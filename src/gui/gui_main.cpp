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

// ─── What is this file? ─────────────────────────────────────────────
// This is the graphical user interface (GUI) for Ext4Windows, built
// with Microsoft WebView2 — a library that embeds a Chromium browser
// (the same engine as Microsoft Edge) inside a native Windows window.
//
// Think of it like this:
//   - The GUI is a web page (HTML + CSS + JavaScript)
//   - WebView2 is the "frame" that displays the web page
//   - The C++ code here creates the frame and handles messages from JS
//
// The HTML page sends commands like "MOUNT Z RW C:\test.img" to C++.
// C++ forwards those commands to the ext4windows server via named pipe
// (the same protocol used by the CLI), then sends the response back
// to the HTML page.
//
// Docs:
//   WebView2: https://learn.microsoft.com/en-us/microsoft-edge/webview2/
//   WRL:      https://learn.microsoft.com/en-us/cpp/cppcx/wrl/
//   COM:      https://learn.microsoft.com/en-us/windows/win32/com/
// ─────────────────────────────────────────────────────────────────────

#include "gui_main.hpp"
#include "gui_resources.hpp"       // GUI_HTML — the embedded HTML page
#include "../pipe_protocol.hpp"    // PIPE_NAME, pipe_send, pipe_recv
#include "../debug_log.hpp"        // g_debug, dbg()
#include "../partition_scanner.hpp" // scan_ext4_partitions
#include "../platform.hpp"         // Administrator, opening programs
#include "../winfsp_setup.hpp"     // the driver that creates the drives
#include "../update.hpp"           // newer versions
#include "../utils.hpp"            // NO_LABEL

// Windows headers
#include <windows.h>
#include <shellapi.h>    // ShellExecuteW, SHAppBarMessage
#include <shlobj.h>      // SHGetKnownFolderPath — AppData path
#include <commdlg.h>     // GetOpenFileNameW — file dialog
#include <knownfolders.h>

// WebView2 headers
// wrl.h provides Microsoft::WRL::Callback — a helper to create COM
// callback objects. In Python terms, it's like passing a lambda to
// an async function. COM (Component Object Model) is Windows' way
// of doing object-oriented programming across different languages.
//
// Docs: https://learn.microsoft.com/en-us/cpp/cppcx/wrl/
#include <wrl.h>
#include <WebView2.h>
#include <dwmapi.h>    // window border color and shadow
#include <windowsx.h>  // GET_X_LPARAM / GET_Y_LPARAM
#pragma comment(lib, "dwmapi.lib")

#include <atomic>
#include <ctime>
#include <string>
#include <thread>
#include <vector>
#include <functional>
#include <filesystem>
#include <fstream>

// ─── Using declarations ─────────────────────────────────────────────
// "using namespace" imports names so we don't need to type the full
// path every time. In Python, this is like "from module import *".
//
// Microsoft::WRL provides Callback<> for COM event handlers.
using namespace Microsoft::WRL;
using namespace ext4windows;

// ─── Global state ───────────────────────────────────────────────────
// These are module-level variables (like Python module globals).
// "static" means they're only visible in this file — similar to
// a leading underscore in Python (_variable = private).
//
// Docs: https://en.cppreference.com/w/cpp/language/storage_duration
static HWND g_hwnd = nullptr;                          // Main window handle
static ICoreWebView2Controller* g_controller = nullptr; // WebView controller
static ICoreWebView2* g_webview = nullptr;              // WebView instance
static bool g_active = true;                            // Does our window have focus?

// True while the setup waits for permission. The server must stay closed.
// atomic: more than one thread uses it.
// Docs: https://en.cppreference.com/w/cpp/atomic/atomic
static std::atomic<bool> g_updating{false};

// Tests have windows of their own, apart from an installed copy
static const wchar_t* WINDOW_CLASS = L"Ext4WindowsGUI" EXT4W_INSTANCE;

// Navy from the logo (#112551). Also the color of the window frame.
static const COLORREF COLOR_NAVY = RGB(0x11, 0x25, 0x51);

// Thickness of the frame we draw around the page, in pixels. It is also
// the area the user grabs to resize the window.
static const int FRAME = 6;

// ─── Forward declarations ───────────────────────────────────────────
// We declare these functions here so we can reference them before
// their full definition appears later in the file. In Python you
// don't need this because Python resolves names at runtime.
//
// Docs: https://en.cppreference.com/w/cpp/language/function
static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
static void InitWebView(HWND hwnd);
static void OnWebMessageReceived(const std::wstring& message);
static std::string to_utf8(const std::wstring& wide);
static std::wstring to_wide(const std::string& utf8);

// ─── Config helpers ─────────────────────────────────────────────────
// These read/write the same config.ini as the interactive terminal
// mode, so settings are shared between GUI and TUI.
//
// Path: %APPDATA%\Ext4Windows\config.ini
// Format: key=value, one per line (like Python's configparser)

static std::wstring get_config_path()
{
    // SHGetKnownFolderPath gets special Windows folders.
    // FOLDERID_RoamingAppData = %APPDATA% (e.g. C:\Users\You\AppData\Roaming)
    // In Python: os.environ['APPDATA']
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/
    //   nf-shlobj_core-shgetknownfolderpath
    std::wstring path = app_data_folder() + L"\\Ext4Windows";

    // Create directory if it doesn't exist
    CreateDirectoryW(path.c_str(), nullptr);
    return path + L"\\config.ini";
}

static std::string read_config_value(const std::string& key)
{
    std::wstring path = get_config_path();

    std::ifstream f(std::filesystem::path{path});
    std::string line;
    while (std::getline(f, line)) {
        if (line.substr(0, key.size() + 1) == key + "=") {
            return line.substr(key.size() + 1);
        }
    }
    return "";
}

static void write_config_value(const std::string& key, const std::string& value)
{
    std::wstring path = get_config_path();

    // Read all lines
    std::vector<std::string> lines;
    bool found = false;
    {
        std::ifstream f(std::filesystem::path{path});
        std::string line;
        while (std::getline(f, line)) {
            if (line.substr(0, key.size() + 1) == key + "=") {
                lines.push_back(key + "=" + value);
                found = true;
            } else {
                lines.push_back(line);
            }
        }
    }
    if (!found) lines.push_back(key + "=" + value);

    // Write back
    std::ofstream f(std::filesystem::path{path});
    for (auto& l : lines) f << l << "\n";
}

// ─── Pipe communication ─────────────────────────────────────────────
// Sends a command to the server via the named pipe and returns the
// response. This is the same protocol used by client.cpp.
//
// If the server isn't running, it starts it automatically.

static bool is_server_running()
{
    return WaitNamedPipeW(PIPE_NAME, 100) != 0;
}

static bool start_server()
{
    const std::wstring exe = exe_path();
    std::wstring cmd = L"\"";
    cmd += exe;
    cmd += L"\" --server";
    if (g_debug) cmd += L" --debug";

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};

    BOOL ok = CreateProcessW(exe.c_str(), const_cast<LPWSTR>(cmd.c_str()),
                             nullptr, nullptr, FALSE,
                             DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                             nullptr, nullptr, &si, &pi);
    if (!ok) return false;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool ensure_server()
{
    if (is_server_running()) return true;
    if (g_updating) return false;
    if (!start_server()) return false;

    // Wait for server to start (up to 3 seconds)
    for (int i = 0; i < 30; i++) {
        if (WaitNamedPipeW(PIPE_NAME, 100)) return true;
        Sleep(100);
    }
    return false;
}

static std::string send_pipe_command(const std::string& command)
{
    if (!ensure_server()) return "ERROR Server not running";

    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; attempt++) {
        pipe = CreateFileW(PIPE_NAME, GENERIC_READ | GENERIC_WRITE,
                           0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;

        if (GetLastError() == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(PIPE_NAME, 2000);
            continue;
        }
        return "ERROR Could not connect to server";
    }

    if (pipe == INVALID_HANDLE_VALUE)
        return "ERROR Server is busy";

    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);

    if (!pipe_send(pipe, command)) {
        CloseHandle(pipe);
        return "ERROR Failed to send command";
    }

    std::string response = pipe_recv(pipe);
    CloseHandle(pipe);

    return response.empty() ? "ERROR No response" : response;
}

// ─── Wide string ↔ UTF-8 conversion ─────────────────────────────────
// WebView2 uses wide strings (wchar_t / UTF-16), but our pipe protocol
// uses narrow strings (char / UTF-8). These helpers convert between them.
//
// In Python, all strings are Unicode — you don't need this. In C/C++
// on Windows, you constantly convert between "wide" (2 bytes per char)
// and "narrow" (1+ bytes per char, UTF-8).
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/
//   nf-stringapiset-widechartomultibyte

static std::string to_utf8(const std::wstring& wide)
{
    if (wide.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(),
                                   nullptr, 0, nullptr, nullptr);
    std::string result(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(),
                         result.data(), len, nullptr, nullptr);
    return result;
}

static std::wstring to_wide(const std::string& utf8)
{
    if (utf8.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(),
                                   nullptr, 0);
    std::wstring result(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(),
                         result.data(), len);
    return result;
}

// ─── Simple JSON helpers ─────────────────────────────────────────────
// We don't want a full JSON library (like nlohmann/json) — that would
// be overkill. These helpers build JSON strings manually.
// They're only used for the WebView2 message channel.

// Escape a string for JSON (handle quotes, backslashes, newlines)
static std::wstring json_escape(const std::wstring& s)
{
    std::wstring out;
    out.reserve(s.size() + 10);
    for (wchar_t c : s) {
        switch (c) {
            case L'"':  out += L"\\\""; break;
            case L'\\': out += L"\\\\"; break;
            case L'\n': out += L"\\n";  break;
            case L'\r': out += L"\\r";  break;
            case L'\t': out += L"\\t";  break;
            default:
                if (c < L' ') {   // JSON allows no other control character
                    wchar_t code[8];
                    swprintf(code, 8, L"\\u%04x", c);
                    out += code;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

// Send a JSON message to the WebView (JavaScript side)
static void post_to_js(const std::wstring& json)
{
    if (g_webview) {
        g_webview->PostWebMessageAsJson(json.c_str());
    }
}

// ─── Custom window frame ─────────────────────────────────────────────
// The title bar is drawn by the HTML page, so Windows must not draw its
// own. The window keeps the WS_OVERLAPPEDWINDOW style, which is what
// makes snapping, the shadow and the minimize animation keep working.
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/dwm/customframe

// Fit the browser inside the window, leaving the frame visible around it.
// The WebView is a child window and swallows the mouse, so without this
// gap there would be nowhere to grab to resize. Maximized has no frame.
static void layout_webview(HWND hwnd)
{
    if (!g_controller) return;
    RECT bounds;
    GetClientRect(hwnd, &bounds);
    if (!IsZoomed(hwnd)) InflateRect(&bounds, -FRAME, -FRAME);
    g_controller->put_Bounds(bounds);
}

// Tell the page how to draw the title bar (focused? maximized?)
static void post_window_state(HWND hwnd)
{
    std::wstring json = L"{\"type\":\"window\",\"maximized\":";
    json += IsZoomed(hwnd) ? L"true" : L"false";
    json += L",\"active\":";
    json += g_active ? L"true" : L"false";
    json += L"}";
    post_to_js(json);
}

// Which part of the frame is under the mouse? Windows uses the answer to
// pick the resize cursor and to start resizing.
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest
static LRESULT hit_test_frame(HWND hwnd, LPARAM lParam)
{
    if (IsZoomed(hwnd)) return HTCLIENT;

    RECT w;
    GetWindowRect(hwnd, &w);
    const int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
    const int corner = FRAME * 2;  // corners are easier to grab when larger

    const bool on_frame = x < w.left + FRAME || x >= w.right - FRAME ||
                          y < w.top + FRAME || y >= w.bottom - FRAME;
    if (!on_frame) return HTCLIENT;

    const bool left = x < w.left + corner, right = x >= w.right - corner;
    const bool top = y < w.top + corner, bottom = y >= w.bottom - corner;

    if (top && left) return HTTOPLEFT;
    if (top && right) return HTTOPRIGHT;
    if (bottom && left) return HTBOTTOMLEFT;
    if (bottom && right) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    return top ? HTTOP : HTBOTTOM;
}

// ─── Recent images ───────────────────────────────────────────────────
// The images opened in the window, newest first. They are kept next to
// config.ini, in recent.txt, one per line: <seconds since 1970>|<path>

struct RecentImage {
    long long time;
    std::wstring path;
};

static const size_t MAX_RECENT = 8;

static std::filesystem::path recent_file()
{
    return std::filesystem::path(get_config_path()).replace_filename(L"recent.txt");
}

static std::vector<RecentImage> read_recent()
{
    std::vector<RecentImage> images;
    std::ifstream f(recent_file());
    std::string line;
    while (std::getline(f, line) && images.size() < MAX_RECENT) {
        const size_t bar = line.find('|');
        if (bar != std::string::npos && bar + 1 < line.size())
            images.push_back({ std::atoll(line.c_str()), to_wide(line.substr(bar + 1)) });
    }
    return images;
}

// Put this image first. Windows ignores upper and lower case in paths.
static void add_recent(const std::wstring& path)
{
    std::vector<RecentImage> images = read_recent();
    for (size_t i = 0; i < images.size(); i++) {
        if (_wcsicmp(images[i].path.c_str(), path.c_str()) == 0) {
            images.erase(images.begin() + i);
            break;
        }
    }
    images.insert(images.begin(), { static_cast<long long>(std::time(nullptr)), path });
    if (images.size() > MAX_RECENT)
        images.resize(MAX_RECENT);

    std::ofstream f(recent_file());
    for (const RecentImage& image : images)
        f << image.time << '|' << to_utf8(image.path) << "\n";
}

// Is the image there now? It may be on a disk that is not connected. Asking a
// network folder can take long, so those are always shown.
static bool image_present(const std::wstring& path)
{
    if (path.substr(0, 2) == L"\\\\" || GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE)
        return true;
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static void post_recent()
{
    std::wstring json;
    for (const RecentImage& image : read_recent()) {
        if (!image_present(image.path))
            continue;
        json += (json.empty() ? L"" : L",");
        json += L"{\"path\":\"" + json_escape(image.path) + L"\",\"time\":" +
                std::to_wstring(image.time) + L"}";
    }
    post_to_js(L"{\"type\":\"recent\",\"files\":[" + json + L"]}");
}

// The user picked an image, in the dialog or by dropping it on the window
static void image_chosen(const std::wstring& path)
{
    add_recent(path);
    post_to_js(L"{\"type\":\"file_selected\",\"path\":\"" + json_escape(path) + L"\"}");
}

// ─── Space and name of the mounted drives ────────────────────────────
// Takes the server's answer to STATUS, with lines like "Z: C:\a.img (read-only)",
// and asks Windows about each of those drives. Returns a JSON object:
//   {"Z":{"total":1000,"free":400,"label":"Backup"}}
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/fileapi/
//   nf-fileapi-getdiskfreespaceexw
static std::wstring drive_details(const std::wstring& status)
{
    std::wstring json;
    for (size_t at = status.find(L'\n'); at != std::wstring::npos; at = status.find(L'\n', at + 1)) {
        if (at + 2 >= status.size() || status[at + 2] != L':')
            continue;
        const std::wstring letter(1, status[at + 1]), root = letter + L":\\";
        ULARGE_INTEGER total = {}, free = {};
        wchar_t label[MAX_PATH + 1] = {};
        if (!GetDiskFreeSpaceExW(root.c_str(), nullptr, &total, &free))
            continue;
        GetVolumeInformationW(root.c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0);
        if (wcscmp(label, NO_LABEL) == 0)
            label[0] = 0;
        json += (json.empty() ? L"" : L",");
        json += L"\"" + letter + L"\":{\"total\":" + std::to_wstring(total.QuadPart) +
                L",\"free\":" + std::to_wstring(free.QuadPart) +
                L",\"label\":\"" + json_escape(label) + L"\"}";
    }
    return L"{" + json + L"}";
}

// ─── Get available drive letters ─────────────────────────────────────
static std::vector<char> get_free_drives()
{
    DWORD used = GetLogicalDrives();
    std::vector<char> drives;
    for (char c = 'Z'; c >= 'D'; c--) {
        if (!(used & (1 << (c - 'A'))))
            drives.push_back(c);
    }
    return drives;
}

// ─── Handle messages from JavaScript ─────────────────────────────────
// When the HTML page calls window.chrome.webview.postMessage({...}),
// this function receives the message. It parses the JSON (simple
// substring matching — no full parser needed) and dispatches the
// appropriate action.
//
// This is like a Flask route handler:
//   @app.route('/api/command', methods=['POST'])
//   def handle_command():
//       data = request.json
//       ...

// Extract a JSON string value by key (simple parser — no library needed)
static std::wstring json_get_string(const std::wstring& json, const std::wstring& key)
{
    std::wstring needle = L"\"" + key + L"\"";
    size_t pos = json.find(needle);
    if (pos == std::wstring::npos) return L"";

    // Find the colon after the key
    pos = json.find(L':', pos + needle.size());
    if (pos == std::wstring::npos) return L"";

    // Find the opening quote of the value
    pos = json.find(L'"', pos + 1);
    if (pos == std::wstring::npos) return L"";
    pos++; // skip the quote

    // Find the closing quote (handling escaped quotes)
    std::wstring value;
    while (pos < json.size() && json[pos] != L'"') {
        if (json[pos] == L'\\' && pos + 1 < json.size()) {
            pos++;
            switch (json[pos]) {
                case L'n': value += L'\n'; break;
                case L't': value += L'\t'; break;
                default:   value += json[pos]; break;
            }
        } else {
            value += json[pos];
        }
        pos++;
    }
    return value;
}

// Extract a JSON boolean value by key
static bool json_get_bool(const std::wstring& json, const std::wstring& key)
{
    std::wstring needle = L"\"" + key + L"\"";
    size_t pos = json.find(needle);
    if (pos == std::wstring::npos) return false;
    pos = json.find(L':', pos);
    if (pos == std::wstring::npos) return false;
    return json.find(L"true", pos) < json.find(L"}", pos);
}

// Sent by the thread below when it ends. wParam is the Windows error.
static const UINT WM_WINFSP_DONE = WM_APP + 2;

// ─── Updates ─────────────────────────────────────────────────────────
// Each of these runs in a thread and answers with a message: the page belongs
// to the window's thread, and no other may touch it.
static const UINT WM_UPDATE_FOUND = WM_APP + 3;    // lParam: a std::string, to delete
static const UINT WM_UPDATE_FAILED = WM_APP + 4;   // lParam: why, see install_update

// What the page's bar offers. Only changed by the window's thread.
static std::string g_new_version;

static void look_for_update(HWND window)
{
    delete_old_setups();
    const std::string version = find_update();
    if (!version.empty())
        PostMessageW(window, WM_UPDATE_FOUND, 0, reinterpret_cast<LPARAM>(new std::string(version)));
}

// Closes the other windows of the app and waits until they are gone. One that
// is still opening starts the server first, and only then closes.
// Docs: https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-findwindowexw
static void close_other_windows(HWND window)
{
    for (int i = 0; i < 100; i++) {   // 10 seconds
        bool found = false;
        for (HWND other = nullptr; (other = FindWindowExW(nullptr, other, WINDOW_CLASS, nullptr)) != nullptr;) {
            if (other == window)
                continue;
            found = true;
            if (i == 0)
                PostMessageW(other, WM_CLOSE, 0, 0);
        }
        if (!found)
            return;
        Sleep(100);
    }
}

static bool nothing_mounted() { return send_pipe_command("STATUS") == "OK No active mounts"; }

// Replaces the app. Returns nullptr when the setup took over, and then this
// window must close. Otherwise the app stays as it was, and the answer is why:
//   busy  a drive is mounted
//   net   the setup did not arrive whole
//   no    the setup was not allowed to run
static const wchar_t* install_update(HWND window, const std::string& version)
{
    if (!nothing_mounted())
        return L"busy";
    std::wstring path;
    HANDLE file = download_setup(version, path);
    if (file == INVALID_HANDLE_VALUE)
        return L"net";

    const wchar_t* problem = nullptr;
    if (!nothing_mounted()) {   // mounted during the download
        problem = L"busy";
    } else {
        // The setup does not run while the server does, and another window
        // would start the server again
        g_updating = true;
        close_other_windows(window);
        send_pipe_command("QUIT");
        for (int i = 0; i < 100; i++) {   // 10 seconds
            HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, SERVER_MUTEX_NAME);
            if (!mutex)
                break;
            CloseHandle(mutex);
            Sleep(100);
        }
        if (!start_setup(path)) {
            problem = L"no";
            g_updating = false;
            ensure_server();
        }
    }
    CloseHandle(file);
    if (problem)
        DeleteFileW(path.c_str());
    return problem;
}

static void OnWebMessageReceived(const std::wstring& message)
{
    std::wstring cmd = json_get_string(message, L"command");
    std::wstring id = json_get_string(message, L"id");

    dbg("GUI message: cmd=%ls", cmd.c_str());

    // ── Pipe commands (MOUNT, UNMOUNT, STATUS, etc.) ──
    // These are forwarded to the server via the named pipe.
    if (cmd.substr(0, 5) == L"MOUNT" ||
        cmd.substr(0, 7) == L"UNMOUNT" ||
        cmd == L"STATUS" ||
        cmd == L"QUIT") {

        std::string response = send_pipe_command(to_utf8(cmd));
        std::wstring wresp = to_wide(response);

        // Send response back to JS with the request ID
        std::wstring json = L"{\"id\":\"" + json_escape(id) +
                            L"\",\"response\":\"" + json_escape(wresp) + L"\"";
        if (cmd == L"STATUS")
            json += L",\"drives\":" + drive_details(wresp);
        post_to_js(json + L"}");

        // "MOUNT X RW <path>": an image that worked goes to the top of the list
        if (cmd.substr(0, 6) == L"MOUNT " && cmd.size() > 11 && response.substr(0, 2) == "OK") {
            add_recent(cmd.substr(11));
            post_recent();
        }
        return;
    }

    // ── Title bar buttons ──
    // PostMessage queues the request and returns right away. That matters
    // for closing: it lets this WebView2 callback finish before the
    // WebView is destroyed.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/menurc/wm-syscommand
    if (cmd == L"GUI_WIN_MIN") {
        PostMessageW(g_hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        return;
    }
    if (cmd == L"GUI_WIN_MAX") {
        PostMessageW(g_hwnd, WM_SYSCOMMAND,
                     IsZoomed(g_hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0);
        return;
    }
    if (cmd == L"GUI_WIN_CLOSE") {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (cmd == L"GUI_WIN_DRAG") {
        // Only used by old WebView2 runtimes (see app-region in gui.html)
        ReleaseCapture();
        PostMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }

    // ── Browse for file ──
    if (cmd == L"GUI_BROWSE") {
        // GetOpenFileNameW shows the standard Windows "Open File" dialog.
        // In Python: tkinter.filedialog.askopenfilename()
        //
        // Docs: https://learn.microsoft.com/en-us/windows/win32/api/commdlg/
        //   nf-commdlg-getopenfilenamew
        wchar_t file[MAX_PATH] = {};
        OPENFILENAMEW ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFilter = L"Disk Images (*.img;*.vhd;*.raw)\0*.img;*.vhd;*.raw\0"
                          L"All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        // NOCHANGEDIR: otherwise the image's folder becomes our current
        // folder, and Windows cannot eject the disk it is on
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (GetOpenFileNameW(&ofn))
            image_chosen(file);
        return;
    }

    // ── Forget the recent images ──
    if (cmd == L"GUI_CLEAR_RECENT") {
        DeleteFileW(recent_file().c_str());
        post_recent();
        return;
    }

    // ── Scan for partitions ──
    if (cmd == L"GUI_SCAN") {
        std::vector<PartitionInfo> partitions;
        const DWORD error = scan_ext4_partitions_as_admin(partitions);

        std::wstring json = L"{\"type\":\"scan_results\",\"error\":" + std::to_wstring(error) +
                            L",\"partitions\":[";
        for (size_t i = 0; i < partitions.size(); i++) {
            if (i > 0) json += L",";
            json += L"{\"path\":\"" + json_escape(partitions[i].device_path) +
                    L"\",\"label\":\"" + json_escape(partitions[i].label) +
                    L"\",\"size\":" + std::to_wstring(partitions[i].size_bytes) + L"}";
        }
        json += L"]}";
        post_to_js(json);
        return;
    }

    // ── Refresh drive letters ──
    if (cmd == L"GUI_REFRESH_DRIVES") {
        auto drives = get_free_drives();
        std::wstring json = L"{\"type\":\"init\",\"drives\":[";
        for (size_t i = 0; i < drives.size(); i++) {
            if (i > 0) json += L",";
            json += L"\"";
            json += (wchar_t)(drives[i]);
            json += L"\"";
        }
        json += L"]}";
        post_to_js(json);
        return;
    }

    // ── Settings: auto-start ──
    if (cmd == L"GUI_SET_AUTOSTART") {
        bool on = json_get_bool(message, L"value");
        set_autostart(on);
        return;
    }

    // ── Settings: default mode ──
    if (cmd == L"GUI_SET_MODE") {
        std::wstring mode = json_get_string(message, L"value");
        write_config_value("default_mode", mode == L"RW" ? "1" : "0");
        return;
    }

    // ── Settings: debug ──
    if (cmd == L"GUI_SET_DEBUG") {
        bool on = json_get_bool(message, L"value");
        write_config_value("debug", on ? "1" : "0");
        g_debug = on;
        send_pipe_command(on ? "DEBUG ON" : "DEBUG OFF");
        return;
    }

    // ── Settings: language ──
    // JS sends: { command: "GUI_SET_LANGUAGE", value: 3 }
    // The value is a bare number (not a string), so we find
    // "value": and parse the digits after the colon.
    if (cmd == L"GUI_SET_LANGUAGE") {
        size_t vpos = message.find(L"\"value\"");
        if (vpos != std::wstring::npos) {
            vpos = message.find(L':', vpos);
            if (vpos != std::wstring::npos) {
                // Skip whitespace after colon
                vpos++;
                while (vpos < message.size() && message[vpos] == L' ') vpos++;
                int v = 0;
                if (vpos < message.size() && message[vpos] >= L'0' && message[vpos] <= L'9')
                    v = message[vpos] - L'0';
                if (v >= 0 && v <= 7)
                    write_config_value("language", std::to_string(v));
            }
        }
        return;
    }

    // ── View logs ──
    if (cmd == L"GUI_VIEW_LOGS") {
        open_server_log();
        return;
    }

    // ── Open drive in Explorer ──
    if (cmd == L"GUI_OPEN_DRIVE") {
        std::wstring drive = json_get_string(message, L"drive");
        if (!drive.empty()) {
            std::wstring path = drive + L":\\";
            open_with_windows(path);
        }
        return;
    }

    // ── Install WinFsp ──
    // It takes a while. In a thread of its own, the window keeps answering.
    // Docs: https://en.cppreference.com/w/cpp/thread/thread
    if (cmd == L"GUI_INSTALL_WINFSP") {
        std::thread([window = g_hwnd] {
            PostMessageW(window, WM_WINFSP_DONE, install_winfsp(), 0);
        }).detach();
        return;
    }

    // ── Update the app ──
    if (cmd == L"GUI_UPDATE") {
        std::thread([window = g_hwnd, version = g_new_version] {
            const wchar_t* problem = install_update(window, version);
            PostMessageW(window, problem ? WM_UPDATE_FAILED : WM_CLOSE, 0, reinterpret_cast<LPARAM>(problem));
        }).detach();
        return;
    }

    // ── Page of the new version ──
    if (cmd == L"GUI_UPDATE_PAGE") {
        open_with_windows(releases_url() + L"/tag/v" + to_wide(g_new_version));
        return;
    }

    // ── Open URL ──
    if (cmd == L"GUI_OPEN_URL") {
        std::wstring url = json_get_string(message, L"url");
        open_with_windows(url);
        return;
    }
}

// ─── Initialize WebView2 ────────────────────────────────────────────
// This is where the WebView2 browser engine is created. It's async
// because initializing Chromium takes a moment. The pattern is:
//
//   1. CreateCoreWebView2Environment() → callback with environment
//   2. env->CreateCoreWebView2Controller() → callback with controller
//   3. controller->get_CoreWebView2() → the actual webview
//   4. webview->NavigateToString() → load our HTML
//
// Each step is a callback (like a JavaScript Promise chain):
//   createEnvironment()
//     .then(env => env.createController(window))
//     .then(controller => controller.getWebView())
//     .then(webview => webview.navigate(html))
//
// Docs: https://learn.microsoft.com/en-us/microsoft-edge/webview2/
//   get-started/win32

// A file was dropped on the page. JavaScript is not allowed to see its
// real path, but WebView2 gives us the file object and we can ask it.
//
// ComPtr is a smart pointer: it calls Release() by itself when it goes out
// of scope, like a Python object being freed when nothing refers to it.
//
// Docs: https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/
//   win32/icorewebview2webmessagereceivedeventargs2
static void OnFileDropped(ICoreWebView2WebMessageReceivedEventArgs* args)
{
    ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> args2;
    ComPtr<ICoreWebView2ObjectCollectionView> objects;
    ComPtr<IUnknown> item;
    ComPtr<ICoreWebView2File> file;
    if (FAILED(args->QueryInterface(IID_PPV_ARGS(&args2))) ||
        FAILED(args2->get_AdditionalObjects(&objects)) || !objects ||
        FAILED(objects->GetValueAtIndex(0, &item)) || !item ||
        FAILED(item.As(&file)))
        return;

    LPWSTR path = nullptr;
    if (SUCCEEDED(file->get_Path(&path)) && path) {
        image_chosen(path);
        CoTaskMemFree(path);
    }
}

static void InitWebView(HWND hwnd)
{
    // Initialize COM (Component Object Model) — Windows' inter-process
    // communication system. WebView2 uses COM internally.
    // In Python, you'd never deal with this — it's a Windows-only thing.
    //
    // COINIT_APARTMENTTHREADED means "this thread owns its COM objects"
    // (as opposed to COINIT_MULTITHREADED where any thread can call them).
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/
    //   nf-combaseapi-coinitializeex
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Step 1: Create the WebView2 environment.
    // The environment is like a browser profile — it stores cookies,
    // cache, etc. We pass nullptr for everything to use defaults.
    //
    // Callback<...> creates a COM callback object. It's like passing
    // a lambda to an async function in Python:
    //   asyncio.ensure_future(create_env()).add_done_callback(lambda result: ...)
    //
    // The HRESULT type is Windows' way of reporting errors. S_OK = success.
    // Docs: https://learn.microsoft.com/en-us/windows/win32/com/error-handling-in-com

    // Use a temp folder for WebView2 user data to avoid cluttering AppData
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    std::wstring user_data = std::wstring(temp) + L"Ext4Windows_WebView2";

    CreateCoreWebView2EnvironmentWithOptions(
        nullptr,                   // browserExecutableFolder (nullptr = auto-detect Edge)
        user_data.c_str(),         // userDataFolder for WebView2 profile
        nullptr,                   // environmentOptions (nullptr = defaults)
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd](HRESULT result, ICoreWebView2Environment* env) -> HRESULT
            {
                if (FAILED(result) || !env) {
                    MessageBoxW(hwnd,
                        L"Failed to initialize WebView2.\n\n"
                        L"Make sure Microsoft Edge (or WebView2 Runtime) is installed.\n"
                        L"Download: https://developer.microsoft.com/en-us/microsoft-edge/webview2/",
                        L"Ext4Windows", MB_ICONERROR | MB_OK);
                    PostQuitMessage(1);
                    return result;
                }

                // Step 2: Create the controller (the browser widget inside our window).
                env->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [hwnd](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT
                        {
                            if (FAILED(result) || !controller) {
                                PostQuitMessage(1);
                                return result;
                            }

                            g_controller = controller;
                            controller->AddRef();  // prevent premature destruction

                            // Step 3: Get the actual WebView2 instance
                            controller->get_CoreWebView2(&g_webview);
                            g_webview->AddRef();

                            // Resize the browser to fill the window
                            layout_webview(hwnd);

                            // ── Configure the WebView ───────────────
                            // Disable the default context menu and DevTools
                            // (we don't want users right-clicking to "Inspect")
                            ICoreWebView2Settings* settings = nullptr;
                            g_webview->get_Settings(&settings);
                            if (settings) {
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_AreDevToolsEnabled(g_debug ? TRUE : FALSE);
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_IsZoomControlEnabled(FALSE);

                                // Let the page mark its title bar with
                                // "app-region: drag". Windows then treats it
                                // as a real one: drag, double-click, snap and
                                // the right-click system menu all work.
                                ComPtr<ICoreWebView2Settings9> settings9;
                                if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings9))))
                                    settings9->put_IsNonClientRegionSupportEnabled(TRUE);
                                settings->Release();
                            }

                            // ── Listen for messages from JavaScript ──
                            // When JS calls window.chrome.webview.postMessage(),
                            // this callback fires. It's our "API endpoint".
                            g_webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [](ICoreWebView2* sender,
                                       ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT
                                    {
                                        LPWSTR raw = nullptr;
                                        args->get_WebMessageAsJson(&raw);
                                        if (raw) {
                                            if (json_get_string(raw, L"command") == L"GUI_DROP")
                                                OnFileDropped(args);
                                            else
                                                OnWebMessageReceived(raw);
                                            CoTaskMemFree(raw);
                                        }
                                        return S_OK;
                                    }).Get(),
                                nullptr);

                            // ── Load the HTML page ──
                            // NavigateToString() loads HTML directly from a
                            // string — no file or URL needed. The entire GUI
                            // is embedded in gui_resources.hpp.
                            //
                            // Docs: https://learn.microsoft.com/en-us/microsoft-edge/
                            //   webview2/reference/win32/icorewebview2#navigatetostring
                            std::wstring html = load_gui_html();
                            g_webview->NavigateToString(html.c_str());

                            // ── Send initial data to JS after navigation ──
                            // We listen for the NavigationCompleted event
                            // to know when the page has loaded.
                            g_webview->add_NavigationCompleted(
                                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                    [](ICoreWebView2* sender,
                                       ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT
                                    {
                                        // Send version, drive letters, and config
                                        post_recent();
                                        auto drives = get_free_drives();
                                        std::wstring json = L"{\"type\":\"init\"";

                                        // Version
                                        #ifdef EXT4W_VERSION
                                        json += L",\"version\":\"";
                                        json += to_wide(EXT4W_VERSION);
                                        json += L"\"";
                                        #endif

                                        // Drive letters
                                        json += L",\"drives\":[";
                                        for (size_t i = 0; i < drives.size(); i++) {
                                            if (i > 0) json += L",";
                                            json += L"\"";
                                            json += (wchar_t)(drives[i]);
                                            json += L"\"";
                                        }
                                        json += L"]";

                                        json += L",\"winfsp\":";
                                        json += winfsp_ready() ? L"true" : L"false";

                                        // Config
                                        json += L",\"config\":{";
                                        json += L"\"autostart\":";
                                        json += is_autostart_enabled() ? L"true" : L"false";

                                        std::string mode_val = read_config_value("default_mode");
                                        json += L",\"default_mode\":\"";
                                        json += (mode_val == "1") ? L"RW" : L"RO";
                                        json += L"\"";

                                        std::string debug_val = read_config_value("debug");
                                        json += L",\"debug\":";
                                        json += (debug_val == "1") ? L"true" : L"false";

                                        json += L"}";

                                        // Language setting
                                        std::string lang_val = read_config_value("language");
                                        int lang = 0;
                                        if (!lang_val.empty()) {
                                            // atoi gives 0 for text; stoi would throw
                                            lang = std::atoi(lang_val.c_str());
                                            if (lang < 0 || lang > 7) lang = 0;
                                        }
                                        json += L",\"language\":";
                                        json += std::to_wstring(lang);

                                        // Show language picker on first launch
                                        // (no config file exists yet)
                                        std::string cfg_path_check = read_config_value("language");
                                        if (cfg_path_check.empty()) {
                                            json += L",\"first_launch\":true";
                                        }

                                        json += L"}";
                                        post_to_js(json);
                                        post_window_state(g_hwnd);
                                        std::thread(look_for_update, g_hwnd).detach();

                                        return S_OK;
                                    }).Get(),
                                nullptr);

                            return S_OK;
                        }).Get()
                );

                return S_OK;
            }).Get()
    );
}

// ─── Window procedure ────────────────────────────────────────────────
// The WndProc handles Windows messages for our main window.
// Every window in Windows has a "window procedure" that receives
// messages (events) like WM_SIZE (window resized), WM_CLOSE
// (user clicked X), etc.
//
// In Python/tkinter terms:
//   root.bind("<Configure>", on_resize)
//   root.protocol("WM_DELETE_WINDOW", on_close)
//
// Docs: https://learn.microsoft.com/en-us/windows/win32/winmsg/
//   window-procedures

// Timer ID for server health check
static const UINT_PTR TIMER_SERVER_CHECK = 1;

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_SIZE:
        // When the window is resized, resize the WebView to match.
        if (wParam != SIZE_MINIMIZED) {
            layout_webview(hwnd);
            post_window_state(hwnd);
        }
        return 0;

    case WM_NCCALCSIZE:
        // Windows asks how much of the window is "client area" (ours to
        // draw). Returning 0 without changing the rectangle means all of
        // it, so no standard title bar or border is drawn.
        //
        // Docs: https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-nccalcsize
        if (wParam) {
            if (IsZoomed(hwnd)) {
                // A maximized window is made slightly bigger than the
                // screen to hide its border. Cut that excess off, or the
                // edges of the page would be off-screen.
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                const int pad = GetSystemMetrics(SM_CXPADDEDBORDER);
                InflateRect(&params->rgrc[0],
                            -(GetSystemMetrics(SM_CXSIZEFRAME) + pad),
                            -(GetSystemMetrics(SM_CYSIZEFRAME) + pad));

                // Covering every pixel would stop an auto-hidden taskbar
                // from sliding back in, so leave it one.
                APPBARDATA bar = {};
                bar.cbSize = sizeof(bar);
                if (SHAppBarMessage(ABM_GETSTATE, &bar) & ABS_AUTOHIDE)
                    params->rgrc[0].bottom -= 1;
            }
            return 0;
        }
        break;

    case WM_NCHITTEST:
        return hit_test_frame(hwnd, lParam);

    case WM_NCACTIVATE:
        // Focus gained or lost. Passing -1 stops Windows from painting its
        // own title bar over ours, a leftover from the pre-Vista days.
        g_active = wParam != 0;
        post_window_state(hwnd);
        return DefWindowProcW(hwnd, msg, wParam, -1);

    case WM_CREATE:
        // Start a timer that fires every 3 seconds to check if the
        // server is still running. If it dies (user quit from tray),
        // we update the status bar in the GUI.
        //
        // SetTimer: https://learn.microsoft.com/en-us/windows/win32/api/
        //   winuser/nf-winuser-settimer
        SetTimer(hwnd, TIMER_SERVER_CHECK, 3000, nullptr);
        return 0;

    case WM_WINFSP_DONE: {
        const bool ok = wParam == ERROR_SUCCESS || wParam == ERROR_SUCCESS_REBOOT_REQUIRED;
        post_to_js(std::wstring(L"{\"type\":\"winfsp\",\"ok\":") + (ok ? L"true" : L"false") +
                   L",\"code\":" + std::to_wstring(wParam) + L"}");
        return 0;
    }

    case WM_UPDATE_FOUND: {
        auto* version = reinterpret_cast<std::string*>(lParam);
        g_new_version = *version;
        delete version;
        post_to_js(L"{\"type\":\"update\",\"version\":\"" + to_wide(g_new_version) + L"\",\"installed\":" +
                   (installed_by_setup() ? L"true" : L"false") + L"}");
        return 0;
    }

    case WM_UPDATE_FAILED:
        post_to_js(std::wstring(L"{\"type\":\"update_failed\",\"why\":\"") +
                   reinterpret_cast<const wchar_t*>(lParam) + L"\"}");
        return 0;

    case WM_TIMER:
        if (wParam == TIMER_SERVER_CHECK && g_webview && !g_updating) {
            bool running = is_server_running();
            // Tell JS to update the server status indicator
            std::wstring json = L"{\"type\":\"server_status\",\"running\":";
            json += running ? L"true" : L"false";
            json += L"}";
            post_to_js(json);

            // If server died, try to restart it
            if (!running) {
                ensure_server();
            }
        }
        return 0;

    case WM_CLOSE:
        KillTimer(hwnd, TIMER_SERVER_CHECK);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        // Clean up WebView2 resources
        if (g_controller) {
            g_controller->Close();
            g_controller->Release();
            g_controller = nullptr;
        }
        if (g_webview) {
            g_webview->Release();
            g_webview = nullptr;
        }
        PostQuitMessage(0);
        return 0;

    case WM_GETMINMAXINFO: {
        // Smallest size where the longest translations still fit
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = 860;
        mmi->ptMinTrackSize.y = 620;
        return 0;
    }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ─── GUI entry point ─────────────────────────────────────────────────
// Called from main.cpp when the user launches ext4windows without
// arguments (and Qt is not being used). Creates the main window,
// initializes WebView2, and runs the message loop.
//
// This replaces interactive_main() as the default mode.

int gui_main()
{
    // ── Hide the console window ──
    // The exe is built as a console application (so CLI commands work).
    // When launching the GUI, we don't want the black terminal window
    // sitting behind it. FreeConsole() detaches the console.
    //
    // In Python: there's no equivalent — Python scripts don't have
    // a console by default unless you run them from cmd.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/console/freeconsole
    FreeConsole();

    // ── Register window class ──
    // Every window in Windows needs a "class" that defines its
    // appearance and behavior. This is NOT a C++ class — it's a
    // Win32 concept. Think of it as a template for windows.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/winuser/
    //   ns-winuser-wndclassexw

    HINSTANCE hInst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COLOR_NAVY);  // Painted as the window frame
    wc.lpszClassName = WINDOW_CLASS;

    // Load the app icon from resources (same icon as the tray)
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));  // IDI_APPICON = 1
    // Ask for the exact small size instead of letting Windows shrink the 32 px one
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));

    RegisterClassExW(&wc);

    // ── Calculate centered window position ──
    int screen_w = GetSystemMetrics(SM_CXSCREEN);
    int screen_h = GetSystemMetrics(SM_CYSCREEN);
    int win_w = 1000;
    int win_h = 700;
    int x = (screen_w - win_w) / 2;
    int y = (screen_h - win_h) / 2;

    // ── Create the window ──
    g_hwnd = CreateWindowExW(
        0,                          // No extended styles
        WINDOW_CLASS,              // Window class name
        L"Ext4Windows",            // Window title
        WS_OVERLAPPEDWINDOW,       // Title bar is removed in WM_NCCALCSIZE
        x, y, win_w, win_h,       // Position and size
        nullptr,                    // No parent window
        nullptr,                    // No menu
        hInst,
        nullptr);

    if (!g_hwnd) {
        MessageBoxW(nullptr, L"Failed to create window", L"Error", MB_ICONERROR);
        return 1;
    }

    // Keep the drop shadow, which Windows drops for frameless windows, and
    // match the thin Windows 11 outline to our frame. Windows 10 does not
    // know the outline attribute and simply returns an error we can ignore.
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/
    //   ne-dwmapi-dwmwindowattribute
    const MARGINS shadow = {0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(g_hwnd, &shadow);
    const DWORD BORDER_COLOR = 34;  // DWMWA_BORDER_COLOR (Windows 11 SDK)
    DwmSetWindowAttribute(g_hwnd, BORDER_COLOR, &COLOR_NAVY, sizeof(COLOR_NAVY));

    // Windows computed the frame while creating the window; make it ask again
    SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    // ── Initialize WebView2 ──
    // This is async — the actual browser will appear after a moment.
    InitWebView(g_hwnd);

    // ── Ensure server is running ──
    // Start the background server if it's not already running,
    // so the GUI can send commands immediately.
    // A server that Windows started at login does not know the setting yet.
    if (read_config_value("debug") == "1")
        g_debug = true;
    if (ensure_server() && g_debug)
        send_pipe_command("DEBUG ON");

    // ── Message loop ──
    // This is the heart of every Windows application. GetMessage()
    // waits for the next event (mouse click, key press, timer, etc.),
    // TranslateMessage() converts key codes to characters, and
    // DispatchMessage() calls the appropriate WndProc.
    //
    // In Python/tkinter: root.mainloop()
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/winmsg/
    //   using-messages-and-message-queues
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
