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

// Finding, downloading and starting a new version, from a web server inside
// the test. Nothing here reaches GitHub.

#include "test_program.hpp"
#include "update.hpp"

using namespace ext4windows;

static const std::string HASH(64, 'a');

TEST_CASE("the list of files says which version is new", "[update]")
{
    const std::string list = HASH + "  Ext4Windows-v2.1.0-portable.zip\r\n" +
                             std::string(64, 'b') + "  ext4w.exe\r\n" +
                             std::string(64, 'c') + "  Ext4Windows-2.1.0-setup.exe\r\n";
    const Update update = read_update(list, "2.0.9");
    CHECK(update.version == "2.1.0");
    CHECK(update.hash == std::string(64, 'c'));
    CHECK(read_update(list, "2.1.0").version.empty());
    CHECK(read_update(list, "2.2.0").version.empty());
    CHECK(read_update(HASH + "  Ext4Windows-2.10.0-setup.exe", "2.9.0").version == "2.10.0");
}

TEST_CASE("a strange list offers nothing", "[update]")
{
    CHECK(read_update("", "1.0.0").version.empty());
    CHECK(read_update("<html>Not Found</html>", "1.0.0").version.empty());
    CHECK(read_update("abc  Ext4Windows-2.1.0-setup.exe", "1.0.0").version.empty());
    CHECK(read_update(HASH + "  Ext4Windows-2.1.0-setup.exe.txt", "1.0.0").version.empty());
    CHECK(read_update(HASH + "  Ext4Windows-2.1.0/../../x-setup.exe", "1.0.0").version.empty());
}

TEST_CASE("SHA-256 is the standard one", "[update]")
{
    CHECK(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("a download arrives whole or not at all", "[update]")
{
    WebServer web;
    const std::string big(300000, 'x');
    web.files["/big"] = big;
    web.redirects["/moved"] = "/big";
    web.files["/cut"] = big;
    web.cut = "/cut";
    CHECK(download(web.url() + L"/big", 300000) == big);
    CHECK(download(web.url() + L"/moved", 300000) == big);
    CHECK(download(web.url() + L"/big", 299999).empty());
    CHECK(download(web.url() + L"/cut", 300000).empty());
    CHECK(download(web.url() + L"/missing", 300000).empty());
    CHECK(download(L"not an address", 10).empty());
    web.stop();
    CHECK(download(web.url() + L"/big", 300000).empty());
}

TEST_CASE("an update is found on the web", "[update]")
{
    CHECK(find_update().version.empty());   // no address, no request
    WebServer web;
    Setting address(L"EXT4W_TEST_UPDATE", web.url());
    CHECK(find_update().version.empty());
    web.publish("99.0.0", "setup");
    CHECK(find_update().version == "99.0.0");
    web.publish(EXT4W_VERSION, "setup");
    CHECK(find_update().version.empty());
}

TEST_CASE("only the setup in the list is kept, and nobody can change it", "[update]")
{
    Sandbox sandbox;
    WebServer web;
    Setting address(L"EXT4W_TEST_UPDATE", web.url());
    web.publish("99.0.0", std::string("MZ\0setup", 8));
    const Update update = find_update();

    std::wstring path;
    HANDLE file = download_setup(update, path);
    REQUIRE(file != INVALID_HANDLE_VALUE);
    CHECK(text_of(path) == std::string("MZ\0setup", 8));
    CHECK(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) ==
          INVALID_HANDLE_VALUE);
    delete_old_setups();
    CHECK(std::filesystem::exists(path));   // in use
    CloseHandle(file);
    std::ofstream(sandbox.folder / L"other.exe") << "x";
    delete_old_setups();
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(std::filesystem::exists(sandbox.folder / L"other.exe"));

    web.files["/download/v99.0.0/Ext4Windows-99.0.0-setup.exe"] = "MZ other";
    path.clear();
    CHECK(download_setup(update, path) == INVALID_HANDLE_VALUE);
    CHECK(path.empty());   // nothing was written
}

TEST_CASE("the setup counts as started once Windows allows it", "[update]")
{
    Sandbox sandbox;
    {
        FakeSetup refused(sandbox, false);
        CHECK_FALSE(start_setup(L"unused"));
        CHECK(refused.asked() == "/SILENT /NORESTART /NOCLOSEAPPLICATIONS /UPDATE=1\n");
    }
    {
        FakeSetup allowed(sandbox, true);
        CHECK(start_setup(L"unused"));
    }
    Setting missing(L"EXT4W_TEST_SETUP", (sandbox.folder / L"missing.exe").wstring());
    // A box of Windows would wait here for a click
    const ULONGLONG before = GetTickCount64();
    CHECK_FALSE(start_setup(L"unused"));
    CHECK(GetTickCount64() - before < 5000);
}

TEST_CASE("a copy that the setup did not install is known", "[update]")
{
    CHECK_FALSE(installed_by_setup());
    Setting installed(L"EXT4W_TEST_INSTALLED", L"1");
    CHECK(installed_by_setup());
}
