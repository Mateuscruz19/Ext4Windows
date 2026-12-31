# Ext4Windows installation

## What the installer contains

The setup is an offline installer. It contains:

- Ext4Windows, and `ext4w` for the terminal;
- the official WinFsp `2.1.25156` MSI;
- the project license and the modern ext4 technical fix record
  (`modern-ext4-r8-fix-record.md`, contributed by @BakaValen).

WinFsp `2.1.25156` is the approved dependency for this release. The official
MSI SHA-256 is:

```text
073A70E00F77423E34BED98B86E600DEF93393BA5822204FAC57A29324DB9F7A
```

The build downloads the MSI from the fixed official GitHub release URL and stops
if the hash is different. The
installer does not download executable code at installation time.

If WinFsp `2.1.25156` or a newer version is already installed, setup leaves it
alone. If WinFsp is missing or older, setup installs the embedded MSI. Windows
may require a restart after a WinFsp upgrade.

Official WinFsp release:
<https://github.com/winfsp/winfsp/releases/tag/v2.1>

## Without the installer

`ext4windows.exe` and the terminal-only `ext4w.exe` need no other file. The same
WinFsp MSI is inside them, with its SHA-256 checked when they are built. When
WinFsp is missing or older, the window shows an Install button, and in a
terminal you run:

```powershell
ext4w install-winfsp
```

## Install

1. Cleanly unmount every Ext4Windows volume.
2. Close Ext4Windows, including its tray process.
3. Run `Ext4Windows-<version>-setup.exe`.
4. Accept the Administrator prompt.
5. Leave `Start on Windows login` disabled unless you specifically want it.
6. Complete setup and restart Windows if setup requests it.
7. Launch Ext4Windows from the Start menu.

Installing over a previous Ext4Windows version upgrades it in place:

```text
C:\Program Files\Ext4Windows
```

## Mount a physical ext4 partition

Open Ext4Windows, press **Find disks**, pick the partition and press **Mount**.

In a terminal, without running it as Administrator:

```powershell
ext4w scan
ext4w mount disk0:2 Z:
```

`disk0:2` is the name that `scan` shows. Windows asks for Administrator
permission to read the disk. Drives are read-only; add `--rw` to allow writing.

Before rebooting, shutting down, or disconnecting the disk:

1. Close every program and Explorer window using the mounted drive.
2. Press **Unmount** in the window, or run `ext4w unmount Z:`.

If read-write safety checks refuse the filesystem, mount it without `--rw`, or
boot Linux and let it perform recovery. Do not force a Windows write mount.

## Updating the pinned WinFsp release

Do not replace the dependency with an unversioned `latest` download. For a new
WinFsp release:

1. Read the official WinFsp release notes.
2. Record the exact MSI filename, version, fixed release URL, size, and SHA-256.
3. Update `scripts/install-winfsp.ps1`.
4. Update the hash and minimum file version in `installer/ext4windows.iss`.
5. Build and test Ext4Windows against that exact version.
6. Publish a new Ext4Windows release with a new SHA-256 manifest.

This keeps old releases reproducible and prevents an installer built today from
executing a different dependency in the future.
