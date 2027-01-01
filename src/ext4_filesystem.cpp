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

#include "ext4_filesystem.hpp"
#include "winfsp_setup.hpp"
#include "debug_log.hpp"
#include "utils.hpp"

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>
#include <algorithm>
#include <vector>
#include <sddl.h>

namespace {

uint32_t current_unix_time()
{
    FILETIME file_time = {};
    GetSystemTimeAsFileTime(&file_time);

    uint64_t ticks = (static_cast<uint64_t>(file_time.dwHighDateTime) << 32) |
                     file_time.dwLowDateTime;
    return ext4windows::windows_filetime_to_posix(ticks);
}

void set_created_timestamps(const char* path)
{
    uint32_t now = current_unix_time();
    int atime_rc = ext4_atime_set(path, now);
    int mtime_rc = ext4_mtime_set(path, now);
    int ctime_rc = ext4_ctime_set(path, now);
    int crtime_rc = ext4_crtime_set(path, now);
    dbg("Timestamps(create): '%s' now=%u rc=%d/%d/%d/%d",
        path, now, atime_rc, mtime_rc, ctime_rc, crtime_rc);
}

void set_modified_timestamps(const char* path)
{
    uint32_t now = current_unix_time();
    int mtime_rc = ext4_mtime_set(path, now);
    int ctime_rc = ext4_ctime_set(path, now);
    dbg("Timestamps(modify): '%s' now=%u rc=%d/%d",
        path, now, mtime_rc, ctime_rc);
}

// Make a file longer. The new part must read as zeros, but the last block
// may still hold what was there before the file was cut. The rest of the new
// part has no blocks, which already reads as zeros.
int grow_file(ext4_file* f, const std::string& mount_point, uint64_t new_size)
{
    ext4_mount_stats stats = {};
    int rc = ext4_mount_point_stats(mount_point.c_str(), &stats);
    if (rc != EOK)
        return rc;
    const uint64_t old_size = ext4_fsize(f);
    const uint64_t used = old_size % stats.block_size;
    if (used != 0) {
        const uint64_t length = (std::min)(stats.block_size - used, new_size - old_size);
        const std::vector<char> zeros(static_cast<size_t>(length));
        size_t written = 0;
        rc = ext4_fseek(f, static_cast<int64_t>(old_size), SEEK_SET);
        if (rc == EOK)
            rc = ext4_fwrite(f, zeros.data(), zeros.size(), &written);
        if (rc != EOK)
            return rc;
    }
    return ext4_ftruncate(f, new_size);
}

std::string parent_path_for(const std::string& path,
                            const std::string& mount_point)
{
    if (path == mount_point)
        return mount_point;

    size_t separator = path.find_last_of('/');
    if (separator == std::string::npos || separator < mount_point.size())
        return mount_point;

    return path.substr(0, separator);
}

// Linux gives up after 40 links, which also ends links that go in circles
constexpr int MAX_LINKS = 40;

bool is_link(const std::string& path)
{
    uint32_t mode = 0;
    return ext4_mode_get(path.c_str(), &mode) == EOK &&
           (mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_SOFTLINK;
}

// A target shorter than 60 bytes is kept inside the inode, where other files
// have their block numbers.
// Docs: https://www.kernel.org/doc/html/latest/filesystems/ext4/dynamic.html#symbolic-links
bool short_link(const std::string& path, ext4_sblock*& sb, ext4_inode& inode)
{
    uint32_t number = 0;
    return is_link(path) && ext4_get_sblock(path.c_str(), &sb) == EOK &&
           ext4_raw_inode_fill(path.c_str(), &number, &inode) == EOK &&
           ext4_inode_get_size(sb, &inode) < sizeof(inode.blocks) &&
           !ext4_inode_has_flag(&inode, EXT4_INODE_FLAG_EXTENTS);
}

// The text of a link, empty if it cannot be read
std::string read_link(const std::string& path)
{
    ext4_sblock* sb = nullptr;
    ext4_inode inode = {};
    if (short_link(path, sb, inode))
        return std::string(reinterpret_cast<const char*>(inode.blocks),
                           static_cast<size_t>(ext4_inode_get_size(sb, &inode)));
    char text[4096];   // the longest path Linux accepts
    size_t length = 0;
    if (ext4_readlink(path.c_str(), text, sizeof(text), &length) != EOK)
        return "";
    return std::string(text, length);
}

// When a short link also has a block, for its extended attributes, lwext4
// takes the text for block numbers and would free blocks of other files.
bool can_remove(const std::string& path)
{
    ext4_sblock* sb = nullptr;
    ext4_inode inode = {};
    return !short_link(path, sb, inode) || ext4_inode_get_blocks_count(sb, &inode) == 0;
}

// Put the parts of "a/b/c" in front of the ones still to be visited
void push_parts(std::vector<std::string>& pending, const std::string& path)
{
    size_t end = path.size();
    while (end > 0) {
        const size_t slash = path.rfind('/', end - 1);
        const size_t start = slash == std::string::npos ? 0 : slash + 1;
        if (end > start)
            pending.push_back(path.substr(start, end - start));
        end = slash == std::string::npos ? 0 : slash;
    }
}

bool inherit_created_metadata(const std::string& path,
                              const std::string& mount_point,
                              bool is_directory)
{
    std::string parent = parent_path_for(path, mount_point);
    uint32_t parent_uid = 0;
    uint32_t parent_gid = 0;
    uint32_t parent_mode = 0;

    int owner_get_rc = ext4_owner_get(parent.c_str(),
                                      &parent_uid, &parent_gid);
    int mode_get_rc = ext4_mode_get(parent.c_str(), &parent_mode);
    if (owner_get_rc != EOK || mode_get_rc != EOK) {
        dbg("Metadata(create): parent='%s' lookup failed rc=%d/%d",
            parent.c_str(), owner_get_rc, mode_get_rc);
        return false;
    }

    // Windows has no direct UID/GID mapping for this filesystem. Inheriting
    // the parent owner makes files created inside a Linux user's home belong
    // to that user instead of root. Permission bits follow the parent's
    // access classes: 0700 -> 0600/0700, 0755 -> 0644/0755, and
    // 0777 -> 0666/0777. A setgid directory also passes its setgid bit to a
    // newly created child directory, matching normal Linux group behavior.
    uint32_t child_mode = is_directory
        ? (parent_mode & 0777u)
        : (parent_mode & 0666u);
    if (is_directory && (parent_mode & 02000u))
        child_mode |= 02000u;

    int owner_set_rc = ext4_owner_set(path.c_str(), parent_uid, parent_gid);
    int mode_set_rc = ext4_mode_set(path.c_str(), child_mode);
    dbg("Metadata(create): '%s' parent='%s' uid=%u gid=%u mode=0%04o "
        "rc=%d/%d",
        path.c_str(), parent.c_str(), parent_uid, parent_gid,
        child_mode, owner_set_rc, mode_set_rc);

    return owner_set_rc == EOK && mode_set_rc == EOK;
}

} // namespace

// Global mutex shared by ALL Ext4FileSystem instances.
// lwext4 uses global internal state (mount table, device registry),
// so concurrent access from multiple instances would corrupt it.
std::mutex& Ext4FileSystem::global_ext4_mutex()
{
    static std::mutex mtx;
    return mtx;
}

// Convert a Windows path to an ext4 path inside this instance's mount point:
// "\\hello.txt" becomes "/mnt_Z/hello.txt" (where Z is the instance ID).
std::string Ext4FileSystem::ToExt4Path(const wchar_t* win_path)
{
    return ext4windows::to_ext4_path(win_path, mount_point_);
}

// Where a link points to, one step: the target may be another link. Returns an
// empty string for a link that cannot be read or goes in circles. A target
// that does not exist is returned anyway, so Windows can say what is missing.
std::string Ext4FileSystem::FollowLink(const std::string& link)
{
    std::string target = read_link(link);
    if (target.empty())
        return "";
    std::string at = target[0] == '/' ? mount_point_ : parent_path_for(link, mount_point_);
    std::vector<std::string> pending;   // the last one is the next to visit
    push_parts(pending, target);

    int links = 0;
    while (!pending.empty()) {
        const std::string name = pending.back();
        pending.pop_back();
        if (name == ".")
            continue;
        if (name == "..") {
            at = parent_path_for(at, mount_point_);
            continue;
        }
        const std::string next = at + (at.back() == '/' ? "" : "/") + name;
        // Only a link in the middle of the path has to be followed here
        if (pending.empty() || !is_link(next)) {
            at = next;
            continue;
        }
        target = read_link(next);
        if (target.empty() || ++links > MAX_LINKS)
            return "";
        if (target[0] == '/')
            at = mount_point_;
        push_parts(pending, target);
    }
    return at;
}

// Windows needs to know if a link is to a file or to a folder
bool Ext4FileSystem::LeadsToDirectory(std::string path)
{
    for (int links = 0; links <= MAX_LINKS && !path.empty(); links++) {
        uint32_t mode = 0;
        if (ext4_mode_get(path.c_str(), &mode) != EOK)
            return false;
        if ((mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_SOFTLINK)
            return (mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY;
        path = FollowLink(path);
    }
    return false;
}

// Describe a link the way Windows stores its own symbolic links. The target
// always starts at the root of this drive, so a link cannot leave it.
// Docs: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_reparse_data_buffer
NTSTATUS Ext4FileSystem::LinkData(FSP_FILE_SYSTEM* FileSystem, PVOID,
    PWSTR FileName, BOOLEAN, PVOID Buffer, PSIZE_T PSize)
{
    auto* self = GetSelf(FileSystem);
    const std::string path = self->ToExt4Path(FileName);
    if (!is_link(path))
        return STATUS_NOT_A_REPARSE_POINT;
    if (!Buffer)   // WinFsp only wants to know if it is a link
        return STATUS_SUCCESS;

    const std::string found = self->FollowLink(path);
    if (found.empty())
        return STATUS_OBJECT_NAME_NOT_FOUND;
    std::wstring target = ext4windows::utf8_to_wide(
        ("/" + found.substr(self->mount_point_.size())).c_str());
    std::replace(target.begin(), target.end(), L'/', L'\\');

    const size_t bytes = target.size() * sizeof(wchar_t);
    const size_t names = offsetof(REPARSE_DATA_BUFFER, SymbolicLinkReparseBuffer.PathBuffer);
    const size_t size = names + 2 * bytes;
    if (size > MAXIMUM_REPARSE_DATA_BUFFER_SIZE)
        return STATUS_NAME_TOO_LONG;
    if (size > *PSize)
        return STATUS_BUFFER_TOO_SMALL;

    auto* data = static_cast<REPARSE_DATA_BUFFER*>(Buffer);
    std::memset(data, 0, names);
    data->ReparseTag = IO_REPARSE_TAG_SYMLINK;
    data->ReparseDataLength = static_cast<USHORT>(size - REPARSE_DATA_BUFFER_HEADER_SIZE);
    auto& link = data->SymbolicLinkReparseBuffer;
    link.Flags = SYMLINK_FLAG_RELATIVE;
    // The name Windows follows, then the same name to show to people
    link.SubstituteNameLength = link.PrintNameLength = static_cast<USHORT>(bytes);
    link.PrintNameOffset = static_cast<USHORT>(bytes);
    std::memcpy(link.PathBuffer, target.data(), bytes);
    std::memcpy(link.PathBuffer + target.size(), target.data(), bytes);
    *PSize = size;
    return STATUS_SUCCESS;
}

Ext4FileSystem* Ext4FileSystem::GetSelf(FSP_FILE_SYSTEM* FileSystem)
{
    return static_cast<Ext4FileSystem*>(FileSystem->UserContext);
}

Ext4FileSystem::Ext4FileSystem()
{
    std::memset(&iface_, 0, sizeof(iface_));

    // Wire up callbacks — tell WinFsp which function to call for each operation
    iface_.GetVolumeInfo = &Ext4FileSystem::OnGetVolumeInfo;
    iface_.GetSecurityByName = &Ext4FileSystem::OnGetSecurityByName;
    iface_.Create = &Ext4FileSystem::OnCreate;
    iface_.Open = &Ext4FileSystem::OnOpen;
    iface_.Overwrite = &Ext4FileSystem::OnOverwrite;
    iface_.Close = &Ext4FileSystem::OnClose;
    iface_.Read = &Ext4FileSystem::OnRead;
    iface_.Write = &Ext4FileSystem::OnWrite;
    iface_.ReadDirectory = &Ext4FileSystem::OnReadDirectory;
    iface_.GetDirInfoByName = &Ext4FileSystem::OnGetDirInfoByName;
    iface_.GetFileInfo = &Ext4FileSystem::OnGetFileInfo;
    iface_.SetBasicInfo = &Ext4FileSystem::OnSetBasicInfo;
    iface_.SetFileSize = &Ext4FileSystem::OnSetFileSize;
    iface_.CanDelete = &Ext4FileSystem::OnCanDelete;
    iface_.GetReparsePoint = &Ext4FileSystem::OnGetReparsePoint;
    iface_.ResolveReparsePoints = &Ext4FileSystem::OnResolveReparsePoints;
    iface_.Rename = &Ext4FileSystem::OnRename;
    iface_.Flush = &Ext4FileSystem::OnFlush;
    iface_.Cleanup = &Ext4FileSystem::OnCleanup;
}

Ext4FileSystem::~Ext4FileSystem()
{
    Unmount();
}

NTSTATUS Ext4FileSystem::Mount(struct ext4_blockdev* bdev, const wchar_t* mount_point,
                                bool read_only, char instance_id)
{
    // As Administrator, WinFsp mounts over a drive that exists and hides it,
    // even C:. GetLogicalDrives has one bit per letter: A is bit 0, B is bit 1.
    // Docs: https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getlogicaldrives
    if (GetLogicalDrives() & (1u << (towupper(mount_point[0]) - L'A'))) {
        dbg("Mount: drive '%ls' is already in use", mount_point);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    if (!ext4windows::load_winfsp()) {
        dbg("Mount: WinFsp is missing or too old");
        return EXT4W_STATUS_WINFSP_MISSING;
    }

    bdev_ = bdev;
    read_only_ = read_only;

    // Generate unique lwext4 names for this instance so multiple
    // filesystems can be mounted simultaneously without collisions.
    device_name_ = std::string("ext4dev_") + instance_id;
    mount_point_ = std::string("/mnt_") + instance_id + "/";

    dbg("Mount: read_only=%d device=%s lwext4_mount=%s",
        (int)read_only, device_name_.c_str(), mount_point_.c_str());

    // Register and mount via lwext4
    dbg("Mount: calling ext4_device_register('%s')", device_name_.c_str());
    int rc = ext4_device_register(bdev_, device_name_.c_str());
    if (rc != EOK) {
        dbg("Mount: ext4_device_register failed rc=%d", rc);
        bdev_ = nullptr;
        return STATUS_UNSUCCESSFUL;
    }
    dbg("Mount: device registered OK");

    // Probe read-write requests with a logical read-only mount first. This
    // lets us reject orphan recovery state that bundled lwext4 cannot safely
    // process. If Linux left ORPHAN_PRESENT set but the checksummed orphan file
    // is valid and completely empty, clear only that superblock feature bit.
    if (!read_only) {
        dbg("Mount: probing superblock read-only before read-write mount");
        rc = ext4_mount(device_name_.c_str(), mount_point_.c_str(), true);
        if (rc != EOK) {
            dbg("Mount: read-only probe mount failed rc=%d", rc);
            ext4_device_unregister(device_name_.c_str());
            bdev_ = nullptr;
            return STATUS_UNSUCCESSFUL;
        }

        struct ext4_sblock* sb = nullptr;
        rc = ext4_get_sblock(mount_point_.c_str(), &sb);
        if (rc != EOK || !sb) {
            dbg("Mount: superblock probe failed rc=%d", rc);
            ext4_umount(mount_point_.c_str());
            ext4_device_unregister(device_name_.c_str());
            bdev_ = nullptr;
            return STATUS_UNSUCCESSFUL;
        }

        uint32_t last_orphan = ext4_get32(sb, last_orphan);
        uint32_t ro_features = ext4_get32(sb, features_read_only);
        uint16_t state = ext4_get16(sb, state);
        bool orphan_recovery_required =
            last_orphan != 0 ||
            (state & EXT4_SUPERBLOCK_STATE_ORPHAN_FS) != 0;

        dbg("Mount: probe last_orphan=%u ro_features=0x%08X "
            "state=0x%04X",
            last_orphan, ro_features, state);

        if (!orphan_recovery_required &&
            (ro_features & EXT4_FRO_COM_ORPHAN_PRESENT) != 0) {
            bool orphan_file_empty = false;
            int orphan_rc = ext4_orphan_file_check_empty(
                mount_point_.c_str(), &orphan_file_empty);
            dbg("Mount: orphan-file validation rc=%d empty=%d",
                orphan_rc, (int)orphan_file_empty);

            if (orphan_rc != EOK || !orphan_file_empty) {
                orphan_recovery_required = true;
            } else {
                ro_features &= ~EXT4_FRO_COM_ORPHAN_PRESENT;
                ext4_set32(sb, features_read_only, ro_features);
                int clear_rc = ext4_sb_write(bdev_, sb);
                if (clear_rc != EOK) {
                    dbg("Mount: failed to clear verified-empty "
                        "ORPHAN_PRESENT rc=%d", clear_rc);
                    ext4_umount(mount_point_.c_str());
                    ext4_device_unregister(device_name_.c_str());
                    bdev_ = nullptr;
                    return STATUS_UNSUCCESSFUL;
                }
                dbg("Mount: verified orphan file is empty; cleared stale "
                    "ORPHAN_PRESENT");
            }
        }

        uint32_t unsupported_ro = ro_features & ~CONFIG_SUPPORTED_FRO_COM;

        int probe_umount_rc = ext4_umount(mount_point_.c_str());
        if (probe_umount_rc != EOK) {
            dbg("Mount: read-only probe unmount failed rc=%d",
                probe_umount_rc);
            ext4_device_unregister(device_name_.c_str());
            bdev_ = nullptr;
            return STATUS_UNSUCCESSFUL;
        }

        if (orphan_recovery_required) {
            dbg("Mount: refusing read-write mount: Linux orphan recovery "
                "is required");
            ext4_device_unregister(device_name_.c_str());
            bdev_ = nullptr;
            return EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED;
        }

        if (unsupported_ro != 0) {
            dbg("Mount: refusing read-write mount: unsupported read-only "
                "compatible features 0x%08X", unsupported_ro);
            ext4_device_unregister(device_name_.c_str());
            bdev_ = nullptr;
            return EXT4W_STATUS_UNSUPPORTED_RW_FEATURE;
        }
    }

    dbg("Mount: calling ext4_mount('%s', '%s', %d)",
        device_name_.c_str(), mount_point_.c_str(), (int)read_only);
    rc = ext4_mount(device_name_.c_str(), mount_point_.c_str(), read_only);
    if (rc != EOK) {
        dbg("Mount: ext4_mount failed rc=%d", rc);
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
        return STATUS_UNSUCCESSFUL;
    }
    dbg("Mount: ext4_mount OK");

    // Without its journal, a crash in the middle of a write could damage the
    // disk. Linux can repair the journal.
    auto refuse_writing = [&] {
        ext4_umount(mount_point_.c_str());
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
        return EXT4W_STATUS_ORPHAN_RECOVERY_REQUIRED;
    };

    // Journal recovery: replay any pending transactions from a previous
    // unclean shutdown (e.g. power loss, crash). This is safe to call even
    // if the filesystem has no journal — lwext4 simply returns EOK.
    rc = ext4_recover(mount_point_.c_str());
    if (rc != EOK && rc != ENOTSUP) {
        dbg("Mount: ext4_recover failed rc=%d", rc);
        if (!read_only)
            return refuse_writing();
    } else {
        dbg("Mount: ext4_recover OK");
    }

    // Start journaling: wraps all future write operations in transactions
    // so they can be rolled back if the system crashes mid-write.
    // Transparent — does nothing if the filesystem has no journal feature.
    if (!read_only) {
        rc = ext4_journal_start(mount_point_.c_str());
        if (rc != EOK) {
            dbg("Mount: ext4_journal_start failed rc=%d", rc);
            return refuse_writing();
        } else {
            dbg("Mount: ext4_journal_start OK");
        }
    }

    // Create WinFsp filesystem
    FSP_FSCTL_VOLUME_PARAMS volume_params;
    std::memset(&volume_params, 0, sizeof(volume_params));
    volume_params.Version = sizeof(FSP_FSCTL_VOLUME_PARAMS);
    volume_params.SectorSize = 512;
    volume_params.SectorsPerAllocationUnit = 8;  // 4KB allocation unit
    volume_params.MaxComponentLength = 255;
    volume_params.FileInfoTimeout = 1000;  // cache metadata for 1 second
    // ext4 is case-sensitive. Advertising it as case-insensitive makes
    // WinFsp normalize existing rename destination components to uppercase
    // when no separate name-normalization callback is present. Those paths
    // do not exist on ext4 (for example /HOME instead of /home), so rename
    // fails. Report the filesystem's real semantics and preserve path case.
    volume_params.CaseSensitiveSearch = TRUE;
    volume_params.CasePreservedNames = TRUE;
    volume_params.UnicodeOnDisk = TRUE;
    volume_params.PersistentAcls = TRUE;
    volume_params.ReparsePoints = TRUE;   // symbolic links
    volume_params.PassQueryDirectoryFileName = TRUE;   // see OnGetDirInfoByName
    volume_params.ReadOnlyVolume = read_only ? TRUE : FALSE;
    // Removed PostCleanupWhenModifiedOnly and PostDispositionWhenNecessaryOnly
    // as they caused duplicate OnClose calls from WinFsp internal threads.
    wcscpy_s(volume_params.FileSystemName,
             sizeof(volume_params.FileSystemName) / sizeof(WCHAR), L"ext4");

    dbg("Mount: calling FspFileSystemCreate");
    NTSTATUS status = FspFileSystemCreate(
        const_cast<PWSTR>(L"" FSP_FSCTL_DISK_DEVICE_NAME),
        &volume_params,
        &iface_,
        &fs_);

    if (!NT_SUCCESS(status)) {
        dbg("Mount: FspFileSystemCreate failed status=0x%08lX", status);
        ext4_umount(mount_point_.c_str());
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
        // The library is there but its driver is not
        return status == STATUS_NO_SUCH_DEVICE ? EXT4W_STATUS_WINFSP_MISSING : status;
    }
    dbg("Mount: FspFileSystemCreate OK");

    fs_->UserContext = this;

    dbg("Mount: calling FspFileSystemSetMountPoint('%ls')", mount_point);
    status = FspFileSystemSetMountPoint(fs_, const_cast<PWSTR>(mount_point));
    if (!NT_SUCCESS(status)) {
        dbg("Mount: FspFileSystemSetMountPoint failed status=0x%08lX", status);
        FspFileSystemDelete(fs_);
        fs_ = nullptr;
        ext4_umount(mount_point_.c_str());
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
        return status;
    }
    dbg("Mount: FspFileSystemSetMountPoint OK");

    // Use 1 dispatcher thread. lwext4 is not thread-safe, so concurrent
    // callbacks corrupt its internal state. A global mutex protects all calls.
    dbg("Mount: calling FspFileSystemStartDispatcher");
    status = FspFileSystemStartDispatcher(fs_, 1);
    if (!NT_SUCCESS(status)) {
        dbg("Mount: FspFileSystemStartDispatcher failed status=0x%08lX", status);
        FspFileSystemDelete(fs_);
        fs_ = nullptr;
        ext4_umount(mount_point_.c_str());
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
        return status;
    }
    dbg("Mount: FspFileSystemStartDispatcher OK");

    return STATUS_SUCCESS;
}

void Ext4FileSystem::Unmount()
{
    if (fs_) {
        FspFileSystemStopDispatcher(fs_);
        FspFileSystemDelete(fs_);
        fs_ = nullptr;
    }

    // Free any deferred contexts
    for (auto* p : deferred_delete_)
        delete static_cast<Ext4FileContext*>(p);
    deferred_delete_.clear();

    if (bdev_) {
        // Stop journaling before unmount — flushes all pending transactions
        // to disk, ensuring the filesystem is in a consistent state.
        if (!read_only_) {
            int rc = ext4_journal_stop(mount_point_.c_str());
            dbg("Unmount: ext4_journal_stop rc=%d", rc);
        }

        ext4_cache_flush(mount_point_.c_str());
        ext4_umount(mount_point_.c_str());
        ext4_device_unregister(device_name_.c_str());
        bdev_ = nullptr;
    }
}

// --- WinFsp Callbacks ---

NTSTATUS NTAPI Ext4FileSystem::OnGetVolumeInfo(FSP_FILE_SYSTEM* FileSystem,
    FSP_FSCTL_VOLUME_INFO* VolumeInfo)
{
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    dbg("GetVolumeInfo");
    struct ext4_mount_stats stats;
    std::memset(&stats, 0, sizeof(stats));

    int rc = ext4_mount_point_stats(self->mount_point_.c_str(), &stats);
    if (rc != EOK)
        return STATUS_UNSUCCESSFUL;

    VolumeInfo->TotalSize = stats.blocks_count * stats.block_size;
    VolumeInfo->FreeSize = stats.free_blocks_count * stats.block_size;

    // Volume label — read from the ext4 superblock.
    // The volume_name field is set when the filesystem is created
    // (e.g. `mkfs.ext4 -L "arch_root" /dev/sda2`). It's stored in
    // the superblock as a 16-byte UTF-8 string.
    //
    // If the volume has a label, we show it (e.g. "arch_root").
    // If it's empty, we show "Ext4 Volume" as a friendly default
    // instead of just "Local Disk".
    //
    // stats.volume_name is a char[16] from ext4_mount_point_stats().
    // Docs: https://github.com/gkostka/lwext4 (ext4.h, ext4_mount_stats)
    const char* label = stats.volume_name;
    wchar_t wlabel[64] = {};

    if (label[0] != '\0') {
        // Convert UTF-8 volume name to wide string for Windows
        MultiByteToWideChar(CP_UTF8, 0, label, -1, wlabel, 64);
    } else {
        wcscpy_s(wlabel, ext4windows::NO_LABEL);
    }

    dbg("GetVolumeInfo: label='%s' total=%llu free=%llu",
        label, VolumeInfo->TotalSize, VolumeInfo->FreeSize);

    wcscpy_s(VolumeInfo->VolumeLabel,
             sizeof(VolumeInfo->VolumeLabel) / sizeof(WCHAR), wlabel);
    VolumeInfo->VolumeLabelLength =
        static_cast<UINT16>(wcslen(VolumeInfo->VolumeLabel) * sizeof(WCHAR));

    return STATUS_SUCCESS;
}

NTSTATUS Ext4FileSystem::FillFileInfo(const char* path,
    FSP_FSCTL_FILE_INFO* FileInfo)
{
    std::memset(FileInfo, 0, sizeof(*FileInfo));

    // Try to open as file first
    ext4_file f;
    std::memset(&f, 0, sizeof(f));

    bool is_directory = false;
    const bool link = is_link(path);
    int rc = link ? EOK : ext4_fopen(&f, path, "rb");
    if (link) {
        is_directory = LeadsToDirectory(path);
    } else if (rc == EOK) {
        // It's a file
        FileInfo->FileAttributes = FILE_ATTRIBUTE_NORMAL;
        FileInfo->FileSize = ext4_fsize(&f);
        FileInfo->AllocationSize =
            (FileInfo->FileSize + 4095) & ~4095ULL; // Round up to 4KB
        ext4_fclose(&f);
    } else {
        // Try as directory
        ext4_dir d;
        std::memset(&d, 0, sizeof(d));

        rc = ext4_dir_open(&d, path);
        if (rc != EOK)
            return STATUS_OBJECT_NAME_NOT_FOUND;

        FileInfo->FileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        FileInfo->FileSize = 0;
        FileInfo->AllocationSize = 0;
        ext4_dir_close(&d);
        is_directory = true;
    }

    // ── Linux permission mapping ──────────────────────────────
    // Read the ext4 inode mode bits (standard POSIX format):
    //   Bits 0-2: others (rwx)
    //   Bits 3-5: group  (rwx)
    //   Bits 6-8: owner  (rwx)
    //   Bits 12-15: file type (regular, directory, symlink, etc.)
    //
    // In Python terms: os.stat(file).st_mode & 0o777 gives the
    // permission bits. 0o755 = rwxr-xr-x, 0o644 = rw-r--r--.
    //
    // We map these to Windows file attributes:
    //   - If owner has no write permission → FILE_ATTRIBUTE_READONLY
    //   - Hidden files (name starts with '.') → FILE_ATTRIBUTE_HIDDEN
    //
    // Docs: https://en.cppreference.com/w/cpp/filesystem/perms
    //       https://learn.microsoft.com/en-us/windows/win32/fileio/file-attribute-constants
    // Hidden files: in Linux, files starting with '.' are hidden.
    uint32_t mode = 0;
    if (ext4_mode_get(path, &mode) != EOK)
        mode = 0200;  // unknown: do not mark it read-only
    const char* slash = strrchr(path, '/');
    FileInfo->FileAttributes = ext4windows::ext4_mode_to_win_attributes(
        mode, is_directory, slash ? slash + 1 : path);
    if (link) {
        FileInfo->FileAttributes &= ~FILE_ATTRIBUTE_NORMAL;   // only valid alone
        FileInfo->FileAttributes |= FILE_ATTRIBUTE_REPARSE_POINT;
    }

    // Read timestamps from ext4 (POSIX seconds → Windows FILETIME)
    uint32_t atime = 0, mtime = 0, ctime = 0, crtime = 0;
    ext4_atime_get(path, &atime);
    ext4_mtime_get(path, &mtime);
    ext4_ctime_get(path, &ctime);
    ext4_crtime_get(path, &crtime);  // real creation time (ext4 extended inode)

    // If crtime is not available (old filesystem), fall back to ctime
    if (crtime == 0)
        crtime = ctime;

    FileInfo->CreationTime   = ext4windows::posix_to_windows_filetime(crtime);  // ext4 crtime → Windows creation time
    FileInfo->LastAccessTime = ext4windows::posix_to_windows_filetime(atime);
    FileInfo->LastWriteTime  = ext4windows::posix_to_windows_filetime(mtime);
    FileInfo->ChangeTime     = ext4windows::posix_to_windows_filetime(ctime);   // ext4 ctime → Windows change time
    FileInfo->IndexNumber = 0;
    FileInfo->HardLinks = 1;
    FileInfo->ReparseTag = link ? IO_REPARSE_TAG_SYMLINK : 0;

    return STATUS_SUCCESS;
}

NTSTATUS NTAPI Ext4FileSystem::OnGetSecurityByName(FSP_FILE_SYSTEM* FileSystem,
    PWSTR FileName, PUINT32 PFileAttributes,
    PSECURITY_DESCRIPTOR SecurityDescriptor,
    SIZE_T* PSecurityDescriptorSize)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    std::string path = self->ToExt4Path(FileName);
    dbg("GetSecurityByName: '%s'", path.c_str());
    // Check if the file/directory exists and get attributes
    FSP_FSCTL_FILE_INFO file_info;
    std::memset(&file_info, 0, sizeof(file_info));

    NTSTATUS status = self->FillFileInfo(path.c_str(), &file_info);
    if (!NT_SUCCESS(status)) {
        // The path may go through a link. Tell Windows which part it is.
        if (FspFileSystemFindReparsePoint(FileSystem, &Ext4FileSystem::LinkData,
                                          nullptr, FileName, PFileAttributes))
            return STATUS_REPARSE;
        return status;
    }

    if (PFileAttributes)
        *PFileAttributes = file_info.FileAttributes;

    // ── Security descriptor from ext4 permissions ──────────────
    // Build a Windows security descriptor based on the ext4 inode
    // mode bits. This tells Windows who can read/write/execute.
    //
    // SDDL (Security Descriptor Definition Language) is a string
    // format for security descriptors. Think of it like a mini-language
    // for expressing "who can do what" — similar to chmod in Linux.
    //
    // Format: "O:owner G:group D:(ACE)(ACE)..."
    //   O:BA = Owner is BUILTIN\Administrators
    //   G:BA = Group is BUILTIN\Administrators
    //   D:   = DACL (Discretionary Access Control List)
    //   A    = Allow
    //   GA   = Generic All (full access)
    //   GR   = Generic Read
    //   GX   = Generic Execute
    //   GW   = Generic Write
    //   WD   = World (Everyone)
    //   BA   = BUILTIN\Administrators
    //
    // We map ext4 permissions like this:
    //   Owner rwx → Administrators get corresponding access
    //   Others rwx → Everyone gets corresponding access
    //
    // Docs: https://learn.microsoft.com/en-us/windows/win32/secauthz/
    //       security-descriptor-definition-language
    if (PSecurityDescriptorSize) {
        // Read ext4 mode bits for this file
        uint32_t mode = 0;
        int mode_rc = ext4_mode_get(path.c_str(), &mode);
        dbg("  mode_get('%s') rc=%d mode=0%03o", path.c_str(), mode_rc, mode);

        // Build a Windows security descriptor from ext4 permissions.
        //
        // We use SDDL (Security Descriptor Definition Language) — a
        // string format that describes "who can do what". Think of it
        // like chmod notation but for Windows.
        //
        // We use NUMERIC access masks (hex) instead of symbolic rights
        // (like GR, GW) because concatenated symbolic rights (GRGWGX)
        // are unreliable across Windows versions.
        //
        // The access mask bits we care about:
        //   0x00120089 = FILE_GENERIC_READ (read files, list dirs)
        //   0x00120116 = FILE_GENERIC_WRITE (write files, create)
        //   0x001200A0 = FILE_GENERIC_EXECUTE (traverse dirs)
        //   0x001F01FF = FILE_ALL_ACCESS (full control)
        //
        // Docs: https://learn.microsoft.com/en-us/windows/win32/secauthz/
        //       security-descriptor-definition-language
        // Docs: https://learn.microsoft.com/en-us/windows/win32/fileio/
        //       file-access-rights-constants

        // Map ext4 owner bits (6-8) to a Windows access mask
        DWORD owner_mask = 0;
        if (mode & 0400) owner_mask |= 0x00120089;  // read
        if (mode & 0200) owner_mask |= 0x00120116;  // write
        if (mode & 0100) owner_mask |= 0x001200A0;  // execute

        // Windows requires DELETE access on the object for rename/delete,
        // while POSIX/ext4 controls removal through write+execute permission
        // on the parent directory. Reflect the ext4 rule in the Windows ACL
        // so a writable parent does not become an unexpected "Access denied".
        if (!self->read_only_ && path != self->mount_point_) {
            std::string parent_path = self->mount_point_;
            size_t separator = path.find_last_of('/');
            if (separator != std::string::npos &&
                separator >= self->mount_point_.size()) {
                parent_path = path.substr(0, separator);
            }

            uint32_t parent_mode = 0;
            if (ext4_mode_get(parent_path.c_str(), &parent_mode) == EOK &&
                (parent_mode & 0300) == 0300) {
                owner_mask |= DELETE;
            }
        }

        // A writable, searchable directory may remove its children.
        if (!self->read_only_ &&
            (file_info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            (mode & 0300) == 0300) {
            owner_mask |= FILE_DELETE_CHILD;
        }

        if (owner_mask == 0) owner_mask = 0x00120089; // fallback: read

        // Map ext4 permissions for Everyone (WD).
        // Windows doesn't have uid/gid — the current user IS the owner.
        // So we grant Everyone the OWNER-level permissions, not the
        // "others" bits. This ensures the user can write to directories
        // like /root (mode 755) where "others" have no write access.
        // We still restrict based on owner bits, so ext4 readonly files
        // (mode 444) remain read-only in Windows too.
        DWORD other_mask = owner_mask;

        // Build SDDL string:
        //   O:WD   = Owner is Everyone (WD = World)
        //   G:WD   = Group is Everyone
        //   D:P    = Protected DACL (won't inherit from parent)
        //   (A;;mask;;;BA) = Allow Administrators the owner-level access
        //   (A;;mask;;;WD) = Allow Everyone the others-level access
        wchar_t sddl[256];
        swprintf(sddl, 256,
            L"O:WDG:WDD:P(A;;0x%08lx;;;BA)(A;;0x%08lx;;;WD)",
            owner_mask, other_mask);

        dbg("  SDDL: '%ls'", sddl);

        PSECURITY_DESCRIPTOR sd = nullptr;
        ULONG sd_size = 0;

        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl, SDDL_REVISION_1, &sd, &sd_size))
        {
            dbg("  SDDL parse FAILED err=%lu, using full-access fallback",
                GetLastError());
            // Fallback: full access to Everyone
            ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:WDG:WDD:P(A;;0x001f01ff;;;WD)", SDDL_REVISION_1,
                &sd, &sd_size);
        }

        if (*PSecurityDescriptorSize < sd_size) {
            *PSecurityDescriptorSize = sd_size;
            LocalFree(sd);
            return STATUS_BUFFER_OVERFLOW;
        }

        *PSecurityDescriptorSize = sd_size;
        if (SecurityDescriptor)
            memcpy(SecurityDescriptor, sd, sd_size);

        LocalFree(sd);
    }


    return STATUS_SUCCESS;
}

// What Windows is told when something could not be written
static NTSTATUS write_error(int rc)
{
    return rc == ENOSPC ? STATUS_DISK_FULL : STATUS_UNSUCCESSFUL;
}

NTSTATUS NTAPI Ext4FileSystem::OnCreate(FSP_FILE_SYSTEM* FileSystem,
    PWSTR FileName, UINT32 CreateOptions, UINT32 GrantedAccess,
    UINT32 FileAttributes, PSECURITY_DESCRIPTOR SecurityDescriptor,
    UINT64 AllocationSize,
    PVOID* PFileContext, FSP_FSCTL_FILE_INFO* FileInfo)
{
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());

    // NOTE: We intentionally do NOT free deferred_delete_ contexts here.
    // Freeing memory allows 'new' to reuse the same address, which causes
    // the ABA problem: a stale WinFsp Close call targets the new context
    // at the recycled address. By never freeing, addresses are unique and
    // stale Closes are always caught by the valid_contexts_ check.
    // Memory is freed on Unmount. ~100 bytes per Open, negligible.

    std::string path = self->ToExt4Path(FileName);
    bool is_directory = (CreateOptions & FILE_DIRECTORY_FILE) != 0;
    dbg("Create: '%s' is_dir=%d", path.c_str(), (int)is_directory);

    // lwext4 would empty an existing file, and accept an existing folder.
    // Windows calls OnOverwrite when replacing the file is what it wants.
    if (ext4_inode_exist(path.c_str(), EXT4_DE_UNKNOWN) == EOK)
        return STATUS_OBJECT_NAME_COLLISION;

    if (is_directory) {
        // Create directory on the ext4 filesystem
        int rc = ext4_dir_mk(path.c_str());
        if (rc != EOK)
            return write_error(rc);
    } else {
        // Create file by opening in "wb" mode (truncate/create)
        ext4_file f;
        std::memset(&f, 0, sizeof(f));

        int rc = ext4_fopen(&f, path.c_str(), "wb");
        if (rc != EOK)
            return write_error(rc);
        ext4_fclose(&f);
    }

    if (!inherit_created_metadata(path, self->mount_point_, is_directory)) {
        dbg("Create: failed to apply inherited metadata, rolling back '%s'",
            path.c_str());
        if (is_directory)
            ext4_dir_rm(path.c_str());
        else
            ext4_fremove(path.c_str());
        return STATUS_UNSUCCESSFUL;
    }

    // lwext4 deliberately leaves timestamp updates to its caller. Without
    // this, newly created entries appear in Windows as 1 January 1970.
    set_created_timestamps(path.c_str());

    // Don't keep ext4 handles open — each callback opens its own.
    NTSTATUS status = self->FillFileInfo(path.c_str(), FileInfo);
    if (!NT_SUCCESS(status))
        return status;

    auto* ctx = new Ext4FileContext{};
    ctx->path.assign(FileName);
    ctx->is_directory = is_directory;
    std::memset(&ctx->file, 0, sizeof(ctx->file));
    std::memset(&ctx->dir, 0, sizeof(ctx->dir));

    *PFileContext = ctx;
    self->valid_contexts_.insert(ctx);

    return STATUS_SUCCESS;
}

NTSTATUS NTAPI Ext4FileSystem::OnOverwrite(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, UINT32 FileAttributes, BOOLEAN ReplaceFileAttributes,
    UINT64 AllocationSize, FSP_FSCTL_FILE_INFO* FileInfo)
{
    // Overwrite: truncate existing file to 0 bytes and reopen for writing.
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;

    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("Overwrite: '%s'", path.c_str());

    // Truncate file to 0 by opening in "wb" mode (write-only, truncate)
    ext4_file f;
    std::memset(&f, 0, sizeof(f));

    int rc = ext4_fopen(&f, path.c_str(), "wb");
    if (rc != EOK)
        return STATUS_UNSUCCESSFUL;
    ext4_fclose(&f);

    set_modified_timestamps(path.c_str());

    return self->FillFileInfo(path.c_str(), FileInfo);
}

NTSTATUS NTAPI Ext4FileSystem::OnOpen(FSP_FILE_SYSTEM* FileSystem,
    PWSTR FileName, UINT32 CreateOptions, UINT32 GrantedAccess,
    PVOID* PFileContext, FSP_FSCTL_FILE_INFO* FileInfo)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());

    // NOTE: We intentionally do NOT free deferred_delete_ contexts here.
    // See OnCreate comment for the ABA problem explanation.

    std::string path = self->ToExt4Path(FileName);
    dbg("Open: '%s'", path.c_str());

    // This also checks that the path exists. No handle stays open: they are
    // opened per operation in OnRead/OnWrite/OnReadDirectory, to avoid a leak
    // from WinFsp sending mismatched Close calls.
    NTSTATUS status = self->FillFileInfo(path.c_str(), FileInfo);
    if (!NT_SUCCESS(status))
        return status;

    auto* ctx = new Ext4FileContext{};
    ctx->path.assign(FileName);
    ctx->is_directory = (FileInfo->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    ctx->is_link = (FileInfo->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    std::memset(&ctx->file, 0, sizeof(ctx->file));
    std::memset(&ctx->dir, 0, sizeof(ctx->dir));

    *PFileContext = ctx;
    self->valid_contexts_.insert(ctx);

    return STATUS_SUCCESS;
}

VOID NTAPI Ext4FileSystem::OnClose(FSP_FILE_SYSTEM* FileSystem, PVOID FileContext)
{
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx) return;

    // Guard against double-close: WinFsp internal threads may call
    // OnClose twice for the same context pointer.
    if (self->valid_contexts_.find(ctx) == self->valid_contexts_.end()) {
        dbg("Close: skipping double-close ctx=%p", (void*)ctx);
        return;
    }
    self->valid_contexts_.erase(ctx);
    FspFileSystemDeleteDirectoryBuffer(&ctx->listing);

    dbg("Close: '%ls' is_dir=%d closed=%d",
        ctx->path.c_str(), (int)ctx->is_directory, (int)ctx->closed);

    // No ext4 handles to close — OnOpen doesn't keep them open.
    // Defer freeing the memory so stale Close calls from WinFsp
    // don't hit a reused address.
    self->deferred_delete_.push_back(ctx);
}

NTSTATUS NTAPI Ext4FileSystem::OnRead(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PVOID Buffer, UINT64 Offset, ULONG Length,
    PULONG PBytesTransferred)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;
    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("Read: '%s' offset=%llu len=%lu", path.c_str(), Offset, Length);

    // Reopen for reading at the right offset
    ext4_file f;
    std::memset(&f, 0, sizeof(f));

    int rc = ext4_fopen(&f, path.c_str(), "rb");
    if (rc != EOK) {
        dbg("Read: fopen failed rc=%d", rc);
        return STATUS_UNSUCCESSFUL;
    }

    rc = ext4_fseek(&f, Offset, SEEK_SET);
    if (rc != EOK) {
        dbg("Read: fseek failed rc=%d", rc);
        ext4_fclose(&f);
        return STATUS_UNSUCCESSFUL;
    }

    size_t bytes_read = 0;
    rc = ext4_fread(&f, Buffer, Length, &bytes_read);
    dbg("Read: fread rc=%d bytes_read=%zu", rc, bytes_read);
    ext4_fclose(&f);

    if (rc != EOK && rc != ENODATA)
        return STATUS_UNSUCCESSFUL;

    *PBytesTransferred = static_cast<ULONG>(bytes_read);

    return STATUS_SUCCESS;
}

NTSTATUS NTAPI Ext4FileSystem::OnWrite(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PVOID Buffer, UINT64 Offset, ULONG Length,
    BOOLEAN WriteToEndOfFile, BOOLEAN ConstrainedIo,
    PULONG PBytesTransferred, FSP_FSCTL_FILE_INFO* FileInfo)
{
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;

    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("Write: '%s' offset=%llu len=%lu eof=%d constrained=%d",
        path.c_str(), Offset, Length, (int)WriteToEndOfFile, (int)ConstrainedIo);

    // Reopen file for each write (lwext4 seek is unreliable on open handles)
    ext4_file f;
    std::memset(&f, 0, sizeof(f));

    int rc = ext4_fopen(&f, path.c_str(), "r+b");
    if (rc != EOK) {
        dbg("Write: fopen failed rc=%d", rc);
        return STATUS_UNSUCCESSFUL;
    }

    uint64_t file_size = ext4_fsize(&f);
    uint64_t write_offset = WriteToEndOfFile ? file_size : Offset;
    ULONG write_length = Length;

    // ConstrainedIo: cannot write beyond current file size
    if (ConstrainedIo) {
        if (write_offset >= file_size) {
            ext4_fclose(&f);
            *PBytesTransferred = 0;
            return STATUS_SUCCESS;
        }
        if (write_offset + write_length > file_size)
            write_length = static_cast<ULONG>(file_size - write_offset);
    }

    // Writing past the end leaves a gap that must read as zeros
    if (write_offset > file_size)
        rc = grow_file(&f, self->mount_point_, write_offset);
    if (rc == EOK)
        rc = ext4_fseek(&f, write_offset, SEEK_SET);
    if (rc != EOK) {
        dbg("Write: fseek failed rc=%d file_size=%llu offset=%llu",
            rc, file_size, write_offset);
        ext4_fclose(&f);
        return write_error(rc);
    }

    size_t bytes_written = 0;
    rc = ext4_fwrite(&f, Buffer, write_length, &bytes_written);
    ext4_fclose(&f);

    if (rc != EOK || bytes_written != write_length) {
        dbg("Write: fwrite failed rc=%d requested=%lu written=%zu",
            rc, write_length, bytes_written);
        return write_error(rc);
    }

    *PBytesTransferred = static_cast<ULONG>(bytes_written);

    set_modified_timestamps(path.c_str());

    return self->FillFileInfo(path.c_str(), FileInfo);
}

NTSTATUS NTAPI Ext4FileSystem::OnReadDirectory(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR Pattern, PWSTR Marker,
    PVOID Buffer, ULONG Length, PULONG PBytesTransferred)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || !ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;
    std::string dir_path = self->ToExt4Path(ctx->path.c_str());
    dbg("ReadDirectory: '%s'", dir_path.c_str());

    // Open directory locally for enumeration — we don't keep handles
    // open in the context to avoid leaks from WinFsp mismatched Close calls.
    ext4_dir d;
    std::memset(&d, 0, sizeof(d));

    int rc = ext4_dir_open(&d, dir_path.c_str());
    if (rc != EOK)
        return STATUS_UNSUCCESSFUL;

    // Windows asks for a big folder in pieces and passes the last name it got
    // as Marker. WinFsp keeps the sorted list and finds the next piece in it,
    // even if that file was deleted in between. We fill it on the first call.
    //
    // Docs: https://winfsp.dev/doc/WinFsp-Tutorial/#directory-operations
    NTSTATUS status = STATUS_SUCCESS;
    const bool fill = FspFileSystemAcquireDirectoryBuffer(
        &ctx->listing, Marker == nullptr, &status) != FALSE;
    const ext4_direntry* entry;

    // Adds one line to the list
    auto add = [&](const wchar_t* name, const std::string& path) {
        union {
            UINT8 bytes[sizeof(FSP_FSCTL_DIR_INFO) + 256 * sizeof(WCHAR)];
            FSP_FSCTL_DIR_INFO info;
        } line;
        std::memset(&line, 0, sizeof(line));
        line.info.Size = static_cast<UINT16>(
            offsetof(FSP_FSCTL_DIR_INFO, FileNameBuf) + wcslen(name) * sizeof(WCHAR));
        self->FillFileInfo(path.c_str(), &line.info.FileInfo);
        wcscpy_s(line.info.FileNameBuf, 256, name);
        return FspFileSystemFillDirectoryBuffer(&ctx->listing, &line.info, &status) != FALSE;
    };

    // Windows expects "." (the folder itself) and ".." (the one above) in every
    // folder but the root. Without them an empty folder answers "file not found".
    if (fill && dir_path != self->mount_point_ && add(L".", dir_path))
        add(L"..", parent_path_for(dir_path, self->mount_point_));

    while (fill && NT_SUCCESS(status) && (entry = ext4_dir_entry_next(&d)) != nullptr) {
        // Skip . and ..
        if (entry->name_length == 1 && entry->name[0] == '.')
            continue;
        if (entry->name_length == 2 && entry->name[0] == '.' && entry->name[1] == '.')
            continue;

        // Convert entry name to wide string
        char name_buf[256] = {};
        std::memcpy(name_buf, entry->name, entry->name_length);
        name_buf[entry->name_length] = '\0';

        wchar_t wide_name[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, name_buf, -1, wide_name, 256);

        // Build full path for stat
        std::string entry_path = dir_path;
        if (entry_path.back() != '/')
            entry_path += '/';
        entry_path += name_buf;

        if (!add(wide_name, entry_path))
            break;
    }
    if (fill)
        FspFileSystemReleaseDirectoryBuffer(&ctx->listing);
    ext4_dir_close(&d);

    if (!NT_SUCCESS(status))
        return status;
    FspFileSystemReadDirectoryBuffer(&ctx->listing, Marker, Buffer, Length,
                                     PBytesTransferred);
    return STATUS_SUCCESS;
}

// Windows asks for one file of a folder by its name. Without this, WinFsp
// would list the whole folder and look for the name in the list.
// The caller gives room for a name of 255 characters after DirInfo.
NTSTATUS NTAPI Ext4FileSystem::OnGetDirInfoByName(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR FileName, FSP_FSCTL_DIR_INFO* DirInfo)
{
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || !ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;

    const size_t length = wcslen(FileName);
    if (length > 255)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    std::wstring path = ctx->path;
    if (path.empty() || path.back() != L'\\')
        path += L'\\';
    path += FileName;

    NTSTATUS status = self->FillFileInfo(self->ToExt4Path(path.c_str()).c_str(), &DirInfo->FileInfo);
    if (!NT_SUCCESS(status))
        return status;
    DirInfo->Size = static_cast<UINT16>(
        offsetof(FSP_FSCTL_DIR_INFO, FileNameBuf) + length * sizeof(WCHAR));
    std::memcpy(DirInfo->FileNameBuf, FileName, length * sizeof(WCHAR));
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI Ext4FileSystem::OnGetFileInfo(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, FSP_FSCTL_FILE_INFO* FileInfo)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx) return STATUS_INVALID_HANDLE;
    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("GetFileInfo: '%s'", path.c_str());

    NTSTATUS r = self->FillFileInfo(path.c_str(), FileInfo);

    return r;
}

NTSTATUS NTAPI Ext4FileSystem::OnSetBasicInfo(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, UINT32 FileAttributes,
    UINT64 CreationTime, UINT64 LastAccessTime, UINT64 LastWriteTime,
    UINT64 ChangeTime, FSP_FSCTL_FILE_INFO* FileInfo)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());

    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx) return STATUS_INVALID_HANDLE;

    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("SetBasicInfo: '%s'", path.c_str());

    if (self->read_only_)
        return self->FillFileInfo(path.c_str(), FileInfo);

    // Convert FILETIME to POSIX seconds
    if (LastAccessTime != 0) {
        uint32_t atime = ext4windows::windows_filetime_to_posix(LastAccessTime);
        ext4_atime_set(path.c_str(), atime);
    }

    if (LastWriteTime != 0) {
        uint32_t mtime = ext4windows::windows_filetime_to_posix(LastWriteTime);
        ext4_mtime_set(path.c_str(), mtime);
    }

    if (CreationTime != 0) {
        uint32_t crtime = ext4windows::windows_filetime_to_posix(CreationTime);
        ext4_crtime_set(path.c_str(), crtime);  // write to ext4 crtime, not ctime
    }

    if (ChangeTime != 0) {
        uint32_t ctime = ext4windows::windows_filetime_to_posix(ChangeTime);
        ext4_ctime_set(path.c_str(), ctime);
    }

    NTSTATUS r2 = self->FillFileInfo(path.c_str(), FileInfo);

    return r2;
}

NTSTATUS NTAPI Ext4FileSystem::OnSetFileSize(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, UINT64 NewSize, BOOLEAN SetAllocationSize,
    FSP_FSCTL_FILE_INFO* FileInfo)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());

    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx || ctx->is_directory)
        return STATUS_INVALID_DEVICE_REQUEST;

    dbg("SetFileSize: '%ls' new_size=%llu alloc=%d",
        ctx->path.c_str(), NewSize, (int)SetAllocationSize);

    if (SetAllocationSize)
        return self->FillFileInfo(
            self->ToExt4Path(ctx->path.c_str()).c_str(), FileInfo);
    std::string path = self->ToExt4Path(ctx->path.c_str());

    ext4_file f;
    std::memset(&f, 0, sizeof(f));

    int rc = ext4_fopen(&f, path.c_str(), "r+b");
    if (rc != EOK) {
        dbg("SetFileSize: fopen failed rc=%d", rc);
        return STATUS_UNSUCCESSFUL;
    }

    uint64_t old_size = ext4_fsize(&f);
    dbg("SetFileSize: truncate old_size=%llu new_size=%llu",
        old_size, NewSize);
    rc = NewSize > old_size ? grow_file(&f, self->mount_point_, NewSize)
                            : ext4_ftruncate(&f, NewSize);
    ext4_fclose(&f);

    if (rc != EOK) {
        dbg("SetFileSize: ext4_ftruncate failed rc=%d", rc);
        return write_error(rc);
    }

    set_modified_timestamps(path.c_str());

    return self->FillFileInfo(path.c_str(), FileInfo);
}

NTSTATUS NTAPI Ext4FileSystem::OnCanDelete(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR FileName)
{
    // Check if a file/directory can be deleted (directories must be empty).
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    if (!ctx) return STATUS_INVALID_HANDLE;
    dbg("CanDelete: '%ls' is_dir=%d", ctx->path.c_str(), (int)ctx->is_directory);

    std::string path = self->ToExt4Path(ctx->path.c_str());
    if (!can_remove(path))
        return STATUS_ACCESS_DENIED;

    // Deleting a link to a folder does not touch what is in the folder
    if (ctx->is_directory && !ctx->is_link) {
        // Check if directory is empty
        ext4_dir d;
        std::memset(&d, 0, sizeof(d));

        int rc = ext4_dir_open(&d, path.c_str());
        if (rc != EOK)
            return STATUS_UNSUCCESSFUL;

        const ext4_direntry* entry;
        bool has_entries = false;

        while ((entry = ext4_dir_entry_next(&d)) != nullptr) {
            // Skip . and ..
            if (entry->name_length == 1 && entry->name[0] == '.')
                continue;
            if (entry->name_length == 2 && entry->name[0] == '.' && entry->name[1] == '.')
                continue;

            has_entries = true;
            break;
        }

        ext4_dir_close(&d);

        if (has_entries)
            return STATUS_DIRECTORY_NOT_EMPTY;
    }

    return STATUS_SUCCESS;
}

// Windows asks what a link that it has open points to
NTSTATUS NTAPI Ext4FileSystem::OnGetReparsePoint(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR FileName, PVOID Buffer, PSIZE_T PSize)
{
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    return LinkData(FileSystem, FileContext, FileName, FALSE, Buffer, PSize);
}

// Windows asks for the real path of something reached through links
NTSTATUS NTAPI Ext4FileSystem::OnResolveReparsePoints(FSP_FILE_SYSTEM* FileSystem,
    PWSTR FileName, UINT32 ReparsePointIndex, BOOLEAN ResolveLastPathComponent,
    PIO_STATUS_BLOCK PIoStatus, PVOID Buffer, PSIZE_T PSize)
{
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    dbg("ResolveReparsePoints: '%ls'", FileName);
    return FspFileSystemResolveReparsePoints(FileSystem, &Ext4FileSystem::LinkData,
        nullptr, FileName, ReparsePointIndex, ResolveLastPathComponent,
        PIoStatus, Buffer, PSize);
}

NTSTATUS NTAPI Ext4FileSystem::OnRename(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR FileName, PWSTR NewFileName,
    BOOLEAN ReplaceIfExists)
{
    // Rename or move a file/directory.
    // lwext4 cannot rename a file while it has an open handle, so we must
    // close the handle first, perform the rename, then reopen with the new path.
    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);

    // Use ctx->path for the old path — WinFsp may pass FileName in
    // uppercase, but ext4 is case-sensitive and needs the original case.
    std::string old_path = ctx ? self->ToExt4Path(ctx->path.c_str())
                               : self->ToExt4Path(FileName);
    std::string new_path = self->ToExt4Path(NewFileName);
    dbg("Rename: '%s' -> '%s' replace=%d",
        old_path.c_str(), new_path.c_str(), (int)ReplaceIfExists);

    if (old_path == new_path)
        return STATUS_SUCCESS;

    const bool replacing =
        ext4_inode_exist(new_path.c_str(), EXT4_DE_UNKNOWN) == EOK;
    if (replacing && !ReplaceIfExists)
        return STATUS_OBJECT_NAME_COLLISION;
    // Windows never replaces a folder, nor a file by a folder
    if (replacing) {
        ext4_dir d;
        std::memset(&d, 0, sizeof(d));
        const bool over_folder = ext4_dir_open(&d, new_path.c_str()) == EOK;
        if (over_folder)
            ext4_dir_close(&d);
        if (over_folder || (ctx && ctx->is_directory) || !can_remove(new_path))
            return STATUS_ACCESS_DENIED;
    }

    // lwext4 cannot replace. Put the old file aside instead of deleting it
    // first, so its content survives if the rename fails half way.
    std::string aside;
    if (replacing) {
        const std::string folder = new_path.substr(0, new_path.rfind('/') + 1);
        for (int i = 0; aside.empty() ||
                        ext4_inode_exist(aside.c_str(), EXT4_DE_UNKNOWN) == EOK; i++)
            aside = folder + ".ext4windows-replaced-" + std::to_string(i);
        if (ext4_frename(new_path.c_str(), aside.c_str()) != EOK)
            return STATUS_UNSUCCESSFUL;
    }

    // No ext4 handles to close — we don't keep them open.
    int rc = ext4_frename(old_path.c_str(), new_path.c_str());
    dbg("Rename: ext4_frename rc=%d", rc);
    if (rc != EOK) {
        if (replacing)
            ext4_frename(aside.c_str(), new_path.c_str());
        return STATUS_UNSUCCESSFUL;
    }
    if (replacing)
        ext4_fremove(aside.c_str());

    // Update the stored path so future callbacks use the new name
    if (ctx)
        ctx->path.assign(NewFileName);

    return STATUS_SUCCESS;
}

NTSTATUS NTAPI Ext4FileSystem::OnFlush(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, FSP_FSCTL_FILE_INFO* FileInfo)
{

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    dbg("Flush");
    if (!self->read_only_)
        ext4_cache_flush(self->mount_point_.c_str());

    if (FileContext && FileInfo) {
        auto* ctx = static_cast<Ext4FileContext*>(FileContext);
        std::string path = self->ToExt4Path(ctx->path.c_str());
        return self->FillFileInfo(path.c_str(), FileInfo);
    }

    return STATUS_SUCCESS;
}

VOID NTAPI Ext4FileSystem::OnCleanup(FSP_FILE_SYSTEM* FileSystem,
    PVOID FileContext, PWSTR FileName, ULONG Flags)
{

    if (!FileContext || !FileName)
        return;

    auto* self = GetSelf(FileSystem);
    std::lock_guard<std::mutex> lock(Ext4FileSystem::global_ext4_mutex());
    auto* ctx = static_cast<Ext4FileContext*>(FileContext);
    std::string path = self->ToExt4Path(ctx->path.c_str());
    dbg("Cleanup: '%s' flags=0x%lx delete=%d",
        path.c_str(), Flags, (int)((Flags & FspCleanupDelete) != 0));

    // If marked for deletion, remove from disk.
    // No ext4 handles to close — we don't keep them open.
    // Do NOT delete ctx here — OnClose will be called next by WinFsp.
    if (Flags & FspCleanupDelete) {
        if (ctx->is_directory && !ctx->is_link)
            ext4_dir_rm(path.c_str());
        else
            ext4_fremove(path.c_str());

        ext4_cache_flush(self->mount_point_.c_str());
        ctx->closed = true;
    }

}
