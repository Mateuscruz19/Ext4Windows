# Changelog

All notable changes to Ext4Windows will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [2.1.1] - Unreleased

### Changed

- Looking for a new version no longer counts as a download of the app on
  GitHub. It reads the address of the last release, and no file.

## [2.1.0] - 2027-01-01

The app now updates itself, recovers better from a crash while writing, and is
faster with big folders and big disks.

To come from 2.0.0, download the setup below and run it. After that, use the
Update button.

### Added

- The window says when there is a new version, and its Update button downloads
  and installs it. It waits until no disk is mounted, and checks the file
  against the SHA-256 list of the release. For a copy from the zip, the button
  opens the download page.
- The app looks for a new version once a day, not only when it opens. Clicking
  the notice opens the window.

### Fixed

These were found by a new test that writes heavily to virtual disks, kills the
app in the middle and has Linux check the disk.

- After a crash or a power cut while writing, recovering the disk could put old
  data inside files saved before it.
- On disks with checksums, which Linux creates by default, the journal had wrong
  ones. After a crash, neither Linux nor the app could use it to repair the disk.
- A disk whose journal cannot be read no longer mounts with writing allowed.
- After a crash, the disk could also go back to records of an earlier mount, and
  new files disappeared.
- Allowing writes on a disk of 2 TB took minutes, because the app prepared all of
  it at once. It now prepares each part when it is used.
- `ext4windows quit` sometimes left a second copy of the app running.
- Big folders got slower with every new file, because finding one file listed the
  whole folder.
- A new empty folder could be unreadable in Linux, which reported a wrong
  checksum.
- A folder with thousands of long names became slow, and Linux reported errors
  in it.
- A full disk was reported as "access denied", and could leave a damaged entry.
  Files written after that stayed in memory until the drive was unmounted.
- Some programs got "file not found" when listing an empty folder.

## [2.0.0] - 2026-12-31

A new window, a new command line, and one file that runs without installing
anything else. Many of the fixes are for problems you reported.

### Changed: check your scripts

- `mount` is read-only unless you add `--rw`. In 1.3.0 the command allowed
  writing by default, although the help said otherwise.
- `scan` only lists partitions. To mount one, use its name from the list:
  `ext4w mount disk0:2`.
- `ext4windows <image>` returns right away and the drive stays mounted. Add
  `--foreground` to keep it only until Ctrl+C.
- Unknown commands and options are errors, and the exit code says what went
  wrong.

### Added

- New window. Mounted drives with their free space, Linux partitions with
  their names and recent images are on one page, and a double click opens a
  drive. It has a new logo too.
- `ext4w`, the command line on its own, with `--json` for scripts. The
  installer includes it.
- WinFsp comes inside both programs. If it is missing, the window has an
  Install button and the terminal has `ext4w install-winfsp` (#3)
- Symbolic links open, for files and folders. Deleting a link leaves its
  target alone.
- Disks with 4096-byte sectors (#10)
- Up to 26 drives at the same time. The limit was 2.

### Fixed

Files:

- Creating a file with the name of an existing one could erase it
- Folders with many files were listed only in part (#8)
- Moving a file over another one failed, which is how many programs save
- The new part of a file that grew could show old data instead of zeros

Mounting:

- Crash when mounting on computers with an older Visual C++ library (#7)
- The window failed to open the first partition it found (#9). Thanks to
  [@Adiker](https://github.com/Adiker) for finding the cause.
- Images with accents in the path did not mount
- A partition that Linux did not close properly mounted read-only and then did
  not open (#6)
- Read-only changed an image file when Linux had left work unfinished in it.
  Nothing is written to a read-only disk or image now.
- Updating an old WinFsp could close other programs that were using it
- The same image or partition could be mounted twice, which can damage it
- As Administrator, a drive could be mounted over an existing one and hide it

Window and server:

- The default access mode and the detailed log settings were ignored
- Settings were lost when the Windows user name has an accent
- "Start with Windows" did nothing for some users
- Starting the app while the old server was closing left it without a server
- New Linux disks are noticed when they are plugged in

Thanks to [@Robislearning](https://github.com/Robislearning) for making the
tests run on any computer. Every function in the app is now tested.

## [1.3.0] - 2026-10-09

Modern ext4 support. Huge thanks to [@BakaValen](https://github.com/BakaValen)
for the fixes and the detailed technical record in
`docs/modern-ext4-r8-fix-record.md`, and to
[@kietelmuis](https://github.com/kietelmuis) for the root partition GUID.

### Fixed

- Mounting fails with `status=0xC0000001` on filesystems created by recent
  distros (`metadata_csum_seed`, `orphan_file`) (#2)
- Partitions mounted from a non-elevated session are not visible in Explorer;
  a short elevated helper now opens the raw disk instead (#1)
- Rename and delete fail with "Access denied"
- New files and folders show 1 January 1970
- Copying large files fails (sparse growth and out-of-order writes)
- Files created from Windows are owned by root in Linux; they now inherit
  owner and mode from the parent directory
- `ext4windows quit` reports "shutting down" but the server keeps running

### Added

- Read-only safety probe before read-write mounts (orphan recovery check)
- Linux root (x86_64) partition GUID detection
- Installer bundles the SHA-256 verified WinFsp 2.1.25156 MSI (offline install)
- `SHA256SUMS.txt` in releases

## [1.0.0] - 2026-04-05

First stable release.

### Features

- Mount ext4 image files (`.img`) as Windows drive letters
- Mount raw ext4 partitions from physical disks
- Full read and write support (files, directories, symlinks)
- Client-server architecture with background daemon
- System tray icon with context menu (unmount, quit)
- CLI client (`mount`, `unmount`, `status`, `scan`, `quit`)
- Auto-detect ext4 partitions with `scan` command
- Multiple simultaneous mounts (Z:, Y:, X:, ...)
- Auto-start server on first mount command
- Auto-start on Windows login (optional, via Registry)
- Ghost mount detection and auto-cleanup on eject
- Named Pipe IPC with SDDL ACL security
- ext4 journaling support (recovery + write transactions)
- Large file support (>4GB with 64-bit block calculations)
- 512KB block cache + WinFsp metadata caching
- File timestamps (ext4 crtime/atime/mtime/ctime mapped to Windows)
- Linux permission mapping (ext4 mode bits to Windows attributes)
- Path traversal and drive letter validation
- Integer overflow guards on block read/write
- Debug logging (console + file)
- Custom application icon
- Interactive mode with 8-language support (EN, PT, ES, DE, FR, ZH, JA, RU)
- Installer with automatic WinFsp dependency installation
- Portable release (.zip)

### Security

- Audited with AddressSanitizer (0 errors)
- Audited with MSVC `/analyze` (0 vulnerabilities)
- Audited with CppCheck 2.20 (0 bugs)
- CRT Debug Heap memory leak check (0 leaks)
- 110 tests / 1359 assertions — all passing

[1.0.0]: https://github.com/Mateuscruz19/Ext4Windows/releases/tag/v1.0.0
