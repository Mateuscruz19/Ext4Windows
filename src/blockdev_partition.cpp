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

#include "blockdev_partition.hpp"
#include "memory_writes.hpp"
#include "utils.hpp"
#include "debug_log.hpp"
#include "platform.hpp"

#include <windows.h>
#include <winioctl.h>
#include <cstdio>
#include <cstring>

extern "C" {
#include <ext4_errno.h>
}

// The unit lwext4 counts in. The disk may have bigger sectors: see transfer().
static constexpr uint32_t BLOCK_SIZE = 512;

// Internal data for a partition-backed block device.
// Uses Windows HANDLE (CreateFile/ReadFile/WriteFile) for raw disk I/O.
struct partition_blockdev_data {
    HANDLE handle;
    bool read_only;
    MemoryWrites kept;      // only used with read_only
    bool retain_handle_between_mounts;
    uint32_t sector_size;   // smallest piece the disk can read or write
    wchar_t path[256];
    uint8_t block_buf[BLOCK_SIZE];
    ext4_blockdev_iface iface;
    ext4_blockdev bdev;
};

// Helper: get partition size from an open handle
static bool get_partition_size(HANDLE h, LARGE_INTEGER* out_size)
{
    if (GetFileSizeEx(h, out_size))
        return true;

    // For raw devices, GetFileSizeEx may not work.
    // Try IOCTL_DISK_GET_LENGTH_INFO instead.
    GET_LENGTH_INFORMATION len_info = {};
    DWORD returned = 0;
    if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO,
            nullptr, 0, &len_info, sizeof(len_info), &returned, nullptr)) {
        out_size->QuadPart = len_info.Length.QuadPart;
        return true;
    }

    return false;
}

// Most disks have sectors of 512 bytes, some have 4096 ("4K native")
static uint32_t get_sector_size(HANDLE h)
{
#ifdef EXT4W_TEST_INSTANCE
    const std::wstring size = ext4windows::test_setting(L"EXT4W_TEST_SECTOR_SIZE");
    if (!size.empty())
        return static_cast<uint32_t>(_wtoi(size.c_str()));
#endif
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/winioctl/
    //       ni-winioctl-ioctl_disk_get_drive_geometry
    DISK_GEOMETRY geometry = {};
    DWORD returned = 0;
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, nullptr, 0, &geometry,
                        sizeof(geometry), &returned, nullptr) &&
        geometry.BytesPerSector > BLOCK_SIZE)
        return geometry.BytesPerSector;
    return BLOCK_SIZE;   // also for an image file
}

// One read or write of whole sectors
static bool disk_io(partition_blockdev_data* data, uint64_t offset, void* buf, DWORD size,
                    bool write)
{
#ifdef EXT4W_TEST_INSTANCE
    if (offset % data->sector_size || size % data->sector_size) {   // like a real disk
        SetLastError(ERROR_INVALID_PARAMETER);
        return false;
    }
#endif
    LARGE_INTEGER position;
    position.QuadPart = static_cast<int64_t>(offset);
    DWORD done = 0;
    BOOL ok = SetFilePointerEx(data->handle, position, nullptr, FILE_BEGIN) &&
              (write ? WriteFile(data->handle, buf, size, &done, nullptr)
                     : ReadFile(data->handle, buf, size, &done, nullptr));
    if (!ok || done != size)
        dbg("disk_io: %s failed offset=%llu size=%lu done=%lu err=%lu",
            write ? "write" : "read", offset, size, done, GetLastError());
    return ok && done == size;
}

// Read or write any number of 512-byte blocks. The disk only accepts whole
// sectors, so go through a buffer that covers all the sectors touched. To
// write part of a sector, read it first and keep the rest as it was.
static int transfer(partition_blockdev_data* data, void* buf, uint64_t blk_id,
                    uint32_t blk_cnt, bool write)
{
    const uint64_t start = blk_id * BLOCK_SIZE;
    const uint64_t length = static_cast<uint64_t>(blk_cnt) * BLOCK_SIZE;
    const uint64_t sector = data->sector_size;
    const uint64_t first = start / sector * sector;
    const uint64_t last = (start + length + sector - 1) / sector * sector;
    if (last - first > MAXDWORD)
        return ENOMEM;
    const DWORD size = static_cast<DWORD>(last - first);

    // FILE_FLAG_NO_BUFFERING also wants the memory aligned to the sector size
    void* aligned_buf = _aligned_malloc(size, sector);
    if (!aligned_buf)
        return ENOMEM;
    char* part = static_cast<char*>(aligned_buf) + (start - first);

    bool ok = true;
    if (!write || size != length)
        ok = disk_io(data, first, aligned_buf, size, false);
    if (ok && write) {
        memcpy(part, buf, static_cast<size_t>(length));
        ok = disk_io(data, first, aligned_buf, size, true);
    } else if (ok) {
        memcpy(buf, part, static_cast<size_t>(length));
    }
    _aligned_free(aligned_buf);
    return ok ? EOK : EIO;
}

static int part_open(struct ext4_blockdev* bdev)
{
    auto* data = static_cast<partition_blockdev_data*>(bdev->bdif->p_user);

    // If handle is already open (from create_partition_blockdev_from_handle),
    // just get the size and return.
    if (data->handle != INVALID_HANDLE_VALUE) {
        dbg("part_open: using pre-opened handle");
    } else {
        DWORD access = data->read_only ? GENERIC_READ : (GENERIC_READ | GENERIC_WRITE);

        data->handle = CreateFileW(data->path, access,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);

        if (data->handle == INVALID_HANDLE_VALUE) {
            dbg("part_open: CreateFileW failed for '%ls' (err=%lu)",
                data->path, GetLastError());
            return EIO;
        }
    }

    // Get partition size
    LARGE_INTEGER size;
    if (!get_partition_size(data->handle, &size)) {
        dbg("part_open: cannot get size (err=%lu)", GetLastError());
        CloseHandle(data->handle);
        data->handle = INVALID_HANDLE_VALUE;
        return EIO;
    }

    bdev->bdif->ph_bcnt = static_cast<uint64_t>(size.QuadPart) / BLOCK_SIZE;
    bdev->part_offset = 0;
    bdev->part_size = static_cast<uint64_t>(size.QuadPart);

    data->sector_size = get_sector_size(data->handle);
    dbg("part_open: size=%llu blocks=%llu sector=%u",
        bdev->part_size, bdev->bdif->ph_bcnt, data->sector_size);

    return EOK;
}

static int part_bread(struct ext4_blockdev* bdev, void* buf, uint64_t blk_id,
                       uint32_t blk_cnt)
{
    auto* data = static_cast<partition_blockdev_data*>(bdev->bdif->p_user);
    const int rc = transfer(data, buf, blk_id, blk_cnt, false);
    if (rc == EOK)
        data->kept.apply(buf, blk_id, blk_cnt);
    return rc;
}

static int part_bwrite(struct ext4_blockdev* bdev, const void* buf,
                        uint64_t blk_id, uint32_t blk_cnt)
{
    auto* data = static_cast<partition_blockdev_data*>(bdev->bdif->p_user);
    if (data->read_only) {
        data->kept.save(buf, blk_id, blk_cnt);
        return EOK;
    }
    return transfer(data, const_cast<void*>(buf), blk_id, blk_cnt, true);
}

static int part_close(struct ext4_blockdev* bdev)
{
    auto* data = static_cast<partition_blockdev_data*>(bdev->bdif->p_user);
    data->kept.clear();

    // A handle duplicated from the elevated helper cannot be reopened by
    // pathname in this non-elevated process. Keep it alive across the logical
    // read-only safety probe and the following read-write mount. The owning
    // block-device object closes it in destroy_partition_blockdev().
    if (data->retain_handle_between_mounts) {
        dbg("part_close: retaining inherited handle for remount");
        return EOK;
    }

    if (data->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(data->handle);
        data->handle = INVALID_HANDLE_VALUE;
    }
    return EOK;
}

struct ext4_blockdev* create_partition_blockdev(const wchar_t* device_path,
                                                bool read_only)
{
    auto* data = new partition_blockdev_data{};

    wcsncpy(data->path, device_path, 255);
    data->path[255] = L'\0';
    data->handle = INVALID_HANDLE_VALUE;
    data->read_only = read_only;
    data->retain_handle_between_mounts = false;

    // Set up the interface
    std::memset(&data->iface, 0, sizeof(data->iface));
    data->iface.open = part_open;
    data->iface.bread = part_bread;
    data->iface.bwrite = part_bwrite;
    data->iface.close = part_close;
    data->iface.ph_bsize = BLOCK_SIZE;
    data->iface.ph_bcnt = 0; // Set during open
    data->iface.ph_bbuf = data->block_buf;
    data->iface.p_user = data;

    // Set up the block device
    std::memset(&data->bdev, 0, sizeof(data->bdev));
    data->bdev.bdif = &data->iface;
    data->bdev.part_offset = 0;
    data->bdev.part_size = 0; // Set during open

    return &data->bdev;
}

struct ext4_blockdev* create_partition_blockdev_from_handle(void* handle,
                                                            bool read_only)
{
    auto* data = new partition_blockdev_data{};

    wcsncpy(data->path, L"(inherited handle)", 255);
    data->path[255] = L'\0';
    data->handle = static_cast<HANDLE>(handle);
    data->read_only = read_only;
    data->retain_handle_between_mounts = true;

    // Set up the interface
    std::memset(&data->iface, 0, sizeof(data->iface));
    data->iface.open = part_open;
    data->iface.bread = part_bread;
    data->iface.bwrite = part_bwrite;
    data->iface.close = part_close;
    data->iface.ph_bsize = BLOCK_SIZE;
    data->iface.ph_bcnt = 0;
    data->iface.ph_bbuf = data->block_buf;
    data->iface.p_user = data;

    // Set up the block device
    std::memset(&data->bdev, 0, sizeof(data->bdev));
    data->bdev.bdif = &data->iface;
    data->bdev.part_offset = 0;
    data->bdev.part_size = 0;

    return &data->bdev;
}

void destroy_partition_blockdev(struct ext4_blockdev* bdev)
{
    if (!bdev) return;

    auto* data = reinterpret_cast<partition_blockdev_data*>(
        reinterpret_cast<char*>(bdev) - offsetof(partition_blockdev_data, bdev));

    if (data->handle != INVALID_HANDLE_VALUE)
        CloseHandle(data->handle);

    delete data;
}
