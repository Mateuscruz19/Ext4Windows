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

// Everything that reaches outside the app: Administrator requests, opening
// other programs, and where settings live. It is kept in one place so the
// EXT4W_TEST_INSTANCE build can replace it. Tests then never show a UAC
// prompt, open a browser or change the settings of an installed copy.
//
// Environment variables read only by that build:
//   EXT4W_TEST_ADMIN       "1": behave as if running as Administrator
//   EXT4W_TEST_DENY_ADMIN  "1": behave as if the user refused the UAC prompt
//   EXT4W_TEST_EXE         program to start in place of this one
//   EXT4W_TEST_APPDATA     folder for the settings
//   EXT4W_TEST_OPENED      file that lists what would have been opened
//   EXT4W_TEST_WINFSP      folder where WinFsp would be installed
//   EXT4W_TEST_MSIEXEC     program to run in place of the Windows Installer
//   EXT4W_TEST_UPDATE      address of the releases, in place of GitHub
//   EXT4W_TEST_SETUP       program to run in place of the downloaded setup
//   EXT4W_TEST_INSTALLED   "1": behave as if the setup installed this program

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "debug_log.hpp"
#include "pipe_protocol.hpp"   // EXT4W_INSTANCE

namespace ext4windows {

// Settings folder and "start on login" registry value
inline const wchar_t* APP_NAME = L"Ext4Windows" EXT4W_INSTANCE;

#ifdef EXT4W_TEST_INSTANCE
inline std::wstring test_setting(const wchar_t* name)
{
    wchar_t value[1024] = {};
    DWORD size = GetEnvironmentVariableW(name, value, 1024);
    return size < 1024 ? std::wstring(value, size) : L"";
}
#endif

// Full path of the running .exe, which starts other copies of itself
inline std::wstring exe_path()
{
#ifdef EXT4W_TEST_INSTANCE
    std::wstring other = test_setting(L"EXT4W_TEST_EXE");
    if (!other.empty())
        return other;
#endif
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

inline std::wstring temp_folder()
{
    wchar_t path[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, path);
    return path;
}

// Roaming AppData of the current user
inline std::wstring app_data_folder()
{
#ifdef EXT4W_TEST_INSTANCE
    return test_setting(L"EXT4W_TEST_APPDATA");
#else
    wchar_t* path = nullptr;
    SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &path);
    std::wstring result = path ? path : L"";
    CoTaskMemFree(path);
    return result;
#endif
}

inline bool is_elevated()
{
#ifdef EXT4W_TEST_INSTANCE
    return test_setting(L"EXT4W_TEST_ADMIN") == L"1";
#else
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation = {};
    DWORD size = sizeof(elevation);
    bool elevated = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size) &&
                    elevation.TokenIsElevated;
    CloseHandle(token);
    return elevated;
#endif
}

// Windows cannot raise a running process to Administrator. This runs another
// program with those rights, or a hidden copy of this one, and waits. Returns ERROR_SUCCESS,
// ERROR_CANCELLED when the user refuses, or another Windows error.
inline DWORD run_as_admin(const std::wstring& program, const std::wstring& arguments,
                          DWORD timeout_ms, DWORD* exit_code = nullptr)
{
    const wchar_t* verb = L"runas";
#ifdef EXT4W_TEST_INSTANCE
    if (test_setting(L"EXT4W_TEST_DENY_ADMIN") == L"1")
        return ERROR_CANCELLED;
    verb = L"open";
    const std::wstring before = test_setting(L"EXT4W_TEST_ADMIN");
    SetEnvironmentVariableW(L"EXT4W_TEST_ADMIN", L"1");   // inherited by the copy
#endif
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = verb;
    sei.lpFile = program.c_str();
    sei.lpParameters = arguments.c_str();
    sei.nShow = SW_HIDE;
    BOOL started = ShellExecuteExW(&sei);
    DWORD error = started ? ERROR_SUCCESS : GetLastError();
#ifdef EXT4W_TEST_INSTANCE
    SetEnvironmentVariableW(L"EXT4W_TEST_ADMIN", before.c_str());
#endif
    if (!started)
        return error;

    DWORD wait = WaitForSingleObject(sei.hProcess, timeout_ms);
    if (exit_code)
        GetExitCodeProcess(sei.hProcess, exit_code);
    CloseHandle(sei.hProcess);
    return wait == WAIT_OBJECT_0 ? ERROR_SUCCESS : ERROR_TIMEOUT;
}

// Writes an installer to a new file. The returned handle keeps every other
// program from changing it while it is open. INVALID_HANDLE_VALUE on failure.
inline HANDLE write_locked(const std::wstring& path, const void* data, DWORD size)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return file;
    DWORD done = 0;
    BOOL ok = WriteFile(file, data, size, &done, nullptr) && done == size;
    CloseHandle(file);

    // It will run as Administrator, so check it again once nobody can change it
    file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string copy(size_t(size) + 1, '\0');
    ok = ok && file != INVALID_HANDLE_VALUE &&
         ReadFile(file, copy.data(), size + 1, &done, nullptr) && done == size &&
         memcmp(copy.data(), data, size) == 0;
    if (!ok && file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
    return file;
}

// Open a file, folder or web page with the program Windows uses for it
inline void open_with_windows(const std::wstring& target)
{
#ifdef EXT4W_TEST_INSTANCE
    if (FILE* f = _wfopen(test_setting(L"EXT4W_TEST_OPENED").c_str(), L"a, ccs=UTF-8")) {
        fwprintf(f, L"%ls\n", target.c_str());
        fclose(f);
    }
#else
    ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
}

// The server writes here when debug is on
inline std::wstring server_log_path() { return temp_folder() + L"ext4windows_server.log"; }

inline void open_server_log()
{
    const std::wstring path = server_log_path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (FILE* f = _wfopen(path.c_str(), L"w")) {
            fprintf(f, "No debug log yet.\n\n"
                       "To write one, turn on debug in Settings, or run:\n"
                       "  ext4windows quit\n"
                       "  ext4windows --debug mount <image>\n");
            fclose(f);
        }
    }
    open_with_windows(path);
}

// Programs in this list start when the user logs in
// Docs: https://learn.microsoft.com/en-us/windows/win32/setupapi/run-and-runonce-registry-keys
inline const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

inline bool is_autostart_enabled()
{
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, RRF_RT_REG_SZ, nullptr, nullptr,
                        nullptr) == ERROR_SUCCESS;
}

// The list may not exist yet for a new Windows user. RegCreateKeyExW opens it,
// or makes it when it is missing.
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-regcreatekeyexw
inline void set_autostart(bool enable)
{
    HKEY key = nullptr;
    LSTATUS error = RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, nullptr, 0, KEY_SET_VALUE,
                                    nullptr, &key, nullptr);
    if (error == ERROR_SUCCESS) {
        const std::wstring command = L"\"" + exe_path() + L"\" --server";
        error = enable ? RegSetValueExW(key, APP_NAME, 0, REG_SZ,
                                        reinterpret_cast<const BYTE*>(command.c_str()),
                                        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)))
                       : RegDeleteValueW(key, APP_NAME);
        RegCloseKey(key);
    }
    dbg("AutoStart: enable=%d err=%ld", enable, error);
}

// Name the user types: "ext4windows", or "ext4w" for the terminal-only build
inline std::string program_name()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring name = path;
    name = name.substr(name.find_last_of(L"\\/") + 1);
    name = name.substr(0, name.rfind(L'.'));
    std::string result;
    for (wchar_t c : name)
        result += c < 128 ? static_cast<char>(c) : '?';
    return result;
}

// Start another program as Administrator, without waiting for it
inline void start_as_admin(const wchar_t* program, const std::wstring& arguments)
{
#ifdef EXT4W_TEST_INSTANCE
    open_with_windows(std::wstring(program) + L" " + arguments);
#else
    ShellExecuteW(nullptr, L"runas", program, arguments.c_str(), nullptr, SW_HIDE);
#endif
}

// Raw disks need Administrator. The hidden copy opens the disk and duplicates
// the handle into this process, then leaves its value in a temporary file.
// Returns INVALID_HANDLE_VALUE on failure.
inline HANDLE open_device_as_admin(const std::wstring& device_path, bool read_only)
{
    const std::wstring file = temp_folder() + L"ext4windows_handle_" +
                              std::to_wstring(GetCurrentProcessId()) + L"_" +
                              std::to_wstring(GetTickCount64()) + L".txt";
    DeleteFileW(file.c_str());

    std::wstring arguments = L"--open-device \"" + device_path + L"\" " +
                             std::to_wstring(GetCurrentProcessId()) + L" \"" + file + L"\"";
    if (!read_only)
        arguments += L" --rw";
    DWORD error = run_as_admin(exe_path(), arguments, 60000);
    if (error != ERROR_SUCCESS) {
        dbg("open_device_as_admin: failed err=%lu", error);
        return INVALID_HANDLE_VALUE;
    }

    FILE* f = _wfopen(file.c_str(), L"r");
    if (!f)
        return INVALID_HANDLE_VALUE;
    unsigned long long value = 0;
    if (fscanf(f, "%llu", &value) != 1)
        value = 0;
    fclose(f);
    DeleteFileW(file.c_str());
    return value ? reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value))
                 : INVALID_HANDLE_VALUE;
}

} // namespace ext4windows
