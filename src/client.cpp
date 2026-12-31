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

#include "client.hpp"
#include "pipe_protocol.hpp"
#include "partition_scanner.hpp"
#include "debug_log.hpp"

#include <windows.h>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace {

// Shows accents and other non-ASCII paths correctly, then puts the terminal
// back as it was. The destructor runs on every way out of the function, like
// the end of a `with` block in Python.
struct Utf8Console {
    UINT previous = GetConsoleOutputCP();
    Utf8Console() { SetConsoleOutputCP(CP_UTF8); }
    ~Utf8Console() { if (previous) SetConsoleOutputCP(previous); }
};

std::string to_utf8(const std::wstring& wide)
{
    if (wide.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                  nullptr, 0, nullptr, nullptr);
    std::string result(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        result.data(), len, nullptr, nullptr);
    return result;
}

void print_error(const std::string& message)
{
    fprintf(stderr, "error: %s\n", message.c_str());
}

// The server holds this mutex while it runs. Checking the pipe instead would
// report "not running" whenever the server is busy with another client.
bool is_server_running()
{
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, SERVER_MUTEX_NAME);
    if (!mutex)
        return false;
    CloseHandle(mutex);
    return true;
}

// Start this same .exe as a background server. DETACHED_PROCESS gives it no
// console and it inherits no handles, so the terminal is free right away.
bool start_server()
{
    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);

    std::wstring cmd = L"\"" + std::wstring(exe_path) + L"\" --server-daemon";
    if (g_debug)
        cmd += L" --debug";

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe_path, cmd.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                        nullptr, nullptr, &si, &pi)) {
        dbg("start_server: CreateProcessW failed err=%lu", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// The server answers one client at a time and recreates the pipe in between,
// so both "busy" and "not found" can be temporary.
HANDLE connect_to_server()
{
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        HANDLE pipe = CreateFileW(PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
            return pipe;

        DWORD err = GetLastError();
        ULONGLONG waited = GetTickCount64() - start;
        if (err == ERROR_PIPE_BUSY && waited < 60000)
            WaitNamedPipeW(PIPE_NAME, 1000);
        else if (err == ERROR_FILE_NOT_FOUND && waited < 5000)
            Sleep(50);
        else {
            dbg("connect_to_server: err=%lu", err);
            return INVALID_HANDLE_VALUE;
        }
    }
}

// Send one command. On success `reply` has the text after "OK ".
int request(const std::string& command, std::string& reply)
{
    if (command.size() >= PIPE_BUFFER_SIZE) {
        print_error("path is too long");
        return EXIT_FAILED;
    }
    if (!is_server_running() && !start_server()) {
        print_error("could not start the background server");
        return EXIT_NO_SERVER;
    }

    HANDLE pipe = connect_to_server();
    if (pipe == INVALID_HANDLE_VALUE) {
        print_error("the background server is not answering");
        return EXIT_NO_SERVER;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);

    std::string response;
    if (pipe_send(pipe, command))
        response = pipe_recv(pipe);
    CloseHandle(pipe);

    if (response.empty()) {
        print_error("the background server closed the connection");
        return EXIT_NO_SERVER;
    }
    if (response.rfind("OK", 0) == 0) {
        reply = response.size() > 3 ? response.substr(3) : "";
        return EXIT_OK;
    }
    print_error(response.rfind("ERROR ", 0) == 0 ? response.substr(6) : response);
    return EXIT_FAILED;
}

int get_mounts(std::vector<MountInfo>& mounts)
{
    if (!is_server_running())
        return EXIT_OK;   // no server means nothing is mounted
    std::string reply;
    int rc = request("STATUS", reply);
    if (rc != EXIT_OK)
        return rc;
    std::istringstream lines(reply);
    std::string line;
    while (std::getline(lines, line)) {
        MountInfo mount;
        if (parse_mount_line(line, mount))
            mounts.push_back(mount);
    }
    return EXIT_OK;
}

std::wstring absolute_path(const std::wstring& path)
{
    DWORD size = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (size == 0)
        return path;
    std::wstring result(size, L'\0');
    result.resize(GetFullPathNameW(path.c_str(), size, result.data(), nullptr));
    return result;
}

int do_mount(const CliArgs& args)
{
    DWORD used = GetLogicalDrives();   // one bit per letter, A is bit 0
    int result = EXIT_OK;
    std::vector<MountInfo> mounted;

    for (const auto& source : args.sources) {
        int disk = 0, partition = 0;
        bool is_partition = true;
        std::wstring path = source;
        if (parse_disk(source, disk, partition))
            path = disk_device_path(disk, partition);
        else if (!is_device_source(source)) {
            path = absolute_path(source);
            is_partition = false;
        }

        wchar_t drive = args.drives.empty() ? 0 : args.drives[0];
        if (drive && (used & (1u << (drive - L'A')))) {
            print_error(std::string("drive ") + static_cast<char>(drive) + ": is already in use");
            result = EXIT_FAILED;
            continue;
        }
        for (wchar_t letter = L'Z'; !drive && letter >= L'D'; letter--)
            if (!(used & (1u << (letter - L'A'))))
                drive = letter;
        if (!drive) {
            print_error("no free drive letter for " + to_utf8(source));
            result = EXIT_FAILED;
            continue;
        }

        MountInfo info;
        info.drive = static_cast<char>(drive);
        info.source = to_utf8(path);
        info.read_only = !args.read_write;

        std::string command = is_partition ? "MOUNT_PARTITION " : "MOUNT ";
        command += info.drive;
        command += info.read_only ? " RO " : " RW ";
        command += info.source;

        std::string reply;
        int rc = request(command, reply);
        if (rc != EXIT_OK) {
            result = rc;
            continue;
        }
        used |= 1u << (drive - L'A');
        mounted.push_back(info);
        if (!args.json)
            printf("Mounted %s on %c: (%s)\n", short_source(info.source).c_str(), info.drive,
                   info.read_only ? "read-only, use --rw to allow writing" : "read-write");
    }

    if (args.json)
        printf("%s\n", mounts_to_json(mounted).c_str());
    return result;
}

int do_unmount(const CliArgs& args)
{
    std::vector<MountInfo> mounts;
    int rc = get_mounts(mounts);
    if (rc != EXIT_OK)
        return rc;

    std::vector<char> drives;
    if (args.all)
        for (const auto& m : mounts) drives.push_back(m.drive);
    else
        for (wchar_t d : args.drives) drives.push_back(static_cast<char>(d));

    if (drives.empty())
        printf("Nothing is mounted.\n");

    int result = EXIT_OK;
    for (char drive : drives) {
        bool found = false;
        for (const auto& m : mounts)
            found = found || m.drive == drive;
        if (!found) {
            print_error(std::string("drive ") + drive + ": is not mounted by Ext4Windows");
            result = EXIT_FAILED;
            continue;
        }
        std::string reply;
        rc = request(std::string("UNMOUNT ") + drive, reply);
        if (rc == EXIT_OK)
            printf("Unmounted %c:\n", drive);
        else
            result = rc;
    }
    return result;
}

int do_status(const CliArgs& args)
{
    std::vector<MountInfo> mounts;
    int rc = get_mounts(mounts);
    if (rc != EXIT_OK)
        return rc;

    if (args.json) {
        printf("%s\n", mounts_to_json(mounts).c_str());
    } else if (mounts.empty()) {
        printf("Nothing is mounted.\n");
    } else {
        printf("DRIVE  MODE        SOURCE\n");
        for (const auto& m : mounts)
            printf("%c:     %-10s  %s\n", m.drive, m.read_only ? "read-only" : "read-write",
                   short_source(m.source).c_str());
    }
    return EXIT_OK;
}

int do_scan(const CliArgs& args)
{
    std::vector<PartitionInfo> partitions;
    DWORD err = scan_ext4_partitions_as_admin(partitions);
    if (err == ERROR_CANCELLED) {
        print_error("Administrator access is needed to read the disks");
        return EXIT_NO_ADMIN;
    }
    if (err != ERROR_SUCCESS) {
        print_error("could not scan the disks (Windows error " + std::to_string(err) + ")");
        return EXIT_FAILED;
    }

    if (args.json) {
        std::string out = "[";
        for (const auto& p : partitions) {
            if (out.size() > 1)
                out += ",";
            out += "{\"source\":\"disk" + std::to_string(p.disk_number) + ":" +
                   std::to_string(p.partition_number) + "\",\"disk\":" +
                   std::to_string(p.disk_number) + ",\"partition\":" +
                   std::to_string(p.partition_number) + ",\"size\":" +
                   std::to_string(p.size_bytes) + "}";
        }
        printf("%s]\n", out.c_str());
    } else if (partitions.empty()) {
        printf("No ext4 partitions found.\n");
    } else {
        printf("SOURCE      SIZE\n");
        for (const auto& p : partitions) {
            std::string name = "disk" + std::to_string(p.disk_number) + ":" +
                               std::to_string(p.partition_number);
            printf("%-10s  %.1f GB\n", name.c_str(), p.size_bytes / (1024.0 * 1024 * 1024));
        }
    }
    return EXIT_OK;
}

int do_quit()
{
    if (!is_server_running()) {
        printf("The background server is not running.\n");
        return EXIT_OK;
    }
    std::string reply;
    int rc = request("QUIT", reply);
    if (rc != EXIT_OK)
        return rc;
    // Wait until it is really gone, so a mount right after this starts a new one.
    for (int i = 0; i < 100 && is_server_running(); i++)
        Sleep(50);
    printf("Background server stopped.\n");
    return EXIT_OK;
}

} // namespace

int client_main(const CliArgs& args)
{
    Utf8Console utf8;
    switch (args.command) {
    case Command::Mount:   return do_mount(args);
    case Command::Unmount: return do_unmount(args);
    case Command::Status:  return do_status(args);
    case Command::Scan:    return do_scan(args);
    case Command::Quit:    return do_quit();
    default:               return EXIT_USAGE;
    }
}
