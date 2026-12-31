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

#pragma once

// Builds a small ext4 image in the temp folder and deletes it at the end of
// the test, so tests need no file from the developer's machine.

#include <windows.h>
#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "blockdev_file.hpp"
#include "utils.hpp"

extern "C" {
#include <ext4.h>
#include <ext4_fs.h>
#include <ext4_mkfs.h>
}

class TestImage {
public:
    std::wstring path;

    // `fill` can add files with lwext4 calls. The root is "/img/".
    explicit TestImage(const wchar_t* name, std::function<void()> fill = nullptr,
                       bool journal = true)
    {
        try {
            build(name, fill, journal);
        } catch (...) {   // the destructor does not run for a failed constructor
            remove();
            throw;
        }
    }
    ~TestImage() { remove(); }
    TestImage(const TestImage&) = delete;
    TestImage& operator=(const TestImage&) = delete;

    ext4_blockdev* open(bool read_only = false) const
    {
        return create_file_blockdev(ext4windows::wide_to_utf8(path.c_str()).c_str(), read_only);
    }

    void edit(const std::function<void()>& change) const
    {
        ext4_blockdev* dev = open();
        REQUIRE(ext4_device_register(dev, "img") == EOK);
        REQUIRE(ext4_mount("img", "/img/", false) == EOK);
        change();
        CHECK(ext4_umount("/img/") == EOK);
        ext4_device_unregister("img");
        destroy_file_blockdev(dev);
    }

    std::vector<char> bytes() const
    {
        std::vector<char> data(32 * 1024 * 1024);
        FILE* f = _wfopen(path.c_str(), L"rb");
        REQUIRE(f != nullptr);
        size_t got = fread(data.data(), 1, data.size(), f);
        fclose(f);
        REQUIRE(got == data.size());
        return data;
    }

    // Change raw bytes, to imitate a damaged or unusual disk
    void poke(long offset, const void* data, size_t size) const
    {
        FILE* f = _wfopen(path.c_str(), L"r+b");
        REQUIRE(f != nullptr);
        fseek(f, offset, SEEK_SET);
        fwrite(data, 1, size, f);
        fclose(f);
    }

private:
    void build(const wchar_t* name, const std::function<void()>& fill, bool journal)
    {
        wchar_t temp[MAX_PATH] = {};
        REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
        path = std::wstring(temp) + L"ext4w_" + std::to_wstring(GetCurrentProcessId()) +
               L"_" + name;

        const uint64_t size = 32ull * 1024 * 1024;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        LARGE_INTEGER end;
        end.QuadPart = static_cast<LONGLONG>(size);
        BOOL sized = SetFilePointerEx(h, end, nullptr, FILE_BEGIN) && SetEndOfFile(h);
        CloseHandle(h);
        REQUIRE(sized);

        ext4_blockdev* dev = open();
        ext4_fs fs = {};
        ext4_mkfs_info info = {};
        info.len = size;
        info.block_size = 4096;
        // One group of exactly the image size. With the default (128 MB)
        // lwext4 counts free space past the end of a smaller image.
        info.blocks_per_group = static_cast<uint32_t>(size / 4096);
        info.journal = journal;
        info.label = "TESTE";
        int rc = ext4_mkfs(&fs, dev, &info, F_SET_EXT4);
        destroy_file_blockdev(dev);
        REQUIRE(rc == EOK);
        if (fill)
            edit(fill);
    }

    // Set EXT4W_KEEP_IMAGES to keep the images and check them with e2fsck
    void remove() const
    {
        if (!GetEnvironmentVariableW(L"EXT4W_KEEP_IMAGES", nullptr, 0))
            DeleteFileW(path.c_str());
    }
};

inline void img_write(const char* path, const std::string& text)
{
    ext4_file f = {};
    REQUIRE(ext4_fopen(&f, path, "wb") == EOK);
    size_t done = 0;
    CHECK(ext4_fwrite(&f, text.data(), text.size(), &done) == EOK);
    CHECK(done == text.size());
    ext4_fclose(&f);
}

inline wchar_t free_drive_letter()
{
    DWORD used = GetLogicalDrives();
    for (wchar_t letter = L'Z'; letter >= L'D'; letter--)
        if (!(used & (1u << (letter - L'A'))))
            return letter;
    FAIL("no free drive letter");
    return 0;
}

// A drive letter that another program uses: a second name for a folder
class UsedLetter {
public:
    const wchar_t letter = free_drive_letter();
    UsedLetter()
    {
        wchar_t temp[MAX_PATH] = {};
        REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
        folder_ = temp;
        REQUIRE(DefineDosDeviceW(0, name_, folder_.c_str()));
    }
    ~UsedLetter()
    {
        DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, name_, folder_.c_str());
    }
    UsedLetter(const UsedLetter&) = delete;
    UsedLetter& operator=(const UsedLetter&) = delete;

private:
    const wchar_t name_[3] = { letter, L':', 0 };
    std::wstring folder_;
};

inline bool write_file(const std::wstring& path, const std::string& text,
                       DWORD how = CREATE_ALWAYS)
{
    HANDLE h = CreateFileW(path.c_str(), how == OPEN_ALWAYS ? FILE_APPEND_DATA : GENERIC_WRITE,
                           0, nullptr, how, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD done = 0;
    BOOL ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &done, nullptr);
    DWORD err = GetLastError();
    CloseHandle(h);
    SetLastError(err);
    return ok && done == text.size();
}

inline std::string read_file(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return "<cannot open>";
    std::string text;
    char buf[65536];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0)
        text.append(buf, got);
    CloseHandle(h);
    return text;
}

inline bool exists(const std::wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}
