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
        // "free" is filled by the last message of the start
        REQUIRE(wait_until([this] { return js("document.readyState + $('free').textContent") !=
                                           "" && js("+$('free').textContent > 0") == "true"; }, 30));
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
    CHECK(window.becomes("$('act-l').textContent", "Montar"));
    CHECK(wait_until([&] { return text_of(sandbox.config()) == "language=1\n"; }));

    // Nothing on screen may show the name of a missing translation
    const std::string missing = "Object.keys(T).filter(function(k){return T[k].length!==8||"
                                "T[k].some(function(x){return !x})}).join()";
    CHECK(window.js(missing) == "");
    CHECK(window.js("Array.from(document.querySelectorAll('[data-i],[data-i-html],[data-i-label]'))"
                    ".map(function(e){return e.dataset.i||e.dataset.iHtml||e.dataset.iLabel})"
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
    CHECK(window.js("$('s-mode').value") == "RW");
    CHECK(window.js("document.querySelector('input[name=mode]:checked').value") == "RW");
    CHECK(window.js("$('s-dbg').checked") == "true");
    CHECK(window.js("$('s-auto').checked") == "true");
    CHECK(window.js("$('ver').textContent") == "Version " EXT4W_VERSION);

    window.js("($('s-mode').value='RO',$('s-mode').onchange())");
    window.js("$('s-dbg').click()");
    window.js("$('s-auto').click()");
    CHECK(window.js("document.querySelector('input[name=mode]:checked').value") == "RO");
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
    for (const std::string page : { "scan", "status", "settings", "about", "mount" }) {
        window.js("$('n-" + page + "').click()");
        CHECK(window.js("document.querySelector('.page.on').id") == "p-" + page);
        CHECK(window.js("document.querySelector('.nav [aria-current]').id") == "n-" + page);
        CHECK(window.js("$('deck').hidden") == (page == "settings" || page == "about" ? "true" : "false"));
    }
    for (const auto& [key, page] : std::vector<std::pair<std::string, std::string>>{
             { "k", "scan" }, { "s", "status" }, { ",", "settings" }, { "m", "mount" } }) {
        window.js("document.dispatchEvent(new KeyboardEvent('keydown',{key:'" + key + "',ctrlKey:true}))");
        CHECK(window.js("document.querySelector('.page.on').id") == "p-" + page);
    }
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

    CHECK(window.js("$('act').disabled") == "true");
    CHECK(window.js("$('lcd-t').textContent") == window.js("tr('select_file')"));
    // Quotes, as "Copy as path" in Explorer adds
    const std::string path = to_utf8(json_escape(L"\"" + image.path + L"\""));
    window.js("($('m-path').value=\"" + path + "\",$('m-path').oninput())");
    CHECK(window.js("$('lcd-s').textContent") ==
          to_utf8(image.path.substr(image.path.rfind(L'\\') + 1)));
    CHECK(window.js("$('lcd-d').textContent") == name + ":");
    CHECK(window.js("$('act').disabled") == "false");

    window.js("document.querySelector('input[name=mode][value=RW]').click()");
    CHECK(window.js("($('act').click(),$('act-w').hidden)") == "false");   // busy until the answer
    CHECK(window.becomes("$('mc').textContent", "Active mounts: 1"));
    CHECK(window.js("$('m-path').value") == "");
    CHECK(window.js("$('toast').className") == "toast show");
    CHECK(write_file(root + L"b.txt", "from the window's drive"));
    CHECK(window.becomes("Array.from($('drv').options).some(function(o){return o.value==='" + name + "'})",
                         "false"));

    // The same image again: refused before asking the server
    window.js("($('m-path').value=\"" + path + "\",$('m-path').oninput())");
    CHECK(window.js("$('act').disabled") == "true");
    CHECK(window.js("$('lcd-t').textContent") == window.js("tr('already')"));

    window.js("$('lib').querySelector('button').click()");
    CHECK(window.js("document.querySelector('.page.on').id") == "p-status");
    CHECK(window.js("$('st-body').rows[0].cells[0].textContent") == name + ":");
    CHECK(window.js("$('st-body').rows[0].cells[2].textContent") == window.js("tr('rw')"));
    window.js("$('st-body').rows[0].click()");
    CHECK(window.js("$('st-body').rows[0].className") == "on");
    window.js("$('ctl-status').querySelector('button').click()");
    CHECK(wait_until([&] { return sandbox.opened() .find(name + ":\\\n") != std::string::npos; }));

    window.js("$('act').click()");
    CHECK(window.becomes("$('mc').textContent", "Active mounts: 0"));
    CHECK_FALSE(exists(root));
    CHECK(window.js("$('st-empty').hidden") == "false");
}

TEST_CASE("the window shows the server's error", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    window.js("($('m-path').value='C:\\\\missing\\\\a.img',$('m-path').oninput())");
    window.js("$('act').click()");
    CHECK(window.becomes("$('toast').className", "toast show err"));
    CHECK(window.js("$('toast').textContent").find("File not found") == 0);
    CHECK(window.js("S.busy") == "false");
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
    Setting partitions(L"EXT4W_TEST_PARTITIONS", one.path + L";" + two.path);
    const std::wstring root = std::wstring(1, free_drive_letter()) + L":\\";
    Window window;
    window.js("$('n-scan').click()");
    window.js("$('btn-scan').click()");
    CHECK(window.becomes("$('sc-body').rows.length", "2"));
    CHECK(window.js("$('sc-body').rows[1].cells[1].textContent") == "32.00 MB");
    CHECK(window.js("$('btn-scan').disabled") == "false");
    window.js("$('sc-body').rows[1].click()");
    CHECK(window.js("S.part") == "1");
    window.js("$('act').click()");
    CHECK(window.becomes("$('mc').textContent", "Active mounts: 1"));
    CHECK(exists(root));
    CHECK(window.js("$('sc-body').rows[1].cells[2].textContent").find(window.js("tr('mounted_on')")) == 0);
    CHECK(window.js("label('\\\\\\\\?\\\\GLOBALROOT\\\\Device\\\\Harddisk0\\\\Partition3')") ==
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
    window.js("$('n-scan').click()");
    window.js("$('btn-scan').click()");
    CHECK(window.becomes("$('sc-body').rows.length", "1"));
    window.js("$('act').click()");
    CHECK(window.becomes("$('mc').textContent", "Active mounts: 1", 3));
    CHECK(exists(root));
}

TEST_CASE("the scan page copes with nothing found and with a refusal", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"w4.img");
    Setting partitions(L"EXT4W_TEST_PARTITIONS", image.path);
    Window window;
    {
        Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
        window.js("doScan()");
        CHECK(window.becomes("S.parts && S.parts.length", "0"));
        CHECK(window.js("$('sc-empty').innerHTML") == window.js("tr('no_partitions')"));
    }
    Setting admin(L"EXT4W_TEST_ADMIN", L"1");   // no second program
    window.js("doScan()");
    CHECK(window.becomes("$('sc-body').rows.length", "1"));
    CHECK(window.js("S.parts[0].path") == to_utf8(L"\\\\?\\" + image.path));
}

TEST_CASE("file names are shown as text, never run as HTML", "[gui][window]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Window window;
    window.js("(S.mounts=[{d:'Q',s:'C:/<img src=x onerror=hacked=1>.img',m:'RO'}],lists())");
    CHECK(window.js("document.querySelectorAll('#lib img,#st-body img').length") == "0");
    CHECK(window.js("typeof hacked") == "undefined");
    CHECK(window.js("esc('<b>&')") == "&lt;b&gt;&amp;");
}

TEST_CASE("a file dropped on the window fills in its path", "[gui][window]")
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
    CHECK(window.becomes("$('m-path').value.split('\\\\').pop()",
                         to_utf8(image.path.substr(image.path.rfind(L'\\') + 1))));
    CHECK(window.js("document.querySelector('.page.on').id") == "p-mount");
    CHECK(window.js("document.body.classList.contains('over')") == "false");
}

// Clicks Browse and answers the Windows dialog with that path
static void browse(Window& window, const std::wstring& path)
{
    window.js("setTimeout(function(){document.querySelector('[data-i=browse]').click()},50)");
    HWND dialog = nullptr, edit = nullptr;
    REQUIRE(wait_until([&] {
        dialog = GetWindow(g_hwnd, GW_ENABLEDPOPUP);
        edit = dialog && dialog != g_hwnd ? GetDlgItem(dialog, 1148) : nullptr;   // cmb13: file name
        return edit != nullptr;
    }));
    Sleep(300);
    SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(path.c_str()));
    PostMessageW(dialog, WM_COMMAND, IDOK, 0);
    CHECK(window.becomes("$('m-path').value.split('\\\\').pop()",
                         to_utf8(path.substr(path.rfind(L'\\') + 1))));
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
    window.js("document.querySelector('#p-about button').click()");
    CHECK(wait_until([&] { return sandbox.opened().find("https://github.com/Mateuscruz19/Ext4Windows\n") !=
                                  std::string::npos; }));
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
    CHECK(window.becomes("$('bar').classList.contains('off')", "true"));
    CHECK(window.becomes("$('bar').classList.contains('off')", "false"));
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

    // Mounting without it shows the notice, not a message that goes away
    std::string path = ext4windows::wide_to_utf8(image.path.c_str());
    for (size_t i = 0; (i = path.find('\\', i)) != std::string::npos; i += 2)
        path.insert(i, 1, '\\');
    window.js("($('need').hidden=true,$('m-path').value=\"" + path + "\",deck(),act())");
    CHECK(window.becomes("$('need').hidden", "false"));
    CHECK(window.js("$('toast').classList.contains('show')") == "false");

    window.js("$('btn-winfsp').click()");
    CHECK(window.js("$('btn-winfsp').disabled") == "true");
    CHECK(window.becomes("$('need').hidden", "true"));
    CHECK(window.js("$('toast').textContent") == window.js("T.winfsp_ok[1]"));
    CHECK(window.js("$('btn-winfsp').disabled") == "false");
    window.js("act()");
    CHECK(window.becomes("S.mounts.length", "1"));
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
