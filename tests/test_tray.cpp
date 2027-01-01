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

// The icon next to the clock. Its hidden window gets the same messages that
// Windows sends for a click or a menu choice.

#include "test_program.hpp"
#include "partition_scanner.hpp"
#include "server.hpp"
#include "tray_icon.hpp"

#include <dbt.h>

static const UINT CLICK = WM_APP + 1;
enum { MENU_OPEN = 39999, MENU_QUIT = 40000, MENU_AUTOSTART, MENU_LOGS, MENU_UNMOUNT = 41000 };

struct Search {
    std::wstring class_name;
    HWND found = nullptr;
};

// A window of our test server. An installed Ext4Windows has the same window
// classes, so the program's file name must match too.
static HWND server_window(const wchar_t* class_name)
{
    Search search = { class_name };
    EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
        auto* search = reinterpret_cast<Search*>(param);
        wchar_t name[64] = {}, path[MAX_PATH] = {};
        GetClassNameW(hwnd, name, 64);
        if (search->class_name != name)
            return TRUE;
        DWORD pid = 0, size = MAX_PATH;
        GetWindowThreadProcessId(hwnd, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        QueryFullProcessImageNameW(process, 0, path, &size);
        CloseHandle(process);
        if (test_folder() + L"ext4windows_test.exe" != path)
            return TRUE;
        search->found = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

static HWND start_tray(const TestImage& image)
{
    REQUIRE(run(L"ext4windows_test.exe", L"mount " + quoted(image)).code == 0);
    HWND tray = server_window(L"Ext4WindowsTrayClass");
    REQUIRE(tray != nullptr);
    return tray;
}

// Right-click, read the menu and close it
static std::vector<std::wstring> read_menu(HWND tray, bool* autostart = nullptr)
{
    PostMessageW(tray, CLICK, 0, WM_RBUTTONUP);
    HWND window = nullptr;
    REQUIRE(wait_until([&] { return (window = server_window(L"#32768")) != nullptr; }));
    HMENU menu = reinterpret_cast<HMENU>(SendMessageW(window, 0x01E1 /* MN_GETHMENU */, 0, 0));
    std::vector<std::wstring> items;
    for (int i = 0; i < GetMenuItemCount(menu); i++) {
        wchar_t text[300] = {};
        GetMenuStringW(menu, i, text, 300, MF_BYPOSITION);
        if (text[0])
            items.push_back(text);
    }
    if (autostart)
        *autostart = (GetMenuState(menu, MENU_AUTOSTART, MF_BYCOMMAND) & MF_CHECKED) != 0;
    PostMessageW(tray, WM_CANCELMODE, 0, 0);
    CHECK(wait_until([&] { return server_window(L"#32768") == nullptr; }));
    return items;
}

TEST_CASE("the tray menu lists the drives and unmounts one", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"tray.img");
    const std::wstring letter(1, free_drive_letter());
    HWND tray = start_tray(image);

    auto items = read_menu(tray);
    REQUIRE(items.size() == 5);
    CHECK(items[0] == L"Open Ext4Windows");
    CHECK(items[1] == letter + L": " + image.path + L" (read-only)");
    CHECK(items[2] == L"Start on login");
    CHECK(items[3] == L"View Logs");
    CHECK(items[4] == L"Quit");

    SendMessageW(tray, WM_COMMAND, MENU_UNMOUNT + 5, 0);   // no such line
    CHECK(exists(letter + L":\\"));
    SendMessageW(tray, WM_COMMAND, MENU_UNMOUNT, 0);
    CHECK_FALSE(exists(letter + L":\\"));
    CHECK(read_menu(tray)[1] == L"No active mounts");
}

TEST_CASE("the tray switches start on login", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"tray2.img");
    HWND tray = start_tray(image);
    bool checked = true;
    read_menu(tray, &checked);
    CHECK_FALSE(checked);
    SendMessageW(tray, WM_COMMAND, MENU_AUTOSTART, 0);
    CHECK(autostart_value() == L"\"" + test_folder() + L"ext4windows_test.exe\" --server");
    read_menu(tray, &checked);
    CHECK(checked);
    SendMessageW(tray, WM_COMMAND, MENU_AUTOSTART, 0);
    CHECK(autostart_value().empty());
}

TEST_CASE("the tray opens the log, even when there is none yet", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"tray3.img");
    HWND tray = start_tray(image);
    SendMessageW(tray, WM_COMMAND, MENU_LOGS, 0);
    const auto log = sandbox.folder / L"ext4windows_server.log";
    CHECK(sandbox.opened().find(log.string()) != std::string::npos);
    CHECK(text_of(log).find("No debug log yet.") == 0);
}

TEST_CASE("the tray opens the window", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"tray4.img");
    // Start this script in place of the program, to see that it was started
    const auto script = sandbox.folder / L"window.cmd";
    // Each copy makes a folder of its own. One file for all would be in use
    // while another copy writes to it.
    std::ofstream(script) << "@echo off\n:again\nmd \"%~dp0started%random%%~1\" 2>nul || goto again\n";
    HWND tray = nullptr;
    {
        Setting exe(L"EXT4W_TEST_EXE", L"");
        REQUIRE(run(L"ext4windows_test.exe", L"status").code == 0);
    }
    Setting exe(L"EXT4W_TEST_EXE", script.wstring());
    Program server = start(L"ext4windows_test.exe", L"--server-daemon --debug", CREATE_NO_WINDOW);
    REQUIRE(wait_until([&] { return (tray = server_window(L"Ext4WindowsTrayClass")) != nullptr; }));
    auto count = [&] {
        int found = 0;
        for (const auto& item : std::filesystem::directory_iterator(sandbox.folder))
            found += item.path().filename().wstring().rfind(L"started", 0) == 0;
        return found;
    };
    // The coverage tool sometimes ends a script before its first line, so a
    // click gets three chances
    auto opens = [&](UINT message, WPARAM wParam, LPARAM lParam) {
        const int before = count();
        for (int i = 0; i < 3; i++) {
            SendMessageW(tray, message, wParam, lParam);
            if (wait_until([&] { return count() > before; }, 4))
                return true;
        }
        UNSCOPED_INFO(text_of(ext4windows::server_log_path()));
        return false;
    };
    CHECK(opens(WM_COMMAND, MENU_OPEN, 0));
    CHECK(opens(CLICK, 0, WM_LBUTTONDBLCLK));
    CHECK(opens(CLICK, 0, NIN_BALLOONUSERCLICK));   // a click on a notice
    SendMessageW(tray, WM_COMMAND, MENU_QUIT, 0);
    CHECK(finish(server).code == 0);
}

TEST_CASE("Quit in the tray unmounts and stops the server", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"tray5.img");
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    HWND tray = start_tray(image);
    REQUIRE(exists(root));
    PostMessageW(tray, WM_COMMAND, MENU_QUIT, 0);
    CHECK(wait_until([&] { return !exists(root) && !IsWindow(tray); }));
    CHECK(ext4w(L"quit").out == "The background server is not running.\n");
}

// ---- Inside this program: a manager and an icon without the server around them

// The app only asks when it is not Administrator yet, and on GitHub it always is
TEST_CASE("another program can be started as Administrator", "[tray]")
{
    Sandbox sandbox;
    ext4windows::start_as_admin(L"reg.exe", L"add \"HKLM\\Some key\" /f");
    CHECK(sandbox.opened().find("reg.exe add \"HKLM\\Some key\" /f\n") != std::string::npos);
}

// Messages of the app since this was created
class Log {
public:
    explicit Log(const Sandbox& sandbox) : path_(sandbox.folder / L"log.txt")
    {
        g_debug_file = _wfopen(path_.c_str(), L"w");
        g_debug = true;
    }
    ~Log()
    {
        g_debug = false;
        fclose(g_debug_file);
        g_debug_file = nullptr;
    }
    bool has(const std::string& text) const { return text_of(path_).find(text) != std::string::npos; }

private:
    std::filesystem::path path_;
};

// The message Windows sends for a new disk. A file stands in for the disk: it
// holds the answer to "which partitions do you have?".
static void plug_in_disk(const Sandbox& sandbox, const wchar_t* name, BYTE partition_type)
{
    DRIVE_LAYOUT_INFORMATION_EX layout = {};
    layout.PartitionStyle = PARTITION_STYLE_MBR;
    layout.PartitionCount = 1;
    layout.PartitionEntry[0].PartitionNumber = 1;
    layout.PartitionEntry[0].PartitionLength.QuadPart = 1 << 30;
    layout.PartitionEntry[0].Mbr.PartitionType = partition_type;
    const std::wstring path = (sandbox.folder / name).wstring();
    std::ofstream(std::filesystem::path(path), std::ios::binary)
        .write(reinterpret_cast<const char*>(&layout), sizeof(layout));

    std::vector<BYTE> message(sizeof(DEV_BROADCAST_DEVICEINTERFACE_W) + path.size() * sizeof(wchar_t));
    auto* device = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(message.data());
    device->dbcc_size = static_cast<DWORD>(message.size());
    device->dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    memcpy(device->dbcc_name, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM device) -> BOOL {
        SendMessageW(hwnd, WM_DEVICECHANGE, DBT_DEVICEARRIVAL, device);
        return TRUE;
    }, reinterpret_cast<LPARAM>(device));
}

TEST_CASE("the server says when there is a new version", "[tray]")
{
    Sandbox sandbox;
    WebServer web;
    web.publish("99.1.2", "setup");
    Setting address(L"EXT4W_TEST_UPDATE", web.url());
    Program server = start(L"ext4w_test.exe", L"--server-daemon --debug", CREATE_NO_WINDOW);
    CHECK(wait_until([&] {
        return text_of(ext4windows::server_log_path())
                   .find("Ext4Windows Update: Version 99.1.2 is available. You have " EXT4W_VERSION ".") !=
               std::string::npos;
    }));
    CHECK(ext4w(L"quit").code == 0);
    CHECK(finish(server).code == 0);
}

TEST_CASE("plugging in a Linux disk shows a notice", "[tray]")
{
    Sandbox sandbox;
    MountManager manager;
    TrayIcon tray(manager);
    Log log(sandbox);
    CHECK_FALSE(log.has("RegisterDeviceNotification failed"));
    plug_in_disk(sandbox, L"windows.bin", 0x07);
    Sleep(3000);
    CHECK_FALSE(log.has("Linux Drive Detected"));
    plug_in_disk(sandbox, L"linux.bin", 0x83);
    CHECK(wait_until([&] { return log.has("Linux Drive Detected: Found 1 Linux partition(s)."); }, 5));
}

// This computer's own disk. The tests do not run as Administrator on a desktop.
TEST_CASE("the partition table can be read without Administrator", "[tray]")
{
    std::vector<uint8_t> buffer;
    REQUIRE(read_disk_layout(L"\\\\.\\PhysicalDrive0", buffer));
    CHECK(reinterpret_cast<DRIVE_LAYOUT_INFORMATION_EX*>(buffer.data())->PartitionCount > 0);
    CHECK_FALSE(read_disk_layout(L"\\\\.\\PhysicalDrive99", buffer));
}

TEST_CASE("mounting gives the drive our icon and unmounting takes it back", "[tray]")
{
    Sandbox sandbox;
    TestImage image(L"icon.img");
    const std::wstring icon = test_folder() + L"ext4windows.ico";
    std::ofstream(icon) << "icon";
    const wchar_t letter = free_drive_letter();
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons\\" +
                             std::wstring(1, letter) + L"\\DefaultIcon";
    {
        MountManager manager;
        CHECK(manager.MountImage(image.path, letter, false).rfind("OK", 0) == 0);
        // Written directly by an Administrator, or requested through reg.exe
        wchar_t value[MAX_PATH] = {};
        DWORD size = sizeof(value);
        RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, value, &size);
        const std::string request = "reg.exe add \"HKLM\\" + ext4windows::wide_to_utf8(key.c_str()) +
                                    "\" /ve /t REG_SZ /d \"" + ext4windows::wide_to_utf8(icon.c_str());
        CHECK((value == icon || sandbox.opened().find(request) != std::string::npos));
        CHECK(manager.Unmount(letter).rfind("OK", 0) == 0);
        CHECK(RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, nullptr,
                           nullptr) != ERROR_SUCCESS);
    }
    DeleteFileW(icon.c_str());
}
