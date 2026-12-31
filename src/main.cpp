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

#include <windows.h>
#include <shellapi.h>

#include "ext4_filesystem.hpp"
#include "blockdev_file.hpp"
#include "blockdev_partition.hpp"
#include "partition_scanner.hpp"
#include "debug_log.hpp"
#include "platform.hpp"
#include "winfsp_setup.hpp"
#include "server.hpp"
#include "client.hpp"
#ifndef EXT4W_CLI_ONLY
#include "interactive.hpp"
#include "gui/gui_main.hpp"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using ext4windows::exe_path;
using ext4windows::is_elevated;
using ext4windows::open_device_as_admin;
using ext4windows::program_name;

// Global event used to signal the main thread to unmount and exit.
// The Ctrl+C handler sets this event so WaitForSingleObject returns.
static HANDLE g_stop_event = nullptr;

static BOOL WINAPI console_ctrl_handler(DWORD type)
{
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        if (g_stop_event)
            SetEvent(g_stop_event);
        return TRUE;
    }
    return FALSE;
}

static void print_usage(FILE* out)
{
    const std::string name = program_name();
    const char* p = name.c_str();
    fprintf(out, "Ext4Windows %s - use Linux ext4 disks and images as Windows drives\n\n", EXT4W_VERSION);
    fprintf(out, "Usage:\n");
    fprintf(out, "  %s mount <source>... [drive:] [--rw] [--json]\n", p);
    fprintf(out, "  %s unmount <drive:>... | --all\n", p);
    fprintf(out, "  %s status [--json]\n", p);
    fprintf(out, "  %s scan [--json]          List ext4 partitions (asks for Administrator)\n", p);
    fprintf(out, "  %s quit                   Unmount everything and stop the server\n", p);
    fprintf(out, "  %s install-winfsp         Install or repair the driver that creates the drives\n", p);
    fprintf(out, "  %s version | help\n\n", p);
    fprintf(out, "A source is an image file or a partition shown by scan, such as disk0:2.\n");
    fprintf(out, "Without a drive letter, the first free one from Z: down is used.\n");
    fprintf(out, "Drives stay mounted in the background and the terminal is free right away.\n\n");
    fprintf(out, "Options:\n");
    fprintf(out, "  --rw               Allow writing (default: read-only)\n");
    fprintf(out, "  --json             Print JSON for scripts\n");
    fprintf(out, "  -f, --foreground   Keep the drive only until Ctrl+C\n");
    fprintf(out, "  --debug            Print a detailed log to stderr\n\n");
    fprintf(out, "Exit codes: 0 ok, 1 failed, 2 wrong usage, 3 no server, 4 no Administrator\n\n");
    fprintf(out, "Examples:\n");
    fprintf(out, "  %s mount C:\\linux.img Z:\n", p);
    fprintf(out, "  %s mount disk0:2 --rw\n", p);
    fprintf(out, "  %s unmount Z:\n", p);
#ifndef EXT4W_CLI_ONLY
    fprintf(out, "\nRun %s without arguments to open the window.\n", p);
#endif
}

#ifdef EXT4W_CLI_ONLY
// Shown when ext4w runs without a command. Plain text in the terminal's own
// colors. R"(...)" is a raw string: backslashes in it are just backslashes.
static void print_start_screen()
{
    printf("%s", R"(
  ___     _   _ _
 | __|_ _| |_| | |
 | _|\ \ /  _|_  _|
 |___/_\_\\__| |_|
 __      ___         _
 \ \    / (_)_ _  __| |_____ __ _____
  \ \/\/ /| | ' \/ _` / _ \ V  V (_-<
   \_/\_/ |_|_||_\__,_\___/\_/\_//__/
)");
    const std::string name = program_name();
    const char* p = name.c_str();
    printf("\n Linux ext4 disks on Windows  v%s\n\n", EXT4W_VERSION);
    printf("   %s mount linux.img Z:\n", p);
    printf("   %s status\n", p);
    printf("   %s scan\n", p);
    printf("   %s unmount Z:\n\n", p);
    printf(" All commands: %s help\n\n", p);
}
#endif

// Find the first available drive letter, starting from Z: going down.
// Returns L'\0' if none found.
static wchar_t find_free_drive_letter()
{
    DWORD used = GetLogicalDrives();
    for (wchar_t letter = L'Z'; letter >= L'D'; letter--) {
        int bit = letter - L'A';
        if (!(used & (1 << bit)))
            return letter;
    }
    return L'\0';
}

// Check if a file exists at the given path.
static bool file_exists(const wchar_t* path)
{
    DWORD attrs = GetFileAttributesW(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

// Shared function: once we have a blockdev, mount it and wait for exit.
// destroy_fn is the cleanup function for the blockdev.
static int mount_and_wait(struct ext4_blockdev* bdev,
                          const wchar_t* mount_point,
                          bool read_only,
                          void (*destroy_fn)(struct ext4_blockdev*))
{
    // Mount the ext4 filesystem via WinFsp
    Ext4FileSystem fs;
    // Extract drive letter as instance ID for lwext4 unique naming.
    // mount_point is like "Z:" — take the first character.
    char instance_id = (mount_point && mount_point[0]) ?
        static_cast<char>(mount_point[0]) : 'A';
    NTSTATUS status = fs.Mount(bdev, mount_point, read_only, instance_id);
    if (!NT_SUCCESS(status)) {
        printf("\n\n");
        if (status == 0xC0000035) {
            wprintf(L"  %s %s\n", L"Error: drive already in use:",
                mount_point);
            printf("  %s\n", "Pick a different letter.");
        } else if (status == 0xC0000022) {
            wprintf(L"  %s %s\n", L"Error: access denied for drive:",
                mount_point);
            printf("  %s\n", "Try a different letter (like Z: or Y:).");
        } else if (status == EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED) {
            printf("  Error: Linux orphan recovery is required before a "
                   "read-write mount.\n");
            printf("  Boot Linux, let it mount this filesystem, then shut "
                   "Linux down cleanly and retry.\n");
            printf("  Read-only mounting remains available.\n");
        } else if (status == EXT4W_STATUS_WINFSP_MISSING) {
            printf("  Error: WinFsp, the driver that creates the drives, is missing or too old.\n");
            printf("  To install it: %s install-winfsp\n", program_name().c_str());
        } else if (status == EXT4W_STATUS_UNSUPPORTED_RW_FEATURE) {
            printf("  Error: this filesystem uses a feature that this build "
                   "cannot safely write.\n");
            printf("  Mount it read-only instead.\n");
        } else {
            printf("  %s (0x%08lX)\n", "Error: failed to mount",
                status);
        }
        destroy_fn(bdev);
        return 1;
    }

    printf(" OK!\n");
    printf("\n");
    wprintf(L"  %s %s\\ (%s)\n",
        L"Mounted at",
        mount_point,
        read_only
            ? L"read-only"
            : L"read-write");
    printf("\n");

    printf("  Press Ctrl+C to unmount.\n");
    printf("\n");

    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    WaitForSingleObject(g_stop_event, INFINITE);

    // Cleanup
    printf("  %s", "Unmounting...");
    fflush(stdout);
    fs.Unmount();
    destroy_fn(bdev);
    printf(" OK!\n");

    return 0;
}

// Mount an .img file and run until Ctrl+C or the stop event is signaled.
static int run(const wchar_t* image_path, const wchar_t* mount_point,
               bool read_only)
{
    // Convert image path to UTF-8 for lwext4
    char image_path_utf8[512] = {};
    WideCharToMultiByte(CP_UTF8, 0, image_path, -1,
                        image_path_utf8, sizeof(image_path_utf8),
                        nullptr, nullptr);

    // Validate the image file exists
    if (!file_exists(image_path)) {
        printf("\n  %s %s\n", "Error: file not found:",
            image_path_utf8);
        return 1;
    }

    printf("\n");
    printf("  --------------------------------------------------------\n");
    printf("\n");
    printf("  %s %s\n", "Image:", image_path_utf8);
    wprintf(L"  %s %s\\\n", L"Mount:", mount_point);
    printf("\n");

    // Create block device backed by the image file
    printf("  %s", "Mounting...");
    fflush(stdout);

    struct ext4_blockdev* bdev = create_file_blockdev(image_path_utf8, read_only);
    if (!bdev) {
        printf("\n\n  %s\n", "Error: could not open the image file.");
        printf("  %s\n", "Is it a valid ext4 image?");
        return 1;
    }

    return mount_and_wait(bdev, mount_point, read_only,
                          destroy_file_blockdev);
}

// Mount a real partition and run until Ctrl+C or the stop event is signaled.
static int run_partition(const wchar_t* device_path,
                         const wchar_t* display_name,
                         const wchar_t* mount_point,
                         bool read_only)
{
    printf("\n");
    printf("  --------------------------------------------------------\n");
    printf("\n");
    wprintf(L"  %s %s\n", L"Partition:", display_name);
    wprintf(L"  %s %s\\\n", L"Mount:", mount_point);
    if (read_only) {
        printf("  %s\n", "Mode: read-only (safe)");
    } else {
        printf("  %s\n", "Mode: read-write");
    }
    printf("\n");

    printf("  %s", "Mounting...");
    fflush(stdout);

    struct ext4_blockdev* bdev = nullptr;

    if (is_elevated()) {
        // Already admin: open directly
        bdev = create_partition_blockdev(device_path, read_only);
    } else {
        // Not admin: get handle via elevated subprocess
        printf("  Requesting Administrator access to open partition...\n");
        HANDLE h = open_device_as_admin(device_path, read_only);
        if (h != INVALID_HANDLE_VALUE) {
            bdev = create_partition_blockdev_from_handle(h, read_only);
        }
    }

    if (!bdev) {
        printf("\n\n  %s\n", "Error: could not open the partition.");
        printf("  %s\n", "Make sure you approved the Administrator prompt.");
        return 1;
    }

    return mount_and_wait(bdev, mount_point, read_only,
                          destroy_partition_blockdev);
}

// Check if a path looks like a Windows device path (starts with \\ or //)
static bool is_device_path(const wchar_t* path)
{
    return path && wcslen(path) > 4 &&
           (wcsncmp(path, L"\\\\", 2) == 0 || wcsncmp(path, L"//", 2) == 0);
}

// Subprocess: open device as admin, duplicate handle into parent process.
static int do_open_device(const wchar_t* device_path, DWORD parent_pid,
                          const wchar_t* output_path, bool read_only)
{
    DWORD access = read_only ? GENERIC_READ : (GENERIC_READ | GENERIC_WRITE);

    HANDLE h = CreateFileW(device_path, access,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);

    if (h == INVALID_HANDLE_VALUE)
        return 1;

    // First make sure we can report back. A handle the parent never hears about
    // would keep the disk open until the parent ends.
    FILE* f = _wfopen(output_path, L"w");
    if (!f) {
        CloseHandle(h);
        return 1;
    }

    // Open the parent process so we can duplicate the handle into it
    HANDLE parent = OpenProcess(PROCESS_DUP_HANDLE, FALSE, parent_pid);
    if (!parent) {
        fclose(f);
        CloseHandle(h);
        return 1;
    }

    HANDLE dup_handle = INVALID_HANDLE_VALUE;
    BOOL ok = DuplicateHandle(
        GetCurrentProcess(), h,       // source
        parent, &dup_handle,           // target
        0, FALSE, DUPLICATE_SAME_ACCESS);

    CloseHandle(h);
    CloseHandle(parent);

    if (!ok) {
        fclose(f);
        return 1;
    }

    // Write the handle value (as seen by the parent process) to the file
    fprintf(f, "%llu",
            static_cast<unsigned long long>(
                reinterpret_cast<uintptr_t>(dup_handle)));
    fclose(f);

    return 0;
}

// Save scan results to a file (used by --scan-save subprocess).
static int do_scan_save(const wchar_t* output_path)
{
    auto partitions = scan_ext4_partitions();

    FILE* f = _wfopen(output_path, L"w, ccs=UTF-8");
    if (!f)
        return 1;

    for (auto& p : partitions) {
        fwprintf(f, L"%s|%s|%llu|%d|%d|%s\n",
                 p.device_path.c_str(),
                 p.display_name.c_str(),
                 p.size_bytes,
                 p.disk_number,
                 p.partition_number,
                 p.label.c_str());
    }

    fclose(f);
    return 0;
}

// Keep the drive mounted by this process until Ctrl+C, without the server.
static int mount_foreground(const CliArgs& args)
{
    wchar_t letter = args.drives.empty() ? find_free_drive_letter() : args.drives[0];
    if (!letter) {
        fprintf(stderr, "error: no free drive letter\n");
        return EXIT_FAILED;
    }
    const wchar_t mount_point[] = { letter, L':', L'\0' };
    const std::wstring& source = args.sources[0];

    int disk = 0, partition = 0;
    std::wstring device = source;
    if (parse_disk(source, disk, partition))
        device = disk_device_path(disk, partition);
    int rc = is_device_path(device.c_str())
        ? run_partition(device.c_str(), source.c_str(), mount_point, !args.read_write)
        : run(source.c_str(), mount_point, !args.read_write);
    return rc == 0 ? EXIT_OK : EXIT_FAILED;
}

static int do_install_winfsp()
{
    const DWORD error = ext4windows::install_winfsp();
    if (error == ERROR_SUCCESS) {
        printf("WinFsp is installed.\n");
        return EXIT_OK;
    }
    if (error == ERROR_SUCCESS_REBOOT_REQUIRED) {
        printf("WinFsp is installed. Restart Windows to finish.\n");
        return EXIT_OK;
    }
    if (error == ERROR_CANCELLED) {
        fprintf(stderr, "error: Administrator access is needed to install WinFsp\n");
        return EXIT_NO_ADMIN;
    }
    fprintf(stderr, "error: could not install WinFsp (Windows error %lu)\n", error);
    return EXIT_FAILED;
}

// Start this .exe again with other arguments, without a console, and return.
static bool relaunch_detached(const std::wstring& arguments)
{
    const std::wstring exe = exe_path();
    std::wstring cmd = L"\"" + exe + L"\" " + arguments;
    if (g_debug)
        cmd += L" --debug";

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int wmain(int argc, wchar_t* argv[])
{
    std::vector<std::wstring> args(argv + 1, argv + argc);

    // Commands that Ext4Windows uses to call itself. Not for users.
    std::vector<std::wstring> internal;
    for (const auto& arg : args) {
        if (arg == L"--debug")
            g_debug = true;
        else
            internal.push_back(arg);
    }
    if (!internal.empty()) {
        const std::wstring& name = internal[0];
        if (name == L"--server")          // autostart entry
            return relaunch_detached(L"--server-daemon") ? EXIT_OK : EXIT_FAILED;
        if (name == L"--server-daemon")
            return run_server();
        if (name == L"--scan-save" && internal.size() >= 2)
            return do_scan_save(internal[1].c_str());
        if (name == L"--open-device" && internal.size() >= 4) {
            bool rw = internal.size() > 4 && internal[4] == L"--rw";
            return do_open_device(internal[1].c_str(),
                                  static_cast<DWORD>(_wtoi(internal[2].c_str())),
                                  internal[3].c_str(), !rw);
        }
#ifndef EXT4W_CLI_ONLY
        if (name == L"--gui")
            return gui_main();
        if (name == L"--tui")
            return interactive_main();
#endif
    }

    const CliArgs cli = parse_cli(args);
    if (!cli.error.empty()) {
        fwprintf(stderr, L"error: %ls\n", cli.error.c_str());
        fprintf(stderr, "Try: %s help\n", program_name().c_str());
        return EXIT_USAGE;
    }

    switch (cli.command) {
    case Command::Help:
        print_usage(stdout);
        return EXIT_OK;
    case Command::Version:
        printf("%s\n", EXT4W_VERSION);
        return EXIT_OK;
    case Command::None:
#ifdef EXT4W_CLI_ONLY
        print_start_screen();
        return EXIT_OK;
#else
    {
        // More than one process on this console means a terminal started us.
        // Open the window in a new process so the terminal is not blocked.
        DWORD ids[2];
        if (GetConsoleProcessList(ids, 2) > 1 && relaunch_detached(L"--gui"))
            return EXIT_OK;
        return gui_main();
    }
#endif
    case Command::InstallWinfsp:
        return do_install_winfsp();
    case Command::Mount:
        if (cli.foreground)
            return mount_foreground(cli);
        break;
    default:
        break;
    }
    return client_main(cli);
}
