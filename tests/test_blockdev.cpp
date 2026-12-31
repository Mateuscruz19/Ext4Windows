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

#include <cstring>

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

TEST_CASE("partition: read-only refuses writes", "[blockdev][partition]")
{
    TestImage image(L"bd3.img");
    const auto before = image.bytes();
    ext4_blockdev* dev = create_partition_blockdev(image.path.c_str(), true);
    REQUIRE(dev->bdif->open(dev) == EOK);
    char block[512] = { 'x' };
    CHECK(dev->bdif->bwrite(dev, block, 0, 1) == EPERM);
    CHECK(dev->bdif->bread(dev, block, 0, 1) == EOK);
    destroy_partition_blockdev(dev);
    CHECK(image.bytes() == before);
}

TEST_CASE("missing files and disks fail to open", "[blockdev]")
{
    ext4_blockdev* file = create_file_blockdev("C:/nonexistent/fake.img");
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
    struct ext4_blockdev* bdev = create_file_blockdev(utf8);
    REQUIRE(bdev != nullptr);
    CHECK(bdev->bdif->open(bdev) == EOK);
    CHECK(bdev->part_size == 512);
    destroy_file_blockdev(bdev);
    DeleteFileW(path.c_str());
}
