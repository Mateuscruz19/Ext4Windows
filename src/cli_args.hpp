// Ext4Windows — Mount ext4 partitions as Windows drive letters
// Copyright (C) 2026 Mateus Cruz
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, see <https://www.gnu.org/licenses/>.

#pragma once

// Command line parsing and text formatting for the CLI. Everything here works
// only on its arguments (no console, disk or server), so tests can call it
// directly. See tests/test_cli_args.cpp.

#include <cstdio>
#include <cwctype>
#include <string>
#include <vector>

// Exit codes. Scripts read them as %ERRORLEVEL% or $LASTEXITCODE.
enum ExitCode {
    EXIT_OK = 0,
    EXIT_FAILED = 1,       // the operation failed (reason on stderr)
    EXIT_USAGE = 2,        // wrong command line
    EXIT_NO_SERVER = 3,    // the background server cannot be reached
    EXIT_NO_ADMIN = 4,     // the Administrator prompt was refused
};

enum class Command { None, Mount, Unmount, Status, Scan, Quit, InstallWinfsp, Help, Version };

struct CliArgs {
    Command command = Command::None;
    std::vector<std::wstring> sources;
    std::vector<wchar_t> drives;
    bool read_write = false;   // read-only unless --rw is given
    bool json = false;
    bool all = false;
    bool foreground = false;
    std::wstring error;        // not empty = wrong usage
};

struct MountInfo {
    char drive = 0;
    std::string source;
    bool read_only = true;
};

// "Z", "z:" and "Z:\" all mean drive Z. Returns 0 for anything else.
inline wchar_t parse_drive(const std::wstring& arg)
{
    if (arg.empty() || arg.size() > 3)
        return 0;
    wchar_t letter = static_cast<wchar_t>(towupper(arg[0]));
    if (letter < L'A' || letter > L'Z')
        return 0;
    if (arg.size() >= 2 && arg[1] != L':')
        return 0;
    if (arg.size() == 3 && arg[2] != L'\\' && arg[2] != L'/')
        return 0;
    return letter;
}

// "disk0:6" -> disk 0, partition 6.
inline bool parse_disk(const std::wstring& arg, int& disk, int& partition)
{
    if (arg.size() < 7 || _wcsnicmp(arg.c_str(), L"disk", 4) != 0)
        return false;
    size_t colon = arg.find(L':');
    if (colon == std::wstring::npos)
        return false;

    auto number = [](const std::wstring& text, int& out) {
        if (text.empty() || text.size() > 4)
            return false;
        out = 0;
        for (wchar_t c : text) {
            if (c < L'0' || c > L'9')
                return false;
            out = out * 10 + (c - L'0');
        }
        return true;
    };
    return number(arg.substr(4, colon - 4), disk) &&
           number(arg.substr(colon + 1), partition) && partition > 0;
}

inline std::wstring disk_device_path(int disk, int partition)
{
    return L"\\\\?\\GLOBALROOT\\Device\\Harddisk" + std::to_wstring(disk) +
           L"\\Partition" + std::to_wstring(partition);
}

inline bool is_device_source(const std::wstring& arg)
{
    return arg.rfind(L"\\\\?\\", 0) == 0 || arg.rfind(L"\\\\.\\", 0) == 0;
}

// Opposite of disk_device_path: shows partitions the way users type them.
// Image paths come back unchanged.
inline std::string short_source(const std::string& source)
{
    int disk = 0, partition = 0, used = 0;
    if (sscanf(source.c_str(), "\\\\?\\GLOBALROOT\\Device\\Harddisk%d\\Partition%d%n",
               &disk, &partition, &used) == 2 &&
        used == static_cast<int>(source.size()))
        return "disk" + std::to_string(disk) + ":" + std::to_string(partition);
    return source;
}

inline CliArgs parse_cli(const std::vector<std::wstring>& args)
{
    CliArgs cli;
    bool ro = false;
    bool have_command = false;
    std::vector<std::wstring> words;

    auto fail = [&cli](const std::wstring& message) {
        if (cli.error.empty())
            cli.error = message;
    };

    for (const auto& arg : args) {
        if (arg == L"-h" || arg == L"--help" || arg == L"/?") {
            cli = CliArgs();
            cli.command = Command::Help;
            return cli;
        }
        if (arg == L"-V" || arg == L"--version") {
            cli = CliArgs();
            cli.command = Command::Version;
            return cli;
        }
        if (arg == L"--rw") cli.read_write = true;
        else if (arg == L"--ro") ro = true;
        else if (arg == L"--json") cli.json = true;
        else if (arg == L"--all" || arg == L"-a") cli.all = true;
        else if (arg == L"--foreground" || arg == L"-f") cli.foreground = true;
        else if (arg == L"--debug") continue;   // handled by wmain
        else if (arg == L"--scan" && !have_command) {
            cli.command = Command::Scan;        // old spelling
            have_command = true;
        }
        else if (arg.size() > 1 && arg[0] == L'-')
            fail(L"unknown option '" + arg + L"'");
        else if (!have_command) {
            have_command = true;
            int disk, partition;
            if (arg == L"mount") cli.command = Command::Mount;
            else if (arg == L"unmount" || arg == L"umount") cli.command = Command::Unmount;
            else if (arg == L"status" || arg == L"list") cli.command = Command::Status;
            else if (arg == L"scan") cli.command = Command::Scan;
            else if (arg == L"quit") cli.command = Command::Quit;
            else if (arg == L"install-winfsp") cli.command = Command::InstallWinfsp;
            else if (arg == L"help") cli.command = Command::Help;
            else if (arg == L"version") cli.command = Command::Version;
            else if (arg.find_first_of(L"\\/.") != std::wstring::npos ||
                     parse_disk(arg, disk, partition)) {
                // "ext4windows linux.img Z:" is short for "mount linux.img Z:"
                cli.command = Command::Mount;
                words.push_back(arg);
            }
            else
                fail(L"unknown command '" + arg + L"'");
        }
        else
            words.push_back(arg);
    }

    for (const auto& word : words) {
        if (wchar_t drive = parse_drive(word))
            cli.drives.push_back(drive);
        else
            cli.sources.push_back(word);
    }

    if (!cli.error.empty())
        return cli;
    if (!have_command) {
        if (!args.empty() && (cli.read_write || ro || cli.json || cli.all || cli.foreground))
            fail(L"missing command");
        return cli;
    }

    const bool mount = cli.command == Command::Mount;
    if ((cli.read_write || ro || cli.foreground) && !mount)
        fail(L"--rw, --ro and --foreground only work with mount");
    if (cli.read_write && ro)
        fail(L"use --rw or --ro, not both");
    if (cli.all && cli.command != Command::Unmount)
        fail(L"--all only works with unmount");
    if (cli.json && (cli.foreground || cli.command == Command::Quit ||
                     cli.command == Command::InstallWinfsp ||
                     cli.command == Command::Unmount))
        fail(L"--json works with mount, status and scan");

    if (mount) {
        if (cli.sources.empty())
            fail(L"mount needs an image file or a partition such as disk0:2");
        if (cli.drives.size() > 1 || (!cli.drives.empty() && cli.sources.size() > 1))
            fail(L"give one drive letter for one source, or no letter for several sources");
        if (cli.foreground && cli.sources.size() > 1)
            fail(L"--foreground mounts one source at a time");
    } else if (cli.command == Command::Unmount) {
        if (!cli.sources.empty())
            fail(L"'" + cli.sources[0] + L"' is not a drive letter");
        if (cli.drives.empty() != cli.all)
            fail(L"unmount needs drive letters, or --all");
    } else if (!cli.sources.empty() || !cli.drives.empty()) {
        fail(cli.command == Command::Scan
            ? L"scan only lists partitions. To mount one: mount disk0:2 Z:"
            : L"this command takes no arguments");
    }
    return cli;
}

// One line of the server's STATUS reply: "Z: C:\linux.img (read-only)".
inline bool parse_mount_line(const std::string& line, MountInfo& out)
{
    static const std::string ro = " (read-only)", rw = " (read-write)";
    if (line.size() < 4 || line[1] != ':' || line[2] != ' ')
        return false;
    auto ends_with = [&line](const std::string& end) {
        return line.size() > 3 + end.size() &&
               line.compare(line.size() - end.size(), end.size(), end) == 0;
    };
    size_t tail = ends_with(ro) ? ro.size() : ends_with(rw) ? rw.size() : 0;
    if (tail == 0)
        return false;
    out.drive = line[0];
    out.source = line.substr(3, line.size() - 3 - tail);
    out.read_only = tail == ro.size();
    return true;
}

// Quote text for JSON. Backslashes matter most: every Windows path has them.
inline std::string json_string(const std::string& text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            char code[8];
            snprintf(code, sizeof(code), "\\u%04x", c);
            out += code;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

inline std::string mounts_to_json(const std::vector<MountInfo>& mounts)
{
    std::string out = "[";
    for (const auto& m : mounts) {
        if (out.size() > 1)
            out += ",";
        out += std::string("{\"drive\":\"") + m.drive + ":\",\"source\":" +
               json_string(short_source(m.source)) + ",\"mode\":\"" +
               (m.read_only ? "ro" : "rw") + "\"}";
    }
    return out + "]";
}
