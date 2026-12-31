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

// Finding Linux partitions in the partition table of a disk

#include <catch_amalgamated.hpp>

#include "partition_scanner.hpp"
#include "utils.hpp"

#include <initguid.h>

DEFINE_GUID(LINUX_DATA, 0x0FC63DAF, 0x8483, 0x4772, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4);
DEFINE_GUID(LINUX_ROOT, 0x4F68BCE3, 0xE8CD, 0x4DB1, 0x96, 0xE7, 0xFB, 0xCA, 0xF9, 0x84, 0xB7, 0x09);
DEFINE_GUID(WINDOWS_DATA, 0xEBD0A0A2, 0xB9E5, 0x4433, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7);

struct Layout {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(4096);
    DRIVE_LAYOUT_INFORMATION_EX& data()
    {
        return *reinterpret_cast<DRIVE_LAYOUT_INFORMATION_EX*>(bytes.data());
    }
    PARTITION_INFORMATION_EX& add(int number, uint64_t size)
    {
        PARTITION_INFORMATION_EX& p = data().PartitionEntry[data().PartitionCount++];
        p.PartitionNumber = number;
        p.PartitionLength.QuadPart = static_cast<LONGLONG>(size);
        return p;
    }
};

TEST_CASE("GPT: only Linux partitions are candidates", "[partition]")
{
    Layout disk;
    disk.data().PartitionStyle = PARTITION_STYLE_GPT;
    disk.add(1, 100 << 20).Gpt.PartitionType = WINDOWS_DATA;
    disk.add(3, 50ull << 30).Gpt.PartitionType = LINUX_DATA;
    disk.add(4, 1 << 20).Gpt.PartitionType = LINUX_ROOT;
    disk.add(5, 0).Gpt.PartitionType = LINUX_DATA;   // empty entry

    auto found = find_linux_partitions(disk.data(), 2);
    REQUIRE(found.size() == 2);
    CHECK(found[0].device_path == L"\\\\?\\GLOBALROOT\\Device\\Harddisk2\\Partition3");
    CHECK(found[0].display_name == L"Disk 2, Partition 3 (50.00 GB)");
    CHECK(found[0].size_bytes == 50ull << 30);
    CHECK(found[0].disk_number == 2);
    CHECK(found[0].partition_number == 3);
    CHECK(found[1].partition_number == 4);
}

TEST_CASE("MBR: type 0x83 is Linux", "[partition]")
{
    Layout disk;
    disk.data().PartitionStyle = PARTITION_STYLE_MBR;
    disk.add(1, 1 << 20).Mbr.PartitionType = 0x07;
    disk.add(0, 1 << 20).Mbr.PartitionType = 0x83;   // without a number: use the position
    auto found = find_linux_partitions(disk.data(), 0);
    REQUIRE(found.size() == 1);
    CHECK(found[0].partition_number == 2);
}

TEST_CASE("an empty or unknown disk has no partitions", "[partition]")
{
    Layout disk;
    disk.data().PartitionStyle = PARTITION_STYLE_RAW;
    CHECK(find_linux_partitions(disk.data(), 0).empty());
    disk.add(1, 1 << 20);
    CHECK(find_linux_partitions(disk.data(), 0).empty());
}

TEST_CASE("update check compares versions", "[update]")
{
    using ext4windows::is_newer_version;
    CHECK(is_newer_version("v1.3.0", "1.2.0"));
    CHECK(is_newer_version("v2.0.0", "1.9.9"));
    CHECK_FALSE(is_newer_version("v1.2.0", "1.2.0"));
    CHECK_FALSE(is_newer_version("v1.1.9", "1.2.0"));
    CHECK_FALSE(is_newer_version("", "1.2.0"));
    CHECK_FALSE(is_newer_version("v", "1.2.0"));
    CHECK_FALSE(is_newer_version("nonsense", "1.2.0"));
    CHECK(is_newer_version("v1.3", "1.2.9"));
}

TEST_CASE("version 1.10 is newer than 1.9", "[update]")
{
    CHECK(ext4windows::is_newer_version("v1.10.0", "1.9.0"));
}
