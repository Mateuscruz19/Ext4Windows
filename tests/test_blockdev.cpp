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

// The two block devices lwext4 reads and writes through: an image file and a
// partition. The partition one also opens a plain file, so an image stands in
// for a real disk here.

#include "test_image.hpp"
#include "blockdev_partition.hpp"
#include "partition_scanner.hpp"

#include <algorithm>
#include <cstring>

#include <initguid.h>
#include <virtdisk.h>

static HANDLE open_handle(const std::wstring& path)
{
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

// Writes two blocks, reads them back and checks the bytes in the file
static void check_read_write(ext4_blockdev* dev, const TestImage& image)
{
    ext4_blockdev_iface* io = dev->bdif;
    REQUIRE(io->open(dev) == EOK);
    CHECK(dev->part_size == 32ull * 1024 * 1024);
    CHECK(io->ph_bcnt == 32ull * 1024 * 1024 / 512);

    char out[1024], in[1024] = {};
    for (size_t i = 0; i < sizeof(out); i++)
        out[i] = static_cast<char>(i * 7);
    CHECK(io->bwrite(dev, out, 1000, 2) == EOK);
    CHECK(io->bread(dev, in, 1000, 2) == EOK);
    CHECK(memcmp(in, out, sizeof(out)) == 0);

    CHECK(io->bread(dev, in, io->ph_bcnt, 1) != EOK);   // past the end
    CHECK(io->close(dev) == EOK);
    CHECK(memcmp(image.bytes().data() + 1000 * 512, out, sizeof(out)) == 0);
}

TEST_CASE("image file: read and write blocks", "[blockdev][file]")
{
    TestImage image(L"bd1.img");
    ext4_blockdev* dev = image.open();
    check_read_write(dev, image);
    destroy_file_blockdev(dev);
}

TEST_CASE("partition: read and write blocks by path and by handle", "[blockdev][partition]")
{
    TestImage image(L"bd2.img");
    ext4_blockdev* dev = create_partition_blockdev(image.path.c_str(), false);
    check_read_write(dev, image);
    destroy_partition_blockdev(dev);

    dev = create_partition_blockdev_from_handle(open_handle(image.path), false);
    check_read_write(dev, image);
    // The handle comes from the elevated helper and cannot be opened again,
    // so it must survive a close
    CHECK(dev->bdif->open(dev) == EOK);
    destroy_partition_blockdev(dev);
}

// Mounts what is on the device, reads a.txt and writes b.txt
static void check_file_system(ext4_blockdev* dev)
{
    REQUIRE(ext4_device_register(dev, "disk") == EOK);
    REQUIRE(ext4_mount("disk", "/img/", false) == EOK);
    ext4_file f = {};
    char text[20] = {};
    size_t got = 0;
    CHECK(ext4_fopen(&f, "/img/a.txt", "rb") == EOK);
    CHECK(ext4_fread(&f, text, sizeof(text), &got) == EOK);
    ext4_fclose(&f);
    CHECK(std::string(text, got) == "from linux");
    img_write("/img/b.txt", "from windows");
    CHECK(ext4_umount("/img/") == EOK);
    ext4_device_unregister("disk");
}

// Issue 10. The disk refuses anything that is not whole sectors.
TEST_CASE("partition: a disk with sectors of 4096 bytes works", "[blockdev][partition]")
{
    SetEnvironmentVariableW(L"EXT4W_TEST_SECTOR_SIZE", L"4096");
    TestImage image(L"bd5.img", [] { img_write("/img/a.txt", "from linux"); });
    const auto before = image.bytes();
    ext4_blockdev* dev = create_partition_blockdev(image.path.c_str(), false);
    REQUIRE(dev->bdif->open(dev) == EOK);

    // Three blocks across two sectors. The rest of both must stay the same.
    const std::vector<char> data(3 * 512, 'x');
    CHECK(dev->bdif->bwrite(dev, data.data(), 8006, 3) == EOK);
    std::vector<char> back(data.size());
    CHECK(dev->bdif->bread(dev, back.data(), 8006, 3) == EOK);
    CHECK(back == data);
    auto expected = before;
    std::copy(data.begin(), data.end(), expected.begin() + 8006 * 512);
    CHECK(image.bytes() == expected);
    CHECK(dev->bdif->bwrite(dev, &before[8006 * 512], 8006, 3) == EOK);
    CHECK(image.bytes() == before);
    dev->bdif->close(dev);

    check_file_system(dev);
    destroy_partition_blockdev(dev);
    SetEnvironmentVariableW(L"EXT4W_TEST_SECTOR_SIZE", nullptr);
    image.edit([] { CHECK(ext4_inode_exist("/img/b.txt", EXT4_DE_REG_FILE) == EOK); });
}

// The same on a disk that Windows itself makes. Only an Administrator can, so
// this runs on GitHub and is skipped on most desktops.
TEST_CASE("partition: a virtual disk with real 4096-byte sectors works", "[blockdev][partition]")
{
    TestImage image(L"bd6.img", [] { img_write("/img/a.txt", "from linux"); });
    const std::wstring file = image.path + L".vhdx";
    VIRTUAL_STORAGE_TYPE type = { VIRTUAL_STORAGE_TYPE_DEVICE_VHDX, VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT };
    CREATE_VIRTUAL_DISK_PARAMETERS create = {};
    create.Version = CREATE_VIRTUAL_DISK_VERSION_2;
    create.Version2.MaximumSize = 64ull * 1024 * 1024;
    create.Version2.SectorSizeInBytes = 4096;
    HANDLE disk = nullptr;
    DWORD error = CreateVirtualDisk(&type, file.c_str(), VIRTUAL_DISK_ACCESS_NONE, nullptr,
                                    CREATE_VIRTUAL_DISK_FLAG_NONE, 0, &create, nullptr, &disk);
    struct Cleanup {   // closing the handle also detaches the disk
        HANDLE& disk;
        std::wstring file;
        ~Cleanup() { if (disk) CloseHandle(disk); DeleteFileW(file.c_str()); }
    } cleanup{ disk, file };
    if (error == ERROR_SUCCESS)
        error = AttachVirtualDisk(disk, nullptr, ATTACH_VIRTUAL_DISK_FLAG_NO_DRIVE_LETTER, 0, nullptr, nullptr);
    const bool github = GetEnvironmentVariableW(L"GITHUB_ACTIONS", nullptr, 0) != 0;
    if (!github && (error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ACCESS_DENIED))
        SKIP("needs Administrator");
    REQUIRE(error == ERROR_SUCCESS);

    wchar_t path[MAX_PATH] = {};   // \\.\PhysicalDriveN of the disk made above
    ULONG size = sizeof(path);
    REQUIRE(GetVirtualDiskPhysicalPath(disk, &size, path) == ERROR_SUCCESS);
    ext4_blockdev* dev = create_partition_blockdev(path, false);
    REQUIRE(dev->bdif->open(dev) == EOK);
    const auto bytes = image.bytes();
    CHECK(dev->bdif->bwrite(dev, bytes.data(), 0, static_cast<uint32_t>(bytes.size() / 512)) == EOK);
    char block[512];
    CHECK(dev->bdif->bread(dev, block, 2, 1) == EOK);   // the read that failed in the report
    dev->bdif->close(dev);
    check_file_system(dev);
    destroy_partition_blockdev(dev);
}

TEST_CASE("partition: read-only never writes to the disk", "[blockdev][partition]")
{
    TestImage image(L"bd3.img");
    const auto before = image.bytes();
    ext4_blockdev* dev = create_partition_blockdev(image.path.c_str(), true);
    REQUIRE(dev->bdif->open(dev) == EOK);
    char block[2 * 512] = { 'x' };
    CHECK(dev->bdif->bwrite(dev, block, 5, 1) == EOK);
    block[0] = 0;
    CHECK(dev->bdif->bread(dev, block, 4, 2) == EOK);   // it reads back what it wrote
    CHECK(block[512] == 'x');
    CHECK(std::equal(block, block + 512, before.data() + 4 * 512));
    destroy_partition_blockdev(dev);
    CHECK(image.bytes() == before);
}

TEST_CASE("missing files and disks fail to open", "[blockdev]")
{
    ext4_blockdev* file = create_file_blockdev("C:/nonexistent/fake.img", false);
    CHECK(file->bdif->open(file) == EIO);
    destroy_file_blockdev(file);
    ext4_blockdev* disk = create_partition_blockdev(L"\\\\.\\PhysicalDrive99", true);
    CHECK(disk->bdif->open(disk) == EIO);
    destroy_partition_blockdev(disk);
}

TEST_CASE("destroying a null device does nothing", "[blockdev]")
{
    destroy_file_blockdev(nullptr);
    destroy_partition_blockdev(nullptr);
    SUCCEED();
}

TEST_CASE("an ext4 partition is recognised by its magic number", "[scan]")
{
    TestImage image(L"bd4.img");
    CHECK(check_ext4_superblock(image.path.c_str()));
    std::wstring label;
    CHECK(check_ext4_superblock(image.path.c_str(), &label));
    CHECK(label == L"TESTE");
    image.poke(1024 + 0x78, "0123456789\xC3\xA9\nxyz", 16);   // all 16 bytes, no zero at the end
    CHECK(check_ext4_superblock(image.path.c_str(), &label));
    CHECK(label == L"0123456789\u00e9 xyz");
    const char zero[2] = {};
    image.poke(1024 + 56, zero, sizeof(zero));   // s_magic
    CHECK_FALSE(check_ext4_superblock(image.path.c_str()));
    CHECK_FALSE(check_ext4_superblock(L"C:\\nonexistent\\fake.img"));
}

TEST_CASE("file_blockdev opens a path with accents", "[blockdev][file]")
{
    wchar_t dir[MAX_PATH] = {};
    REQUIRE(GetTempPathW(MAX_PATH, dir) != 0);
    std::wstring path = std::wstring(dir) + L"ext4w_a\u00e7\u00e3o_\u65e5.img";
    FILE* f = _wfopen(path.c_str(), L"wb");
    REQUIRE(f != nullptr);
    char sector[512] = { 'o', 'k' };
    fwrite(sector, 1, sizeof(sector), f);
    fclose(f);

    char utf8[1024] = {};
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8, sizeof(utf8), nullptr, nullptr);
    struct ext4_blockdev* bdev = create_file_blockdev(utf8, false);
    REQUIRE(bdev != nullptr);
    CHECK(bdev->bdif->open(bdev) == EOK);
    CHECK(bdev->part_size == 512);
    destroy_file_blockdev(bdev);
    DeleteFileW(path.c_str());
}
