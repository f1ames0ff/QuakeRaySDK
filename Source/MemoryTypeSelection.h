// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#pragma once

#include <cstdint>

namespace qray
{

struct MemoryTypeSelectionQuery
{
    const uint32_t *typePropertyFlags = nullptr;
    uint32_t typeCount = 0u;
    uint32_t memoryTypeBits = 0u;
    uint32_t requiredFlags = 0u;
    uint32_t preferredFlags = 0u;
    uint32_t avoidedFlags = 0u;
};

inline bool FindMemoryTypePass(const uint32_t *typePropertyFlags,
                               uint32_t typeCount,
                               uint32_t memoryTypeBits,
                               uint32_t required,
                               uint32_t disallowed,
                               uint32_t &outIndex)
{
    if (typePropertyFlags == nullptr)
    {
        return false;
    }

    uint32_t bits = memoryTypeBits;
    for (uint32_t i = 0u; i < typeCount; i++)
    {
        if ((bits & 1u) != 0u)
        {
            const uint32_t flags = typePropertyFlags[i];
            if ((flags & required) == required && (flags & disallowed) == 0u)
            {
                outIndex = i;
                return true;
            }
        }
        bits >>= 1u;
    }
    return false;
}

inline bool SelectMemoryTypeIndex(const MemoryTypeSelectionQuery &q, uint32_t &outIndex)
{
    if (q.preferredFlags != 0u && q.avoidedFlags != 0u &&
        FindMemoryTypePass(q.typePropertyFlags, q.typeCount, q.memoryTypeBits,
                           q.requiredFlags | q.preferredFlags, q.avoidedFlags, outIndex))
    {
        return true;
    }
    if (q.preferredFlags != 0u &&
        FindMemoryTypePass(q.typePropertyFlags, q.typeCount, q.memoryTypeBits,
                           q.requiredFlags | q.preferredFlags, 0u, outIndex))
    {
        return true;
    }
    if (q.avoidedFlags != 0u &&
        FindMemoryTypePass(q.typePropertyFlags, q.typeCount, q.memoryTypeBits,
                           q.requiredFlags, q.avoidedFlags, outIndex))
    {
        return true;
    }
    return FindMemoryTypePass(q.typePropertyFlags, q.typeCount, q.memoryTypeBits,
                              q.requiredFlags, 0u, outIndex);
}

} // namespace qray
