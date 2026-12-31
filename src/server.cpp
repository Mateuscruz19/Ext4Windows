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

#include "server.hpp"
#include "pipe_protocol.hpp"
#include "tray_icon.hpp"
#include "blockdev_file.hpp"
#include "blockdev_partition.hpp"
#include "debug_log.hpp"

#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>
#include <sddl.h>
#include <shlobj.h>
#include <thread>

// Raw disk handles require Administrator access. The server normally runs as
// the desktop user, so open the partition in a short elevated helper and have
// that helper duplicate the handle back into this server process. The main
// executable already implements the internal --open-device helper command.
static bool process_is_elevated()
{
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
}

static HANDLE open_partition_elevated(const std::wstring& device_path,
                                      bool read_only)
{
    wchar_t temp_dir[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, temp_dir))
        return INVALID_HANDLE_VALUE;

    wchar_t temp_name[96] = {};
    swprintf(temp_name, 96, L"ext4windows_handle_%lu_%llu.txt",
             GetCurrentProcessId(),
             static_cast<unsigned long long>(GetTickCount64()));
    std::wstring temp_file = std::wstring(temp_dir) + temp_name;
    DeleteFileW(temp_file.c_str());

    wchar_t exe_path[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exe_path, MAX_PATH))
        return INVALID_HANDLE_VALUE;

    wchar_t pid[32] = {};
    swprintf(pid, 32, L"%lu", GetCurrentProcessId());

    std::wstring args = L"--open-device \"";
    args += device_path;
    args += L"\" ";
    args += pid;
    args += L" \"";
    args += temp_file;
    args += L"\"";
    if (!read_only)
        args += L" --rw";

    dbg("MountPartition: requesting elevated raw handle");

    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe_path;
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        dbg("MountPartition: elevation failed err=%lu", GetLastError());
        return INVALID_HANDLE_VALUE;
    }

    DWORD wait = WaitForSingleObject(sei.hProcess, 60000);
    CloseHandle(sei.hProcess);
    if (wait != WAIT_OBJECT_0) {
        dbg("MountPartition: elevated helper timed out");
        return INVALID_HANDLE_VALUE;
    }

    FILE* file = _wfopen(temp_file.c_str(), L"r");
    if (!file)
        return INVALID_HANDLE_VALUE;

    unsigned long long value = 0;
    if (fscanf(file, "%llu", &value) != 1)
        value = 0;
    fclose(file);
    DeleteFileW(temp_file.c_str());

    return value
        ? reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value))
        : INVALID_HANDLE_VALUE;
}

// ── Drive Icon Helpers ──────────────────────────────────
// Set a custom icon for a drive letter in the Windows Registry.
// This makes the drive show our app icon in Explorer instead of
// the generic hard drive icon.
//
// Registry path:
//   HKLM\Software\Microsoft\Windows\CurrentVersion\Explorer\
//     DriveIcons\<letter>\DefaultIcon
//
// We use HKLM (local machine) because Windows 11 ignores HKCU
// for drive icons. HKLM requires admin privileges, so we first
// try writing directly (works if the server is already elevated),
// and if that fails we use ShellExecuteW("runas") to run reg.exe
// with a UAC prompt — the same pattern we use for partition scan.
//
// The value is the path to our .ico file. We find it by looking
// next to the running exe (installed layout) or in the source
// assets/ folder (development layout).
//
// In Python terms:
//   subprocess.run(["reg", "add",
//       r"HKLM\Software\...\DriveIcons\Z\DefaultIcon",
//       "/ve", "/t", "REG_SZ", "/d", icon_path, "/f"],
//       shell=True)
//   # If access denied:
//   ctypes.windll.shell32.ShellExecuteW(
//       None, "runas", "reg.exe", args, None, 0)
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/
//       winreg/nf-winreg-regcreatekeyexw
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/
//       shellapi/nf-shellapi-shellexecutew

// Find the .ico file path.
// Checks two locations:
//   1. Same folder as the exe (installed/release layout)
//   2. ../assets/ relative to the exe (development layout, e.g. build2/)
static std::wstring find_icon_path()
{
    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);

    // Get directory of the exe
    std::wstring exe_dir(exe_path);
    auto pos = exe_dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos)
        exe_dir = exe_dir.substr(0, pos);

    // Try 1: icon next to the exe (installed layout)
    std::wstring candidate = exe_dir + L"\\ext4windows.ico";
    if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
        return candidate;

    // Try 2: ../assets/ (development layout, exe is in build2/)
    candidate = exe_dir + L"\\..\\assets\\ext4windows.ico";
    // Resolve to absolute path for clean registry value
    wchar_t resolved[MAX_PATH] = {};
    if (GetFullPathNameW(candidate.c_str(), MAX_PATH, resolved, nullptr) > 0
        && GetFileAttributesW(resolved) != INVALID_FILE_ATTRIBUTES)
        return resolved;

    dbg("DriveIcon: icon file not found");
    return L"";
}

static void set_drive_icon(wchar_t drive_letter)
{
    std::wstring icon_path = find_icon_path();
    if (icon_path.empty()) return;

    // Registry key path under HKLM
    wchar_t key_path[256];
    swprintf(key_path, 256,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
        L"\\DriveIcons\\%c\\DefaultIcon", drive_letter);

    // Try writing directly to HKLM (works if already elevated)
    HKEY key;
    LSTATUS result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key_path,
        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);

    if (result == ERROR_SUCCESS) {
        RegSetValueExW(key, nullptr, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(icon_path.c_str()),
            static_cast<DWORD>((icon_path.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
        dbg("DriveIcon: set for %c: (direct HKLM)", static_cast<char>(drive_letter));
    } else {
        // Not elevated — use reg.exe with UAC elevation.
        // ShellExecuteW with "runas" verb triggers the UAC prompt.
        // SW_HIDE = 0 hides the reg.exe console window.
        std::wstring args = L"add \"HKLM\\";
        args += key_path;
        args += L"\" /ve /t REG_SZ /d \"";
        args += icon_path;
        args += L"\" /f";

        ShellExecuteW(nullptr, L"runas", L"reg.exe",
            args.c_str(), nullptr, SW_HIDE);
        dbg("DriveIcon: set for %c: (elevated reg.exe)", static_cast<char>(drive_letter));
    }

    // Notify Explorer to refresh the icon cache.
    // SHCNE_ASSOCCHANGED forces a full icon cache refresh so
    // the custom icon from the registry is picked up immediately.
    std::wstring drive_root = std::wstring(1, drive_letter) + L":\\";
    SHChangeNotify(SHCNE_DRIVEADD, SHCNF_PATHW,
        drive_root.c_str(), nullptr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

static void remove_drive_icon(wchar_t drive_letter)
{
    // Registry key path under HKLM
    wchar_t key_path[256];
    swprintf(key_path, 256,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
        L"\\DriveIcons\\%c", drive_letter);

    // Try deleting directly from HKLM (works if already elevated)
    LSTATUS result = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key_path);

    if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
        // Not elevated — use reg.exe with UAC elevation
        std::wstring args = L"delete \"HKLM\\";
        args += key_path;
        args += L"\" /f";

        ShellExecuteW(nullptr, L"runas", L"reg.exe",
            args.c_str(), nullptr, SW_HIDE);
    }
    dbg("DriveIcon: removed for %c:", static_cast<char>(drive_letter));

    SHChangeNotify(SHCNE_DRIVEREMOVED, SHCNF_PATHW,
        (std::wstring(1, drive_letter) + L":\\").c_str(), nullptr);
}

// --- MountManager ---

MountManager::MountManager() {}

MountManager::~MountManager()
{
    // Unmount everything on destruction
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    for (auto& [letter, entry] : mounts_) {
        try {
            if (entry->fs)
                entry->fs->Unmount();
        } catch (...) {}
        try {
            if (entry->bdev && entry->destroy_fn)
                entry->destroy_fn(entry->bdev);
        } catch (...) {}
        remove_drive_icon(letter);
    }
    mounts_.clear();
}

std::string MountManager::MountImage(const std::wstring& image_path,
                                      wchar_t drive_letter, bool read_write)
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    // Check if drive letter is already in use
    if (mounts_.count(drive_letter)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "ERROR Drive %c: is already in use",
                 static_cast<char>(drive_letter));
        return msg;
    }

    // Two mounts of one filesystem do not see each other's changes, and
    // writing through either can corrupt it.
    for (auto& [letter, other] : mounts_) {
        if (_wcsicmp(other->source_path.c_str(), image_path.c_str()) == 0)
            return std::string("ERROR Already mounted on ") +
                   static_cast<char>(letter) + ":";
    }

    // Convert wide path to UTF-8 for blockdev_file
    int len = WideCharToMultiByte(CP_UTF8, 0, image_path.c_str(), -1,
                                   nullptr, 0, nullptr, nullptr);
    std::string utf8_path(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, image_path.c_str(), -1,
                         utf8_path.data(), len, nullptr, nullptr);

    // Check if file exists
    DWORD attrs = GetFileAttributesW(image_path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return "ERROR File not found: " + utf8_path;
    }

    // Create block device from image file
    struct ext4_blockdev* bdev = create_file_blockdev(utf8_path.c_str());
    if (!bdev) {
        return "ERROR Failed to create block device for: " + utf8_path;
    }

    // Create filesystem and mount
    auto fs = std::make_unique<Ext4FileSystem>();
    wchar_t mount_point[4] = { drive_letter, L':', L'\0' };
    char instance_id = static_cast<char>(drive_letter);

    NTSTATUS status = fs->Mount(bdev, mount_point, !read_write, instance_id);
    if (!NT_SUCCESS(status)) {
        destroy_file_blockdev(bdev);
        if (status == EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED)
            return "ERROR Linux orphan recovery is required. Boot Linux, "
                   "mount this filesystem, shut Linux down cleanly, then "
                   "retry read-write. Read-only mounting is available.";
        if (status == EXT4W_STATUS_UNSUPPORTED_RW_FEATURE)
            return "ERROR This filesystem uses a feature that this build "
                   "cannot safely write. Mount it read-only instead.";
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "ERROR Mount failed on %c: (status=0x%08lX)",
                 static_cast<char>(drive_letter), status);
        return msg;
    }

    // Store the mount entry
    auto entry = std::make_unique<MountEntry>();
    entry->drive_letter = drive_letter;
    entry->source_path = image_path;
    entry->read_only = !read_write;
    entry->bdev = bdev;
    entry->destroy_fn = destroy_file_blockdev;
    entry->fs = std::move(fs);

    mounts_[drive_letter] = std::move(entry);
    set_drive_icon(drive_letter);
    NotifyTray();

    char msg[512];
    snprintf(msg, sizeof(msg), "OK Mounted %s on %c: (%s)",
             utf8_path.c_str(), static_cast<char>(drive_letter),
             read_write ? "read-write" : "read-only");
    return msg;
}

std::string MountManager::MountPartition(const std::wstring& device_path,
                                          wchar_t drive_letter, bool read_write)
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    // Check if drive letter is already in use
    if (mounts_.count(drive_letter)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "ERROR Drive %c: is already in use",
                 static_cast<char>(drive_letter));
        return msg;
    }

    // Two mounts of one filesystem do not see each other's changes, and
    // writing through either can corrupt it.
    for (auto& [letter, other] : mounts_) {
        if (_wcsicmp(other->source_path.c_str(), device_path.c_str()) == 0)
            return std::string("ERROR Already mounted on ") +
                   static_cast<char>(letter) + ":";
    }

    // Create the raw block device. A non-elevated background server obtains
    // an Administrator-opened handle through the helper above, then retains
    // that duplicated handle for the lifetime of the mount.
    struct ext4_blockdev* bdev = nullptr;
    if (process_is_elevated()) {
        bdev = create_partition_blockdev(device_path.c_str(), !read_write);
    } else {
        HANDLE handle = open_partition_elevated(device_path, !read_write);
        if (handle != INVALID_HANDLE_VALUE)
            bdev = create_partition_blockdev_from_handle(handle, !read_write);
    }
    if (!bdev) {
        // Convert device path to UTF-8 for the error message
        int len = WideCharToMultiByte(CP_UTF8, 0, device_path.c_str(), -1,
                                       nullptr, 0, nullptr, nullptr);
        std::string utf8_path(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, device_path.c_str(), -1,
                             utf8_path.data(), len, nullptr, nullptr);
        return "ERROR Failed to open partition: " + utf8_path;
    }

    // Create filesystem and mount
    auto fs = std::make_unique<Ext4FileSystem>();
    wchar_t mount_point[4] = { drive_letter, L':', L'\0' };
    char instance_id = static_cast<char>(drive_letter);

    NTSTATUS status = fs->Mount(bdev, mount_point, !read_write, instance_id);
    if (!NT_SUCCESS(status)) {
        destroy_partition_blockdev(bdev);
        if (status == EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED)
            return "ERROR Linux orphan recovery is required. Boot Linux, "
                   "mount this filesystem, shut Linux down cleanly, then "
                   "retry read-write. Read-only mounting is available.";
        if (status == EXT4W_STATUS_UNSUPPORTED_RW_FEATURE)
            return "ERROR This filesystem uses a feature that this build "
                   "cannot safely write. Mount it read-only instead.";
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "ERROR Mount failed on %c: (status=0x%08lX)",
                 static_cast<char>(drive_letter), status);
        return msg;
    }

    // Store the mount entry
    auto entry = std::make_unique<MountEntry>();
    entry->drive_letter = drive_letter;
    entry->source_path = device_path;
    entry->read_only = !read_write;
    entry->bdev = bdev;
    entry->destroy_fn = destroy_partition_blockdev;
    entry->fs = std::move(fs);

    mounts_[drive_letter] = std::move(entry);
    set_drive_icon(drive_letter);
    NotifyTray();

    // Convert device path to UTF-8 for the response
    int len = WideCharToMultiByte(CP_UTF8, 0, device_path.c_str(), -1,
                                   nullptr, 0, nullptr, nullptr);
    std::string utf8_path(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, device_path.c_str(), -1,
                         utf8_path.data(), len, nullptr, nullptr);

    char msg[512];
    snprintf(msg, sizeof(msg), "OK Mounted %s on %c: (%s)",
             utf8_path.c_str(), static_cast<char>(drive_letter),
             read_write ? "read-write" : "read-only");
    return msg;
}

std::string MountManager::Unmount(wchar_t drive_letter)
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    auto it = mounts_.find(drive_letter);
    if (it == mounts_.end()) {
        char msg[128];
        snprintf(msg, sizeof(msg), "ERROR Drive %c: is not mounted",
                 static_cast<char>(drive_letter));
        return msg;
    }

    auto& entry = it->second;
    // Use try/catch: if the filesystem was already ejected by Windows,
    // the WinFsp handles may be invalid and Unmount could throw.
    try {
        if (entry->fs)
            entry->fs->Unmount();
    } catch (...) {
        dbg("Unmount: exception during fs->Unmount(), ignoring");
    }
    try {
        if (entry->bdev && entry->destroy_fn)
            entry->destroy_fn(entry->bdev);
    } catch (...) {
        dbg("Unmount: exception during destroy_fn(), ignoring");
    }

    mounts_.erase(it);
    remove_drive_icon(drive_letter);
    NotifyTray();

    char msg[128];
    snprintf(msg, sizeof(msg), "OK Unmounted %c:",
             static_cast<char>(drive_letter));
    return msg;
}

std::string MountManager::Status()
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    // Clean up ejected mounts: if the drive letter no longer exists
    // in Windows, the user ejected it via Explorer. Remove the ghost.
    DWORD drives = GetLogicalDrives();
    std::vector<wchar_t> to_remove;
    for (auto& [letter, entry] : mounts_) {
        int bit = letter - L'A';
        if (!(drives & (1 << bit))) {
            dbg("Status: drive %c: was ejected, cleaning up", (char)letter);
            to_remove.push_back(letter);
        }
    }
    for (wchar_t letter : to_remove) {
        auto& entry = mounts_[letter];
        try { if (entry->bdev && entry->destroy_fn) entry->destroy_fn(entry->bdev); }
        catch (...) {}
        mounts_.erase(letter);
    }
    if (!to_remove.empty())
        NotifyTray();

    if (mounts_.empty())
        return "OK No active mounts";

    std::ostringstream oss;
    oss << "OK " << mounts_.size() << " mount(s) active";

    for (auto& [letter, entry] : mounts_) {
        // Convert source path to UTF-8 for display
        int len = WideCharToMultiByte(CP_UTF8, 0, entry->source_path.c_str(),
                                       -1, nullptr, 0, nullptr, nullptr);
        std::string src(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, entry->source_path.c_str(), -1,
                             src.data(), len, nullptr, nullptr);

        oss << "\n" << static_cast<char>(letter) << ": "
            << src << " (" << (entry->read_only ? "read-only" : "read-write")
            << ")";
    }

    return oss.str();
}

// ID of the thread running the tray message loop in run_server().
// `static` keeps it private to this file (like a `_name` in Python).
// Docs: https://en.cppreference.com/w/cpp/language/storage_duration
static DWORD g_server_main_thread_id = 0;

std::string MountManager::Quit()
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    // Unmount all
    for (auto& [letter, entry] : mounts_) {
        if (entry->fs)
            entry->fs->Unmount();
        if (entry->bdev && entry->destroy_fn)
            entry->destroy_fn(entry->bdev);
    }
    mounts_.clear();
    quit_requested_ = true;

    // Post WM_QUIT to the MAIN thread's message loop.
    //
    // PostQuitMessage() only posts to the queue of the thread that calls it.
    // The QUIT pipe command runs on the pipe thread, so PostQuitMessage()
    // there never reached the GetMessage() loop in run_server(): the server
    // answered "shutting down" but kept running. PostThreadMessageW() lets us
    // name the target thread explicitly — like putting an item in a specific
    // queue.Queue in Python instead of "whatever queue belongs to me".
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       winuser/nf-winuser-postthreadmessagew
    if (g_server_main_thread_id != 0)
        PostThreadMessageW(g_server_main_thread_id, WM_QUIT, 0, 0);
    else
        PostQuitMessage(0);

    return "OK Server shutting down";
}

size_t MountManager::ActiveCount()
{
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return mounts_.size();
}

void MountManager::NotifyTray()
{
    if (tray_)
        tray_->Update();
}

// --- Path & Input Validation ---

static bool is_valid_drive_letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool path_contains_traversal(const std::string& path)
{
    // Reject directory traversal sequences
    if (path.find("..") != std::string::npos) return true;
    // Reject null bytes (could truncate path in C APIs)
    if (path.find('\0') != std::string::npos) return true;
    return false;
}

// --- Command Dispatcher ---

static std::string dispatch_command(MountManager& manager,
                                     const std::string& cmd)
{
    dbg("Server received command: '%s'", cmd.c_str());

    // Parse the command (first word determines the action)
    std::istringstream iss(cmd);
    std::string action;
    iss >> action;

    // MOUNT protocol: "MOUNT <drive_letter> [RW] <source_path>"
    // The source path comes LAST because it may contain spaces
    // (e.g. "C:\Users\Mateus Cruz\test.img"). Using getline to
    // read the rest of the line captures the full path.
    //
    // This is like Python's str.split(maxsplit=N) — we split the
    // first 2-3 tokens and keep the rest as one string.
    if (action == "MOUNT") {
        std::string drive_str;
        std::string rw_or_path;
        iss >> drive_str >> rw_or_path;

        if (drive_str.empty() || rw_or_path.empty())
            return "ERROR Usage: MOUNT <drive_letter> [RW] <source_path>";

        if (!is_valid_drive_letter(drive_str[0]))
            return "ERROR Invalid drive letter";

        // Determine if second token is RW flag or start of path
        bool read_write = false;
        std::string source;
        if (rw_or_path == "RW" || rw_or_path == "RO") {
            read_write = (rw_or_path == "RW");
            // Rest of line is the source path
            std::getline(iss, source);
            // Trim leading space left by getline after >>
            if (!source.empty() && source[0] == ' ')
                source = source.substr(1);
        } else {
            // No RW/RO flag — second token + rest of line is the path
            std::string rest;
            std::getline(iss, rest);
            source = rw_or_path + rest;
        }

        if (source.empty())
            return "ERROR Usage: MOUNT <drive_letter> [RW] <source_path>";

        if (path_contains_traversal(source))
            return "ERROR Path contains invalid sequences";

        wchar_t drive_letter = static_cast<wchar_t>(drive_str[0]);
        if (drive_letter >= L'a') drive_letter -= 32;

        // Convert source path to wide string
        int wlen = MultiByteToWideChar(CP_UTF8, 0, source.c_str(), -1,
                                        nullptr, 0);
        if (wlen <= 0)
            return "ERROR Invalid path encoding";

        std::wstring wsource(wlen - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, source.c_str(), -1,
                             wsource.data(), wlen);

        return manager.MountImage(wsource, drive_letter, read_write);
    }

    if (action == "MOUNT_PARTITION") {
        std::string device_path;
        std::string drive_str;
        std::string rw_flag;

        // Read the rest of the line as device_path (may contain spaces)
        // Format: MOUNT_PARTITION <drive_letter> <RW|RO> <device_path>
        iss >> drive_str >> rw_flag;
        std::getline(iss, device_path);
        // Trim leading space left by getline after >>
        if (!device_path.empty() && device_path[0] == ' ')
            device_path = device_path.substr(1);

        if (device_path.empty() || drive_str.empty())
            return "ERROR Usage: MOUNT_PARTITION <drive_letter> <RW|RO> <device_path>";

        if (!is_valid_drive_letter(drive_str[0]))
            return "ERROR Invalid drive letter";

        if (path_contains_traversal(device_path))
            return "ERROR Path contains invalid sequences";

        wchar_t drive_letter = static_cast<wchar_t>(drive_str[0]);
        if (drive_letter >= L'a') drive_letter -= 32;
        bool read_write = (rw_flag == "RW");

        // Convert device path to wide string
        int wlen = MultiByteToWideChar(CP_UTF8, 0, device_path.c_str(), -1,
                                        nullptr, 0);
        std::wstring wdevice(wlen - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, device_path.c_str(), -1,
                             wdevice.data(), wlen);

        return manager.MountPartition(wdevice, drive_letter, read_write);
    }

    // SCAN is handled client-side (needs admin privileges that the
    // server may not have). See client.cpp scan command.

    if (action == "UNMOUNT") {
        std::string drive_str;
        iss >> drive_str;
        if (drive_str.empty())
            return "ERROR Usage: UNMOUNT <drive_letter>";
        wchar_t drive_letter = static_cast<wchar_t>(drive_str[0]);
        return manager.Unmount(drive_letter);
    }

    if (action == "STATUS") {
        return manager.Status();
    }

    if (action == "QUIT") {
        return manager.Quit();
    }

    return "ERROR Unknown command: " + action;
}

// --- Pipe Server Thread ---

static void pipe_server_thread(MountManager& manager)
{
    dbg("Pipe server thread started");

    // Build a security descriptor that restricts pipe access to the
    // current user only. Without this, any user on the system could
    // connect and issue mount commands (privilege escalation risk).
    //
    // We get the current user's SID from the process token and build
    // an SDDL string like "D:(A;;GA;;;S-1-5-21-xxx)" that grants
    // full access only to that specific user.
    //
    // In Python, this would be like:
    //   import os, win32security
    //   sid = win32security.GetTokenInformation(token, TokenUser)
    //   acl.add_access_allowed_ace(sid, GENERIC_ALL)
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       securitybaseapi/nf-securitybaseapi-gettokeninformation
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       sddl/nf-sddl-convertsidtostringsidw
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    PSECURITY_DESCRIPTOR psd = nullptr;

    // Get the current user's SID from the process token
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        DWORD token_size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &token_size);

        if (token_size > 0) {
            std::vector<BYTE> token_buf(token_size);
            if (GetTokenInformation(token, TokenUser, token_buf.data(),
                                     token_size, &token_size)) {
                auto* token_user = reinterpret_cast<TOKEN_USER*>(
                    token_buf.data());
                LPWSTR sid_str = nullptr;
                if (ConvertSidToStringSidW(token_user->User.Sid, &sid_str)) {
                    // Build SDDL: "D:(A;;GA;;;<user-SID>)"
                    std::wstring sddl = L"D:(A;;GA;;;";
                    sddl += sid_str;
                    sddl += L")";
                    LocalFree(sid_str);

                    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                            sddl.c_str(), SDDL_REVISION_1, &psd, nullptr)) {
                        dbg("WARNING: SDDL parse failed for pipe security");
                    } else {
                        dbg("Pipe security: restricted to current user");
                    }
                }
            }
        }
        CloseHandle(token);
    }

    if (!psd) {
        dbg("WARNING: could not create pipe security descriptor, "
            "falling back to default");
    }
    sa.lpSecurityDescriptor = psd;

    while (!manager.QuitRequested()) {
        // Create a named pipe instance and wait for a client
        HANDLE pipe = CreateNamedPipeW(
            PIPE_NAME,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            1,                  // Only 1 instance (one client at a time)
            PIPE_BUFFER_SIZE,
            PIPE_BUFFER_SIZE,
            0,                  // Default timeout
            psd ? &sa : nullptr);

        if (pipe == INVALID_HANDLE_VALUE) {
            dbg("CreateNamedPipe failed: %lu", GetLastError());
            Sleep(1000);
            continue;
        }

        // Wait for a client to connect
        BOOL connected = ConnectNamedPipe(pipe, nullptr)
                         || (GetLastError() == ERROR_PIPE_CONNECTED);

        if (!connected) {
            dbg("ConnectNamedPipe failed: %lu", GetLastError());
            CloseHandle(pipe);
            continue;
        }

        // Read command from client
        std::string cmd = pipe_recv(pipe);
        if (!cmd.empty()) {
            // Dispatch and send response
            std::string response = dispatch_command(manager, cmd);
            dbg("Pipe: sending response: '%s'", response.c_str());
            pipe_send(pipe, response);
            dbg("Pipe: response sent OK");
        }

        // Disconnect and close pipe for this client
        dbg("Pipe: disconnecting client");
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        dbg("Pipe: client disconnected, waiting for next");
    }

    if (psd) LocalFree(psd);
    dbg("Pipe server thread exiting");
}

// --- Server Entry Point ---

int run_server()
{
    // ── Prevent multiple server instances ────────────────────
    // CreateMutexW creates a system-wide "named mutex" — a global
    // lock identified by a string name. If another process already
    // created a mutex with the same name, GetLastError() returns
    // ERROR_ALREADY_EXISTS.
    //
    // Think of it like a lockfile in Python:
    //   try:
    //       lock = open("/tmp/ext4windows.lock", "x")  # exclusive
    //   except FileExistsError:
    //       sys.exit(0)  # another instance is running
    //
    // The "Local\\" prefix means it's per-session (per-user login).
    // "Global\\" would be system-wide across all sessions.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       synchapi/nf-synchapi-createmutexw
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\Ext4WindowsServer");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Another server is already running — exit silently.
        if (hMutex) CloseHandle(hMutex);
        dbg("Server already running, exiting");
        return 0;
    }

    // Detach from console (server runs in background)
    FreeConsole();

    // If debug is enabled, log to a file since we have no console
    if (g_debug) {
        wchar_t temp_path[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp_path);
        wcscat_s(temp_path, L"ext4windows_server.log");
        g_debug_file = _wfopen(temp_path, L"w");
    }

    dbg("Server starting");

    MountManager manager;

    // Remember which thread owns the message loop so Quit() can stop it
    // from any thread (the pipe thread or the tray menu).
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       processthreadsapi/nf-processthreadsapi-getcurrentthreadid
    g_server_main_thread_id = GetCurrentThreadId();

    // Start pipe listener on a separate thread
    std::thread pipe_thread(pipe_server_thread, std::ref(manager));
    pipe_thread.detach();

    // Create system tray icon and run Win32 message loop
    TrayIcon tray(manager);
    manager.SetTrayIcon(&tray);

    // ── Background update check ─────────────────────────────
    // Check GitHub for a newer release on startup. Runs in a
    // background thread so it doesn't block the server.
    //
    // Uses PowerShell to fetch the GitHub API (simpler than
    // WinHTTP for a single request). Compares the latest tag
    // with our compiled-in version.
    //
    // In Python, this would be:
    //   r = requests.get("https://api.github.com/repos/.../releases/latest")
    //   if r.json()["tag_name"] > f"v{current_version}":
    //       show_notification("Update available!")
    //
    // Docs: https://docs.github.com/en/rest/releases/releases
    std::thread update_thread([&tray]() {
        Sleep(5000);  // Wait 5s before checking (let server start)

        dbg("UpdateCheck: starting");

        // Write a PowerShell one-liner to temp file and run it.
        // The script fetches the latest release tag from GitHub.
        wchar_t temp_dir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp_dir);
        std::wstring result_file = std::wstring(temp_dir)
            + L"ext4windows_update.txt";
        DeleteFileW(result_file.c_str());

        // PowerShell command: fetch latest release tag from GitHub API
        std::wstring ps_cmd =
            L"-NoProfile -ExecutionPolicy Bypass -Command \""
            L"try { "
            L"[Net.ServicePointManager]::SecurityProtocol = "
            L"[Net.SecurityProtocolType]::Tls12; "
            L"$r = Invoke-RestMethod -Uri "
            L"'https://api.github.com/repos/Mateuscruz19/Ext4Windows"
            L"/releases/latest' -TimeoutSec 10; "
            L"$r.tag_name | Out-File -Encoding ascii '"
            + result_file + L"'"
            L" } catch { }\"";

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};

        if (!CreateProcessW(
                L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
                const_cast<LPWSTR>(ps_cmd.c_str()),
                nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW,
                nullptr, nullptr, &si, &pi)) {
            dbg("UpdateCheck: failed to launch PowerShell");
            return;
        }

        WaitForSingleObject(pi.hProcess, 30000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        // Read the result file
        FILE* f = _wfopen(result_file.c_str(), L"r");
        if (!f) {
            dbg("UpdateCheck: no result file (network error?)");
            return;
        }
        char tag[64] = {};
        if (!fgets(tag, sizeof(tag), f)) {
            fclose(f);
            return;
        }
        fclose(f);
        DeleteFileW(result_file.c_str());

        // Trim whitespace/newline
        size_t len = strlen(tag);
        while (len > 0 && (tag[len - 1] == '\n' || tag[len - 1] == '\r'
                           || tag[len - 1] == ' '))
            tag[--len] = '\0';

        dbg("UpdateCheck: latest=%s current=v%s", tag, EXT4W_VERSION);

        // Compare: tag is like "v1.0.5", our version is "1.0.5"
        std::string latest = tag;
        std::string current = std::string("v") + EXT4W_VERSION;

        if (latest > current && latest.size() > 1) {
            dbg("UpdateCheck: new version available!");
            wchar_t msg[128];
            swprintf_s(msg, L"Version %hs is available. You have v%hs.",
                       tag, EXT4W_VERSION);
            tray.ShowBalloon(L"Ext4Windows Update", msg);
        } else {
            dbg("UpdateCheck: up to date");
        }
    });
    update_thread.detach();

    // Message loop — required for the tray icon to receive events.
    // This blocks until PostQuitMessage(0) is called (by QUIT command
    // or tray menu "Quit").
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    dbg("Server shutting down");

    // Release the mutex so another server can start if needed.
    // ReleaseMutex "unlocks" it, CloseHandle destroys our reference.
    // When the process exits, Windows auto-releases it anyway, but
    // being explicit is good practice.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       synchapi/nf-synchapi-releasemutex
    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }

    if (g_debug_file) {
        fclose(g_debug_file);
        g_debug_file = nullptr;
    }

    return 0;
}
