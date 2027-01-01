# Creates a virtual disk with one empty Linux partition and attaches it, for
# scripts/check_writes.py. Windows treats it like a disk in the computer.
# Needs Administrator. Prints the number of the disk.
param(
    [Parameter(Mandatory)] [string] $Path,      # a new .vhdx file
    [uint64] $Size = 4GB,                       # the file only takes what is written
    [uint32] $SectorSize = 512                  # 512 or 4096
)
$ErrorActionPreference = 'Stop'

# New-VHD needs Hyper-V. This is the function behind it:
# https://learn.microsoft.com/en-us/windows/win32/api/virtdisk/nf-virtdisk-createvirtualdisk
Add-Type -Namespace Native -Name VirtDisk -MemberDefinition @'
[DllImport("virtdisk.dll", CharSet = CharSet.Unicode)]
public static extern int CreateVirtualDisk(byte[] type, string path, int access, IntPtr security,
    int flags, int providerFlags, byte[] parameters, IntPtr overlapped, out IntPtr handle);
[DllImport("kernel32.dll")]
public static extern bool CloseHandle(IntPtr handle);
'@

# VIRTUAL_STORAGE_TYPE: 3 is VHDX, followed by the identifier of Microsoft
$type = [BitConverter]::GetBytes(3) + ([guid]'EC984AEC-A0F9-47e9-901F-71415A66345B').ToByteArray()
# CREATE_VIRTUAL_DISK_PARAMETERS, version 2
$parameters = [byte[]]::new(160)
[BitConverter]::GetBytes(2).CopyTo($parameters, 0)
[BitConverter]::GetBytes($Size).CopyTo($parameters, 24)
[BitConverter]::GetBytes($SectorSize).CopyTo($parameters, 36)
$handle = [IntPtr]::Zero
$code = [Native.VirtDisk]::CreateVirtualDisk($type, $Path, 0, [IntPtr]::Zero, 0, 0, $parameters, [IntPtr]::Zero, [ref] $handle)
if ($code) { throw "CreateVirtualDisk: error $code" }
[void] [Native.VirtDisk]::CloseHandle($handle)

$number = (Mount-DiskImage $Path -NoDriveLetter -PassThru | Get-Disk).Number
Initialize-Disk $number -PartitionStyle GPT
Get-Partition -DiskNumber $number -ErrorAction SilentlyContinue | Remove-Partition -Confirm:$false
[void] (New-Partition -DiskNumber $number -UseMaximumSize -GptType '{0FC63DAF-8483-4772-8E79-3D69D8477DE4}')

$disk = Get-Disk $number
if ($disk.LogicalSectorSize -ne $SectorSize) { throw "The sectors have $($disk.LogicalSectorSize) bytes" }
if (@(Get-Partition -DiskNumber $number).Count -ne 1) { throw 'The disk should have one partition' }
$number
