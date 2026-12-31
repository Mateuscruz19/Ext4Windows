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

#include "tray_icon.hpp"
#include "server.hpp"
#include "partition_scanner.hpp"
#include "debug_log.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <sstream>
#include <thread>
#include <dbt.h>

// Window class name for our hidden message window
static const wchar_t* TRAY_WND_CLASS = L"Ext4WindowsTrayClass";

// Store pointer to TrayIcon instance for the static WndProc
static TrayIcon* g_tray_instance = nullptr;

TrayIcon::TrayIcon(MountManager& manager)
    : manager_(manager)
{
    g_tray_instance = this;

    // Register window class
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TrayIcon::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = TRAY_WND_CLASS;
    RegisterClassExW(&wc);

    // Create a hidden window (not message-only!) to receive messages.
    // We use a regular hidden window instead of HWND_MESSAGE because
    // message-only windows don't receive broadcast messages like
    // WM_DEVICECHANGE (needed for USB detection).
    //
    // The window is 0x0 pixels and never shown, so it's invisible.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/winmsg/
    //       window-features#message-only-windows
    hwnd_ = CreateWindowExW(
        0, TRAY_WND_CLASS, L"Ext4Windows Tray",
        0, 0, 0, 0, 0,
        nullptr,        // Regular hidden window (receives WM_DEVICECHANGE)
        nullptr,
        GetModuleHandleW(nullptr),
        nullptr);

    if (!hwnd_) {
        dbg("TrayIcon: CreateWindowEx failed err=%lu", GetLastError());
        return;
    }

    // Load our custom icon from the embedded resource (ext4windows.rc).
    // IDI_APPICON (1) is defined in the .rc file.
    // GetModuleHandleW(nullptr) makes Windows look inside OUR exe,
    // not from the system icons.
    //
    // LoadImageW lets us ask for the small size the tray uses. LoadIconW
    // always returns the 32 px drawing, which gets blurry when shrunk.
    // LR_SHARED means Windows owns the icon, so we never have to free it.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-loadimagew
    icon_ = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    if (!icon_) {
        // Fallback to generic icon if resource not found (e.g. during dev)
        dbg("TrayIcon: custom icon not found, using default");
        icon_ = LoadIconW(nullptr, IDI_APPLICATION);
    }

    CreateTrayIcon();
    dbg("TrayIcon: created");
}

TrayIcon::~TrayIcon()
{
    RemoveTrayIcon();
    if (hwnd_)
        DestroyWindow(hwnd_);
    UnregisterClassW(TRAY_WND_CLASS, GetModuleHandleW(nullptr));
    g_tray_instance = nullptr;
    dbg("TrayIcon: destroyed");
}

void TrayIcon::CreateTrayIcon()
{
    std::memset(&nid_, 0, sizeof(nid_));
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = WM_TRAYICON;
    nid_.hIcon = icon_;
    wcscpy_s(nid_.szTip, L"Ext4Windows - No active mounts");

    Shell_NotifyIconW(NIM_ADD, &nid_);
}

void TrayIcon::RemoveTrayIcon()
{
    Shell_NotifyIconW(NIM_DELETE, &nid_);
}

void TrayIcon::Update()
{
    size_t prev_count = prev_mount_count_;
    size_t count = manager_.ActiveCount();
    prev_mount_count_ = count;

    if (count == 0)
        wcscpy_s(nid_.szTip, L"Ext4Windows - No active mounts");
    else
        swprintf_s(nid_.szTip, L"Ext4Windows - %zu mount(s) active", count);

    nid_.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &nid_);

    // Show a balloon (toast) notification when mounts change.
    // Balloon notifications are the small pop-up messages that
    // appear above the system tray — like when Windows says
    // "USB device connected" or "Updates available".
    //
    // NIF_INFO tells Shell_NotifyIconW to show a balloon.
    // NIIF_INFO gives it the blue info icon.
    //
    // In Python, this would be like:
    //   from win10toast import ToastNotifier
    //   toast.show_toast("Ext4Windows", "Mounted on Z:")
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
    //       shellapi/ns-shellapi-notifyicondataw
    if (count > prev_count) {
        // New mount added
        wchar_t msg[128];
        swprintf_s(msg, L"%zu mount(s) active", count);
        ShowBalloon(L"Drive mounted", msg);
    } else if (count < prev_count && prev_count > 0) {
        // Mount removed
        if (count == 0)
            ShowBalloon(L"Drive unmounted", L"No active mounts");
        else {
            wchar_t msg[128];
            swprintf_s(msg, L"%zu mount(s) remaining", count);
            ShowBalloon(L"Drive unmounted", msg);
        }
    }
}

void TrayIcon::ShowBalloon(const wchar_t* title, const wchar_t* message)
{
    nid_.uFlags = NIF_INFO;
    wcscpy_s(nid_.szInfoTitle, title);
    wcscpy_s(nid_.szInfo, message);
    nid_.dwInfoFlags = NIIF_INFO;  // Blue info icon
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
    dbg("TrayIcon: balloon '%ls: %ls'", title, message);
}

void TrayIcon::ShowContextMenu()
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    // "Open" item at the top — launches the interactive terminal.
    // MF_DEFAULT makes it bold, signaling it's the "main action"
    // (same as what double-click does).
#ifndef EXT4W_CLI_ONLY
    AppendMenuW(menu, MF_STRING | MF_DEFAULT, IDM_OPEN, L"Open Ext4Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
#endif

    // Add active mounts
    std::string status = manager_.Status();
    // Parse status response to get mount lines
    // Format: "OK N mount(s) active\nZ: path (mode)\n..."
    size_t count = manager_.ActiveCount();
    if (count > 0) {
        // Parse each line after the first
        std::istringstream iss(status);
        std::string line;
        std::getline(iss, line); // skip "OK N mount(s) active"

        UINT idx = 0;
        while (std::getline(iss, line)) {
            if (line.empty()) continue;

            // Convert to wide string for the menu
            int wlen = MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1,
                                            nullptr, 0);
            std::wstring wline(wlen - 1, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1,
                                 wline.data(), wlen);

            // Create a submenu with "Unmount" option
            HMENU sub = CreatePopupMenu();
            AppendMenuW(sub, MF_STRING, IDM_UNMOUNT_BASE + idx, L"Unmount");
            AppendMenuW(menu, MF_STRING | MF_POPUP,
                        reinterpret_cast<UINT_PTR>(sub), wline.c_str());
            idx++;
        }
    } else {
        AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED,
                    0, L"No active mounts");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // Auto-start toggle: adds/removes a Windows Registry "Run" key
    // so the server starts automatically on login.
    // MF_CHECKED shows a checkmark next to the item if enabled.
    bool autostart = IsAutoStartEnabled();
    AppendMenuW(menu, MF_STRING | (autostart ? MF_CHECKED : 0),
                IDM_AUTOSTART, L"Start on login");
    AppendMenuW(menu, MF_STRING, IDM_VIEWLOGS, L"View Logs");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_QUIT, L"Quit");

    // Show the menu at the cursor position
    POINT pt;
    GetCursorPos(&pt);

    // Required for the menu to disappear when clicking elsewhere
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN,
                   pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);

    DestroyMenu(menu);
}

LRESULT CALLBACK TrayIcon::WndProc(HWND hwnd, UINT msg,
                                    WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_TRAYICON && g_tray_instance) {
        // lParam contains the mouse message.
        // WM_LBUTTONDBLCLK = double-click on tray icon.
        // WM_RBUTTONUP / WM_CONTEXTMENU = right-click menu.
        //
        // Docs: https://learn.microsoft.com/en-us/windows/win32/shell/
        //       notification-area
        if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            g_tray_instance->LaunchInteractive();
            return 0;
        }
        if (LOWORD(lParam) == WM_RBUTTONUP ||
            LOWORD(lParam) == WM_CONTEXTMENU) {
            g_tray_instance->ShowContextMenu();
            return 0;
        }
    }

    if (msg == WM_COMMAND && g_tray_instance) {
        UINT cmd_id = LOWORD(wParam);

        if (cmd_id == IDM_OPEN) {
            g_tray_instance->LaunchInteractive();
            return 0;
        }

        if (cmd_id == IDM_QUIT) {
            g_tray_instance->manager_.Quit();
            return 0;
        }

        if (cmd_id == IDM_AUTOSTART) {
            g_tray_instance->ToggleAutoStart();
            return 0;
        }

        if (cmd_id == IDM_VIEWLOGS) {
            g_tray_instance->ViewLogs();
            return 0;
        }

        // Unmount commands: IDM_UNMOUNT_BASE + index
        if (cmd_id >= IDM_UNMOUNT_BASE && cmd_id < IDM_UNMOUNT_BASE + 26) {
            UINT idx = cmd_id - IDM_UNMOUNT_BASE;
            // Find the drive letter at this index
            std::string status = g_tray_instance->manager_.Status();
            std::istringstream iss(status);
            std::string line;
            std::getline(iss, line); // skip header

            UINT current = 0;
            while (std::getline(iss, line)) {
                if (line.empty()) continue;
                if (current == idx) {
                    // First char is the drive letter
                    wchar_t drive = static_cast<wchar_t>(line[0]);
                    g_tray_instance->manager_.Unmount(drive);
                    g_tray_instance->Update();
                    break;
                }
                current++;
            }
            return 0;
        }
    }

    // ── USB device detection ──────────────────────────────────
    // WM_DEVICECHANGE is sent by Windows whenever a device is
    // plugged in or removed. DBT_DEVICEARRIVAL means a new device
    // was connected (e.g. USB drive plugged in).
    //
    // When we detect a new disk, we scan it for ext4 partitions
    // in a background thread (scanning needs admin and takes time).
    // If found, we show a toast notification.
    //
    // In Python, this would be like:
    //   import win32api
    //   win32api.RegisterWindowMessage("WM_DEVICECHANGE")
    //   if msg == DBT_DEVICEARRIVAL and dev.dbch_devicetype == DBT_DEVTYP_VOLUME:
    //       scan_for_ext4()
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/devio/
    //       wm-devicechange
    // Docs: https://learn.microsoft.com/en-us/windows/win32/devio/
    //       dbt-devicearrival
    if (msg == WM_DEVICECHANGE && g_tray_instance) {
        if (wParam == DBT_DEVICEARRIVAL) {
            auto* hdr = reinterpret_cast<DEV_BROADCAST_HDR*>(lParam);
            if (hdr && hdr->dbch_devicetype == DBT_DEVTYP_VOLUME) {
                dbg("TrayIcon: USB device arrived, scanning for ext4...");
                // Scan in background thread to avoid blocking the message loop
                std::thread([]() {
                    Sleep(2000);  // Give Windows time to initialize the device
                    auto partitions = scan_ext4_partitions();
                    if (!partitions.empty() && g_tray_instance) {
                        wchar_t msg[128];
                        swprintf_s(msg,
                            L"Found %zu ext4 partition(s). Open Ext4Windows to mount.",
                            partitions.size());
                        g_tray_instance->ShowBalloon(
                            L"Linux Drive Detected", msg);
                    }
                }).detach();
            }
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ── Launch interactive terminal ─────────────────────────
// Opens a new terminal window running ext4windows.exe with
// no arguments (interactive mode). Uses CreateProcessW to
// launch ourselves — the same exe, but without "--server".
//
// CREATE_NEW_CONSOLE creates a separate console window for
// the interactive session (the server itself has no console
// because it called FreeConsole on startup).
//
// In Python terms, this is like:
//   subprocess.Popen([sys.executable], creationflags=CREATE_NEW_CONSOLE)
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/
//       processthreadsapi/nf-processthreadsapi-createprocessw

void TrayIcon::LaunchInteractive()
{
#ifdef EXT4W_CLI_ONLY
    return;   // this build has no window to open
#endif
    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);

    // Quote the path in case it contains spaces
    std::wstring cmd = L"\"";
    cmd += exe_path;
    cmd += L"\"";

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};

    if (CreateProcessW(
            exe_path,
            const_cast<LPWSTR>(cmd.c_str()),
            nullptr, nullptr,
            FALSE,
            CREATE_NEW_CONSOLE,  // Opens in its own terminal window
            nullptr, nullptr,
            &si, &pi))
    {
        // We don't need to track this process — close handles immediately
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        dbg("TrayIcon: launched interactive terminal");
    } else {
        dbg("TrayIcon: failed to launch interactive (err=%lu)", GetLastError());
    }
}

// ── View Logs ───────────────────────────────────────────
// Opens the server debug log in Notepad. The log file is at
// %TEMP%\ext4windows_server.log (created when --debug is used).
// If no log file exists, creates one with a helpful message.
//
// ShellExecuteW with "open" verb launches the default program
// for .log files (usually Notepad).
//
// In Python: subprocess.Popen(["notepad", log_path])
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/
//       shellapi/nf-shellapi-shellexecutew

void TrayIcon::ViewLogs()
{
    wchar_t temp_path[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp_path);
    std::wstring log_path = std::wstring(temp_path) + L"ext4windows_server.log";

    // If log doesn't exist, create one with a tip
    if (GetFileAttributesW(log_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = _wfopen(log_path.c_str(), L"w");
        if (f) {
            fprintf(f, "No debug log yet.\n\n");
            fprintf(f, "To enable debug logging, start the server with --debug:\n");
            fprintf(f, "  ext4windows --debug mount <image>\n");
            fprintf(f, "\nOr enable debug in Settings (option 6) in the interactive terminal.\n");
            fclose(f);
        }
    }

    ShellExecuteW(nullptr, L"open", log_path.c_str(),
                  nullptr, nullptr, SW_SHOWNORMAL);
    dbg("TrayIcon: opened log file");
}

// ── Auto-start on login ─────────────────────────────────
// Uses the Windows Registry "Run" key to start the server
// automatically when the user logs in.
//
// The registry key is:
//   HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run
//
// This is the same place where apps like Steam, Discord, etc.
// register themselves to start on login. Each value in this key
// is a program path that Windows runs automatically.
//
// HKEY_CURRENT_USER means it only applies to THIS user (no admin
// needed). HKEY_LOCAL_MACHINE\...\Run would apply to all users
// but requires admin.
//
// In Python, this would be like:
//   import winreg
//   key = winreg.OpenKey(winreg.HKEY_CURRENT_USER,
//         r"Software\Microsoft\Windows\CurrentVersion\Run",
//         0, winreg.KEY_SET_VALUE)
//   winreg.SetValueEx(key, "Ext4Windows", 0, winreg.REG_SZ, exe_path)
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/winreg/
//       nf-winreg-regsetvalueexw
// Docs: https://learn.microsoft.com/en-us/windows/win32/setupapi/
//       run-and-runonce-registry-keys

// Registry path and value name
static const wchar_t* RUN_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* RUN_VALUE = L"Ext4Windows";

bool TrayIcon::IsAutoStartEnabled()
{
    // Try to read the registry value. If it exists, auto-start is enabled.
    // RegGetValueW is a simpler wrapper around RegQueryValueExW.
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/winreg/
    //       nf-winreg-reggetvaluew
    DWORD size = 0;
    LONG result = RegGetValueW(
        HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE,
        RRF_RT_REG_SZ,    // Only accept REG_SZ (string) type
        nullptr,           // Don't need the type
        nullptr,           // Don't need the data (just checking existence)
        &size);            // Size of the data

    return result == ERROR_SUCCESS;
}

void TrayIcon::ToggleAutoStart()
{
    if (IsAutoStartEnabled()) {
        // Remove the registry value → disable auto-start
        // RegDeleteKeyValueW deletes a specific value from a key.
        // Docs: https://learn.microsoft.com/en-us/windows/win32/api/winreg/
        //       nf-winreg-regdeletekeyvaluew
        HKEY key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0,
                          KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            RegDeleteValueW(key, RUN_VALUE);
            RegCloseKey(key);
            dbg("AutoStart: disabled");
        }
    } else {
        // Add the registry value → enable auto-start
        // Get the path to our own exe
        wchar_t exe_path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe_path, MAX_PATH);

        // The value is: "path\to\ext4windows.exe" --server
        // This tells Windows to run our server on login.
        std::wstring cmd = L"\"";
        cmd += exe_path;
        cmd += L"\" --server";

        HKEY key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0,
                          KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            // RegSetValueExW sets a registry value.
            // REG_SZ = null-terminated string type.
            // Docs: https://learn.microsoft.com/en-us/windows/win32/api/
            //       winreg/nf-winreg-regsetvalueexw
            RegSetValueExW(key, RUN_VALUE, 0, REG_SZ,
                reinterpret_cast<const BYTE*>(cmd.c_str()),
                static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
            dbg("AutoStart: enabled → %ls", cmd.c_str());
        }
    }
}
