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

#include "partition_scanner.hpp"
#include "debug_log.hpp"
#include "platform.hpp"
#include "utils.hpp"

#include <shellapi.h>
#include <cstdio>
#include <cstring>

// We detect Linux/ext4 partitions by:
// 1. Enumerating physical disks (\\.\PhysicalDrive0, 1, 2, ...)
// 2. Reading each disk's partition table via DeviceIoControl
// 3. Filtering partitions whose type is Linux (MBR type 0x83) or
//    Linux filesystem GUID (GPT type 0FC63DAF-...)
// 4. Skipping partitions that Windows has already mounted (have a drive letter)
//
// Then for each candidate, we try to read the ext4 superblock at offset
// 1024 bytes. If the magic number 0xEF53 matches, it's ext4.

// GPT partition type GUID for Linux filesystem:
// 0FC63DAF-8483-4772-8E79-3D69D8477DE4
static const GUID LINUX_FS_GUID = {
    0x0FC63DAF, 0x8483, 0x4772,
    { 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 }
};

static const GUID LINUX_ROOT_X86_64_GUID = {
    0x4F68BCE3, 0xE8CD, 0x4DB1,
    { 0x96, 0xE7, 0xFB, 0xCA, 0xF9, 0x84, 0xB7, 0x09 }
};

// ext4 superblock magic number at offset 0x38 within the superblock
static const uint16_t EXT4_SUPER_MAGIC = 0xEF53;

using ext4windows::format_size;
using ext4windows::guid_equal;

// Try to read the ext4 superblock from a partition and check the magic number.
// The superblock is at byte offset 1024 from the start of the partition.
bool check_ext4_superblock(const wchar_t* device_path, std::wstring* label)
{
    HANDLE h = CreateFileW(device_path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        dbg("  check_ext4_superblock: cannot open '%ls' (err=%lu)",
            device_path, GetLastError());
        return false;
    }

    // The ext4 superblock starts at byte 1024. We need to read at least
    // up to offset 0x38+2 = 58 bytes into the superblock, so 1024+58 = 1082.
    // But disk reads must be sector-aligned (512 bytes), so read 2 sectors
    // (1024 bytes) starting from offset 0, then read 1 more sector from
    // offset 1024. Actually, just read 4096 bytes from offset 0 to keep
    // it simple — superblock is at bytes 1024..2047 within that.
    uint8_t buf[4096] = {};
    DWORD bytes_read = 0;

    // Seek and read — for raw disk handles, offset must be sector-aligned
    LARGE_INTEGER offset;
    offset.QuadPart = 0;
    SetFilePointerEx(h, offset, nullptr, FILE_BEGIN);

    BOOL ok = ReadFile(h, buf, sizeof(buf), &bytes_read, nullptr);
    CloseHandle(h);

    if (!ok || bytes_read < 2048) {
        dbg("  check_ext4_superblock: read failed for '%ls'", device_path);
        return false;
    }

    // Superblock starts at byte 1024. Magic is at offset 0x38 within the
    // superblock, so absolute offset 1024 + 0x38 = 1080.
    uint16_t magic = 0;
    memcpy(&magic, &buf[1024 + 0x38], 2);

    dbg("  check_ext4_superblock: magic=0x%04X (expected 0x%04X)",
        magic, EXT4_SUPER_MAGIC);

    if (magic == EXT4_SUPER_MAGIC && label) {
        // The name is at offset 0x78: up to 16 bytes of UTF-8, and the zero at
        // the end is missing when it uses all of them.
        // Docs: https://www.kernel.org/doc/html/latest/filesystems/ext4/super.html
        const char* name = reinterpret_cast<const char*>(&buf[1024 + 0x78]);
        wchar_t wide[17] = {};
        MultiByteToWideChar(CP_UTF8, 0, name, static_cast<int>(strnlen(name, 16)), wide, 16);
        *label = wide;
        for (wchar_t& c : *label)
            if (c < L' ')   // a line break would split the list of partitions
                c = L' ';
    }
    return magic == EXT4_SUPER_MAGIC;
}

std::vector<PartitionInfo> find_linux_partitions(const DRIVE_LAYOUT_INFORMATION_EX& layout,
                                                 int disk)
{
    std::vector<PartitionInfo> results;
    for (DWORD i = 0; i < layout.PartitionCount; i++) {
        auto& p = layout.PartitionEntry[i];

        // Skip empty/unused entries
        if (p.PartitionLength.QuadPart == 0)
            continue;

        bool is_linux = false;

        if (layout.PartitionStyle == PARTITION_STYLE_MBR) {
            // MBR: Linux partition type is 0x83
            dbg("  Partition %lu: MBR type=0x%02X size=%llu",
                i, (int)p.Mbr.PartitionType,
                (uint64_t)p.PartitionLength.QuadPart);
            is_linux = (p.Mbr.PartitionType == 0x83);
        } else if (layout.PartitionStyle == PARTITION_STYLE_GPT) {
            // GPT: check for Linux filesystem GUID
            dbg("  Partition %lu: GPT size=%llu",
                i, (uint64_t)p.PartitionLength.QuadPart);
            is_linux =
                guid_equal(p.Gpt.PartitionType, LINUX_FS_GUID) ||
                guid_equal(p.Gpt.PartitionType, LINUX_ROOT_X86_64_GUID);
        }

        if (!is_linux) {
            dbg("  Partition %lu: not Linux, skipping", i);
            continue;
        }

        dbg("  Partition %lu: Linux partition detected!", i);

        // Build the device path for this partition.
        // Windows uses 1-based partition numbers.
        int part_num = p.PartitionNumber;
        if (part_num <= 0)
            part_num = static_cast<int>(i + 1);

        wchar_t part_path[128];
        swprintf(part_path, 128,
            L"\\\\?\\GLOBALROOT\\Device\\Harddisk%d\\Partition%d",
            disk, part_num);

        PartitionInfo info;
        info.device_path = part_path;
        info.size_bytes = static_cast<uint64_t>(p.PartitionLength.QuadPart);
        info.disk_number = disk;
        info.partition_number = part_num;

        wchar_t display[256];
        std::wstring size_str = format_size(info.size_bytes);
        swprintf(display, 256, L"Disk %d, Partition %d (%s)",
            disk, part_num, size_str.c_str());
        info.display_name = display;

        results.push_back(info);
    }
    return results;
}

bool read_disk_layout(const wchar_t* disk_path, std::vector<uint8_t>& buffer)
{
    // DRIVE_LAYOUT_INFORMATION_EX is variable-size, so use a generous buffer
    buffer.assign(16384, 0);
    DWORD returned = 0;

    // Access 0 is enough to ask about a disk and needs no Administrator.
    // Reading its content does.
    HANDLE h = CreateFileW(disk_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    BOOL ok = DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, nullptr, 0, buffer.data(),
                              static_cast<DWORD>(buffer.size()), &returned, nullptr);
    if (!ok)
        dbg("  Could not get partition layout of %ls (err=%lu)", disk_path, GetLastError());
    CloseHandle(h);
#ifdef EXT4W_TEST_INSTANCE
    if (!ok) {   // a file that holds the answer of a disk
        if (FILE* f = _wfopen(disk_path, L"rb")) {
            ok = fread(buffer.data(), 1, buffer.size(), f) >= sizeof(DRIVE_LAYOUT_INFORMATION_EX);
            fclose(f);
        }
    }
#endif
    return ok != FALSE;
}

std::vector<PartitionInfo> scan_ext4_partitions()
{
    std::vector<PartitionInfo> results;

#ifdef EXT4W_TEST_INSTANCE
    // Image files, separated by ';', that stand in for partitions of disk 0.
    // Like real disks, only an Administrator can see them.
    std::wstring images = ext4windows::test_setting(L"EXT4W_TEST_PARTITIONS");
    if (!images.empty()) {
        for (size_t start = 0; ext4windows::is_elevated() && start < images.size();) {
            size_t end = images.find(L';', start);
            if (end == std::wstring::npos)
                end = images.size();
            PartitionInfo info;
            info.device_path = L"\\\\?\\" + images.substr(start, end - start);
            info.disk_number = 0;
            info.partition_number = static_cast<int>(results.size()) + 1;
            info.size_bytes = 32ull * 1024 * 1024;
            info.display_name = L"Disk 0, Partition " + std::to_wstring(info.partition_number) +
                                L" (" + format_size(info.size_bytes) + L")";
            if (check_ext4_superblock(info.device_path.c_str(), &info.label))
                results.push_back(info);
            start = end + 1;
        }
        return results;
    }
#endif

    // Try up to 16 physical disks
    for (int disk = 0; disk < 16; disk++) {
        wchar_t disk_path[64];
        swprintf(disk_path, 64, L"\\\\.\\PhysicalDrive%d", disk);

        std::vector<uint8_t> buffer;
        if (!read_disk_layout(disk_path, buffer))
            continue;
        dbg("Scanning disk %d", disk);

        auto* layout = reinterpret_cast<DRIVE_LAYOUT_INFORMATION_EX*>(buffer.data());
        dbg("  Partition style=%d, count=%lu",
            (int)layout->PartitionStyle, layout->PartitionCount);

        for (PartitionInfo& info : find_linux_partitions(*layout, disk)) {
            // The type only says "Linux". Check that it really holds ext4.
            if (!check_ext4_superblock(info.device_path.c_str(), &info.label)) {
                dbg("  Partition %d: no ext4 superblock, skipping", info.partition_number);
                continue;
            }
            results.push_back(info);
            dbg("  Found ext4: %ls", info.display_name.c_str());
        }
    }

    return results;
}

DWORD scan_ext4_partitions_as_admin(std::vector<PartitionInfo>& results)
{
    if (ext4windows::is_elevated()) {
        results = scan_ext4_partitions();
        return ERROR_SUCCESS;
    }

    // A hidden copy of this .exe can read the disks. It leaves the list in a file.
    wchar_t temp_dir[MAX_PATH] = {};
    wchar_t temp_file[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, temp_dir) ||
        !GetTempFileNameW(temp_dir, L"e4w", 0, temp_file))
        return GetLastError();

    DWORD exit_code = 1;
    DWORD err = ext4windows::run_as_admin(ext4windows::exe_path(), L"--scan-save \"" + std::wstring(temp_file) + L"\"",
                                          60000, &exit_code);
    if (err != ERROR_SUCCESS || exit_code != 0) {
        DeleteFileW(temp_file);
        return err != ERROR_SUCCESS ? err : ERROR_READ_FAULT;
    }

    FILE* f = _wfopen(temp_file, L"r, ccs=UTF-8");
    if (!f) {
        DeleteFileW(temp_file);
        return ERROR_READ_FAULT;
    }
    wchar_t line[512];
    while (fgetws(line, 512, f)) {
        // device path|display name|size|disk|partition|label
        // The label is last because it may have a '|' of its own
        wchar_t* ctx = nullptr;
        wchar_t* dev = wcstok(line, L"|\n", &ctx);
        wchar_t* name = wcstok(nullptr, L"|\n", &ctx);
        wchar_t* size = wcstok(nullptr, L"|\n", &ctx);
        wchar_t* disk = wcstok(nullptr, L"|\n", &ctx);
        wchar_t* number = wcstok(nullptr, L"|\n", &ctx);
        if (!number)
            continue;
        PartitionInfo info;
        info.device_path = dev;
        info.display_name = name;
        info.size_bytes = _wcstoui64(size, nullptr, 10);
        info.disk_number = _wtoi(disk);
        info.partition_number = _wtoi(number);
        if (wchar_t* label = wcstok(nullptr, L"\n", &ctx))
            info.label = label;
        results.push_back(info);
    }
    fclose(f);
    DeleteFileW(temp_file);
    return ERROR_SUCCESS;
}
