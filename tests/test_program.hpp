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

// Runs the test build of the app as a separate program, the way a user does,
// in a temporary folder of its own.

#include "test_image.hpp"
#include "platform.hpp"
#include "winfsp_setup.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

struct Result {
    int code = -1;
    std::string out;   // stdout and stderr together, without \r
};

struct Program {
    PROCESS_INFORMATION process = {};
    HANDLE output = nullptr;
};

inline std::wstring test_folder()
{
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring path = self;
    return path.substr(0, path.find_last_of(L'\\') + 1);
}

inline Program start(const wchar_t* program, const std::wstring& args, DWORD flags,
                     const std::string& input = "")
{
    // An absolute path replaces the folder
    const std::wstring exe = (std::filesystem::path(test_folder()) / program).wstring();
    std::wstring cmd = L"\"" + exe + L"\" " + args;

    SECURITY_ATTRIBUTES inherit = { sizeof(inherit), nullptr, TRUE };
    Program p;
    HANDLE write = nullptr, in_read = nullptr, in_write = nullptr;
    REQUIRE(CreatePipe(&p.output, &write, &inherit, 0));
    REQUIRE(CreatePipe(&in_read, &in_write, &inherit, 1 << 16));
    SetHandleInformation(p.output, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_read;
    si.hStdOutput = si.hStdError = write;
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                             nullptr, nullptr, &si, &p.process);
    CloseHandle(write);
    CloseHandle(in_read);
    DWORD done = 0;
    if (!input.empty())
        WriteFile(in_write, input.data(), static_cast<DWORD>(input.size()), &done, nullptr);
    CloseHandle(in_write);
    REQUIRE(ok);
    return p;
}

inline Result finish(Program& p)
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

inline Result run(const wchar_t* program, const std::wstring& args, const std::string& input = "")
{
    Program p = start(program, args, CREATE_NO_WINDOW, input);
    return finish(p);
}

inline Result ext4w(const std::wstring& args) { return run(L"ext4w_test.exe", args); }

inline bool has(const Result& r, const std::string& text)
{
    return r.out.find(text) != std::string::npos;
}

inline std::string text_of(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    std::string result;
    for (char c : text.str())
        if (c != '\r') result += c;
    return result;
}

template <class Condition>
bool wait_until(Condition condition, int seconds = 10)
{
    for (int i = 0; i < seconds * 50; i++) {
        if (condition())
            return true;
        Sleep(20);
    }
    return condition();
}

// A setting for the test build. Programs started later inherit it.
class Setting {
public:
    Setting(const wchar_t* name, const std::wstring& value) : name_(name)
    {
        SetEnvironmentVariableW(name, value.c_str());
    }
    ~Setting() { SetEnvironmentVariableW(name_, nullptr); }
    Setting(const Setting&) = delete;

private:
    const wchar_t* name_;
};

inline std::wstring autostart_value()
{
    wchar_t value[1024] = {};
    DWORD size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                 ext4windows::APP_NAME, RRF_RT_REG_SZ, nullptr, value, &size);
    return value;
}

// The server stops answering a moment before it is gone, and until then no
// other can start
inline void stop_server()
{
    ext4w(L"quit");
    CHECK(wait_until([] {
        HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, SERVER_MUTEX_NAME);
        if (mutex)
            CloseHandle(mutex);
        return mutex == nullptr;
    }));
}

// Before any Sandbox changes it
inline const std::filesystem::path& real_temp()
{
    static const std::filesystem::path path = std::filesystem::temp_directory_path();
    return path;
}

// The browser inside the window closes after the program, which takes several
// seconds on a busy computer
inline bool remove_folder(const std::filesystem::path& folder)
{
    std::error_code error;
    if (wait_until([&] {
            std::filesystem::remove_all(folder, error);
            return !error;
        }, 30))
        return true;
    std::string left = error.message();
    for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (it->is_regular_file(error))
            left += "\n" + it->path().filename().string();
    UNSCOPED_INFO("Still there: " << left);
    return false;
}

// One per test: an empty folder for settings and temporary files. Whatever the
// test leaves running or registered is removed at the end, even on failure.
class Sandbox {
public:
    std::filesystem::path folder;

    explicit Sandbox(const wchar_t* name = L"")
    {
        static int count = 0;
        folder = real_temp() / (L"ext4w_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                                std::to_wstring(++count) + name);
        std::filesystem::create_directories(folder);
        for (const wchar_t* key : { L"TEMP", L"TMP", L"APPDATA", L"EXT4W_TEST_APPDATA" })
            SetEnvironmentVariableW(key, folder.c_str());
        SetEnvironmentVariableW(L"EXT4W_TEST_OPENED", (folder / L"opened.txt").c_str());
        stop_server();
    }
    ~Sandbox()
    {
        stop_server();
        RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                           ext4windows::APP_NAME);
        CHECK(remove_folder(folder));   // fails when something still holds a file
    }
    Sandbox(const Sandbox&) = delete;

    std::string opened() const
    {
        const std::string text = text_of(folder / L"opened.txt");
        return text.substr(0, 3) == "\xEF\xBB\xBF" ? text.substr(3) : text;   // UTF-8 mark
    }
    std::filesystem::path config() const { return folder / L"Ext4Windows" / L"config.ini"; }
    void write_config(const std::string& text) const
    {
        std::filesystem::create_directories(config().parent_path());
        std::ofstream(config(), std::ios::binary) << text;
    }
};

// A computer without WinFsp. A script stands in for the Windows Installer: it
// writes down what it was asked, keeps the installer and, when `works`, puts
// the real library where the app looks for it.
class NoWinfsp {
public:
    NoWinfsp(const Sandbox& sandbox, int code = 0, bool works = true)
        : folder_(sandbox.folder), real_(ext4windows::winfsp_dll()),
          target_(L"EXT4W_TEST_WINFSP", (folder_ / L"WinFsp").wstring()),
          installer_(L"EXT4W_TEST_MSIEXEC", (folder_ / L"msiexec.cmd").wstring())
    {
        REQUIRE(std::filesystem::exists(real_));
        std::filesystem::create_directories(folder_ / L"WinFsp" / L"bin");
        std::ofstream script(folder_ / L"msiexec.cmd");
        script << "@echo off\n>>\"%~dp0asked.txt\" echo %*\ncopy /y %2 \"%~dp0used.msi\" >nul\n";
        if (works)
            script << "copy /y \"" << std::filesystem::path(real_).string()
                   << "\" \"%~dp0WinFsp\\bin\" >nul\n";
        script << "exit /b " << code << "\n";
    }
    std::string asked() const { return text_of(folder_ / L"asked.txt"); }
    std::string used() const { return text_of(folder_ / L"used.msi"); }
    // The temporary copy of the installer must be gone
    bool cleaned() const
    {
        for (const auto& file : std::filesystem::directory_iterator(folder_))
            if (file.path().filename().wstring().rfind(L"ext4windows_winfsp_", 0) == 0)
                return false;
        return true;
    }
    void put_old_version() const
    {
        std::ifstream file(real_, std::ios::binary);
        std::string dll{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
        const size_t info = dll.find("\xBD\x04\xEF\xFE");   // start of VS_FIXEDFILEINFO
        REQUIRE(info != std::string::npos);
        dll.replace(info + 8, 4, std::string("\0\0\x02\0", 4));   // version 2.0
        std::ofstream(folder_ / L"WinFsp" / L"bin" / L"winfsp-x64.dll", std::ios::binary) << dll;
    }

private:
    std::filesystem::path folder_;
    std::wstring real_;   // before the settings below change where to look
    Setting target_, installer_;
};

inline std::wstring quoted(const TestImage& image) { return L"\"" + image.path + L"\""; }

inline void make_orphan(const TestImage& image)
{
    const uint32_t inode = 12;
    image.poke(1024 + 0xE8, &inode, sizeof(inode));   // s_last_orphan
}
