"""Turn a dynamic VHDX into a plain disk image. The empty parts take no space.

    python scripts/vhdx_to_raw.py disk.vhdx disk.raw

qemu-img does the same, but refuses disks with sectors of 4096 bytes.
Format: https://learn.microsoft.com/openspecs/windows_protocols/ms-vhdx
"""
import struct
import sys
import uuid

MB = 1 << 20
BAT = "2dc27766-f623-4200-9d64-115e9bfd4a08"
METADATA = "8b7ca206-4790-4b9a-b8fe-575f050f886e"
PARAMETERS = "caa16737-fa36-4d43-b3b6-33f0aa44e76b"
DISK_SIZE = "2fa54224-cd1b-4876-b211-5dbed83bf4b8"
SECTOR_SIZE = "8141bf1d-a96f-4709-ba47-f233a8faab5f"


def convert(source, target):
    def read(at, size):
        source.seek(at)
        return source.read(size)

    def table(at, start, count):
        """Each line is a GUID and two numbers, in 32 bytes"""
        for i in range(count):
            yield read(at + start + 32 * i, 32)

    assert read(0, 8) == b"vhdxfile", "not a VHDX"
    headers = [h for h in (read(64 << 10, 64), read(128 << 10, 64)) if h[:4] == b"head"]
    newest = max(headers, key=lambda h: struct.unpack_from("<Q", h, 8))
    assert newest[48:64] == bytes(16), "the disk was not closed properly"

    regions = {}
    for line in table(192 << 10, 16, struct.unpack("<I", read((192 << 10) + 8, 4))[0]):
        regions[str(uuid.UUID(bytes_le=line[:16]))] = struct.unpack_from("<Q", line, 16)[0]
    at = regions[METADATA]
    values = {}
    for line in table(at, 32, struct.unpack("<H", read(at + 10, 2))[0]):
        offset, length = struct.unpack_from("<II", line, 16)
        values[str(uuid.UUID(bytes_le=line[:16]))] = int.from_bytes(read(at + offset, min(length, 8)), "little")
    block = values[PARAMETERS] & 0xFFFFFFFF
    size = values[DISK_SIZE]
    ratio = (1 << 23) * values[SECTOR_SIZE] // block    # after so many blocks comes another kind of line

    count = (size + block - 1) // block
    lines = count + (count - 1) // ratio
    blocks = struct.unpack(f"<{lines}Q", read(regions[BAT], 8 * lines))
    used = 0
    for i in range(count):
        line = blocks[i + i // ratio]
        if line & 7 != 6:       # 6: the block is in the file
            continue
        for part in range(0, block, MB):
            data = read((line >> 20) * MB + part, MB)
            if data.strip(b"\0"):
                target.seek(i * block + part)
                target.write(data)
        used += 1
    target.truncate(size)
    print(f"{size / MB:.0f} MB, {used} of {count} blocks of {block // MB} MB in use")


if __name__ == "__main__":
    with open(sys.argv[1], "rb") as source, open(sys.argv[2], "wb") as target:
        convert(source, target)
