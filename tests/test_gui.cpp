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

// The window. The tests open the real one, run JavaScript in its page, click
// its buttons and look at what the page shows and what the server did.
//
// gui_main.cpp is included, not linked, to reach its static functions.

#include "../src/gui/gui_main.cpp"
#include "test_program.hpp"

#include <atomic>
#include <future>
#include <thread>

// ============================================================
//  Parts that need no window
// ============================================================

TEST_CASE("JSON helpers read and write what the page sends", "[gui]")
{
    CHECK(json_escape(L"C:\\a \"b\"\n\r\tç") == L"C:\\\\a \\\"b\\\"\\n\\r\\tç");
    const std::wstring json = L"{\"command\":\"MOUNT Z RW C:\\\\a \\\"b\\\"\",\"id\":\"x\\n\\ty\",\"value\":true,\"off\":false}";
    CHECK(json_get_string(json, L"command") == L"MOUNT Z RW C:\\a \"b\"");
    CHECK(json_get_string(json, L"id") == L"x\n\ty");
    CHECK(json_escape(L"a\x01") == L"a\\u0001");
    CHECK(json_get_string(json, L"missing").empty());
    CHECK(json_get_bool(json, L"value"));
    CHECK_FALSE(json_get_bool(json, L"off"));
    CHECK_FALSE(json_get_bool(json, L"missing"));
}

TEST_CASE("text conversion keeps every alphabet", "[gui]")
{
    CHECK(to_utf8(L"ação 日本 Привет") == u8"ação 日本 Привет");
    CHECK(to_wide(u8"ação 日本 Привет") == L"ação 日本 Привет");
    CHECK(to_utf8(L"").empty());
    CHECK(to_wide("").empty());
}

TEST_CASE("the page is inside the program", "[gui]")
{
    const std::wstring html = load_gui_html();
    CHECK(html.find(L"<title>") != std::wstring::npos);
    CHECK(html.find(L"</html>") != std::wstring::npos);
    CHECK(html.find(L"Português") != std::wstring::npos);
}

TEST_CASE("free drives are the letters Windows does not use", "[gui]")
{
    const DWORD used = GetLogicalDrives();
    std::vector<char> expected;
    for (char c = 'Z'; c >= 'D'; c--)
        if (!(used & (1u << (c - 'A'))))
            expected.push_back(c);
    CHECK(get_free_drives() == expected);
}

TEST_CASE("settings are kept and the other lines stay", "[gui]")
{
    Sandbox sandbox;
    CHECK(read_config_value("language").empty());
    sandbox.write_config("language=2\nother=x\n");
    write_config_value("debug", "1");
    write_config_value("language", "3");
    CHECK(read_config_value("language") == "3");
    CHECK(text_of(sandbox.config()) == "language=3\nother=x\ndebug=1\n");
    CHECK(get_config_path() == sandbox.config().wstring());
}

TEST_CASE("settings are kept when the user's name has an accent", "[gui]")
{
    Sandbox sandbox(L" Jo\u00e3o");
    write_config_value("language", "3");
    CHECK(read_config_value("language") == "3");
    CHECK(text_of(sandbox.config()) == "language=3\n");
}

TEST_CASE("recent images: newest first, once each, and only a few", "[gui]")
{
    Sandbox sandbox(L" Jo\u00e3o");
    CHECK(read_recent().empty());
    const long long before = std::time(nullptr);
    add_recent(L"C:\\a\u00e7\u00e3o.img");
    add_recent(L"C:\\b|c.img");
    add_recent(L"c:\\A\u00e7\u00e3o.IMG");   // the same file for Windows
    auto images = read_recent();
    REQUIRE(images.size() == 2);
    CHECK(images[0].path == L"c:\\A\u00e7\u00e3o.IMG");
    CHECK(images[1].path == L"C:\\b|c.img");
    CHECK(images[0].time >= before);
    for (int i = 0; i < 20; i++)
        add_recent(L"C:\\" + std::to_wstring(i) + L".img");
    images = read_recent();
    REQUIRE(images.size() == MAX_RECENT);
    CHECK(images[0].path == L"C:\\19.img");

    std::ofstream(recent_file()) << "damaged\n5|\n7|C:\\ok.img\n";
    images = read_recent();
    REQUIRE(images.size() == 1);
    CHECK(images[0].time == 7);
}

TEST_CASE("an image on a disk that is not connected is left out", "[gui]")
{
    CHECK(image_present(test_folder() + L"test_gui.exe"));
    CHECK_FALSE(image_present(test_folder() + L"missing.img"));
    CHECK_FALSE(image_present(std::wstring(1, free_drive_letter()) + L":\\a.img"));
    CHECK(image_present(L"\\\\server\\folder\\a.img"));   // a network can be slow: do not ask
}

TEST_CASE("space of the mounted drives comes from Windows", "[gui]")
{
    CHECK(drive_details(L"OK No active mounts") == L"{}");
    CHECK(drive_details(std::wstring(L"OK 1 mount(s) active\n") + free_drive_letter() + L": C:\\a.img (read-only)") == L"{}");
    const std::wstring json = drive_details(L"OK 1 mount(s) active\nC: C:\\a.img (read-only)\n");
    ULARGE_INTEGER total = {};
    REQUIRE(GetDiskFreeSpaceExW(L"C:\\", nullptr, &total, nullptr));
    CHECK(json.find(L"{\"C\":{\"total\":" + std::to_wstring(total.QuadPart) + L",\"free\":") == 0);
}

TEST_CASE("start on login is switched in the registry", "[gui]")
{
    Sandbox sandbox;
    CHECK_FALSE(is_autostart_enabled());
    set_autostart(true);
    CHECK(is_autostart_enabled());
    CHECK(autostart_value() == L"\"" + test_folder() + L"test_gui.exe\" --server");
    set_autostart(false);
    CHECK_FALSE(is_autostart_enabled());
}

// A new Windows user may not have the list of programs that start on login
TEST_CASE("start on login works when nothing has used it before", "[gui]")
{
    Sandbox sandbox;
    // Give this program an empty registry of its own
    const std::wstring name = L"Software\\Ext4Windows-test-" + std::to_wstring(GetCurrentProcessId());
    HKEY empty = nullptr;
    REQUIRE(RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                            nullptr, &empty, nullptr) == ERROR_SUCCESS);
    REQUIRE(RegOverridePredefKey(HKEY_CURRENT_USER, empty) == ERROR_SUCCESS);
    set_autostart(false);
    const bool before = is_autostart_enabled();
    set_autostart(true);
    const bool after = is_autostart_enabled();
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);   // back to the real one
    RegCloseKey(empty);
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, name.c_str()) == ERROR_SUCCESS);
    CHECK_FALSE(before);
    CHECK(after);
}

TEST_CASE("the window edges resize and the inside does not", "[gui]")
{
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 100, 200, 400, 300, nullptr, nullptr,
                                nullptr, nullptr);
    REQUIRE(hwnd != nullptr);
    auto at = [&](int x, int y) { return hit_test_frame(hwnd, MAKELPARAM(x, y)); };
    CHECK(at(300, 350) == HTCLIENT);
    CHECK(at(100, 200) == HTTOPLEFT);
    CHECK(at(499, 200) == HTTOPRIGHT);
    CHECK(at(100, 499) == HTBOTTOMLEFT);
    CHECK(at(499, 499) == HTBOTTOMRIGHT);
    CHECK(at(101, 350) == HTLEFT);
    CHECK(at(498, 350) == HTRIGHT);
    CHECK(at(300, 201) == HTTOP);
    CHECK(at(300, 498) == HTBOTTOM);
    DestroyWindow(hwnd);
}

TEST_CASE("the window starts the server and talks to it", "[gui]")
{
    Sandbox sandbox;
    Setting exe(L"EXT4W_TEST_EXE", test_folder() + L"ext4windows_test.exe");
    CHECK_FALSE(is_server_running());
    CHECK(start_server());
    CHECK(wait_until([] { return is_server_running(); }));
    CHECK(ensure_server());
    CHECK(send_pipe_command("STATUS") == "OK No active mounts");
    CHECK(send_pipe_command("NONSENSE") == "ERROR Unknown command: NONSENSE");
}

// Whoever finds no pipe starts another server, which takes over after a quit
TEST_CASE("the server can be reached between one client and the next", "[gui]")
{
    Sandbox sandbox;
    Setting exe(L"EXT4W_TEST_EXE", test_folder() + L"ext4windows_test.exe");
    REQUIRE(ensure_server());
    int missing = 0;
    for (int i = 0; i < 2000; i++) {
        HANDLE pipe = CreateFileW(PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            missing += GetLastError() == ERROR_FILE_NOT_FOUND;
            continue;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
        if (pipe_send(pipe, "STATUS"))
            pipe_recv(pipe);
        CloseHandle(pipe);
    }
    CHECK(missing == 0);
}

TEST_CASE("the window says so when the server cannot start", "[gui]")
{
    Sandbox sandbox;
    Setting exe(L"EXT4W_TEST_EXE", L"C:\\missing\\ext4windows.exe");
    CHECK_FALSE(start_server());
    CHECK_FALSE(ensure_server());
    CHECK(send_pipe_command("STATUS") == "ERROR Server not running");
}

// A server that is closing does not answer but still holds the mutex
TEST_CASE("the server can start right after another one closed", "[gui]")
{
    Sandbox sandbox;
    Setting exe(L"EXT4W_TEST_EXE", test_folder() + L"ext4windows_test.exe");
    std::promise<void> ready;
    std::thread old_server([&] {
        HANDLE mutex = CreateMutexW(nullptr, TRUE, SERVER_MUTEX_NAME);
        ready.set_value();
        Sleep(500);
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    });
    ready.get_future().wait();
    CHECK(ensure_server());
    old_server.join();
}

// ============================================================
//  The real window
// ============================================================

static std::atomic<bool> g_caption_pressed{false};

// Work to run on the window's thread
static LRESULT CALLBACK run_task(int code, WPARAM wParam, LPARAM lParam)
{
    MSG* msg = reinterpret_cast<MSG*>(lParam);
    if (code >= 0 && wParam == PM_REMOVE && msg->message == WM_APP + 77) {
        auto* task = reinterpret_cast<std::function<void()>*>(msg->lParam);
        msg->message = WM_NULL;
        (*task)();
        delete task;
    }
    if (code >= 0 && msg->message == WM_NCLBUTTONDOWN && msg->wParam == HTCAPTION)
        g_caption_pressed = true;
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

class Window {
public:
    Window()
    {
        SetEnvironmentVariableW(L"EXT4W_TEST_EXE", (test_folder() + L"ext4windows_test.exe").c_str());
        SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", profile().c_str());
        std::promise<DWORD> id;
        auto started = id.get_future();
        thread_ = std::thread([this, &id] {
            MSG msg;
            PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);   // creates the message queue
            hook_ = SetWindowsHookExW(WH_GETMESSAGE, run_task, nullptr, GetCurrentThreadId());
            id.set_value(GetCurrentThreadId());
            exit_code_ = gui_main();
        });
        thread_id_ = started.get();
        // The letters come in the last message of the start
        REQUIRE(wait_until([this] { return js("S.known && $('drv').options.length > 0") == "true"; }, 30));
        devtools(L"Profiler.enable", L"{}");
        devtools(L"Profiler.startPreciseCoverage", L"{\"callCount\":true}");
    }

    ~Window()
    {
        if (thread_.joinable()) {
            save_coverage();
            PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
            thread_.join();
        }
        UnhookWindowsHookEx(hook_);
        g_hwnd = nullptr;
        SetEnvironmentVariableW(L"EXT4W_TEST_EXE", nullptr);
    }

    // Runs JavaScript in the page. Returns the value as text.
    std::string js(const std::string& code)
    {
        const std::wstring wrapped = L"(function(){try{return String(" + to_wide(code) +
                                     L")}catch(e){return ''+e}})()";
        const std::wstring json = call([wrapped](auto done) {
            return g_webview->ExecuteScript(wrapped.c_str(),
                Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                    [done](HRESULT, LPCWSTR result) { done(result); return S_OK; }).Get());
        });
        return to_utf8(json_get_string(L"{\"v\":" + json + L"}", L"v"));
    }

    std::wstring devtools(const std::wstring& method, const std::wstring& parameters)
    {
        return call([=](auto done) {
            return g_webview->CallDevToolsProtocolMethod(method.c_str(), parameters.c_str(),
                Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
                    [done](HRESULT, LPCWSTR result) { done(result); return S_OK; }).Get());
        });
    }

    bool becomes(const std::string& code, const std::string& value, int seconds = 10)
    {
        std::string last;
        bool ok = wait_until([&] { return (last = js(code)) == value; }, seconds);
        if (!ok)
            UNSCOPED_INFO(code << " is '" << last << "', expected '" << value << "'");
        return ok;
    }

    int close()
    {
        save_coverage();
        // Later, so that this script can answer before the page is gone
        js("setTimeout(function(){document.querySelector('.caps .x').click()},50)");
        if (WaitForSingleObject(thread_.native_handle(), 10000) != WAIT_OBJECT_0) {
            FAIL_CHECK("the close button did not close the window");
            PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        }
        thread_.join();
        return exit_code_;
    }

    // The window closes without a click. Call save_coverage before.
    bool closes_itself()
    {
        if (WaitForSingleObject(thread_.native_handle(), 15000) != WAIT_OBJECT_0)
            return false;
        thread_.join();
        return true;
    }

private:
    // Data of the browser inside the window. The browser holds it for a moment
    // after the last window closes.
    static std::wstring profile()
    {
        struct Folder {
            std::filesystem::path path =
                real_temp() / (L"ext4w_test_webview2_" + std::to_wstring(GetCurrentProcessId()));
            ~Folder() { remove_folder(path); }
        };
        static const Folder folder;
        return folder.path.wstring();
    }

    template <class Start>
    std::wstring call(Start start)
    {
        auto result = std::make_shared<std::promise<std::wstring>>();
        auto future = result->get_future();
        auto* task = new std::function<void()>([=] {
            auto done = [result](LPCWSTR text) { result->set_value(text ? text : L""); };
            if (!g_webview || FAILED(start(done)))
                result->set_value(L"\"\"");
        });
        PostThreadMessageW(thread_id_, WM_APP + 77, 0, reinterpret_cast<LPARAM>(task));
        if (future.wait_for(std::chrono::seconds(20)) != std::future_status::ready)
            return L"\"no answer\"";
        return future.get();
    }

public:
    // Names of the page's functions that ran, for scripts/check_tests.py
    void save_coverage()
    {
        wchar_t file[MAX_PATH] = {};
        if (!GetEnvironmentVariableW(L"EXT4W_JS_COVERAGE", file, MAX_PATH))
            return;
        const std::string json = to_utf8(devtools(L"Profiler.takePreciseCoverage", L"{}"));
        std::ofstream out(file, std::ios::app);
        const std::string& all = json;
        size_t at = 0;
        while ((at = all.find("\"functionName\":\"", at)) != std::string::npos) {
            at += 16;
            const std::string name = all.substr(at, all.find('"', at) - at);
            const size_t count = all.find("\"count\":", at);
            if (!name.empty() && count != std::string::npos && all[count + 8] != '0')
                out << name << "\n";
        }
    }

private:
    std::thread thread_;
    DWORD thread_id_ = 0;
    HHOOK hook_ = nullptr;
    int exit_code_ = -1;
};

TEST_CASE("the first start asks for the language and every language is complete", "[gui][window]")
{
    Sandbox sandbox;
    Window window;
    CHECK(window.js("$('lang-pick').hidden") == "false");
    window.js("document.querySelectorAll('#lang-pick button')[1].click()");
    CHECK(window.js("$('lang-pick').hidden") == "true");
    CHECK(window.becomes("document.querySelector('#first h1').textContent", u8"Onde estão os seus arquivos do Linux?"));
    CHECK(wait_until([&] { return text_of(sandbox.config()) == "language=1\n"; }));

    // Nothing on screen may show the name of a missing translation
    const std::string missing = "Object.keys(T).filter(function(k){return T[k].length!==8||"
                                "T[k].some(function(x){return !x})}).join()";
    CHECK(window.js(missing) == "");
    CHECK(window.js("Array.from(document.querySelectorAll('[data-i],[data-i-label]'))"
                    ".map(function(e){return e.dataset.i||e.dataset.iLabel})"
                    ".filter(function(k){return !T[k]}).join()") == "");
    const char* codes[] = { "en", "pt-BR", "es", "de", "fr", "zh", "ja", "ru" };
    for (int i = 0; i < 8; i++) {
        window.js("($('s-lang').value='" + std::to_string(i) + "',$('s-lang').onchange())");
        CHECK(window.js("document.documentElement.lang") == codes[i]);
        CHECK(wait_until([&] { return text_of(sandbox.config()) == "language=" + std::to_string(i) + "\n"; }));
    }
}

TEST_CASE("the window remembers the settings", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\ndefault_mode=1\ndebug=1\n");
    set_autostart(true);
    Window window;
    CHECK(window.js("$('lang-pick').hidden") == "true");
    CHECK(window.js("$('s-rw').checked") == "true");
    CHECK(window.js("$('rw').checked") == "true");
    CHECK(window.js("$('s-dbg').checked") == "true");
    CHECK(window.js("$('s-auto').checked") == "true");
    CHECK(window.js("$('ver').textContent") == "Version " EXT4W_VERSION);

    window.js("$('s-rw').click()");
    window.js("$('s-dbg').click()");
    window.js("$('s-auto').click()");
    CHECK(window.js("$('rw').checked") == "false");
    CHECK(wait_until([&] { return text_of(sandbox.config()) == "language=0\ndefault_mode=0\ndebug=0\n"; }));
    CHECK(wait_until([] { return autostart_value().empty(); }));
}

TEST_CASE("a damaged language setting does not stop the window", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=77\n");
    Window window;
    CHECK(window.js("document.documentElement.lang") == "en");
}

TEST_CASE("pages change with clicks and with the keyboard", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    for (const std::string page : { "settings", "about", "disks" }) {
        window.js("$('n-" + page + "').click()");
        CHECK(window.js("document.querySelector('.page.on').id") == "p-" + page);
        CHECK(window.js("document.querySelector('.nav [aria-current]').id") == "n-" + page);
        CHECK(window.js("$('deck').hidden") == (page == "disks" ? "false" : "true"));
    }
    for (const auto& [key, page] : std::vector<std::pair<std::string, std::string>>{
             { ",", "settings" }, { "m", "disks" } }) {
        window.js("document.dispatchEvent(new KeyboardEvent('keydown',{key:'" + key + "',ctrlKey:true}))");
        CHECK(window.js("document.querySelector('.page.on').id") == "p-" + page);
    }
}

// As if the user had picked it in the Windows dialog
static void choose(Window& window, const std::wstring& path)
{
    window.js("pickFile(\"" + to_utf8(json_escape(path)) + "\")");
}

static std::string file_name(const std::wstring& path)
{
    return to_utf8(path.substr(path.rfind(L'\\') + 1));
}

// Mouse clicks at the middle of an element, the way Windows sends them
static void press(Window& window, const std::string& element, int clicks)
{
    const std::string at = window.js("(function(r){return '\"x\":'+(r.x+r.width/2)+',\"y\":'+(r.y+r.height/2)})(" +
                                     element + ".getBoundingClientRect())");
    for (int i = 1; i <= clicks; i++)
        for (const char* type : { "mousePressed", "mouseReleased" })
            window.devtools(L"Input.dispatchMouseEvent", to_wide(std::string("{\"type\":\"") + type +
                            "\"," + at + ",\"button\":\"left\",\"clickCount\":" + std::to_string(i) + "}"));
}

TEST_CASE("mount, open and unmount an image in the window", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"janela \u00e7\u00e3o.img", [] { img_write("/img/a.txt", "x"); });
    const wchar_t letter = free_drive_letter();
    const std::string name(1, static_cast<char>(letter));
    const std::wstring root = std::wstring(1, letter) + L":\\";
    Window window;

    CHECK(window.js("$('first').hidden") == "false");
    CHECK(window.js("$('act').hidden") == "true");
    CHECK(window.js("$('lcd-s').textContent") == "No disk mounted yet");
    choose(window, image.path);
    CHECK(window.js("$('first').hidden") == "true");
    CHECK(window.js("$('files').children[0].getAttribute('aria-pressed')") == "true");
    CHECK(window.js("$('lcd-s').textContent") == file_name(image.path));
    CHECK(window.js("$('lcd-d').textContent") == name + ":");
    CHECK(window.js("$('lcd-t').textContent") == "Ready to mount");
    CHECK(window.js("$('act').disabled") == "false");

    window.js("$('rw').click()");
    CHECK(window.js("$('lcd-t').textContent") == "Mount with writing");
    CHECK(window.js("($('act').click(),$('act-w').hidden)") == "false");   // busy until the answer
    CHECK(window.becomes("S.mounts.length", "1"));
    CHECK(window.js("$('toast').className") == "toast show");
    CHECK(write_file(root + L"b.txt", "from the window's drive"));
    CHECK(window.becomes("Array.from($('drv').options).some(function(o){return o.value==='" + name + "'})",
                         "false"));

    // It moved to the mounted ones, with its name, its space and the writing mark
    CHECK(window.js("$('files').children.length") == "0");
    const std::string tile = "$('mounted').children[0]";
    CHECK(window.js(tile + ".querySelector('.name b').textContent") == name + ":");
    CHECK(window.js(tile + ".querySelector('.name span').textContent") == "TESTE");
    CHECK(window.js(tile + ".querySelector('.tag').className") == "tag rw");
    CHECK(window.js("/^[\\d.]+ MB free of \\d+ MB · /.test(" + tile + ".querySelector('small').textContent)") == "true");
    CHECK(window.js(tile + ".querySelector('small').textContent").find(file_name(image.path)) != std::string::npos);
    CHECK(window.js(tile + ".querySelector('.space i').offsetWidth > 0") == "true");
    CHECK(window.js("$('act-l').textContent") == "Open");

    press(window, tile, 1);
    CHECK(sandbox.opened().empty());
    press(window, tile, 2);
    CHECK(wait_until([&] { return sandbox.opened() == name + ":\\\n"; }));
    CHECK(window.js("$('lcd-t').textContent") == "Opening in Explorer...");
    CHECK(window.becomes("$('lcd-t').textContent", "Mounted"));
    window.js("$('act').click()");
    CHECK(wait_until([&] { return sandbox.opened() == name + ":\\\n" + name + ":\\\n"; }));

    window.js("$('btn-unmount').click()");
    CHECK(window.becomes("S.mounts.length", "0"));
    CHECK_FALSE(exists(root));
    CHECK(window.js("$('g-mounted').hidden") == "true");
    // Selected again, and writing is off again
    CHECK(window.js("$('files').children[0].getAttribute('aria-pressed')") == "true");
    press(window, "$('files').children[0]", 2);
    CHECK(window.js("$('rw').checked") == "false");
    CHECK(window.js("S.busy + S.mounts.length") == "0");   // a double click does not mount
}

TEST_CASE("recent images stay after the window closes and can be cleared", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"recent.img");
    add_recent(image.path);
    add_recent(L"C:\\missing\\gone.img");
    Window window;
    CHECK(window.js("$('files').children.length") == "1");
    const std::string info = window.js("$('files').children[0].querySelector('small').textContent");
    CHECK(info == to_utf8(image.path.substr(0, image.path.rfind(L'\\'))) + u8" · today");
    CHECK(window.js("when(Date.now()/1000-864e2)") == "yesterday");
    CHECK(window.js("when(new Date(2020,11,12,12).getTime()/1000)") == "December 12, 2020");
    CHECK(window.js("$('recent-n').textContent") == "1 in the list");

    window.js("$('btn-clear').click()");
    CHECK(window.becomes("S.recent.length", "0"));
    CHECK(window.js("$('btn-clear').disabled") == "true");
    CHECK_FALSE(std::filesystem::exists(recent_file()));
}

TEST_CASE("mounting puts the image at the top of the recent ones", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"top.img");
    add_recent(image.path);
    add_recent(test_folder() + L"test_gui.exe");
    Window window;
    press(window, "$('files').children[1]", 1);
    window.js("$('act').click()");
    CHECK(window.becomes("S.mounts.length", "1"));
    CHECK(wait_until([&] { return read_recent()[0].path == image.path; }));
    CHECK(window.js(".5+S.mounts[0].rw") == "0.5");   // read-only
    CHECK(window.js("$('mounted').querySelector('.tag').textContent") == "Read-only");
}

TEST_CASE("the space bar turns red only when the disk is almost full", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    auto bar = [&](const std::string& free, const std::string& rw) {
        window.js("(S.mounts=[{d:'Q',path:'C:/a.img',rw:" + rw + ",total:1000,free:" + free + ",label:''}],lists())");
        return window.js("$('mounted').querySelector('.space').className + '|' + $('mounted').querySelector('small').textContent");
    };
    CHECK(bar("500", "true") == "space|500 B free of 1,000 B");
    CHECK(bar("101", "false") == "space|101 B free of 1,000 B");
    CHECK(bar("60", "false") == u8"space full|60 B free of 1,000 B · almost full");
    CHECK(window.js("size(1536)") == "1.5 KB");
    CHECK(window.js("size(255013683200)") == "238 GB");
}

TEST_CASE("the window shows the server's error", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    choose(window, L"C:\\missing\\a.img");
    window.js("$('act').click()");
    CHECK(window.becomes("$('toast').className", "toast show err"));
    CHECK(window.js("$('toast').textContent").find("File not found") == 0);
    CHECK(window.js("S.busy") == "");
}

// A path has no spaces where the line could break
TEST_CASE("a long error stays inside its box", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    window.js("toast('Failed to open partition: C:\\\\'+'folder_'.repeat(20)+'.img',true)");
    CHECK(window.js("$('toast').scrollWidth <= $('toast').clientWidth") == "true");
}

TEST_CASE("find and mount a partition in the window", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage one(L"w1.img"), two(L"w2.img");
    const char name[16] = "Caf\xC3\xA9 | casa";
    const char none[16] = {};
    one.poke(1024 + 0x78, name, sizeof(name));
    two.poke(1024 + 0x78, none, sizeof(none));
    Setting partitions(L"EXT4W_TEST_PARTITIONS", one.path + L";" + two.path);
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    Window window;
    CHECK(window.js("document.querySelector('#first .scan').textContent") == "Find disks");
    window.js("document.querySelector('#first .scan').click()");
    CHECK(window.becomes("$('parts').children.length", "2"));
    CHECK(window.js("$('btn-scan').disabled + $('btn-scan').textContent") == "falseSearch again");
    // The name given in Linux, or the place when there is none
    CHECK(window.js("$('parts').children[0].querySelector('.name').textContent") == u8"Café | casa");
    CHECK(window.js("$('parts').children[0].querySelector('small').textContent") == file_name(one.path) + u8" · 32 MB");
    CHECK(window.js("$('parts').children[1].querySelector('.name').textContent") == file_name(two.path));
    CHECK(window.js("$('parts').children[1].querySelector('small').textContent") == "32 MB");

    press(window, "$('parts').children[1]", 1);
    CHECK(window.js("$('parts').children[1].getAttribute('aria-pressed')") == "true");
    window.js("$('act').click()");
    CHECK(window.becomes("S.mounts.length", "1"));
    CHECK(exists(root));
    CHECK(window.js("$('parts').children.length") == "1");
    CHECK(window.js("$('mounted').querySelector('.name span').textContent") == file_name(two.path));
    CHECK(read_recent().empty());   // a partition is not an image
    CHECK(window.js("place('\\\\\\\\?\\\\GLOBALROOT\\\\Device\\\\Harddisk0\\\\Partition3')") ==
          "Disk 0, Partition 3");
}

TEST_CASE("the first partition found can be mounted", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"w3.img");
    Setting partitions(L"EXT4W_TEST_PARTITIONS", image.path);
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    Window window;
    window.js("$('btn-scan').click()");
    CHECK(window.becomes("$('parts').children.length", "1"));
    window.js("$('act').click()");
    CHECK(window.becomes("S.mounts.length", "1", 3));
    CHECK(exists(root));
    CHECK(window.js("$('parts-note').textContent") == "All of them are mounted.");
}

TEST_CASE("the search copes with nothing found and with a refusal", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"w4.img");
    Setting partitions(L"EXT4W_TEST_PARTITIONS", image.path);
    Window window;
    {
        // Refusing is not the same as having no disks
        Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
        window.js("doScan()");
        CHECK(window.becomes("$('toast').textContent", window.js("T.scan_no[0]")));
        CHECK(window.js("S.parts") == "null");
        CHECK(window.js("$('first').hidden + ' ' + $('btn-scan').disabled") == "false false");
    }
    window.js("showScan([],30)");
    CHECK(window.js("$('toast').textContent") == "Could not search the disks. Windows error: 30");
    Setting admin(L"EXT4W_TEST_ADMIN", L"1");   // no second program
    {
        Setting other(L"EXT4W_TEST_PARTITIONS", L"C:\\missing.img");
        window.js("doScan()");
        CHECK(window.becomes("S.parts && S.parts.length", "0"));
        CHECK(window.js("$('parts-note').textContent") == window.js("tr('no_partitions')"));
    }
    SetEnvironmentVariableW(L"EXT4W_TEST_PARTITIONS", image.path.c_str());
    window.js("doScan()");
    CHECK(window.becomes("$('parts').children.length", "1"));
    CHECK(window.js("S.parts[0].path") == to_utf8(L"\\\\?\\" + image.path));
}

TEST_CASE("file names are shown as text, never run as HTML", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    const std::string evil = "<img src=x onerror=hacked=1>";
    window.js("(S.mounts=[{d:'Q',path:'C:/" + evil + ".img',total:9,free:1,label:'" + evil + "'}],"
              "S.parts=[{path:'C:/p',label:'" + evil + "',size:1}],S.recent=[{path:'C:/" + evil + "/b',time:1}],lists())");
    CHECK(window.js("document.querySelectorAll('.tile').length") == "3");
    CHECK(window.js("document.querySelectorAll('.tile img').length") == "0");
    CHECK(window.js("typeof hacked") == "undefined");
    CHECK(window.js("esc('<b>&')") == "&lt;b&gt;&amp;");
}

TEST_CASE("a file dropped on the window is selected", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"drop.img");
    Window window;
    window.js("$('n-about').click()");
    const std::wstring data = L"\"x\":400,\"y\":300,\"data\":{\"items\":[],\"files\":[\"" +
                              json_escape(image.path) + L"\"],\"dragOperationsMask\":1}}";
    window.devtools(L"Input.dispatchDragEvent", L"{\"type\":\"dragEnter\"," + data);
    window.devtools(L"Input.dispatchDragEvent", L"{\"type\":\"dragOver\"," + data);
    CHECK(window.js("document.body.classList.contains('over')") == "true");
    window.devtools(L"Input.dispatchDragEvent", L"{\"type\":\"drop\"," + data);
    CHECK(window.becomes("$('lcd-s').textContent", file_name(image.path)));
    CHECK(window.js("document.querySelector('.page.on').id") == "p-disks");
    CHECK(read_recent().at(0).path == image.path);
    CHECK(window.js("document.body.classList.contains('over')") == "false");
}

// Clicks Browse and answers the Windows dialog with that path
static void browse(Window& window, const std::wstring& path)
{
    window.js("setTimeout(function(){$('btn-open').click()},50)");
    HWND dialog = nullptr, edit = nullptr;
    REQUIRE(wait_until([&] {
        dialog = GetWindow(g_hwnd, GW_ENABLEDPOPUP);
        edit = dialog && dialog != g_hwnd ? GetDlgItem(dialog, 1148) : nullptr;   // cmb13: file name
        return edit != nullptr;
    }));
    Sleep(300);
    SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(path.c_str()));
    PostMessageW(dialog, WM_COMMAND, IDOK, 0);
    CHECK(window.becomes("$('lcd-s').textContent", file_name(path)));
}

class KeepFolder {
public:
    ~KeepFolder() { std::filesystem::current_path(folder); }
    const std::filesystem::path folder = std::filesystem::current_path();
};

TEST_CASE("Browse opens the Windows file dialog", "[gui][window]")
{
    Sandbox sandbox;
    KeepFolder keep;
    sandbox.write_config("language=0\n");
    TestImage image(L"browse.img");
    Window window;
    browse(window, image.path);
}

// As the current folder, it would keep a USB stick from being ejected
TEST_CASE("Browse does not hold the folder of the image", "[gui][window]")
{
    Sandbox sandbox;
    KeepFolder keep;
    sandbox.write_config("language=0\n");
    TestImage image(L"browse2.img");
    Window window;
    browse(window, image.path);
    CHECK(std::filesystem::current_path() == keep.folder);
}

TEST_CASE("scanning works when the user's name has an accent", "[gui][window]")
{
    Sandbox sandbox(L" Jo\u00e3o");
    TestImage image(L"w5.img");
    Setting partitions(L"EXT4W_TEST_PARTITIONS", image.path);
    Window window;
    window.js("doScan()");
    CHECK(window.becomes("S.parts ? S.parts.length : 'none'", "1", 3));
}

TEST_CASE("View Logs opens something when there is no log yet", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    window.js("document.querySelector('[data-i=view_logs]').click()");
    REQUIRE(wait_until([&] { return !sandbox.opened().empty(); }));
    CHECK(exists((sandbox.folder / L"ext4windows_server.log").wstring()));
}

// In a program of its own, because it crashes
static bool stays_open(const char* config)
{
    Sandbox sandbox;
    sandbox.write_config(config);
    const std::wstring profile = (sandbox.folder / L"webview2").wstring();
    Setting folder(L"WEBVIEW2_USER_DATA_FOLDER", profile);
    Program app = start(L"ext4windows_test.exe", L"", CREATE_NO_WINDOW);
    const bool crashed = WaitForSingleObject(app.process.hProcess, 4000) == WAIT_OBJECT_0;
    EnumWindows([](HWND hwnd, LPARAM pid) -> BOOL {
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        if (owner == static_cast<DWORD>(pid) && IsWindowVisible(hwnd))
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return TRUE;
    }, app.process.dwProcessId);
    if (WaitForSingleObject(app.process.hProcess, 5000) != WAIT_OBJECT_0)
        TerminateProcess(app.process.hProcess, 99);
    stop_server();   // it holds the other side of the output
    return finish(app).code == 0 && !crashed;
}

TEST_CASE("the program without arguments opens the window", "[gui][window]")
{
    CHECK(stays_open("language=0\n"));
}

TEST_CASE("a language setting that is not a number does not crash", "[gui][window]")
{
    CHECK(stays_open("language=abc\n"));
}

TEST_CASE("links and logs open outside the window", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    std::ofstream(sandbox.folder / L"ext4windows_server.log") << "log";
    Window window;
    window.js("document.querySelectorAll('#p-about button').forEach(function(b){b.click()})");
    CHECK(wait_until([&] { return sandbox.opened() == "https://github.com/Mateuscruz19/Ext4Windows\n"
                                                      "https://github.com/Mateuscruz19/Ext4Windows/issues\n"; }));
    window.js("document.querySelector('[data-i=view_logs]').click()");
    CHECK(wait_until([&] { return sandbox.opened().find("ext4windows_server.log\n") != std::string::npos; }));
}

TEST_CASE("the title bar buttons minimize, maximize, restore and close", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    window.js("$('w-max').click()");
    CHECK(wait_until([] { return IsZoomed(g_hwnd) != FALSE; }));
    CHECK(window.becomes("$('w-max').title", window.js("tr('w_restore')")));
    CHECK(hit_test_frame(g_hwnd, MAKELPARAM(0, 0)) == HTCLIENT);   // no edges to drag
    MONITORINFO monitor = { sizeof(monitor) };
    GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    RECT client;
    GetClientRect(g_hwnd, &client);
    CHECK(client.right == monitor.rcWork.right - monitor.rcWork.left);   // nothing cut off
    window.js("$('w-max').click()");
    CHECK(wait_until([] { return IsZoomed(g_hwnd) == FALSE; }));

    window.js("document.querySelector('.caps button').click()");
    CHECK(wait_until([] { return IsIconic(g_hwnd) != FALSE; }));
    ShowWindowAsync(g_hwnd, SW_RESTORE);
    CHECK(wait_until([] { return IsIconic(g_hwnd) == FALSE; }));

    SetWindowPos(g_hwnd, nullptr, 0, 0, 100, 100, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT size;
    GetWindowRect(g_hwnd, &size);
    CHECK(size.right - size.left == 860);
    CHECK(size.bottom - size.top == 620);

    CHECK(window.close() == 0);
    CHECK(run(L"ext4windows_test.exe", L"status").out == "Nothing is mounted.\n");   // server stays
}

// The mouse button is not really down, so Windows does not start moving
TEST_CASE("the title bar asks Windows to move the window", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    g_caption_pressed = false;
    window.js("$('title').dispatchEvent(new MouseEvent('mousedown',{bubbles:true,button:0,detail:1}))");
    CHECK(wait_until([] { return g_caption_pressed.load(); }));
    window.js("$('title').dispatchEvent(new MouseEvent('mousedown',{bubbles:true,button:0,detail:2}))");
    CHECK(wait_until([] { return IsZoomed(g_hwnd) != FALSE; }));   // double click
}

TEST_CASE("the window restarts a server that stopped", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    REQUIRE(ext4w(L"quit").code == 0);
    CHECK(window.becomes("$('lcd-t').textContent", "Reconnecting..."));
    CHECK(window.becomes("$('lcd-t').textContent", "Ready"));
    CHECK(is_server_running());
}

TEST_CASE("the debug switch makes the server write a log", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\ndebug=1\n");
    struct Restore { ~Restore() { g_debug = false; } } restore;
    const auto log = sandbox.folder / L"ext4windows_server.log";
    Window window;
    CHECK(text_of(log).find("[DEBUG]") != std::string::npos);

    // Off and on again, without restarting anything
    window.js("$('s-dbg').click()");
    CHECK(wait_until([&] { return text_of(sandbox.config()) == "language=0\ndebug=0\n"; }));
    window.js("1");   // answered only after the switch was handled
    send_pipe_command("STATUS");
    const size_t size = text_of(log).size();
    send_pipe_command("STATUS");
    CHECK(text_of(log).size() == size);
    window.js("$('s-dbg').click()");
    CHECK(wait_until([&] { return text_of(log).size() > size; }));
    CHECK(send_pipe_command("DEBUG maybe") == "ERROR Usage: DEBUG <ON|OFF>");
}

TEST_CASE("the window installs WinFsp when it is missing", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=1\n");
    TestImage image(L"gui driver.img");
    NoWinfsp missing(sandbox);
    Window window;
    CHECK(window.js("$('need').hidden") == "false");
    CHECK(window.js("$('btn-winfsp').textContent") == "Instalar");

    CHECK(window.js("$('wf').textContent") == u8"Falta ou é antigo");
    CHECK(window.js("$('btn-repair').textContent") == "Instalar");

    // Mounting without it shows the notice, not a message that goes away
    choose(window, image.path);
    window.js("($('need').hidden=true,act())");
    CHECK(window.becomes("$('need').hidden", "false"));
    CHECK(window.js("$('toast').classList.contains('show')") == "false");

    window.js("$('btn-winfsp').click()");
    CHECK(window.js("$('btn-winfsp').disabled") == "true");
    CHECK(window.becomes("$('need').hidden", "true"));
    CHECK(window.js("$('toast').textContent") == window.js("T.winfsp_ok[1]"));
    CHECK(window.js("$('btn-winfsp').disabled") == "false");
    CHECK(window.js("$('wf').textContent + $('btn-repair').textContent") == "FuncionandoReparar");
    window.js("act()");
    CHECK(window.becomes("S.mounts.length", "1"));
    // Repairing now would take the drive away
    CHECK(window.js("$('btn-repair').disabled") == "true");
}

TEST_CASE("the window says when WinFsp could not be installed", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    NoWinfsp missing(sandbox, 1618, false);
    Window window;
    window.js("$('btn-winfsp').click()");
    CHECK(window.becomes("$('toast').textContent", "Could not install WinFsp. Windows error: 1618"));
    CHECK(window.js("$('need').hidden") == "false");
    CHECK(window.js("$('btn-winfsp').disabled") == "false");
    {
        Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
        window.js("$('btn-winfsp').click()");
        CHECK(window.becomes("$('toast').textContent", window.js("T.winfsp_no[0]")));
    }
    window.js("winfspDone(true,3010)");
    CHECK(window.js("$('toast').textContent") == window.js("T.winfsp_boot[0]"));
    CHECK(window.js("$('need').hidden") == "true");
}

TEST_CASE("the window installs a new version and gives way to it", "[gui][window][update]")
{
    Sandbox sandbox;
    sandbox.write_config("language=1\n");
    WebServer web;
    web.publish("99.0.0", "new setup");
    Setting address(L"EXT4W_TEST_UPDATE", web.url()), installed(L"EXT4W_TEST_INSTALLED", L"1");
    FakeSetup setup(sandbox, true);
    std::ofstream(sandbox.folder / L"ext4windows_update_old.exe") << "left by the last update";

    Window window;
    CHECK(window.becomes("$('news').hidden", "false"));
    CHECK(window.js("$('news-t').textContent") == u8"A versão 99.0.0 está disponível.");
    CHECK(window.js("$('btn-update').textContent") == "Atualizar");
    CHECK_FALSE(std::filesystem::exists(sandbox.folder / L"ext4windows_update_old.exe"));
    window.js("$('btn-news').click()");
    CHECK(wait_until([&] { return sandbox.opened() == to_utf8(web.url()) + "/tag/v99.0.0\n"; }));

    // A second window would start the server again
    Program other = start(L"ext4windows_test.exe", L"", CREATE_NO_WINDOW);
    HWND second = nullptr;
    CHECK(wait_until([&] {
        second = nullptr;
        while ((second = FindWindowExW(nullptr, second, WINDOW_CLASS, nullptr)) == g_hwnd && second) {}
        return second != nullptr;
    }));

    window.js("$('btn-update').click()");
    CHECK(window.js("$('btn-update').disabled + $('btn-update').textContent") == "trueAtualizando...");
    window.save_coverage();
    CHECK(window.closes_itself());
    finish(other);   // waits until it closes, at any point of its start
    CHECK(setup.asked() == "/SILENT /NORESTART /NOCLOSEAPPLICATIONS /UPDATE=1\n");
    CHECK_FALSE(is_server_running());
    g_updating = false;   // the real program ends here
}

TEST_CASE("the app stays as it was when the update fails", "[gui][window][update]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"gui update.img");
    WebServer web;
    web.publish("99.0.0", "new setup");
    Setting address(L"EXT4W_TEST_UPDATE", web.url()), installed(L"EXT4W_TEST_INSTALLED", L"1");
    FakeSetup refused(sandbox, false);
    auto leftovers = [&] {
        for (const auto& file : std::filesystem::directory_iterator(sandbox.folder))
            if (file.path().filename().wstring().rfind(SETUP_FILE, 0) == 0)
                return true;
        return false;
    };

    Window window;
    REQUIRE(window.becomes("$('news').hidden", "false"));
    const char* open = "S.updating || $('btn-update').disabled";

    // Windows asks and the user refuses
    window.js("$('btn-update').click()");
    CHECK(window.becomes("$('toast').textContent", window.js("T.upd_no[0]")));
    CHECK(window.js(open) == "false");
    CHECK(wait_until([] { return is_server_running(); }));
    CHECK_FALSE(leftovers());

    // Not the file in the list
    web.stop();
    window.js("$('btn-update').click()");
    CHECK(window.becomes("$('toast').textContent", window.js("T.upd_net[0]")));
    CHECK(window.js(open) == "false");

    // A mounted drive is never taken away
    choose(window, image.path);
    window.js("act()");
    CHECK(window.becomes("S.mounts.length", "1"));
    CHECK(window.js("$('btn-update').disabled") == "true");
    CHECK(window.js("$('news-t').textContent") == "Version 99.0.0 is available. Unmount the disks to update.");
    window.js("update()");
    CHECK(window.becomes("$('toast').textContent", window.js("T.upd_mounted[0]")));
    CHECK(send_pipe_command("STATUS").find("1 mount(s)") != std::string::npos);

    window.js("$('btn-later').click()");
    CHECK(window.js("$('news').hidden") == "true");
}

TEST_CASE("a copy from the zip opens the download page", "[gui][window][update]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    WebServer web;
    web.publish("99.0.0", "new setup");
    Setting address(L"EXT4W_TEST_UPDATE", web.url());
    Window window;
    REQUIRE(window.becomes("$('news').hidden", "false"));
    CHECK(window.js("$('btn-update').textContent + $('btn-news').hidden") == "Downloadtrue");
    window.js("$('btn-update').click()");
    CHECK(wait_until([&] { return sandbox.opened() == to_utf8(web.url()) + "/tag/v99.0.0\n"; }));
    CHECK(window.js("S.updating") == "false");
}
