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

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace qray
{

constexpr uint32_t PORTAL_FLAG_SUBD_BAKED_NORMALS = (1u << 9);
constexpr uint32_t COMPUTE_SUBDIVIDE_GROUP_SIZE_X = 64u;
constexpr uint32_t SUBD_BATCH_FLAG_BAKED_NORMALS  = (1u << 0);

struct ShSubdWeightEntry
{
    uint32_t baseVertex;
    float    weight;
};
static_assert(sizeof(ShSubdWeightEntry) == 8, "ShSubdWeightEntry layout mismatch");

struct ShSubdOutputVertexDesc
{
    uint32_t posWeightOffset;
    uint32_t posCountNormCountPhong; // bits 0..15 posCount, 16..23 normCount (0=reuse), 24..31 unorm8 phongMask
    uint32_t normWeightOffset;
    uint32_t packedBary;             // bits 0..15 unorm16 u, 16..31 unorm16 v
    uint32_t corner0;
    uint32_t corner1;
    uint32_t corner2;
    uint32_t pad0;
};
static_assert(sizeof(ShSubdOutputVertexDesc) == 32, "ShSubdOutputVertexDesc layout mismatch");

struct ShSubdBatchDesc
{
    uint32_t srcBaseVertex;
    uint32_t dstBaseVertex;
    uint32_t stencilVertOffset;
    uint32_t outVertexCount;
    uint32_t firstWorkgroup;
    uint32_t flags;
    float    phongStrength;
    uint32_t stencilWeightOffset;
};
static_assert(sizeof(ShSubdBatchDesc) == 32, "ShSubdBatchDesc layout mismatch");

struct ShSubdPushConstants
{
    uint32_t totalWorkgroups;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};
static_assert(sizeof(ShSubdPushConstants) == 16, "ShSubdPushConstants layout mismatch");

inline uint32_t PackSubdCountsAndPhong(uint32_t posCount, uint32_t normCount, uint32_t phongMask)
{
    return (posCount & 0xFFFFu) | ((normCount & 0xFFu) << 16u) | ((phongMask & 0xFFu) << 24u);
}

inline uint32_t PackSubdBary(float u, float v)
{
    const float cu = std::clamp(u, 0.0f, 1.0f);
    const float cv = std::clamp(v, 0.0f, 1.0f);
    const uint32_t qu = static_cast<uint32_t>(std::lround(cu * 65535.0f));
    const uint32_t qv = static_cast<uint32_t>(std::lround(cv * 65535.0f));
    return (qu & 0xFFFFu) | ((qv & 0xFFFFu) << 16u);
}

inline uint32_t PackSubdOctNormalU32(const float n[3])
{
    float nx = n[0];
    float ny = n[1];
    float nz = n[2];
    const float l1 = std::fabs(nx) + std::fabs(ny) + std::fabs(nz);
    if (!(l1 > 1e-12f) || !std::isfinite(l1))
    {
        nx = 0.0f;
        ny = 0.0f;
        nz = 1.0f;
    }
    else
    {
        nx /= l1;
        ny /= l1;
        nz /= l1;
    }
    if (nz < 0.0f)
    {
        const float ox = (1.0f - std::fabs(ny)) * (nx >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(nx)) * (ny >= 0.0f ? 1.0f : -1.0f);
        nx = ox;
        ny = oy;
    }
    const int32_t qx = static_cast<int32_t>(std::lround(std::clamp(nx, -1.0f, 1.0f) * 32767.0f));
    const int32_t qy = static_cast<int32_t>(std::lround(std::clamp(ny, -1.0f, 1.0f) * 32767.0f));
    return (static_cast<uint32_t>(qx) & 0xFFFFu) | ((static_cast<uint32_t>(qy) & 0xFFFFu) << 16u);
}

inline void UnpackSubdOctNormalU32(uint32_t packed, float out[3])
{
    const int16_t qx = static_cast<int16_t>(packed & 0xFFFFu);
    const int16_t qy = static_cast<int16_t>((packed >> 16u) & 0xFFFFu);
    float x = std::max(-1.0f, static_cast<float>(qx) / 32767.0f);
    float y = std::max(-1.0f, static_cast<float>(qy) / 32767.0f);
    const float z = 1.0f - std::fabs(x) - std::fabs(y);
    if (z < 0.0f)
    {
        const float ox = (1.0f - std::fabs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = ox;
        y = oy;
    }
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len > 1e-12f)
    {
        out[0] = x / len;
        out[1] = y / len;
        out[2] = z / len;
    }
    else
    {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
    }
}

inline uint16_t PackSubdOctNormalU16(const float n[3])
{
    float nx = n[0];
    float ny = n[1];
    float nz = n[2];
    const float l1 = std::fabs(nx) + std::fabs(ny) + std::fabs(nz);
    if (!(l1 > 1e-12f) || !std::isfinite(l1))
    {
        nx = 0.0f;
        ny = 0.0f;
        nz = 1.0f;
    }
    else
    {
        nx /= l1;
        ny /= l1;
        nz /= l1;
    }
    if (nz < 0.0f)
    {
        const float ox = (1.0f - std::fabs(ny)) * (nx >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(nx)) * (ny >= 0.0f ? 1.0f : -1.0f);
        nx = ox;
        ny = oy;
    }
    const int32_t qx = static_cast<int32_t>(std::lround(std::clamp(nx, -1.0f, 1.0f) * 127.0f));
    const int32_t qy = static_cast<int32_t>(std::lround(std::clamp(ny, -1.0f, 1.0f) * 127.0f));
    return static_cast<uint16_t>((static_cast<uint32_t>(qx) & 0xFFu) |
                                 ((static_cast<uint32_t>(qy) & 0xFFu) << 8u));
}

inline void UnpackSubdOctNormalU16(uint16_t packed, float out[3])
{
    const int8_t qx = static_cast<int8_t>(packed & 0xFFu);
    const int8_t qy = static_cast<int8_t>((packed >> 8u) & 0xFFu);
    float x = std::max(-1.0f, static_cast<float>(qx) / 127.0f);
    float y = std::max(-1.0f, static_cast<float>(qy) / 127.0f);
    const float z = 1.0f - std::fabs(x) - std::fabs(y);
    if (z < 0.0f)
    {
        const float ox = (1.0f - std::fabs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float oy = (1.0f - std::fabs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = ox;
        y = oy;
    }
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len > 1e-12f)
    {
        out[0] = x / len;
        out[1] = y / len;
        out[2] = z / len;
    }
    else
    {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
    }
}

} // namespace qray
