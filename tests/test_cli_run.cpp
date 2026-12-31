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

#include "test_image.hpp"
#include "pipe_protocol.hpp"

struct Result {
    int code = -1;
    std::string out;   // stdout and stderr together
};

struct Program {
    PROCESS_INFORMATION process = {};
    HANDLE output = nullptr;
};

static Program start(const wchar_t* program, const std::wstring& args, DWORD flags)
{
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring exe = self;
    exe = exe.substr(0, exe.find_last_of(L'\\') + 1) + program;
    std::wstring cmd = L"\"" + exe + L"\" " + args;

    SECURITY_ATTRIBUTES inherit = { sizeof(inherit), nullptr, TRUE };
    Program p;
    HANDLE write = nullptr;
    REQUIRE(CreatePipe(&p.output, &write, &inherit, 0));
    SetHandleInformation(p.output, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = write;
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                             nullptr, nullptr, &si, &p.process);
    CloseHandle(write);
    REQUIRE(ok);
    return p;
}

static Result finish(Program& p)
{
    // This only ends when nobody holds the other side: if the background
    // server kept it open, the terminal would hang here too.
    Result result;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(p.output, buf, sizeof(buf), &got, nullptr) && got > 0)
        for (DWORD i = 0; i < got; i++)
            if (buf[i] != '\r')
                result.out += buf[i];
    CloseHandle(p.output);
    WaitForSingleObject(p.process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(p.process.hProcess, &code);
    CloseHandle(p.process.hProcess);
    CloseHandle(p.process.hThread);
    result.code = static_cast<int>(code);
    return result;
}

static Result run(const wchar_t* program, const std::wstring& args)
{
    Program p = start(program, args, CREATE_NO_WINDOW);
    return finish(p);
}

static Result ext4w(const std::wstring& args) { return run(L"ext4w_test.exe", args); }

static bool has(const Result& r, const std::string& text)
{
    return r.out.find(text) != std::string::npos;
}

// Stops the test server even when a check fails half way
struct ServerGuard {
    ServerGuard() { ext4w(L"quit"); }
    ~ServerGuard() { ext4w(L"quit"); }
};

static std::wstring quoted(const TestImage& image) { return L"\"" + image.path + L"\""; }

TEST_CASE("help, version and start screen need no server", "[cli-run]")
{
    ServerGuard server;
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

// Only commands that never reach the server: this is the real program, so its
// server could be the installed one
TEST_CASE("the full app has the same command line", "[cli-run]")
{
    Result version = run(L"..\\ext4windows.exe", L"--version");
    CHECK(version.code == 0);
    CHECK(version.out == EXT4W_VERSION "\n");
    CHECK(has(run(L"..\\ext4windows.exe", L"help"), "ext4windows mount"));
    CHECK(run(L"..\\ext4windows.exe", L"mout").code == 2);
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
    ServerGuard server;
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
    ServerGuard server;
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
    ServerGuard server;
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
    ServerGuard server;
    TestImage image(L"quit.img");
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    REQUIRE(ext4w(L"mount " + quoted(image)).code == 0);
    CHECK(exists(root));
    CHECK(ext4w(L"quit").out == "Background server stopped.\n");
    CHECK_FALSE(exists(root));
}

TEST_CASE("mount explains files it cannot use", "[cli-run]")
{
    ServerGuard server;
    Result missing = ext4w(L"mount C:\\does\\not\\exist.img");
    CHECK(missing.code == 1);
    CHECK(has(missing, "File not found"));
    TestImage broken(L"broken.img");
    std::vector<char> zeros(4096);
    broken.poke(0, zeros.data(), zeros.size());
    CHECK(ext4w(L"mount " + quoted(broken)).code == 1);
    TestImage orphan(L"orphan.img");
    const uint32_t inode = 12;
    orphan.poke(1024 + 0xE8, &inode, sizeof(inode));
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
    ServerGuard server;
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
