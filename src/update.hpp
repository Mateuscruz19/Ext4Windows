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

// Finds, downloads and starts a newer version of the app. The server uses the
// first part for its notice, and the window uses all of it.

#include "platform.hpp"
#include "utils.hpp"

#include <bcrypt.h>
#include <winhttp.h>

#include <filesystem>
#include <sstream>

#pragma comment(lib, "bcrypt.lib")    // BCryptHash
#pragma comment(lib, "winhttp.lib")   // WinHttpOpen and the rest

// Held by the new setup once Windows let it run. Must match ext4windows.iss
static const wchar_t* SETUP_MUTEX_NAME = L"Local\\Ext4WindowsSetup" EXT4W_INSTANCE;

namespace ext4windows {

// Where the releases are. Tests use a server of their own, or none.
inline std::wstring releases_url()
{
#ifdef EXT4W_TEST_INSTANCE
    return test_setting(L"EXT4W_TEST_UPDATE");
#else
    return L"https://github.com/Mateuscruz19/Ext4Windows/releases";
#endif
}

// A file from the web. Empty when anything goes wrong, or when it is larger
// than `limit`.
// Docs: https://learn.microsoft.com/en-us/windows/win32/winhttp/winhttp-sessions-overview
inline std::string download(const std::wstring& url, size_t limit)
{
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTSW parts = { sizeof(parts) };
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
        return "";

    std::string data;
    bool ok = false;
    HINTERNET session = WinHttpOpen(L"Ext4Windows/" EXT4W_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    nullptr, nullptr, 0);
    HINTERNET server = session ? WinHttpConnect(session, host, parts.nPort, 0) : nullptr;
    HINTERNET request = server ? WinHttpOpenRequest(server, L"GET", path, nullptr, nullptr, nullptr,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    if (request && WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, expected = 0, size = sizeof(DWORD), got = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                            &status, &size, nullptr);
        size = sizeof(DWORD);
        const bool known = WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                               nullptr, &expected, &size, nullptr);
        char buffer[16384];
        ok = status == 200;
        while (ok && (ok = WinHttpReadData(request, buffer, sizeof(buffer), &got)) && got > 0) {
            data.append(buffer, got);
            ok = data.size() <= limit;
        }
        ok = ok && (!known || data.size() == expected);   // else the connection fell
        dbg("download: %ls status=%lu size=%zu", url.c_str(), status, data.size());
    } else {
        dbg("download: %ls err=%lu", url.c_str(), GetLastError());
    }
    for (HINTERNET handle : { request, server, session })
        if (handle)
            WinHttpCloseHandle(handle);
    return ok ? data : "";
}

// SHA-256 as text, the way SHA256SUMS.txt has it
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/bcrypt/nf-bcrypt-bcrypthash
inline std::string sha256(const std::string& data)
{
    unsigned char hash[32] = {};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<unsigned char*>(const_cast<char*>(data.data())),
                   static_cast<ULONG>(data.size()), hash, sizeof(hash)) != 0)
        return "";
    std::string text;
    for (unsigned char byte : hash) {
        char two[3];
        snprintf(two, sizeof(two), "%02x", byte);
        text += two;
    }
    return text;
}

struct Update {
    std::string version;   // "2.1.0", or empty when there is nothing new
    std::string hash;      // SHA-256 of its setup
};

// Every release has a list of its files, with lines like
//   <64 digits>  Ext4Windows-2.1.0-setup.exe
// which says both the version and what the file must contain.
inline Update read_update(const std::string& list, const std::string& current)
{
    std::istringstream lines(list);
    std::string hash, name;
    while (lines >> hash >> name) {
        int a = 0, b = 0, c = 0;
        if (sscanf_s(name.c_str(), "Ext4Windows-%d.%d.%d", &a, &b, &c) != 3)
            continue;
        const std::string version = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
        if (name == "Ext4Windows-" + version + "-setup.exe" && hash.size() == 64 &&
            is_newer_version("v" + version, current))
            return { version, hash };
    }
    return {};
}

inline Update find_update()
{
    const std::wstring url = releases_url();
    return url.empty() ? Update{} : read_update(download(url + L"/latest/download/SHA256SUMS.txt", 1 << 16),
                                                EXT4W_VERSION);
}

// Did the setup put this program where it is? Copies from the zip are not
// touched: the setup would install another one.
inline bool installed_by_setup()
{
    wchar_t folder[MAX_PATH] = {};
#ifdef EXT4W_TEST_INSTANCE
    return test_setting(L"EXT4W_TEST_INSTALLED") == L"1";
#endif
    DWORD size = sizeof(folder);
    return RegGetValueW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                        L"{E4W-2026-EXT4-WINDOWS-DRIVER}_is1",
                        L"InstallLocation", RRF_RT_REG_SZ, nullptr, folder, &size) == ERROR_SUCCESS &&
           _wcsicmp((std::wstring(folder) + L"ext4windows.exe").c_str(), exe_path().c_str()) == 0;
}

static const wchar_t* SETUP_FILE = L"ext4windows_update_";

// A setup cannot be deleted while it runs, so the next start does it
inline void delete_old_setups()
{
    std::error_code error;
    for (std::filesystem::directory_iterator it(temp_folder(), error), end; !error && it != end; it.increment(error))
        if (it->path().filename().wstring().rfind(SETUP_FILE, 0) == 0)
            DeleteFileW(it->path().c_str());
}

// Downloads the setup to `path` and compares it with the list. The returned
// handle keeps every other program from changing the file while it is open.
inline HANDLE download_setup(const Update& update, std::wstring& path)
{
    const std::wstring version(update.version.begin(), update.version.end());
    const std::string data = download(releases_url() + L"/download/v" + version + L"/Ext4Windows-" +
                                      version + L"-setup.exe", 200 << 20);
    if (data.empty() || sha256(data) != update.hash) {
        dbg("download_setup: not the file in the list");
        return INVALID_HANDLE_VALUE;
    }
    path = temp_folder() + SETUP_FILE + std::to_wstring(GetCurrentProcessId()) + L"_" +
           std::to_wstring(GetTickCount64()) + L".exe";
    return write_locked(path, data.data(), static_cast<DWORD>(data.size()));
}

// Starts the setup. It asks for permission by itself, which lets it open the
// app again as the normal user. Returns true once it has the permission, and
// false when it closes without it.
inline bool start_setup(const std::wstring& path)
{
    std::wstring program = path;
#ifdef EXT4W_TEST_INSTANCE
    program = test_setting(L"EXT4W_TEST_SETUP");
#endif
    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    // NO_UI: when the file is gone, for example to an antivirus, the app says
    // so itself and Windows shows no box of its own
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = program.c_str();
    // It must not close programs: one of ours can have a drive open
    sei.lpParameters = L"/SILENT /NORESTART /NOCLOSEAPPLICATIONS /UPDATE=1";
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        dbg("start_setup: err=%lu", GetLastError());
        return false;
    }
    bool running = false, closed = false;
    while (!running && !closed) {
        closed = WaitForSingleObject(sei.hProcess, 50) == WAIT_OBJECT_0;
        HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, SETUP_MUTEX_NAME);
        running = mutex || GetLastError() == ERROR_ACCESS_DENIED;
        if (mutex)
            CloseHandle(mutex);
    }
    CloseHandle(sei.hProcess);
    dbg("start_setup: running=%d", running);
    return running;
}

} // namespace ext4windows
