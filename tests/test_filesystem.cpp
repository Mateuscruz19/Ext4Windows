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

// Mounts real ext4 images as Windows drives and uses them through the same
// calls Explorer and other programs make.

#include "test_image.hpp"
#include "blockdev_partition.hpp"
#include "ext4_filesystem.hpp"

extern "C" {
#include "ext4_crc32.h"
}

#include <algorithm>
#include <map>
#include <chrono>
#include <random>
#include <filesystem>
#include <memory>
#include <set>

// Mounts an image for the length of a test
class Drive {
public:
    std::wstring root;   // "Z:\"
    NTSTATUS status;

    // `partition` opens the image the way a partition is opened
    Drive(const TestImage& image, bool read_only, wchar_t letter = 0, bool partition = false)
        : partition_(partition)
    {
        if (!letter)
            letter = free_drive_letter();
        root = std::wstring(1, letter) + L":\\";
        dev_ = partition ? create_partition_blockdev(image.path.c_str(), read_only)
                         : image.open(read_only);
        wchar_t point[] = { letter, L':', 0 };
        status = fs_.Mount(dev_, point, read_only, static_cast<char>(letter));
    }
    ~Drive()
    {
        fs_.Unmount();
        (partition_ ? destroy_partition_blockdev : destroy_file_blockdev)(dev_);
    }
    std::wstring operator/(const std::wstring& name) const { return root + name; }

private:
    Ext4FileSystem fs_;
    ext4_blockdev* dev_ = nullptr;
    const bool partition_;
};

static std::vector<std::wstring> list(const std::wstring& dir)
{
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &found);
    if (h == INVALID_HANDLE_VALUE)
        return names;
    do {
        std::wstring name = found.cFileName;
        if (name != L"." && name != L"..")
            names.push_back(name);
    } while (FindNextFileW(h, &found));
    FindClose(h);
    std::sort(names.begin(), names.end());
    return names;
}

TEST_CASE("files written from Windows are still there after remounting", "[fs]")
{
    TestImage image(L"persist.img");
    std::string big(300000, '\0');
    for (size_t i = 0; i < big.size(); i++)
        big[i] = static_cast<char>(i * 31 + i / 256);
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        CHECK(write_file(d / L"small.txt", "hello"));
        CHECK(write_file(d / L"big.bin", big));
        CHECK(write_file(d / L"empty", ""));
        CHECK(read_file(d / L"small.txt") == "hello");
    }
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(read_file(d / L"small.txt") == "hello");
    CHECK(read_file(d / L"big.bin") == big);
    CHECK(read_file(d / L"empty").empty());
    CHECK(read_file(d / L"missing") == "<cannot open>");
}

TEST_CASE("an image without a journal can be written", "[fs]")
{
    TestImage image(L"nojournal.img", nullptr, false);
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(write_file(d / L"a.txt", "abc"));
    CHECK(read_file(d / L"a.txt") == "abc");
}

TEST_CASE("overwrite, append and resize", "[fs]")
{
    TestImage image(L"size.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    const std::wstring path = d / L"a.txt";

    REQUIRE(write_file(path, "first version"));
    REQUIRE(write_file(path, "second"));
    CHECK(read_file(path) == "second");
    REQUIRE(write_file(path, "+more", OPEN_ALWAYS));
    CHECK(read_file(path) == "second+more");

    auto resize = [&](LONG size) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        SetFilePointer(h, size, nullptr, FILE_BEGIN);
        BOOL ok = SetEndOfFile(h);
        CloseHandle(h);
        return ok != FALSE;
    };
    CHECK(resize(3));
    CHECK(read_file(path) == "sec");
    CHECK(resize(6));
    CHECK(read_file(path).size() == 6);
}

TEST_CASE("writing in the middle keeps the rest", "[fs]")
{
    TestImage image(L"middle.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.txt", "0123456789"));
    HANDLE h = CreateFileW((d / L"a.txt").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    SetFilePointer(h, 4, nullptr, FILE_BEGIN);
    DWORD done = 0;
    CHECK(WriteFile(h, "XY", 2, &done, nullptr));
    CHECK(FlushFileBuffers(h));
    CloseHandle(h);
    CHECK(read_file(d / L"a.txt") == "0123XY6789");
}

TEST_CASE("memory-mapped files can be read and written", "[fs]")
{
    TestImage image(L"mapped.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.bin", std::string(5000, 'a')));
    HANDLE h = CreateFileW((d / L"a.bin").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    HANDLE map = CreateFileMappingW(h, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    REQUIRE(map != nullptr);
    char* view = static_cast<char*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0));
    REQUIRE(view != nullptr);
    CHECK(view[4999] == 'a');
    view[4999] = 'z';
    CHECK(FlushViewOfFile(view, 0));
    UnmapViewOfFile(view);
    CloseHandle(map);
    CloseHandle(h);
    CHECK(read_file(d / L"a.bin") == std::string(4999, 'a') + "z");
}

TEST_CASE("folders: create, nest, refuse to delete when full, delete", "[fs]")
{
    TestImage image(L"folders.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"a").c_str(), nullptr));
    REQUIRE(CreateDirectoryW((d / L"a\\b").c_str(), nullptr));
    REQUIRE(write_file(d / L"a\\b\\c.txt", "deep"));
    CHECK(read_file(d / L"a\\b\\c.txt") == "deep");
    CHECK(list(d / L"a") == std::vector<std::wstring>{ L"b" });

    CHECK_FALSE(RemoveDirectoryW((d / L"a\\b").c_str()));
    CHECK(GetLastError() == ERROR_DIR_NOT_EMPTY);

    CHECK(DeleteFileW((d / L"a\\b\\c.txt").c_str()));
    CHECK_FALSE(exists(d / L"a\\b\\c.txt"));
    CHECK(RemoveDirectoryW((d / L"a\\b").c_str()));
    CHECK(list(d / L"a").empty());
}

TEST_CASE("a folder with a few files is listed completely", "[fs]")
{
    TestImage image(L"few.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"few").c_str(), nullptr));
    std::vector<std::wstring> expected;
    for (int i = 10; i < 30; i++) {
        expected.push_back(L"file" + std::to_wstring(i));
        REQUIRE(write_file(d / (L"few\\" + expected.back()), "x"));
    }
    CHECK(list(d / L"few") == expected);
}

TEST_CASE("rename and move", "[fs]")
{
    TestImage image(L"rename.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"Folder").c_str(), nullptr));
    REQUIRE(write_file(d / L"a.txt", "A"));
    REQUIRE(write_file(d / L"b.txt", "B"));

    CHECK_FALSE(MoveFileW((d / L"a.txt").c_str(), (d / L"b.txt").c_str()));
    CHECK(GetLastError() == ERROR_ALREADY_EXISTS);
    CHECK(read_file(d / L"b.txt") == "B");

    CHECK(MoveFileW((d / L"a.txt").c_str(), (d / L"Folder\\New.txt").c_str()));
    CHECK_FALSE(exists(d / L"a.txt"));
    CHECK(read_file(d / L"Folder\\New.txt") == "A");

    CHECK(MoveFileW((d / L"Folder").c_str(), (d / L"Other").c_str()));
    CHECK(list(d.root) == std::vector<std::wstring>{ L"Other", L"b.txt", L"lost+found" });
}

TEST_CASE("names with accents, other alphabets and spaces", "[fs]")
{
    TestImage image(L"names.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    const std::wstring names[] = { L"a\u00e7\u00e3o.txt", L"\u65e5\u672c\u8a9e", L"with space" };
    for (const auto& name : names) {
        REQUIRE(write_file(d / name, "x"));
        CHECK(read_file(d / name) == "x");
    }
    auto all = list(d.root);
    for (const auto& name : names)
        CHECK(std::count(all.begin(), all.end(), name) == 1);
}

TEST_CASE("Linux permissions and hidden files become attributes", "[fs]")
{
    TestImage image(L"attrs.img", [] {
        img_write("/img/normal", "x");
        img_write("/img/locked", "x");
        img_write("/img/.hidden", "x");
        ext4_mode_set("/img/normal", 0644);
        ext4_mode_set("/img/locked", 0444);
        ext4_mode_set("/img/.hidden", 0644);
    });
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(GetFileAttributesW((d / L"normal").c_str()) == FILE_ATTRIBUTE_NORMAL);
    CHECK(GetFileAttributesW((d / L"locked").c_str()) == FILE_ATTRIBUTE_READONLY);
    CHECK(GetFileAttributesW((d / L".hidden").c_str()) == FILE_ATTRIBUTE_HIDDEN);
    CHECK(GetFileAttributesW((d / L"lost+found").c_str()) == FILE_ATTRIBUTE_DIRECTORY);
    CHECK_FALSE(write_file(d / L"locked", "changed", OPEN_ALWAYS));
    CHECK(read_file(d / L"locked") == "x");
}

TEST_CASE("new files belong to the owner of their folder", "[fs]")
{
    TestImage image(L"owner.img", [] {
        REQUIRE(ext4_dir_mk("/img/home") == EOK);
        ext4_owner_set("/img/home", 1000, 1001);
        ext4_mode_set("/img/home", 02755);
    });
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        REQUIRE(write_file(d / L"home\\f", "x"));
        REQUIRE(CreateDirectoryW((d / L"home\\d").c_str(), nullptr));
    }
    image.edit([] {
        uint32_t uid = 0, gid = 0, mode = 0;
        CHECK(ext4_owner_get("/img/home/f", &uid, &gid) == EOK);
        CHECK(uid == 1000);
        CHECK(gid == 1001);
        CHECK(ext4_mode_get("/img/home/f", &mode) == EOK);
        CHECK((mode & 07777) == 0644);
        CHECK(ext4_mode_get("/img/home/d", &mode) == EOK);
        CHECK((mode & 07777) == 02755);
    });
}

TEST_CASE("file times: now when created, and any time that is set", "[fs]")
{
    TestImage image(L"times.img");
    const uint64_t second = 10000000ULL;
    auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    FILETIME created, accessed, written, now;
    const uint64_t want = ext4windows::posix_to_windows_filetime(1000000000);
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        REQUIRE(write_file(d / L"a.txt", "x"));
        GetSystemTimeAsFileTime(&now);
        HANDLE h = CreateFileW((d / L"a.txt").c_str(), GENERIC_READ | FILE_WRITE_ATTRIBUTES, 0,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        REQUIRE(GetFileTime(h, &created, &accessed, &written));
        CHECK(ticks(now) - ticks(written) < 60 * second);
        CHECK(ticks(now) - ticks(created) < 60 * second);
        FILETIME set = { static_cast<DWORD>(want), static_cast<DWORD>(want >> 32) };
        CHECK(SetFileTime(h, &set, &set, &set));
        CloseHandle(h);
    }
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    WIN32_FILE_ATTRIBUTE_DATA info;
    REQUIRE(GetFileAttributesExW((d / L"a.txt").c_str(), GetFileExInfoStandard, &info));
    CHECK(ticks(info.ftLastWriteTime) == want);
    CHECK(ticks(info.ftLastAccessTime) == want);
    CHECK(ticks(info.ftCreationTime) == want);
}

TEST_CASE("the drive shows label, type and free space", "[fs]")
{
    TestImage image(L"volume.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    wchar_t label[64] = {}, type[16] = {};
    DWORD flags = 0;
    REQUIRE(GetVolumeInformationW(d.root.c_str(), label, 64, nullptr, nullptr, &flags, type, 16));
    CHECK(std::wstring(label) == L"TESTE");
    CHECK(std::wstring(type) == L"ext4");
    CHECK((flags & FILE_READ_ONLY_VOLUME) == 0);
    ULARGE_INTEGER available, total, free;
    REQUIRE(GetDiskFreeSpaceExW(d.root.c_str(), &available, &total, &free));
    CHECK(total.QuadPart > 20ull * 1024 * 1024);
    CHECK(total.QuadPart <= 32ull * 1024 * 1024);
    CHECK(free.QuadPart < total.QuadPart);
    CHECK(free.QuadPart > 0);
}

TEST_CASE("a read-only drive refuses changes and leaves the image untouched", "[fs]")
{
    TestImage image(L"readonly.img", [] {
        img_write("/img/a.txt", "original");
    });
    const std::vector<char> before = image.bytes();
    {
        Drive d(image, true);
        REQUIRE(d.status == STATUS_SUCCESS);
        CHECK(read_file(d / L"a.txt") == "original");
        CHECK_FALSE(write_file(d / L"a.txt", "changed"));
        CHECK_FALSE(write_file(d / L"new.txt", "new"));
        CHECK_FALSE(CreateDirectoryW((d / L"dir").c_str(), nullptr));
        CHECK_FALSE(DeleteFileW((d / L"a.txt").c_str()));
        CHECK_FALSE(MoveFileW((d / L"a.txt").c_str(), (d / L"b.txt").c_str()));
        CHECK(read_file(d / L"a.txt") == "original");
    }
    CHECK(image.bytes() == before);
}

TEST_CASE("two images can be mounted at the same time", "[fs]")
{
    TestImage one(L"one.img"), two(L"two.img");
    Drive a(one, false);
    REQUIRE(a.status == STATUS_SUCCESS);
    Drive b(two, false);
    REQUIRE(b.status == STATUS_SUCCESS);
    CHECK(write_file(a / L"who", "one"));
    CHECK(write_file(b / L"who", "two"));
    CHECK(read_file(a / L"who") == "one");
    CHECK(read_file(b / L"who") == "two");
}

TEST_CASE("a file that is not ext4 is refused", "[fs]")
{
    TestImage image(L"broken.img");
    std::vector<char> zeros(4096);
    image.poke(0, zeros.data(), zeros.size());
    CHECK(Drive(image, true).status != STATUS_SUCCESS);
    CHECK(Drive(image, false).status != STATUS_SUCCESS);
}

TEST_CASE("a drive letter in use is refused and the image stays usable", "[fs]")
{
    TestImage image(L"busy.img");
    UsedLetter used;
    CHECK(Drive(image, false, used.letter).status == STATUS_OBJECT_NAME_COLLISION);
    CHECK(Drive(image, false).status == STATUS_SUCCESS);
}

TEST_CASE("a disk that needs Linux recovery only mounts read-only", "[fs]")
{
    TestImage image(L"orphan.img");
    const uint32_t inode = 12;
    image.poke(1024 + 0xE8, &inode, sizeof(inode));   // s_last_orphan
    CHECK(Drive(image, false).status == EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED);
    CHECK(Drive(image, true).status == STATUS_SUCCESS);
}

// ============================================================
//  Bugs that were fixed and must not come back
// ============================================================

// Windows reads a big folder in several calls. Every name must come back.
// Whether names go missing depends on their length, so try several.
TEST_CASE("a folder with many files is listed completely", "[fs]")
{
    const int count = 500;
    const int lengths[] = { 21, 41, 86 };
    TestImage image(L"many.img", [&] {
        for (int length : lengths) {
            const std::string dir = "/img/" + std::to_string(length);
            REQUIRE(ext4_dir_mk(dir.c_str()) == EOK);
            for (int i = 1000; i < 1000 + count; i++)
                img_write((dir + "/" + std::to_string(i) + std::string(length, 'x')).c_str(), "x");
        }
    });
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    for (int length : lengths)
        CHECK(list(d / std::to_wstring(length)).size() == count);
}

// Like deleting a folder in Explorer: names disappear between two calls
TEST_CASE("files deleted while listing do not cut the list short", "[fs]")
{
    const int count = 500;
    TestImage image(L"shrinking.img", [&] {
        for (int i = 1000; i < 1000 + count; i++)
            img_write(("/img/" + std::to_string(i) + std::string(40, 'x')).c_str(), "x");
    });
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW((d / L"*").c_str(), &found);
    REQUIRE(search != INVALID_HANDLE_VALUE);
    int deleted = 0;
    do {
        if (found.cFileName[0] == L'1')
            deleted += DeleteFileW((d / found.cFileName).c_str()) != FALSE;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    CHECK(deleted == count);
}

// Many programs save by writing a temporary file and moving it over the old one
TEST_CASE("a file can be moved over another one", "[fs]")
{
    TestImage image(L"replace.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.txt", "new"));
    REQUIRE(write_file(d / L"b.txt", "old"));
    CHECK(MoveFileExW((d / L"a.txt").c_str(), (d / L"b.txt").c_str(), MOVEFILE_REPLACE_EXISTING));
    CHECK(read_file(d / L"b.txt") == "new");
    CHECK_FALSE(exists(d / L"a.txt"));
    CHECK(list(d / L"").size() == 2);   // b.txt and lost+found: nothing left aside

    // Without asking to replace, and with folders, it is refused
    REQUIRE(write_file(d / L"c.txt", "c"));
    REQUIRE(CreateDirectoryW((d / L"dir").c_str(), nullptr));
    CHECK_FALSE(MoveFileExW((d / L"c.txt").c_str(), (d / L"b.txt").c_str(), 0));
    CHECK_FALSE(MoveFileExW((d / L"c.txt").c_str(), (d / L"dir").c_str(), MOVEFILE_REPLACE_EXISTING));
    CHECK_FALSE(MoveFileExW((d / L"dir").c_str(), (d / L"c.txt").c_str(), MOVEFILE_REPLACE_EXISTING));
    CHECK(read_file(d / L"b.txt") == "new");
    CHECK(read_file(d / L"c.txt") == "c");
}

TEST_CASE("creating a new file never erases one with the same name", "[fs]")
{
    TestImage image(L"createnew.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.txt", "precious"));
    CHECK_FALSE(write_file(d / L"a.txt", "", CREATE_NEW));
    CHECK(read_file(d / L"a.txt") == "precious");
}

TEST_CASE("creating a folder that exists is refused", "[fs]")
{
    TestImage image(L"mkdir.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"a").c_str(), nullptr));
    CHECK_FALSE(CreateDirectoryW((d / L"a").c_str(), nullptr));
}

TEST_CASE("growing a file adds zeros, not old data", "[fs]")
{
    TestImage image(L"grow.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.txt", "secret"));
    for (LONG size : { 3, 6 }) {
        HANDLE h = CreateFileW((d / L"a.txt").c_str(), GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        SetFilePointer(h, size, nullptr, FILE_BEGIN);
        REQUIRE(SetEndOfFile(h));
        CloseHandle(h);
    }
    CHECK(read_file(d / L"a.txt") == std::string("sec\0\0\0", 6));
}

TEST_CASE("growing by many blocks and writing past the end leave zeros", "[fs]")
{
    TestImage image(L"grow2.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(write_file(d / L"a.txt", std::string(10000, 'x')));
    HANDLE h = CreateFileW((d / L"a.txt").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    SetFilePointer(h, 5000, nullptr, FILE_BEGIN);
    CHECK(SetEndOfFile(h));
    SetFilePointer(h, 20000, nullptr, FILE_BEGIN);
    DWORD done = 0;
    CHECK(WriteFile(h, "end", 3, &done, nullptr));
    CloseHandle(h);
    CHECK(read_file(d / L"a.txt") == std::string(5000, 'x') + std::string(15000, '\0') + "end");
}

// --- Symbolic links ---

static void img_link(const char* path, const std::string& target)
{
    REQUIRE(ext4_fsymlink(target.c_str(), path) == EOK);
}

static DWORD attributes(const std::wstring& path) { return GetFileAttributesW(path.c_str()); }

// "/img/home/docs/a.txt" says "text" and "/img/home/docs/sub" is a folder
static void img_docs()
{
    REQUIRE(ext4_dir_mk("/img/home") == EOK);
    REQUIRE(ext4_dir_mk("/img/home/docs") == EOK);
    REQUIRE(ext4_dir_mk("/img/home/docs/sub") == EOK);
    img_write("/img/home/docs/a.txt", "text");
}

TEST_CASE("a link to a file opens the file", "[fs][links]")
{
    const std::string long_name(100, 'n');   // longer names are stored elsewhere
    TestImage image(L"links.img", [&] {
        img_docs();
        img_write(("/img/" + long_name).c_str(), "long");
        img_write("/img/home/caf\xC3\xA9", "accent");
        img_link("/img/home/docs/relative", "a.txt");
        img_link("/img/home/up", "../home/docs/a.txt");
        img_link("/img/absolute", "/home/docs/a.txt");
        img_link("/img/dots", "./home/./docs//a.txt");
        img_link("/img/above", "../../../home/docs/a.txt");   // the root has no parent
        img_link("/img/chain", "home/up");
        img_link("/img/long", long_name);
        img_link("/img/accent", "home/caf\xC3\xA9");
    });
    for (bool read_only : { true, false }) {
        Drive d(image, read_only);
        REQUIRE(d.status == STATUS_SUCCESS);
        for (const wchar_t* name : { L"home\\docs\\relative", L"home\\up", L"absolute",
                                     L"dots", L"above", L"chain" }) {
            CAPTURE(name, read_only);
            CHECK(read_file(d / name) == "text");
            CHECK(attributes(d / name) == FILE_ATTRIBUTE_REPARSE_POINT);
        }
        CHECK(read_file(d / L"long") == "long");
        CHECK(read_file(d / L"accent") == "accent");
        CHECK(std::filesystem::read_symlink(d / L"absolute") == L"\\home\\docs\\a.txt");
    }
}

TEST_CASE("a link to a folder works as a folder", "[fs][links]")
{
    TestImage image(L"folderlinks.img", [] {
        img_docs();
        img_link("/img/docs", "home/docs");
        img_link("/img/again", "/docs");
        img_link("/img/home/root", "/");
        img_link("/img/home/docs/here", ".");
        img_link("/img/through", "docs/a.txt");
        // Linux goes to the real folder first, and only then to its parent
        img_link("/img/parent", "docs/../docs/a.txt");
    });
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    for (const wchar_t* name : { L"docs", L"again", L"home\\root", L"home\\docs\\here" }) {
        CAPTURE(name);
        CHECK(attributes(d / name) ==
              (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    }
    CHECK(list(d / L"docs") == std::vector<std::wstring>{ L"a.txt", L"here", L"sub" });
    CHECK(list(d / L"again").size() == 3);
    CHECK(list(d / L"home\\root").size() == list(d.root).size());
    CHECK(read_file(d / L"docs\\a.txt") == "text");
    CHECK(read_file(d / L"home\\docs\\here\\here\\a.txt") == "text");
    CHECK(read_file(d / L"home\\root\\docs\\a.txt") == "text");
    CHECK(read_file(d / L"through") == "text");
    CHECK(read_file(d / L"parent") == "text");
    CHECK_FALSE(exists(d / L"docs\\missing"));

    // Everything done inside happens in the real folder
    CHECK(write_file(d / L"docs\\new.txt", "new"));
    CHECK(read_file(d / L"home\\docs\\new.txt") == "new");
    CHECK(MoveFileW((d / L"docs\\new.txt").c_str(), (d / L"again\\sub\\moved.txt").c_str()));
    CHECK(read_file(d / L"home\\docs\\sub\\moved.txt") == "new");
    CHECK(CreateDirectoryW((d / L"docs\\made").c_str(), nullptr));
    CHECK(attributes(d / L"home\\docs\\made") == FILE_ATTRIBUTE_DIRECTORY);
}

TEST_CASE("writing to a link changes the file it points to", "[fs][links]")
{
    TestImage image(L"writelink.img", [] {
        img_docs();
        img_link("/img/link", "home/docs/a.txt");
    });
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(write_file(d / L"link", "changed"));
    CHECK(write_file(d / L"link", "+more", OPEN_ALWAYS));
    CHECK(read_file(d / L"home\\docs\\a.txt") == "changed+more");
    CHECK((attributes(d / L"link") & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
}

TEST_CASE("broken links are listed but do not open", "[fs][links]")
{
    TestImage image(L"broken.img", [] {
        img_docs();
        img_link("/img/gone", "nothing/here");
        img_link("/img/self", "self");
        img_link("/img/one", "two/x");
        img_link("/img/two", "one/x");
    });
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(list(d.root).size() == 6);   // these, "home" and "lost+found"
    for (const wchar_t* name : { L"gone", L"self", L"one", L"two" }) {
        CAPTURE(name);
        CHECK(attributes(d / name) == FILE_ATTRIBUTE_REPARSE_POINT);
        CHECK(read_file(d / name) == "<cannot open>");
    }
}

TEST_CASE("deleting or moving a link leaves the target alone", "[fs][links]")
{
    const std::string long_target = "/home/docs/" + std::string(30, '.') + "/../a.txt" +
                                    std::string(40, 'x');
    TestImage image(L"deletelink.img", [&] {
        img_docs();
        REQUIRE(ext4_dir_mk("/img/trash") == EOK);
        img_link("/img/trash/file", "../home/docs/a.txt");
        img_link("/img/trash/folder", "/home/docs");
        img_link("/img/trash/long", long_target);
        img_link("/img/file", "home/docs/a.txt");
        img_link("/img/folder", "home/docs");
        img_link("/img/old", "/home/docs/a.txt");
        img_link("/img/replaced", "/home/docs/a.txt");
        img_write("/img/plain", "plain");
    });
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        CHECK(DeleteFileW((d / L"file").c_str()));
        CHECK(RemoveDirectoryW((d / L"folder").c_str()));
        CHECK(MoveFileW((d / L"old").c_str(), (d / L"new").c_str()));
        CHECK(MoveFileExW((d / L"plain").c_str(), (d / L"replaced").c_str(),
                          MOVEFILE_REPLACE_EXISTING));
        std::error_code error;
        CHECK(std::filesystem::remove_all(d / L"trash", error) == 4);
        CHECK_FALSE(error);
    }
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(list(d.root) ==
          std::vector<std::wstring>{ L"home", L"lost+found", L"new", L"replaced" });
    CHECK(read_file(d / L"home\\docs\\a.txt") == "text");
    CHECK(exists(d / L"home\\docs\\sub"));
    CHECK(read_file(d / L"new") == "text");
    CHECK(read_file(d / L"replaced") == "plain");
}

// lwext4 takes the text of such a link for block numbers and would free them
TEST_CASE("a link with a block of attributes opens but is not deleted", "[fs][links]")
{
    const std::string value(2000, 'v');
    TestImage image(L"attrlink.img", [&] {
        img_docs();
        img_link("/img/link", "home/docs/a.txt");
        REQUIRE(ext4_setxattr("/img/link", "trusted.big", 11, value.data(), value.size()) == EOK);
        img_write("/img/plain", "plain");
    });
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(read_file(d / L"link") == "text");
    CHECK_FALSE(DeleteFileW((d / L"link").c_str()));
    CHECK(GetLastError() == ERROR_ACCESS_DENIED);
    CHECK_FALSE(MoveFileExW((d / L"plain").c_str(), (d / L"link").c_str(),
                            MOVEFILE_REPLACE_EXISTING));
    CHECK(read_file(d / L"link") == "text");
    CHECK(read_file(d / L"plain") == "plain");
}

// After a power cut, or while Linux still uses the disk, the last changes are
// only in the journal. Reading needs them, but read-only must not write them.
// Programs such as Python's rmtree got "file not found" from an empty folder
TEST_CASE("an empty folder can be listed", "[fs]")
{
    TestImage image(L"empty.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"empty").c_str(), nullptr));

    WIN32_FIND_DATAW found = {};
    HANDLE h = FindFirstFileW((d / L"empty\\*").c_str(), &found);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    CHECK(std::wstring(found.cFileName) == L".");
    CHECK((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    REQUIRE(FindNextFileW(h, &found));
    CHECK(std::wstring(found.cFileName) == L"..");
    CHECK_FALSE(FindNextFileW(h, &found));
    FindClose(h);
}

namespace {

uint32_t big_endian(const char* at)
{
    uint32_t value;
    std::memcpy(&value, at, 4);
    return _byteswap_ulong(value);
}

void big_endian(char* at, uint32_t value)
{
    value = _byteswap_ulong(value);
    std::memcpy(at, &value, 4);
}

// The checksum of a block whose own 4 bytes of checksum count as zero
uint32_t checksum_without(uint32_t seed, std::vector<char> block, size_t at)
{
    std::memset(&block[at], 0, 4);
    return ext4_crc32c(seed, block.data(), static_cast<uint32_t>(block.size()));
}

// Linux puts checksums in the journal of any disk that has them elsewhere.
// It does so when it mounts the disk, which lwext4 never does by itself.
// Returns where each block of the journal is in the image, in bytes.
std::vector<size_t> add_journal_checksums(const TestImage& image)
{
    std::vector<size_t> blocks;
    image.edit([&] {
        ext4_sblock* sb = nullptr;
        REQUIRE(ext4_get_sblock("/img/", &sb) == EOK);
        auto* fs = reinterpret_cast<ext4_fs*>(reinterpret_cast<char*>(sb) - offsetof(ext4_fs, sb));
        ext4_inode_ref journal;
        REQUIRE(ext4_fs_get_inode_ref(fs, 8, &journal) == EOK);   // always inode 8
        const size_t size = ext4_sb_get_block_size(sb);
        for (uint32_t i = 0; i < ext4_inode_get_size(sb, journal.inode) / size; i++) {
            ext4_fsblk_t block = 0;
            REQUIRE(ext4_fs_get_inode_dblk_idx(&journal, i, &block, false) == EOK);
            blocks.push_back(static_cast<size_t>(block) * size);
        }
        ext4_fs_put_inode_ref(&journal);
    });
    std::vector<char> disk = image.bytes();
    char* sb = &disk[blocks[0]];
    REQUIRE(big_endian(sb) == 0xC03B3998);
    big_endian(sb + 40, 0x12);   // 64 bit block numbers, checksums version 3
    sb[80] = 4;                  // crc32c
    big_endian(sb + 252, 0);
    big_endian(sb + 252, ext4_crc32c(~0u, sb, 1024));
    image.poke(static_cast<long>(blocks[0]), sb, 1024);
    return blocks;
}

// Reads the journal as Linux does and refuses what Linux would refuse.
// Returns the newest copy of each block it holds.
// Docs: https://www.kernel.org/doc/html/latest/filesystems/ext4/journal.html
std::map<uint64_t, std::vector<char>> read_journal(
    const std::vector<char>& disk, const std::vector<size_t>& journal)
{
    const char* sb = &disk[journal[0]];
    const uint32_t size = big_endian(sb + 12), length = big_endian(sb + 16), first = big_endian(sb + 20);
    uint32_t id = big_endian(sb + 24), at = big_endian(sb + 28);
    const uint32_t seed = ext4_crc32c(~0u, sb + 48, 16);
    auto block = [&](uint32_t n) {
        const char* start = &disk[journal[n]];
        return std::vector<char>(start, start + size);
    };
    auto next = [&] { at = at + 1 < length ? at + 1 : first; };

    std::map<uint64_t, std::vector<char>> newest;
    std::map<uint64_t, std::vector<char>> waiting;   // no commit block yet
    while (at != 0) {
        const std::vector<char> b = block(at);
        if (big_endian(&b[0]) != 0xC03B3998 || big_endian(&b[8]) != id)
            break;
        const uint32_t type = big_endian(&b[4]);
        if (type == 2) {   // the transaction is complete
            REQUIRE(big_endian(&b[16]) == checksum_without(seed, b, 16));
            for (auto& [number, data] : waiting)
                newest[number] = data;
            waiting.clear();
            id++;
        } else {
            REQUIRE(big_endian(&b[size - 4]) == checksum_without(seed, b, size - 4));
        }
        if (type == 5) {   // these blocks must not come back
            for (size_t i = 16; i < big_endian(&b[12]); i += 8)
                newest.erase(uint64_t(big_endian(&b[i])) << 32 | big_endian(&b[i + 4]));
        }
        uint32_t flags = type == 1 ? 0 : 8;
        for (size_t tag = 12; !(flags & 8); tag += flags & 2 ? 16 : 32) {
            flags = big_endian(&b[tag + 4]);
            next();
            std::vector<char> data = block(at);
            char id_bytes[4];
            big_endian(id_bytes, id);
            REQUIRE(big_endian(&b[tag + 12]) ==
                    ext4_crc32c(ext4_crc32c(seed, id_bytes, 4), data.data(), size));
            if (flags & 1)     // the block began like a journal block
                big_endian(&data[0], 0xC03B3998);
            waiting[uint64_t(big_endian(&b[tag + 8])) << 32 | big_endian(&b[tag])] = data;
        }
        next();
    }
    return newest;
}

} // namespace

// The journal keeps copies of blocks that describe files. When such a block is
// freed and used again for the content of a file, a replay after a crash must
// not put the old copy back.
TEST_CASE("replaying the journal does not damage files written later", "[fs]")
{
    TestImage image(L"replay.img");
    const bool checksums = GENERATE(false, true);
    const auto journal = checksums ? add_journal_checksums(image) : std::vector<size_t>();
    std::map<std::wstring, std::string> files;   // what the disk must have
    std::mt19937 random(1);                      // the same numbers every time
    auto upto = [&](size_t n) { return static_cast<size_t>(random()) % n; };

    const std::vector<char> empty = image.bytes();
    size_t replayed = 0;
    auto damaged = [&](std::vector<char> disk) {
        if (checksums) {
            // Undo what the journal has a copy of, as if only the copy had
            // reached the disk.
            const auto copies = read_journal(disk, journal);
            const uint32_t size = big_endian(&disk[journal[0] + 12]);
            for (const auto& [number, data] : copies)
                if (number != 0)   // says that there is a journal to replay
                    std::memcpy(&disk[size_t(number) * size], &empty[size_t(number) * size], size);
            replayed += copies.size();
        }
        TestImage copy(L"replayed.img");
        copy.poke(0, disk.data(), disk.size());
        int count = 0;
        for (const bool read_only : { true, false }) {   // the journal is replayed in both
            Drive d(copy, read_only);
            REQUIRE(d.status == STATUS_SUCCESS);
            for (const auto& [name, content] : files)
                count += read_file(d / name) != content;
            if (read_only) {
                const bool untouched = copy.bytes() == disk;
                CHECK(untouched);
            }
        }
        return count;
    };

    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    for (int i = 1; i <= 1200; i++) {
        // Adding to one of several files in turn leaves them in many pieces.
        // The list of the pieces then needs a block of its own.
        const std::wstring name = L"file" + std::to_wstring(upto(40));
        if (upto(5) == 0) {
            files.erase(name);
            DeleteFileW((d / name).c_str());
        } else {
            const std::string more(1 + upto(40'000), static_cast<char>('a' + upto(26)));
            REQUIRE(write_file(d / name, more, OPEN_ALWAYS));
            files[name] += more;
        }
        if (i % 200 == 0) {
            CAPTURE(i);
            CHECK(damaged(image.bytes()) == 0);   // as if the computer stopped here
        }
    }
    if (checksums)
        CHECK(replayed > 20);   // the journal was really needed
}

// Without a journal nothing protects the disk from a crash in the middle
TEST_CASE("a disk whose journal cannot be read is not written", "[fs]")
{
    TestImage image(L"nojournal.img");
    const auto journal = add_journal_checksums(image);
    const std::vector<char> zeros(4096, 0);
    image.poke(static_cast<long>(journal[0]), zeros.data(), zeros.size());

    CHECK(Drive(image, false).status == EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED);
    CHECK(Drive(image, true).status == STATUS_SUCCESS);   // reading is fine
}

// Each time a disk is mounted, its journal is written from the beginning, over
// the records of the time before. What is left of those must not be replayed.
TEST_CASE("the journal of an earlier mount is never replayed", "[fs]")
{
    TestImage image(L"sessions.img");
    if (GENERATE(false, true))
        add_journal_checksums(image);
    auto write = [](const Drive& d, const wchar_t* name, int count) {
        for (int i = 0; i < count; i++)
            REQUIRE(write_file(d / (name + std::to_wstring(i)), "text"));
    };
    REQUIRE(Drive(image, false).status == STATUS_SUCCESS);   // a new disk counts differently
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        write(d, L"first", 20);
    }
    std::vector<char> crashed;
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        write(d, L"later", 10);    // the same steps, but only half of them
        crashed = image.bytes();   // the computer stops here
    }
    image.poke(0, crashed.data(), crashed.size());

    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(list(d.root).size() == 31);   // and "lost+found"
    for (int i = 0; i < 10; i++)
        CHECK(read_file(d / (L"later" + std::to_wstring(i))) == "text");
}

// Windows and the antivirus ask for one file by its name all the time. Listing
// the whole folder to answer made big folders slower with every new file.
TEST_CASE("one file is found without listing its folder", "[fs]")
{
    TestImage image(L"find.img");
    Drive d(image, false);
    REQUIRE(d.status == STATUS_SUCCESS);
    REQUIRE(CreateDirectoryW((d / L"big").c_str(), nullptr));
    for (int i = 0; i < 1000; i++)
        REQUIRE(write_file(d / (L"big\\" + std::to_wstring(i)), "text"));

    WIN32_FIND_DATAW data = {};
    auto find = [&](const wchar_t* name) {
        const HANDLE h = FindFirstFileW((d / name).c_str(), &data);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        FindClose(h);
        return true;
    };

    REQUIRE(find(L"big\\7"));
    CHECK(std::wstring(data.cFileName) == L"7");
    CHECK(data.nFileSizeLow == 4);
    REQUIRE(find(L"big"));
    CHECK((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    const bool found = find(L"big\\missing");
    const DWORD error = GetLastError();   // before Catch2 writes anything
    CHECK_FALSE(found);
    CHECK(error == ERROR_FILE_NOT_FOUND);
    REQUIRE(find(L"big\\99?"));   // a pattern still goes through the list
    CHECK(std::wstring(data.cFileName) == L"99");

    // 200 questions must take less time than listing the folder 20 times
    auto now = [] { return std::chrono::steady_clock::now(); };
    auto start = now();
    for (int i = 0; i < 4; i++)
        REQUIRE(list(d / L"big").size() == 1000);
    const auto one_list = (now() - start) / 4;
    start = now();
    for (int i = 0; i < 200; i++)
        REQUIRE(find((L"big\\" + std::to_wstring(i)).c_str()));
    const auto questions = now() - start;
    INFO("one list: " << one_list.count() / 1000 << " us, 200 questions: " << questions.count() / 1000 << " us");
    CHECK(questions < one_list * 20);
}

TEST_CASE("a full disk says so and keeps working", "[fs]")
{
    TestImage image(L"full.img");
    const std::string big(1024 * 1024, 'b');
    {
        Drive d(image, false);
        REQUIRE(d.status == STATUS_SUCCESS);
        REQUIRE(write_file(d / L"before.txt", "before"));
        int count = 0;
        while (count < 100 && write_file(d / (L"big" + std::to_wstring(count)), big))
            count++;
        CHECK(GetLastError() == ERROR_DISK_FULL);
        CHECK(count > 10);
        CHECK(count < 32);

        // With space again, a new file reaches the disk without waiting for
        // the drive to be unmounted
        REQUIRE(DeleteFileW((d / L"big0").c_str()));
        REQUIRE(write_file(d / L"after.txt", "written after the disk was full"));
        const std::vector<char> disk = image.bytes();
        const std::string text = "written after the disk was full";
        CHECK(std::search(disk.begin(), disk.end(), text.begin(), text.end()) != disk.end());
    }
    Drive d(image, true);
    REQUIRE(d.status == STATUS_SUCCESS);
    CHECK(read_file(d / L"before.txt") == "before");
    CHECK(read_file(d / L"big1") == big);
    CHECK(read_file(d / L"after.txt") == "written after the disk was full");
}

TEST_CASE("read-only shows what is in the journal and writes nothing", "[fs]")
{
    TestImage image(L"journal.img", [] { img_write("/img/old.txt", "old"); });
    std::vector<char> unplugged;
    image.edit([&] {
        REQUIRE(ext4_journal_start("/img/") == EOK);
        for (int i = 0; i < 20; i++)
            img_write(("/img/late" + std::to_string(i)).c_str(), "late");
        unplugged = image.bytes();
        REQUIRE(ext4_journal_stop("/img/") == EOK);
    });
    image.poke(0, unplugged.data(), unplugged.size());

    for (bool partition : { false, true }) {
        CAPTURE(partition);
        {
            Drive d(image, true, 0, partition);
            REQUIRE(d.status == STATUS_SUCCESS);
            CHECK(read_file(d / L"old.txt") == "old");
            for (int i = 0; i < 20; i++)
                CHECK(read_file(d / (L"late" + std::to_wstring(i))) == "late");
            CHECK_FALSE(exists(d / L"desktop.ini"));
            CHECK(list(d.root).size() == 22);   // these and "lost+found"
        }
        const bool same = image.bytes() == unplugged;   // too long to print
        CHECK(same);
    }

    // Allowing writes finishes the work on the disk
    CHECK(read_file(Drive(image, false) / L"late19") == "late");
    const bool changed = image.bytes() != unplugged;
    CHECK(changed);
}
