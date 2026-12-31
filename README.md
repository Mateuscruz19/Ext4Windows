<p align="center">
  <img src="assets/logo-readme.svg" alt="A penguin surfing on a disc" width="150">
</p>

<h1 align="center">Ext4Windows</h1>

<p align="center">
  Opens Linux ext4 partitions and disk images in Windows, as normal drive letters.
</p>

<p align="center">
  <a href="https://github.com/Mateuscruz19/Ext4Windows/releases/latest"><img alt="Release" src="https://img.shields.io/github/v/release/Mateuscruz19/Ext4Windows?style=flat-square&color=112551"></a>
  <a href="https://github.com/Mateuscruz19/Ext4Windows/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/Mateuscruz19/Ext4Windows/total?style=flat-square&color=112551"></a>
  <a href="https://github.com/Mateuscruz19/Ext4Windows/actions/workflows/build.yml"><img alt="Build" src="https://img.shields.io/github/actions/workflow/status/Mateuscruz19/Ext4Windows/build.yml?branch=main&style=flat-square&label=build%20and%20tests"></a>
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/github/license/Mateuscruz19/Ext4Windows?style=flat-square&color=112551"></a>
</p>

<p align="center">
  <a href="#install"><b>Install</b></a> &nbsp;·&nbsp;
  <a href="#what-works-and-what-doesnt"><b>What works</b></a> &nbsp;·&nbsp;
  <a href="#command-line"><b>Command line</b></a> &nbsp;·&nbsp;
  <a href="#building-from-source"><b>Build</b></a>
</p>

<p align="center">
  <img src="docs/images/drives.png" alt="The window with two mounted images, one of them with writing on, two Linux partitions and a recent image" width="820">
</p>

Windows can't read ext4, the file system most Linux distributions use. If you dual boot, your Linux files are on the same computer but you can't get to them from Windows. Ext4Windows mounts the partition as a drive such as `Z:`, and you use it from Explorer or any other program. It also opens ext4 image files and USB disks.

It is free and open source. The only time it goes online is to ask GitHub whether there is a newer release.

## Install

Get it from the [latest release](https://github.com/Mateuscruz19/Ext4Windows/releases/latest). It needs 64-bit Windows 10 or 11.

| File | What it is |
|---|---|
| `Ext4Windows-<version>-setup.exe` | The installer |
| `ext4windows.exe` | The same app in a single file, with nothing to install or extract |
| `ext4w.exe` | Only the command line, also a single file |

The drives are created by [WinFsp](https://winfsp.dev), a separate driver. You don't have to download it: its installer comes inside all three files. If WinFsp is missing, the window shows an **Install** button, and in a terminal you run `ext4w install-winfsp`. Windows asks for Administrator permission once.

The window needs the WebView2 Runtime, which comes with Windows 11 and Microsoft Edge. `ext4w.exe` doesn't use it.

## Using it

The first time, the window asks where your files are.

<p align="center">
  <img src="docs/images/start.png" alt="The first screen, with a button to find disks and another to open an image file" width="820">
</p>

### A partition or USB disk

Press **Find disks**. Windows asks for permission, because reading a physical disk needs Administrator. Partitions appear with the name they have in Linux, if they have one. Pick the partition, pick a drive letter and press **Mount**.

<p align="center">
  <img src="docs/images/disks.png" alt="Two Linux partitions, the first one selected and ready to mount as drive X:" width="820">
</p>

### An image file

Drag the file into the window or press **Open image**, then **Mount**. This doesn't need Administrator. The window remembers the last images you opened, and you can clear that list in **Settings**.

### Mounted drives

Each mounted drive shows its free space and whether writing is on. Double-click one to open it in Explorer, or select it and press **Unmount**.

Drives stay mounted after you close the window. The penguin icon next to the clock lists them, and from there you can unmount a drive or quit. **Settings** has the language (English, Portuguese, Spanish, German, French, Chinese, Japanese and Russian), whether writing starts allowed, and starting with Windows.

## Before you turn on writing

Drives are read-only unless you check **Allow writing**. Writing to a Linux disk from Windows can damage it if something goes wrong, so keep a backup of anything you can't lose.

- Shut Linux down completely first. Don't write to a partition while Linux is hibernated or while WSL or a virtual machine is using it.
- Unmount the drive before you unplug the disk or restart into Linux.
- If Linux left recovery work unfinished on the disk, or the disk uses a feature that Ext4Windows can't write safely, it refuses to mount it read-write. Boot Linux once and shut it down normally, or mount it read-only.

Files you create from Windows get the owner and permissions of the folder they are in, so Linux doesn't see them as belonging to root.

## What works and what doesn't

| | Supported |
|---|---|
| Reading and writing files, folders, dates | Yes |
| ext2 and ext3 | Yes |
| Files over 4 GB | Yes |
| Several drives at once | Yes |
| Disks with 4096-byte sectors | Yes, tested on virtual disks only |
| Symbolic links | Yes, except creating new ones from Windows |
| Images of a whole disk, with a partition table inside | No. The image has to be of the ext4 partition itself |
| File systems made with `encrypt`, `casefold` or `inline_data` | No |
| LUKS, LVM, Btrfs, XFS | No |

WSL can also mount Linux disks, with `wsl --mount`. It attaches the entire disk to a virtual machine, so it [can't open a partition on the disk Windows boots from](https://learn.microsoft.com/en-us/windows/wsl/wsl2-mount-disk#limitations), which is where Linux often is on a dual-boot laptop. For a separate disk that is entirely Linux, WSL uses the real Linux ext4 driver and is a good choice.

## Command line

`ext4w.exe` does everything from the terminal. The commands also work with `ext4windows.exe`.

```console
> ext4w mount D:\images\rootfs.img
Mounted D:\images\rootfs.img on Z: (read-only, use --rw to allow writing)

> ext4w mount D:\images\backup.img Y: --rw
Mounted D:\images\backup.img on Y: (read-write)

> ext4w status
DRIVE  MODE        SOURCE
Y:     read-write  D:\images\backup.img
Z:     read-only   D:\images\rootfs.img
```

| Command | What it does |
|---|---|
| `ext4w scan` | List the Linux partitions. Asks for Administrator |
| `ext4w mount <source>... [drive:] [--rw]` | Mount image files, or partitions from `scan` such as `disk0:2` |
| `ext4w unmount <drive:>...` or `--all` | Unmount |
| `ext4w status` | List what is mounted |
| `ext4w quit` | Unmount everything and stop the background server |
| `ext4w install-winfsp` | Install or repair WinFsp |

Without a drive letter, it takes the first free one from `Z:` down. The command returns right away and the drive stays; with `--foreground` it lasts until Ctrl+C.

For scripts, `mount`, `status` and `scan` accept `--json`, and the exit code is 0 for success, 1 for a failure, 2 for wrong usage, 3 when the server isn't running and 4 when Administrator permission was refused.

## When something goes wrong

**"Mount failed (status=0xC0000001)"** usually means the file system uses a feature from the "No" rows above, or the image is of a whole disk. In Linux, `sudo dumpe2fs -h <partition>` shows the features. Running the command again with `--debug` shows where it stopped.

**The scan doesn't list my partition.** Partitions inside LUKS or LVM don't show up.

**The drive disappeared.** Ejecting it in Explorer unmounts it. `ext4w status` shows what is still mounted.

If none of that helps, [open an issue](https://github.com/Mateuscruz19/Ext4Windows/issues) with your Windows version, the Linux distribution that made the disk and the log. In **Settings**, turn on the detailed log, repeat the problem and press **Open log**. The log has file names from your disk, so read it before posting.

## How it works

```
Explorer or any program
        |
     WinFsp           driver that turns requests for Z: into calls to a normal program
        |
   Ext4Windows        background server that holds the mounted drives
        |
     lwext4           library that reads and writes the ext4 format
        |
partition or image file
```

The ext4 code runs in a normal program, outside the Windows kernel. The window, the tray icon and the command line all send their commands to that one server through a named pipe that only your Windows user can open. For physical disks, a small helper runs as Administrator just long enough to open the partition and hand it to the server, which keeps running as you.

The project uses [its own copy of lwext4](https://github.com/Mateuscruz19/lwext4), with fixes for files over 4 GB and for file systems made by recent distributions. Those are described in the [technical record](docs/modern-ext4-r8-fix-record.md).

## Building from source

You need Visual Studio 2022 or its Build Tools with "Desktop development with C++", CMake 3.16 or newer, and [WinFsp](https://winfsp.dev/rel/) installed with its Developer option. In a Developer Command Prompt:

```bat
git clone --recursive https://github.com/Mateuscruz19/Ext4Windows.git
cd Ext4Windows
cmake -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -B build -S .
cmake --build build
```

The programs are `build\ext4windows.exe` and `build\ext4w.exe`. The first configure downloads the WinFsp installer that goes inside them and checks its SHA-256.

To run the tests:

```bat
ctest --test-dir build/tests --output-on-failure
```

They create their own ext4 images, mount them and check the results, using a server separate from an installed copy. Every function in `src/` has to be run by a test, and GitHub checks that on each push.

## Contributing

Bug reports and pull requests are welcome. [CONTRIBUTING.md](CONTRIBUTING.md) explains the setup and the test rule. For a large change, open an issue first.

Thanks to [@BakaValen](https://github.com/BakaValen), who made file systems from recent distributions work, to [@Adiker](https://github.com/Adiker) and [@kietelmuis](https://github.com/kietelmuis) for partition fixes, and to [@Robislearning](https://github.com/Robislearning) for the first test that builds its own ext4 image.

## License

[GPL-2.0](LICENSE). Built on [WinFsp](https://github.com/winfsp/winfsp) and [lwext4](https://github.com/gkostka/lwext4).
