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

// WinFsp is the driver that creates the drives. A driver has to be installed
// in Windows, so its official installer travels inside our .exe and runs when
// it is missing. Nothing else has to be downloaded.
//
// Docs: https://winfsp.dev/

#include "platform.hpp"

#include <cstdint>
#include <cstring>

#pragma comment(lib, "version.lib")   // GetFileVersionInfoW

// The installer inside the .exe. Must match ext4windows.rc
#define IDR_WINFSP_MSI 101

namespace ext4windows {

// Where the installed WinFsp keeps its library. Empty when it is not there.
inline std::wstring winfsp_dll()
{
    wchar_t folder[MAX_PATH] = {};
#ifdef EXT4W_TEST_INSTANCE
    const std::wstring other = test_setting(L"EXT4W_TEST_WINFSP");
    if (!other.empty())
        return other + L"\\bin\\winfsp-x64.dll";
#endif
    DWORD size = sizeof(folder);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\WinFsp", L"InstallDir",
                     RRF_RT_REG_SZ, nullptr, folder, &size) != ERROR_SUCCESS)
        return L"";
    return std::wstring(folder) + L"bin\\winfsp-x64.dll";
}

// The installed version is at least the one this program was made with.
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/winver/ns-winver-vs_fixedfileinfo
inline bool winfsp_ready()
{
    const std::wstring dll = winfsp_dll();
    DWORD size = dll.empty() ? 0 : GetFileVersionInfoSizeW(dll.c_str(), nullptr);
    std::string data(size, '\0');
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!size || !GetFileVersionInfoW(dll.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length))
        return false;

    unsigned major = 0, minor = 0, build = 0;
    sscanf(EXT4W_WINFSP_VERSION, "%u.%u.%u", &major, &minor, &build);
    const uint64_t needed = (uint64_t(major) << 48) | (uint64_t(minor) << 32) | (build << 16);
    const uint64_t found = (uint64_t(info->dwFileVersionMS) << 32) | info->dwFileVersionLS;
    return found >= needed;
}

// Call before any other WinFsp function. The linker option /DELAYLOAD lets the
// program start without the library, and once it is loaded here Windows finds
// it by name.
// Docs: https://learn.microsoft.com/en-us/cpp/build/reference/linker-support-for-delay-loaded-dlls
inline bool load_winfsp()
{
    return winfsp_ready() && LoadLibraryW(winfsp_dll().c_str()) != nullptr;
}

// Writes the installer inside the .exe to `path`. The returned handle keeps
// every other program from changing the file while it is open.
inline HANDLE unpack_winfsp(const std::wstring& path)
{
    HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_WINFSP_MSI), RT_RCDATA);
    if (!found)
        return INVALID_HANDLE_VALUE;
    const void* data = LockResource(LoadResource(nullptr, found));
    const DWORD size = SizeofResource(nullptr, found);

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return file;
    DWORD done = 0;
    BOOL ok = WriteFile(file, data, size, &done, nullptr) && done == size;
    CloseHandle(file);

    // It will run as Administrator, so check it again once nobody can change it
    file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string copy(size + 1, '\0');
    ok = ok && file != INVALID_HANDLE_VALUE &&
         ReadFile(file, copy.data(), size + 1, &done, nullptr) && done == size &&
         memcmp(copy.data(), data, size) == 0;
    if (!ok && file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
    return file;
}

// Installs WinFsp, or repairs it when it is already there. Windows asks for
// permission and shows the progress. Returns ERROR_SUCCESS,
// ERROR_SUCCESS_REBOOT_REQUIRED, ERROR_CANCELLED or another Windows error.
// Docs: https://learn.microsoft.com/en-us/windows/win32/msi/standard-installer-command-line-options
inline DWORD install_winfsp()
{
    const std::wstring path = temp_folder() + L"ext4windows_winfsp_" +
                              std::to_wstring(GetCurrentProcessId()) + L"_" +
                              std::to_wstring(GetTickCount64()) + L".msi";
    HANDLE file = unpack_winfsp(path);
    DWORD error = ERROR_WRITE_FAULT, code = 0;
    if (file != INVALID_HANDLE_VALUE) {
        wchar_t system[MAX_PATH] = {};
        GetSystemDirectoryW(system, MAX_PATH);
        std::wstring installer = std::wstring(system) + L"\\msiexec.exe";
#ifdef EXT4W_TEST_INSTANCE
        installer = test_setting(L"EXT4W_TEST_MSIEXEC");
#endif
        // Explorer and other programs can be using an older WinFsp. The last
        // argument keeps them open unless Windows can open all of them again.
        // MSIRESTARTMANAGERCONTROL does not reach the removal of the old version.
        // Docs: https://learn.microsoft.com/en-us/windows/win32/msi/msirmshutdown
        const std::wstring arguments = (winfsp_ready() ? L"/fomus \"" : L"/i \"") + path +
                                       L"\" /passive /norestart MSIRMSHUTDOWN=2";
        error = run_as_admin(installer, arguments, INFINITE, &code);
        CloseHandle(file);
    }
    DeleteFileW(path.c_str());

    if (error == ERROR_SUCCESS) {
        error = code;
        if (code == ERROR_SUCCESS_REBOOT_INITIATED)
            error = ERROR_SUCCESS_REBOOT_REQUIRED;
        else if (code == ERROR_INSTALL_USEREXIT)
            error = ERROR_CANCELLED;
        else if (code == ERROR_SUCCESS && !winfsp_ready())
            error = ERROR_INSTALL_FAILURE;
    }
    dbg("install_winfsp: err=%lu", error);
    return error;
}

} // namespace ext4windows
