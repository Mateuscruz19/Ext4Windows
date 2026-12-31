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


#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <unordered_map>

// What lwext4 writes while a disk is mounted read-only. After a power cut, or
// while Linux still uses the disk, the last changes are only in the journal,
// and lwext4 has to apply them before it can read the files. Keeping them here
// gives it the finished file system without touching the disk.
class MemoryWrites {
public:
    static constexpr uint32_t BLOCK_SIZE = 512;

    void save(const void* buf, uint64_t block, uint32_t count)
    {
        auto* from = static_cast<const uint8_t*>(buf);
        for (uint32_t i = 0; i < count; i++)
            std::memcpy(blocks_[block + i].data(), from + i * size_t{BLOCK_SIZE}, BLOCK_SIZE);
    }

    // Replace the blocks just read from the disk that were written since
    void apply(void* buf, uint64_t block, uint32_t count) const
    {
        if (blocks_.empty())
            return;
        auto* to = static_cast<uint8_t*>(buf);
        for (uint32_t i = 0; i < count; i++) {
            auto found = blocks_.find(block + i);
            if (found != blocks_.end())
                std::memcpy(to + i * size_t{BLOCK_SIZE}, found->second.data(), BLOCK_SIZE);
        }
    }

    void clear() { blocks_.clear(); }

private:
    std::unordered_map<uint64_t, std::array<uint8_t, BLOCK_SIZE>> blocks_;
};
