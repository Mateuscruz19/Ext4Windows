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

#include "catch_amalgamated.hpp"
#include "cli_args.hpp"

static bool is_error(const std::vector<std::wstring>& args)
{
    return !parse_cli(args).error.empty();
}

TEST_CASE("mount is read-only unless --rw is given", "[cli]")
{
    CliArgs cli = parse_cli({ L"mount", L"C:\\linux.img", L"z:" });
    REQUIRE(cli.error.empty());
    CHECK(cli.command == Command::Mount);
    CHECK_FALSE(cli.read_write);
    CHECK(cli.sources == std::vector<std::wstring>{ L"C:\\linux.img" });
    CHECK(cli.drives == std::vector<wchar_t>{ L'Z' });

    CHECK(parse_cli({ L"mount", L"a.img", L"--rw" }).read_write);
    CHECK_FALSE(parse_cli({ L"mount", L"a.img", L"--ro" }).read_write);
    CHECK(is_error({ L"mount", L"a.img", L"--rw", L"--ro" }));
}

TEST_CASE("a source alone is short for mount", "[cli]")
{
    CHECK(parse_cli({ L"linux.img", L"Z:" }).command == Command::Mount);
    CHECK(parse_cli({ L"disk0:2" }).command == Command::Mount);
    CHECK(is_error({ L"mout" }));
}

TEST_CASE("mount checks sources and drive letters", "[cli]")
{
    CHECK(is_error({ L"mount" }));
    CHECK(is_error({ L"mount", L"Z:" }));
    CHECK(is_error({ L"mount", L"a.img", L"b.img", L"Z:" }));
    CHECK(is_error({ L"mount", L"a.img", L"Y:", L"Z:" }));
    CHECK(is_error({ L"mount", L"a.img", L"b.img", L"-f" }));
    CHECK(parse_cli({ L"mount", L"a.img", L"b.img" }).sources.size() == 2);
}

TEST_CASE("unmount takes letters or --all", "[cli]")
{
    CHECK(parse_cli({ L"unmount", L"z", L"Y:\\" }).drives == std::vector<wchar_t>{ L'Z', L'Y' });
    CHECK(parse_cli({ L"unmount", L"--all" }).all);
    CHECK(is_error({ L"unmount" }));
    CHECK(is_error({ L"unmount", L"Z:", L"--all" }));
    CHECK(is_error({ L"unmount", L"a.img" }));
}

TEST_CASE("options are refused where they do nothing", "[cli]")
{
    CHECK(is_error({ L"status", L"--rw" }));
    CHECK(is_error({ L"mount", L"a.img", L"--all" }));
    CHECK(is_error({ L"quit", L"--json" }));
    CHECK(is_error({ L"mount", L"a.img", L"--read-only" }));
    CHECK(is_error({ L"--json" }));
    CHECK(is_error({ L"scan", L"Z:" }));
}

TEST_CASE("global options work in any position", "[cli]")
{
    CHECK(parse_cli({}).command == Command::None);
    CHECK(parse_cli({ L"--debug" }).command == Command::None);
    CHECK(parse_cli({ L"--debug", L"status" }).command == Command::Status);
    CHECK(parse_cli({ L"--json", L"status" }).json);
    CHECK(parse_cli({ L"--version" }).command == Command::Version);
    CHECK(parse_cli({ L"mount", L"--help" }).command == Command::Help);
    CHECK(parse_cli({ L"mount", L"--help" }).error.empty());
}

TEST_CASE("parse_drive accepts only a drive letter", "[cli]")
{
    CHECK(parse_drive(L"z") == L'Z');
    CHECK(parse_drive(L"Z:/") == L'Z');
    CHECK(parse_drive(L"") == 0);
    CHECK(parse_drive(L"1:") == 0);
    CHECK(parse_drive(L"ab") == 0);
    CHECK(parse_drive(L"Z:a") == 0);
}

TEST_CASE("partitions convert to device paths and back", "[cli]")
{
    int disk = -1, partition = -1;
    REQUIRE(parse_disk(L"Disk10:3", disk, partition));
    CHECK(disk == 10);
    CHECK(partition == 3);
    CHECK_FALSE(parse_disk(L"disk0:0", disk, partition));
    CHECK_FALSE(parse_disk(L"disk0", disk, partition));
    CHECK_FALSE(parse_disk(L"disk:1", disk, partition));
    CHECK_FALSE(parse_disk(L"disk0:x", disk, partition));

    CHECK(disk_device_path(10, 3) == L"\\\\?\\GLOBALROOT\\Device\\Harddisk10\\Partition3");
    CHECK(short_source("\\\\?\\GLOBALROOT\\Device\\Harddisk10\\Partition3") == "disk10:3");
    CHECK(short_source("C:\\linux.img") == "C:\\linux.img");
}

TEST_CASE("status lines from the server", "[cli]")
{
    MountInfo m;
    REQUIRE(parse_mount_line("Z: C:\\my (old) disk.img (read-write)", m));
    CHECK(m.drive == 'Z');
    CHECK(m.source == "C:\\my (old) disk.img");
    CHECK_FALSE(m.read_only);
    CHECK_FALSE(parse_mount_line("2 mount(s) active", m));
    CHECK_FALSE(parse_mount_line("", m));
}

TEST_CASE("JSON output escapes Windows paths", "[cli]")
{
    CHECK(json_string("C:\\a \"b\"\n") == "\"C:\\\\a \\\"b\\\"\\u000a\"");
    CHECK(mounts_to_json({}) == "[]");
    MountInfo a{ 'Z', "C:\\x.img", true };
    MountInfo b{ 'Y', "\\\\?\\GLOBALROOT\\Device\\Harddisk0\\Partition6", false };
    CHECK(mounts_to_json({ a, b }) ==
          "[{\"drive\":\"Z:\",\"source\":\"C:\\\\x.img\",\"mode\":\"ro\"},"
          "{\"drive\":\"Y:\",\"source\":\"disk0:6\",\"mode\":\"rw\"}]");
}

TEST_CASE("install-winfsp takes nothing else", "[cli]")
{
    CHECK(parse_cli({ L"install-winfsp" }).command == Command::InstallWinfsp);
    CHECK(parse_cli({ L"install-winfsp" }).error.empty());
    CHECK_FALSE(parse_cli({ L"install-winfsp", L"Z:" }).error.empty());
    CHECK_FALSE(parse_cli({ L"install-winfsp", L"--json" }).error.empty());
}
