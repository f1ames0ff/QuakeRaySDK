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

struct CmCloudNoiseParams_BT
{
    uint4 texConfig; // x = size, y = mode (0 = 128^3 shape, 1 = 64^3 detail), z = seed, w = unused
};

[[vk::binding(0, 0), vk::image_format("rgba8")]] RWTexture3D<float4> noiseOut;
[[vk::binding(1, 0)]] ConstantBuffer<CmCloudNoiseParams_BT> params;

static const float3 CLOUD_GRAD3[12] =
{
    float3( 1.0,  1.0,  0.0), float3(-1.0,  1.0,  0.0), float3( 1.0, -1.0,  0.0), float3(-1.0, -1.0,  0.0),
    float3( 1.0,  0.0,  1.0), float3(-1.0,  0.0,  1.0), float3( 1.0,  0.0, -1.0), float3(-1.0,  0.0, -1.0),
    float3( 0.0,  1.0,  1.0), float3( 0.0, -1.0,  1.0), float3( 0.0,  1.0, -1.0), float3( 0.0, -1.0, -1.0),
};

uint3 cloudNoiseWrapCell(const int3 cell, const int period)
{
    int3 w = cell % period;
    w.x = w.x < 0 ? w.x + period : w.x;
    w.y = w.y < 0 ? w.y + period : w.y;
    w.z = w.z < 0 ? w.z + period : w.z;
    return uint3(w);
}

uint cloudNoiseHashU3(const uint3 p, const uint seed)
{
    uint h = p.x * 374761393u + p.y * 668265263u + p.z * 2147483647u + seed * 1597334677u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float3 cloudNoiseHash3(const uint3 p, const uint seed)
{
    const uint h0 = cloudNoiseHashU3(p, seed);
    const uint h1 = cloudNoiseHashU3(p, seed + 17u);
    const uint h2 = cloudNoiseHashU3(p, seed + 53u);
    return float3(
        float(h0 & 0xFFFFu) / 65535.0,
        float(h1 & 0xFFFFu) / 65535.0,
        float(h2 & 0xFFFFu) / 65535.0);
}

float cloudPeriodicPerlin3D(const float3 uvw, const int period, const uint seed)
{
    const float3 p = uvw * float(period);
    const int3 baseCell = int3(floor(p));
    const float3 f = p - float3(baseCell);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    float accum = 0.0;
    [unroll]
    for (int dz = 0; dz <= 1; dz++)
    {
        const float wz = dz == 0 ? (1.0 - u.z) : u.z;
        [unroll]
        for (int dy = 0; dy <= 1; dy++)
        {
            const float wy = dy == 0 ? (1.0 - u.y) : u.y;
            [unroll]
            for (int dx = 0; dx <= 1; dx++)
            {
                const float wx = dx == 0 ? (1.0 - u.x) : u.x;
                const uint3 cell = cloudNoiseWrapCell(baseCell + int3(dx, dy, dz), period);
                const float3 grad = CLOUD_GRAD3[cloudNoiseHashU3(cell, seed) % 12u];
                const float3 rel = f - float3(dx, dy, dz);
                accum += dot(grad, rel) * (wx * wy * wz);
            }
        }
    }
    return saturate(accum * 0.72 + 0.5);
}

float cloudPeriodicWorley3D(const float3 uvw, const int period, const uint seed)
{
    const float3 p = uvw * float(period);
    const int3 baseCell = int3(floor(p));
    const float3 f = p - float3(baseCell);

    float minDist2 = 10.0;
    for (int dz = -1; dz <= 1; dz++)
    {
        for (int dy = -1; dy <= 1; dy++)
        {
            for (int dx = -1; dx <= 1; dx++)
            {
                const int3 neighbor = baseCell + int3(dx, dy, dz);
                const uint3 wrapped = cloudNoiseWrapCell(neighbor, period);
                const float3 feature = float3(dx, dy, dz) + 0.15 + 0.70 * cloudNoiseHash3(wrapped, seed) - f;
                minDist2 = min(minDist2, dot(feature, feature));
            }
        }
    }

    const float dist = sqrt(minDist2);
    return saturate(lerp(1.0 - dist * 1.05, 1.0 - dist * dist * 1.15, 0.5));
}

float cloudNoiseRemap(const float val, const float low, const float high, const float newLow, const float newHigh)
{
    return newLow + saturate((val - low) / max(high - low, 1.0e-4)) * (newHigh - newLow);
}

[numthreads(8, 8, 4)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint size = params.texConfig.x;
    if (dispatchThreadID.x >= size ||
        dispatchThreadID.y >= size ||
        dispatchThreadID.z >= size)
    {
        return;
    }

    const float3 uvw = (float3(dispatchThreadID) + 0.5) / float(max(size, 1u));
    const uint seed = params.texConfig.z;

    if (params.texConfig.y == 0u)
    {
        const float perlinRaw =
            0.55 * cloudPeriodicPerlin3D(uvw, 4, seed + 11u) +
            0.30 * cloudPeriodicPerlin3D(uvw, 8, seed + 37u) +
            0.15 * cloudPeriodicPerlin3D(uvw, 16, seed + 73u);

        const float w0 = cloudPeriodicWorley3D(uvw, 4, seed + 101u);
        const float w1 = cloudPeriodicWorley3D(uvw, 8, seed + 211u);
        const float w2 = cloudPeriodicWorley3D(uvw, 16, seed + 307u);
        const float w3 = cloudPeriodicWorley3D(uvw, 32, seed + 409u);

        const float worleyMacro = saturate(w0 * 0.55 + w1 * 0.28 + w2 * 0.12 + w3 * 0.05);
        const float pw = saturate(cloudNoiseRemap(perlinRaw, (1.0 - worleyMacro) * 0.45, 1.0, 0.0, 1.0));

        noiseOut[dispatchThreadID] = float4(pw, w1, w2, w3);
    }
    else
    {
        const float d0 = cloudPeriodicWorley3D(uvw, 4, seed + 503u);
        const float d1 = cloudPeriodicWorley3D(uvw, 8, seed + 601u);
        const float d2 = cloudPeriodicWorley3D(uvw, 16, seed + 709u);
        const float dFbm = saturate(0.625 * d0 + 0.25 * d1 + 0.125 * d2);

        noiseOut[dispatchThreadID] = float4(d0, d1, d2, dFbm);
    }
}
