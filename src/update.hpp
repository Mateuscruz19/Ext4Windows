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

// Asks a web server for `url` and, when it answers 200, calls `answered` with
// the open request. Redirects are followed.
// Docs: https://learn.microsoft.com/en-us/windows/win32/winhttp/winhttp-sessions-overview
template <typename Answered>
void ask_web(const wchar_t* method, const std::wstring& url, Answered answered)
{
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTSW parts = { sizeof(parts) };
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
        return;

    HINTERNET session = WinHttpOpen(L"Ext4Windows/" EXT4W_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    nullptr, nullptr, 0);
    HINTERNET server = session ? WinHttpConnect(session, host, parts.nPort, 0) : nullptr;
    HINTERNET request = server ? WinHttpOpenRequest(server, method, path, nullptr, nullptr, nullptr,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    if (request && WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, size = sizeof(DWORD);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                            &status, &size, nullptr);
        dbg("ask_web: %ls %ls status=%lu", method, url.c_str(), status);
        if (status == 200)
            answered(request);
    } else {
        dbg("ask_web: %ls %ls err=%lu", method, url.c_str(), GetLastError());
    }
    for (HINTERNET handle : { request, server, session })
        if (handle)
            WinHttpCloseHandle(handle);
}

// A file from the web. Empty when anything goes wrong, or when it is larger
// than `limit`.
inline std::string download(const std::wstring& url, size_t limit)
{
    std::string data;
    bool ok = false;
    ask_web(L"GET", url, [&](HINTERNET request) {
        DWORD expected = 0, size = sizeof(DWORD), got = 0;
        const bool known = WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                               nullptr, &expected, &size, nullptr);
        char buffer[16384];
        while ((ok = WinHttpReadData(request, buffer, sizeof(buffer), &got)) && got > 0) {
            data.append(buffer, got);
            if (data.size() > limit) {
                ok = false;
                break;
            }
        }
        ok = ok && (!known || data.size() == expected);   // else the connection fell
    });
    return ok ? data : "";
}

// Where the redirects of `url` end. Only the headers are asked for, not the page.
inline std::wstring final_address(const std::wstring& url)
{
    wchar_t address[2048] = {};
    ask_web(L"HEAD", url, [&](HINTERNET request) {
        DWORD size = sizeof(address);
        if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, address, &size))
            address[0] = L'\0';
    });
    return address;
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

// The page of a release is .../releases/tag/v2.1.0. Returns "2.1.0" when that
// is newer than `current`, and nothing for any other address.
inline std::string new_version(const std::wstring& page, const std::string& current)
{
    const size_t tag = page.rfind(L"/tag/v");
    int a = 0, b = 0, c = 0;
    if (tag == std::wstring::npos || swscanf_s(page.c_str() + tag, L"/tag/v%d.%d.%d", &a, &b, &c) != 3)
        return "";
    const std::string version = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
    // Anything after the numbers would end up in the address of the setup
    const bool exact = page.substr(tag) == L"/tag/v" + std::wstring(version.begin(), version.end());
    return exact && is_newer_version("v" + version, current) ? version : "";
}

// The newer version, or nothing. GitHub leads /latest to the page of the last
// release. Reading a file of the release here would count as one more download
// of the app, every day and for every user.
inline std::string find_update()
{
    const std::wstring url = releases_url();
    return url.empty() ? "" : new_version(final_address(url + L"/latest"), EXT4W_VERSION);
}

// Every release has a list of its files, with lines like
//   <64 digits>  Ext4Windows-2.1.0-setup.exe
// Returns the digits of the file `name`, or nothing.
inline std::string listed_hash(const std::string& list, const std::string& name)
{
    std::istringstream lines(list);
    std::string hash, file;
    while (lines >> hash >> file)
        if (file == name && hash.size() == 64)
            return hash;
    return "";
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

// Downloads the setup to `path` and compares it with the list of the release.
// The returned handle keeps every other program from changing the file while
// it is open.
inline HANDLE download_setup(const std::string& version, std::wstring& path)
{
    const std::string name = "Ext4Windows-" + version + "-setup.exe";
    const std::wstring folder = releases_url() + L"/download/v" +
                                std::wstring(version.begin(), version.end()) + L"/";
    const std::string hash = listed_hash(download(folder + L"SHA256SUMS.txt", 1 << 16), name);
    const std::string data = hash.empty() ? "" :
        download(folder + std::wstring(name.begin(), name.end()), 200 << 20);
    if (data.empty() || sha256(data) != hash) {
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
