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

// The text menu (ext4windows --tui), driven through its input like a person
// typing. An action ends with "press Enter", so each needs one more line.

#include "test_program.hpp"
#include "gui/gui_main.hpp"

static Result tui(const std::string& input) { return run(L"ext4windows_test.exe", L"--tui", input); }
static const std::string LEAVE = "8\n1\n";

TEST_CASE("the first run asks for the language and remembers it", "[tui]")
{
    Sandbox sandbox;
    Result r = tui("2\n" + LEAVE);
    CHECK(r.code == 0);
    CHECK(has(r, "Select language:"));
    CHECK(has(r, "MENU PRINCIPAL"));
    CHECK(has(r, "Janela fechada."));
    CHECK(text_of(sandbox.config()) == "language=1\ndefault_mode=0\ndebug=0\n");

    Result again = tui(LEAVE);
    CHECK_FALSE(has(again, "Select language:"));
    CHECK(has(again, "MENU PRINCIPAL"));
}

TEST_CASE("every language has its own menu, help and status", "[tui]")
{
    Sandbox sandbox;
    const char* menu[] = { "MAIN MENU", "MENU PRINCIPAL", "Montar archivo de imagen", "HAUPTMENU",
                           "Monter un fichier image", u8"主菜单", u8"メインメニュー", u8"ГЛАВНОЕ МЕНЮ" };
    const char* help[] = { "HOW TO USE:", "COMO USAR:", "CONSEJOS:", "ANLEITUNG:",
                           "COMMENT UTILISER:", u8"使用方法", u8"使い方", u8"КАК ИСПОЛЬЗОВАТЬ" };
    for (int language = 0; language < 8; language++) {
        sandbox.write_config("language=" + std::to_string(language) + "\n");
        Result r = tui("7\n\n3\n\n4\n\n9\n\n" + LEAVE);
        INFO("language " << language);
        CHECK(r.code == 0);
        CHECK(has(r, menu[language]));
        CHECK(has(r, help[language]));
        CHECK(has(r, "OK No active mounts"));
    }
}

TEST_CASE("a damaged settings file falls back to the defaults", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=99\ndefault_mode=7\nnonsense\n");
    CHECK(has(tui(LEAVE), "MAIN MENU"));
}

TEST_CASE("the language can be changed from the menu", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    CHECK(has(tui("5\n4\n\n" + LEAVE), "HAUPTMENU"));
    CHECK(text_of(sandbox.config()).rfind("language=3\n", 0) == 0);
}

TEST_CASE("settings are shown, changed and saved", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    Result r = tui("6\n1\n2\n2\n4\n0\n\n" + LEAVE);
    CHECK(has(r, "Default mode: Read-only"));
    CHECK(has(r, "Debug: OFF"));
    CHECK(has(r, "Modo padrao: Leitura e escrita"));
    CHECK(has(r, "Debug: LIGADO"));
    CHECK(text_of(sandbox.config()) == "language=1\ndefault_mode=1\ndebug=1\n");
}

TEST_CASE("start on login can be switched on and off", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    REQUIRE(autostart_value().empty());
    CHECK(has(tui("6\n3\n0\n\n" + LEAVE), "Start on login: ON"));
    CHECK(autostart_value() == L"\"" + test_folder() + L"ext4windows_test.exe\" --server");
    CHECK(has(tui("6\n3\n0\n\n" + LEAVE), "Start on login: OFF"));
    CHECK(autostart_value().empty());
}

TEST_CASE("mount, see and unmount an image from the menu", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"menu.img", [] { img_write("/img/a.txt", "x"); });
    const std::string path = "\"" + ext4windows::wide_to_utf8(image.path.c_str()) + "\"";
    const wchar_t letter = free_drive_letter();
    const std::string name(1, static_cast<char>(letter));
    const std::wstring root = std::wstring(1, letter) + L":\\";

    // Drive: automatic. Mode: 2, read-write.
    CHECK(has(tui("1\n" + path + "\n\n2\n\n" + LEAVE), "on " + name + ": (read-write)"));
    CHECK(write_file(root + L"b.txt", "written"));   // still mounted after the menu closed
    CHECK(has(tui("3\n\n" + LEAVE), "OK 1 mount(s) active"));

    const std::string lower(1, static_cast<char>(letter + 32));
    CHECK(has(tui("4\n" + lower + "\n\n" + LEAVE), "OK Unmounted " + name));
    CHECK_FALSE(exists(root));

    // Same with a letter typed in lower case and the default mode
    CHECK(has(tui("1\n" + path + "\n" + lower + "\n\n\n" + LEAVE), "on " + name + ": (read-only)"));
    CHECK(read_file(root + L"b.txt") == "written");
    CHECK(has(tui("8\n2\n"), "Server stopped. Goodbye!"));
    CHECK(wait_until([&] { return !exists(root); }));
}

TEST_CASE("an image with accents in its path can be mounted from the menu", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"a\u00e7\u00e3o \u00c1.img");
    CHECK(has(tui("1\n" + ext4windows::wide_to_utf8(image.path.c_str()) + "\n\n1\n\n" + LEAVE),
              "OK Mounted"));
}

TEST_CASE("the menu explains wrong answers", "[tui]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    CHECK(has(tui("9\n\n" + LEAVE), "Invalid option. Choose 1-8."));
    CHECK(has(tui("1\n\n\n" + LEAVE), "No file specified."));
    CHECK(has(tui("1\nC:\\a.img\n5\n\n" + LEAVE), "Invalid drive letter."));
    CHECK(has(tui("1\nC:\\missing\\a.img\n\n1\n\n" + LEAVE), "ERROR File not found"));
    CHECK(has(tui("4\n\n" + LEAVE), "Nothing is mounted."));

    TestImage image(L"wrong.img");
    REQUIRE(ext4w(L"mount " + quoted(image)).code == 0);
    CHECK(has(tui("4\n5\n\n" + LEAVE), "Invalid letter."));
    CHECK(tui("").code == 0);   // the input ends: leave, do not loop
}

TEST_CASE("find and mount a partition from the menu", "[tui][partition]")
{
    Sandbox sandbox;
    sandbox.write_config("language=0\n");
    TestImage image(L"part.img", [] { img_write("/img/a.txt", "x"); });
    Setting partitions(L"EXT4W_TEST_PARTITIONS", image.path);
    const wchar_t letter = free_drive_letter();
    const std::wstring root = std::wstring(1, letter) + L":\\";

    Result r = tui("2\n1\n\n2\n\n" + LEAVE);
    CHECK(has(r, "Requesting Administrator access..."));
    CHECK(has(r, "Found 1 ext4 partition(s):"));
    CHECK(has(r, "[1] Disk 0, Partition 1 (32.00 MB)"));
    CHECK(has(r, "(read-write)"));
    CHECK(read_file(root + L"a.txt") == "x");
    REQUIRE(ext4w(L"unmount --all").code == 0);

    CHECK_FALSE(has(tui("2\n0\n\n" + LEAVE), "ACCESS MODE"));
    CHECK(has(tui("2\n1\n5\n\n" + LEAVE), "Invalid drive letter."));
    {
        Setting admin(L"EXT4W_TEST_ADMIN", L"1");
        Result direct = tui("2\n0\n\n" + LEAVE);
        CHECK(has(direct, "Found 1"));
        CHECK_FALSE(has(direct, "Requesting Administrator"));
    }
    Setting deny(L"EXT4W_TEST_DENY_ADMIN", L"1");
    Result denied = tui("2\n\n" + LEAVE);
    CHECK(has(denied, "Administrator access denied."));
    CHECK(has(denied, "No ext4 partitions found."));
}

// gui_stub.cpp is for builds without WebView2: its "window" is the menu
int interactive_main() { return 42; }
TEST_CASE("the build without a window opens the menu instead", "[tui]")
{
    CHECK(gui_main() == 42);
}
