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

// Runs ext4w_test.exe the way a user does and checks what it prints, its exit
// code and the drives it creates. The build uses a server of its own, so an
// installed Ext4Windows is never touched.

#include "test_program.hpp"

#include <algorithm>
#pragma comment(lib, "version.lib")

TEST_CASE("help, version and start screen need no server", "[cli-run]")
{
    Sandbox sandbox;
    Result version = ext4w(L"--version");
    CHECK(version.code == 0);
    CHECK(version.out == EXT4W_VERSION "\n");
    Result help = ext4w(L"help");
    CHECK(help.code == 0);
    CHECK(has(help, "Exit codes:"));
    CHECK(has(help, "ext4w_test mount"));
    Result start = ext4w(L"");
    CHECK(start.code == 0);
    CHECK(has(start, "All commands: ext4w_test help"));
    CHECK(ext4w(L"status").out == "Nothing is mounted.\n");
    CHECK(ext4w(L"status --json").out == "[]\n");
    CHECK(ext4w(L"unmount --all").out == "Nothing is mounted.\n");
    CHECK(ext4w(L"quit").out == "The background server is not running.\n");
}

TEST_CASE("the full app has the same command line", "[cli-run]")
{
    Result version = run(L"ext4windows_test.exe", L"--version");
    CHECK(version.code == 0);
    CHECK(version.out == EXT4W_VERSION "\n");
    CHECK(has(run(L"ext4windows_test.exe", L"help"), "ext4windows_test mount"));
    CHECK(run(L"ext4windows_test.exe", L"mout").code == 2);
}

TEST_CASE("wrong usage exits with 2 and explains why", "[cli-run]")
{
    Result r = ext4w(L"mout");
    CHECK(r.code == 2);
    CHECK(has(r, "unknown command 'mout'"));
    CHECK(ext4w(L"mount").code == 2);
    CHECK(ext4w(L"status --rw").code == 2);
}

TEST_CASE("mount, use, list and unmount an image", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"cli a\u00e7\u00e3o.img", [] { img_write("/img/a.txt", "from linux"); });
    const wchar_t letter = free_drive_letter();
    const std::wstring drive(1, letter);
    const std::string narrow(1, static_cast<char>(letter));

    Result mount = ext4w(L"mount " + quoted(image) + L" " + drive + L":");
    CHECK(mount.code == 0);
    CHECK(has(mount, "on " + narrow + ": (read-only"));
    CHECK(read_file(drive + L":\\a.txt") == "from linux");
    CHECK_FALSE(write_file(drive + L":\\b.txt", "x"));

    CHECK(has(ext4w(L"status"), narrow + ":     read-only"));
    CHECK(has(ext4w(L"status --json"), "\"drive\":\"" + narrow + ":\""));
    CHECK(has(ext4w(L"status --json"), "\"mode\":\"ro\""));

    Result twice = ext4w(L"mount " + quoted(image) + L" --rw");
    CHECK(twice.code == 1);
    CHECK(has(twice, "Already mounted on " + narrow + ":"));
    TestImage other(L"other.img");
    Result busy = ext4w(L"mount " + quoted(other) + L" " + drive + L":");
    CHECK(busy.code == 1);
    CHECK(has(busy, "already in use"));

    CHECK(ext4w(L"unmount " + drive + L":").out == "Unmounted " + narrow + ":\n");
    CHECK_FALSE(exists(drive + L":\\"));
    CHECK(ext4w(L"unmount " + drive + L":").code == 1);
}

TEST_CASE("--rw allows writing and several images get their own letters", "[cli-run]")
{
    Sandbox sandbox;
    TestImage one(L"rw1.img"), two(L"rw2.img");
    const wchar_t letter = free_drive_letter();
    Result r = ext4w(L"mount " + quoted(one) + L" " + quoted(two) + L" --rw --json");
    CHECK(r.code == 0);
    CHECK(has(r, "\"mode\":\"rw\""));
    CHECK(write_file(std::wstring(1, letter) + L":\\new.txt", "x"));
    CHECK(read_file(std::wstring(1, letter) + L":\\new.txt") == "x");
    CHECK(ext4w(L"unmount --all").code == 0);
    CHECK(ext4w(L"status").out == "Nothing is mounted.\n");
}

TEST_CASE("--foreground mounts until it is interrupted", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"front.img", [] { img_write("/img/a.txt", "x"); });
    const std::wstring drive = std::wstring(1, free_drive_letter()) + L":";
    if (!GetConsoleCP())
        AllocConsole();   // Ctrl+Break only reaches programs in the same console
    // A group of its own, so Ctrl+Break does not also stop this test
    Program p = start(L"ext4w_test.exe", L"mount " + quoted(image) + L" " + drive +
                      L" --foreground", CREATE_NEW_PROCESS_GROUP);
    for (int i = 0; i < 500 && !exists(drive + L"\\a.txt"); i++)
        Sleep(20);
    CHECK(read_file(drive + L"\\a.txt") == "x");
    CHECK(ext4w(L"status").out == "Nothing is mounted.\n");   // no server involved

    if (!GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, p.process.dwProcessId)) {
        TerminateProcess(p.process.hProcess, 99);
        FAIL_CHECK("could not send Ctrl+Break");
    }
    Result r = finish(p);
    CHECK(r.code == 0);
    CHECK(has(r, "Unmounting... OK!"));
    CHECK_FALSE(exists(drive + L"\\"));
}

TEST_CASE("quit unmounts everything", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"quit.img");
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    REQUIRE(ext4w(L"mount " + quoted(image)).code == 0);
    CHECK(exists(root));
    CHECK(ext4w(L"quit").out == "Background server stopped.\n");
    CHECK_FALSE(exists(root));
}

TEST_CASE("mount explains files it cannot use", "[cli-run]")
{
    Sandbox sandbox;
    Result missing = ext4w(L"mount C:\\does\\not\\exist.img");
    CHECK(missing.code == 1);
    CHECK(has(missing, "File not found"));
    TestImage broken(L"broken.img");
    std::vector<char> zeros(4096);
    broken.poke(0, zeros.data(), zeros.size());
    CHECK(ext4w(L"mount " + quoted(broken)).code == 1);
    TestImage orphan(L"orphan.img");
    make_orphan(orphan);
    CHECK(has(ext4w(L"mount " + quoted(orphan) + L" --rw"), "Boot Linux"));
}

// Talks to the server directly, as another program could
static std::string ask_server(const std::string& command)
{
    for (int i = 0; i < 100; i++) {
        HANDLE pipe = CreateFileW(PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(20);
            continue;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
        std::string reply = pipe_send(pipe, command) ? pipe_recv(pipe) : "";
        CloseHandle(pipe);
        return reply;
    }
    return "<no server>";
}

TEST_CASE("the server refuses bad requests and keeps running", "[cli-run]")
{
    Sandbox sandbox;
    ext4w(L"mount C:\\does\\not\\exist.img");   // starts it
    CHECK(ask_server("NONSENSE") == "ERROR Unknown command: NONSENSE");
    CHECK(ask_server("MOUNT").rfind("ERROR Usage", 0) == 0);
    CHECK(ask_server("MOUNT Z RO").rfind("ERROR Usage", 0) == 0);
    CHECK(ask_server("MOUNT 1 RO C:\\a.img") == "ERROR Invalid drive letter");
    CHECK(ask_server("MOUNT Z RO C:\\a\\..\\b.img") == "ERROR Path contains invalid sequences");
    CHECK(ask_server("MOUNT_PARTITION Z").rfind("ERROR Usage", 0) == 0);
    CHECK(ask_server("MOUNT_PARTITION 1 RO x") == "ERROR Invalid drive letter");
    CHECK(ask_server("UNMOUNT").rfind("ERROR Usage", 0) == 0);
    CHECK(ask_server("UNMOUNT Q") == "ERROR Drive Q: is not mounted");
    CHECK(ask_server("MOUNT Z RO C:\\" + std::string(6000, 'x')).rfind("ERROR File not found", 0) == 0);
    CHECK(ask_server("STATUS") == "OK No active mounts");
}

// As Administrator this once mounted over the drive and hid it, even C:
TEST_CASE("the server never mounts over a drive that exists", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"over.img");
    UsedLetter used;
    const std::string drive(1, static_cast<char>(used.letter));
    const std::string path = ext4windows::wide_to_utf8(image.path.c_str());
    ext4w(L"mount C:\\does\\not\\exist.img");   // starts it
    CHECK(ask_server("MOUNT " + drive + " RO " + path) == "ERROR Drive " + drive + ": is already in use");
    CHECK(ask_server("MOUNT_PARTITION " + drive + " RO \\\\?\\" + path) ==
          "ERROR Drive " + drive + ": is already in use");
    CHECK(ask_server("STATUS") == "OK No active mounts");
}

// ============================================================
//  Partitions. Image files stand in for them, and the copy of the program
//  that would be Administrator runs without a prompt (see platform.hpp).
// ============================================================

TEST_CASE("scan lists ext4 partitions", "[cli-run][partition]")
{
    Sandbox sandbox;
    TestImage one(L"p1.img"), two(L"p2.img"), broken(L"p3.img");
    std::vector<char> zeros(4096);
    broken.poke(0, zeros.data(), zeros.size());
    Setting partitions(L"EXT4W_TEST_PARTITIONS", one.path + L";" + broken.path + L";" + two.path);

    Result r = ext4w(L"scan");
    CHECK(r.code == 0);
    CHECK(r.out == "SOURCE      SIZE\ndisk0:1     0.0 GB\ndisk0:2     0.0 GB\n");
    CHECK(ext4w(L"scan --json").out ==
          "[{\"source\":\"disk0:1\",\"disk\":0,\"partition\":1,\"size\":33554432},"
          "{\"source\":\"disk0:2\",\"disk\":0,\"partition\":2,\"size\":33554432}]\n");

    Setting admin(L"EXT4W_TEST_ADMIN", L"1");   // already Administrator: no second program
    CHECK(has(ext4w(L"scan"), "disk0:2"));
}

TEST_CASE("scan explains when it finds nothing or is refused", "[cli-run][partition]")
{
    Sandbox sandbox;
    TestImage broken(L"p4.img");
    std::vector<char> zeros(4096);
    broken.poke(0, zeros.data(), zeros.size());
    {
        Setting partitions(L"EXT4W_TEST_PARTITIONS", broken.path);
        CHECK(ext4w(L"scan").out == "No ext4 partitions found.\n");
        CHECK(ext4w(L"scan --json").out == "[]\n");
    }
    // Reads the real disks. Whatever they hold, it must end well.
    CHECK(ext4w(L"scan").code == 0);

    Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
    Result r = ext4w(L"scan");
    CHECK(r.code == 4);
    CHECK(has(r, "Administrator access is needed"));
}

TEST_CASE("a partition can be mounted, written and unmounted", "[cli-run][partition]")
{
    Sandbox sandbox;
    TestImage image(L"p5.img", [] { img_write("/img/a.txt", "from linux"); });
    const std::wstring device = L"\\\\?\\" + image.path;
    const std::wstring drive = std::wstring(1, free_drive_letter()) + L":";

    REQUIRE(ext4w(L"mount \"" + device + L"\" " + drive).code == 0);
    CHECK(read_file(drive + L"\\a.txt") == "from linux");
    CHECK_FALSE(write_file(drive + L"\\b.txt", "x"));
    Result twice = ext4w(L"mount \"" + device + L"\"");
    CHECK(twice.code == 1);
    CHECK(has(twice, "Already mounted on"));
    REQUIRE(ext4w(L"unmount " + drive).code == 0);

    REQUIRE(ext4w(L"mount \"" + device + L"\" --rw " + drive).code == 0);
    CHECK(write_file(drive + L"\\b.txt", "from windows"));
    REQUIRE(ext4w(L"unmount " + drive).code == 0);
    stop_server();

    Setting admin(L"EXT4W_TEST_ADMIN", L"1");
    REQUIRE(ext4w(L"mount \"" + device + L"\" " + drive).code == 0);
    CHECK(read_file(drive + L"\\b.txt") == "from windows");
}

TEST_CASE("mounting a partition explains what went wrong", "[cli-run][partition]")
{
    Sandbox sandbox;
    CHECK(has(ext4w(L"mount disk99:1"), "Failed to open partition"));
    TestImage orphan(L"p6.img");
    make_orphan(orphan);
    CHECK(has(ext4w(L"mount \"\\\\?\\" + orphan.path + L"\" --rw"), "Boot Linux"));
    TestImage broken(L"p7.img");
    std::vector<char> zeros(4096);
    broken.poke(0, zeros.data(), zeros.size());
    CHECK(has(ext4w(L"mount \"\\\\?\\" + broken.path + L"\""), "Mount failed on"));
    Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
    stop_server();
    CHECK(has(ext4w(L"mount \"\\\\?\\" + orphan.path + L"\""), "Failed to open partition"));
}

TEST_CASE("the helper that opens disks fails cleanly", "[cli-run][partition]")
{
    Sandbox sandbox;
    const std::wstring file = (sandbox.folder / L"handle.txt").wstring();
    const std::wstring pid = std::to_wstring(GetCurrentProcessId());
    CHECK(ext4w(L"--open-device C:\\missing.img " + pid + L" \"" + file + L"\"").code == 1);
    TestImage image(L"p8.img");
    CHECK(ext4w(L"--open-device " + quoted(image) + L" 0 \"" + file + L"\"").code == 1);
    CHECK(ext4w(L"--scan-save C:\\missing\\x.txt").code == 1);

    // The value it writes is a handle of this process
    REQUIRE(ext4w(L"--open-device " + quoted(image) + L" " + pid + L" \"" + file + L"\"").code == 0);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(text_of(file))));
    LARGE_INTEGER size = {};
    CHECK(GetFileSizeEx(h, &size));
    CHECK(size.QuadPart == 32 * 1024 * 1024);
    CloseHandle(h);
}

// Closes what this process has open at that path and returns how many there were
static int close_handles_to(const std::wstring& path)
{
    int closed = 0;
    for (uintptr_t value = 4; value < 0x4000; value += 4) {
        HANDLE h = reinterpret_cast<HANDLE>(value);
        wchar_t name[MAX_PATH] = {};
        if (GetFileType(h) == FILE_TYPE_DISK && GetFinalPathNameByHandleW(h, name, MAX_PATH, 0) &&
            path.substr(path.rfind(L'\\')) == std::wstring(name).substr(std::wstring(name).rfind(L'\\'))) {
            CloseHandle(h);
            closed++;
        }
    }
    return closed;
}

TEST_CASE("a helper that cannot report back leaves the disk closed", "[cli-run][partition]")
{
    Sandbox sandbox;
    TestImage image(L"p10.img");
    REQUIRE(close_handles_to(image.path) == 0);
    REQUIRE(ext4w(L"--open-device " + quoted(image) + L" " + std::to_wstring(GetCurrentProcessId()) +
                  L" C:\\missing\\x.txt").code == 1);
    CHECK(close_handles_to(image.path) == 0);
}

static Result foreground(const std::wstring& args, const std::wstring& drive, bool ask = true)
{
    if (!GetConsoleCP())
        AllocConsole();
    Program p = start(L"ext4w_test.exe", L"mount " + args + L" " + (ask ? drive : L"") + L" --foreground",
                      CREATE_NEW_PROCESS_GROUP);
    wait_until([&] {
        return exists(drive + L"\\") || WaitForSingleObject(p.process.hProcess, 0) == WAIT_OBJECT_0;
    });
    if (exists(drive + L"\\") && !GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, p.process.dwProcessId))
        TerminateProcess(p.process.hProcess, 99);
    return finish(p);
}

TEST_CASE("--foreground works with partitions and explains failures", "[cli-run][partition]")
{
    Sandbox sandbox;
    TestImage image(L"p9.img");
    const std::wstring device = L"\"\\\\?\\" + image.path + L"\"";
    const std::wstring drive = std::wstring(1, free_drive_letter()) + L":";
    for (const wchar_t* admin : { L"0", L"1" }) {
        Setting setting(L"EXT4W_TEST_ADMIN", admin);
        Result r = foreground(device + L" --rw", drive);
        CHECK(r.code == 0);
        CHECK(has(r, "Mode: read-write"));
        CHECK(has(r, "Unmounting... OK!"));
    }
    // Without a letter it takes the first free one, which is the same
    CHECK(has(foreground(device, drive, false), "Mode: read-only (safe)"));
    CHECK(has(foreground(L"C:\\missing.img", drive), "file not found"));
    CHECK(has(foreground(L"disk99:1", drive), "could not open the partition"));
    make_orphan(image);
    Result orphan = foreground(device + L" --rw", drive);
    CHECK(orphan.code == 1);
    CHECK(has(orphan, "Boot Linux"));
}

// The list of paths is also longer than one pipe buffer
TEST_CASE("many images can be mounted at the same time", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"many.img");
    int mounted = 0;
    for (; mounted < 20; mounted++) {
        const std::wstring name = std::to_wstring(mounted) + std::wstring(150, L'x') + L".img";
        const std::wstring link = L"\\\\?\\" + (sandbox.folder / name).wstring();
        REQUIRE(CreateHardLinkW(link.c_str(), image.path.c_str(), nullptr));
        const Result r = ext4w(L"mount \"" + link.substr(4) + L"\"");
        INFO(r.out);
        REQUIRE(r.code == 0);
    }
    REQUIRE(mounted == 20);
    const Result r = ext4w(L"status");
    CHECK(std::count(r.out.begin(), r.out.end(), '\n') >= mounted);
}

TEST_CASE("a command right after quit starts a new server", "[cli-run]")
{
    Sandbox sandbox;
    TestImage image(L"again.img");
    HANDLE mutex = CreateMutexW(nullptr, TRUE, SERVER_MUTEX_NAME);   // the old one, closing
    Program mount = start(L"ext4w_test.exe", L"mount " + quoted(image), CREATE_NO_WINDOW);
    Sleep(500);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    CHECK(finish(mount).code == 0);

    // A second server leaves the first alone
    CHECK(run(L"ext4w_test.exe", L"--server-daemon").code == 0);
    CHECK(has(ext4w(L"status"), "again.img"));
}

// A second one waited in line and took over after quit
TEST_CASE("a server that opens slowly is started only once", "[cli-run]")
{
    Sandbox sandbox;
    const auto script = sandbox.folder / L"slow.cmd";
    std::ofstream(script) << "@echo off\necho started>> \"%~dp0starts.txt\"\n"
                             "ping -n 2 127.0.0.1 >nul\n"   // about one second
                          << "start \"\" /b \"" << std::filesystem::path(test_folder()).string()
                          << "ext4w_test.exe\" %*\n";
    TestImage image(L"slow.img");
    {
        Setting exe(L"EXT4W_TEST_EXE", script.wstring());
        CHECK(ext4w(L"mount " + quoted(image)).code == 0);
    }
    CHECK(text_of(sandbox.folder / L"starts.txt") == "started\n");
    CHECK(ext4w(L"quit").out == "Background server stopped.\n");
    CHECK(ext4w(L"quit").out == "The background server is not running.\n");
}

// An old Visual C++ library on the computer crashed the program (issue 7)
TEST_CASE("the programs need no Visual C++ library", "[cli-run]")
{
    for (const wchar_t* program : { L"ext4w_test.exe", L"ext4windows_test.exe" }) {
        std::string exe = text_of(test_folder() + program);
        REQUIRE(exe.size() > 100000);
        for (char& c : exe)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        CHECK(exe.find("kernel32.dll") != std::string::npos);   // this is how a library appears
        CHECK(exe.find("msvcp140") == std::string::npos);
        CHECK(exe.find("vcruntime140") == std::string::npos);
        CHECK(exe.find("ucrtbase") == std::string::npos);
    }
}

// ============================================================
//  WinFsp, the driver that creates the drives, comes inside the program
// ============================================================

TEST_CASE("the program opens alone in a folder", "[cli-run][winfsp]")
{
    Sandbox sandbox;
    const auto exe = sandbox.folder / L"alone.exe";
    std::filesystem::copy_file(test_folder() + L"ext4w_test.exe", exe);
    Result r = run(exe.c_str(), L"version");
    CHECK(r.code == 0);
    CHECK(r.out == EXT4W_VERSION "\n");
}

TEST_CASE("without WinFsp a mount says how to install it, and then works", "[cli-run][winfsp]")
{
    Sandbox sandbox;
    TestImage image(L"driver.img", [] { img_write("/img/a.txt", "from linux"); });
    NoWinfsp missing(sandbox);
    const std::wstring drive = std::wstring(1, free_drive_letter()) + L":";

    Result r = ext4w(L"mount " + quoted(image) + L" " + drive);
    CHECK(r.code == 1);
    CHECK(has(r, "WinFsp, the driver that creates the drives, is missing or too old."));
    CHECK(has(r, "ext4w_test install-winfsp"));
    r = ext4w(L"mount " + quoted(image) + L" " + drive + L" --foreground");
    CHECK(r.code == 1);
    CHECK(has(r, "ext4w_test install-winfsp"));

    r = ext4w(L"install-winfsp");
    CHECK(r.code == 0);
    CHECK(r.out == "WinFsp is installed.\n");
    CHECK(missing.asked().rfind("/i \"", 0) == 0);
    CHECK(missing.asked().find("/passive /norestart") != std::string::npos);
    CHECK(missing.asked().find("MSIRESTARTMANAGERCONTROL=Disable") != std::string::npos);
    CHECK(missing.used().size() > 2000000);
    CHECK(missing.used() == text_of(test_folder() + L"..\\winfsp.msi"));
    CHECK(missing.cleaned());

    // The same server finds it, without starting again
    CHECK(ext4w(L"mount " + quoted(image) + L" " + drive).code == 0);
    CHECK(read_file(drive + L"\\a.txt") == "from linux");

    // Asked again, it repairs
    CHECK(ext4w(L"install-winfsp").code == 0);
    CHECK(missing.asked().find("\n/fomus \"") != std::string::npos);
}

TEST_CASE("an old WinFsp is replaced", "[cli-run][winfsp]")
{
    Sandbox sandbox;
    TestImage image(L"olddriver.img");
    NoWinfsp missing(sandbox);
    missing.put_old_version();
    CHECK(has(ext4w(L"mount " + quoted(image)), "missing or too old"));
    CHECK(ext4w(L"install-winfsp").code == 0);
    CHECK(missing.asked().rfind("/i \"", 0) == 0);
    CHECK(ext4w(L"mount " + quoted(image)).code == 0);
}

TEST_CASE("the WinFsp installer can fail, be refused or want a restart", "[cli-run][winfsp]")
{
    struct { int code; bool works; int exit; const char* text; } cases[] = {
        { 3010, true, 0, "Restart Windows to finish" },
        { 1641, true, 0, "Restart Windows to finish" },
        { 1602, false, 4, "Administrator access is needed" },
        { 1618, false, 1, "Windows error 1618" },
        { 0, false, 1, "Windows error 1603" },   // says yes, but nothing was installed
    };
    for (const auto& c : cases) {
        INFO("installer code " << c.code);
        Sandbox sandbox;
        NoWinfsp missing(sandbox, c.code, c.works);
        Result r = ext4w(L"install-winfsp");
        CHECK(r.code == c.exit);
        CHECK(has(r, c.text));
        CHECK(missing.cleaned());
    }
    Sandbox sandbox;
    NoWinfsp missing(sandbox);
    Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
    CHECK(ext4w(L"install-winfsp").code == 4);
    CHECK(missing.asked().empty());
    CHECK(missing.cleaned());
}

// Explorer shows it, and the installer takes its own version from there
TEST_CASE("the version is written in both programs", "[cli-run]")
{
    for (const wchar_t* program : { L"ext4w_test.exe", L"ext4windows_test.exe" }) {
        CAPTURE(program);
        const std::wstring exe = test_folder() + program;
        DWORD unused = 0;
        std::vector<char> info(GetFileVersionInfoSizeW(exe.c_str(), &unused));
        REQUIRE_FALSE(info.empty());
        REQUIRE(GetFileVersionInfoW(exe.c_str(), 0, static_cast<DWORD>(info.size()), info.data()));
        wchar_t* text = nullptr;
        UINT length = 0;
        REQUIRE(VerQueryValueW(info.data(), L"\\StringFileInfo\\040904B0\\ProductVersion",
                               reinterpret_cast<void**>(&text), &length));
        CHECK(ext4windows::wide_to_utf8(text) == EXT4W_VERSION);
        VS_FIXEDFILEINFO* fixed = nullptr;
        REQUIRE(VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &length));
        CHECK(std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." +
              std::to_string(LOWORD(fixed->dwFileVersionMS)) + "." +
              std::to_string(HIWORD(fixed->dwFileVersionLS)) == EXT4W_VERSION);
    }
}
