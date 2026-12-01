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

#include "VolumetricSmokeCommon.hlsli"

[[vk::binding(0, 0), vk::image_format("rgba8")]] RWTexture3D<float4> outNoise3D;

uint3 smokeNoiseWrapCell(const int3 cell, const int period)
{
    int3 w = cell % period;
    w.x = w.x < 0 ? w.x + period : w.x;
    w.y = w.y < 0 ? w.y + period : w.y;
    w.z = w.z < 0 ? w.z + period : w.z;
    return uint3(w);
}

uint smokeNoiseHashU3(const uint3 p, const uint seed)
{
    uint h = p.x * 374761393u + p.y * 668265263u + p.z * 2147483647u + seed * 1597334677u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float3 smokeNoiseHash3(const uint3 p, const uint seed)
{
    const uint h0 = smokeNoiseHashU3(p, seed);
    const uint h1 = smokeNoiseHashU3(p, seed + 17u);
    const uint h2 = smokeNoiseHashU3(p, seed + 53u);
    return float3(
        float(h0 & 0xFFFFu) / 65535.0,
        float(h1 & 0xFFFFu) / 65535.0,
        float(h2 & 0xFFFFu) / 65535.0);
}

float smokePeriodicValue3D(const float3 uvw, const int period, const uint seed)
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
                const uint3 cell = smokeNoiseWrapCell(baseCell + int3(dx, dy, dz), period);
                const float v = float(smokeNoiseHashU3(cell, seed) & 0xFFFFu) / 65535.0;
                accum += v * (wx * wy * wz);
            }
        }
    }
    return accum;
}

float smokePeriodicWorley3D(const float3 uvw, const int period, const uint seed)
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
                const uint3 wrapped = smokeNoiseWrapCell(neighbor, period);
                const float3 feature = float3(dx, dy, dz) + 0.15 + 0.70 * smokeNoiseHash3(wrapped, seed) - f;
                minDist2 = min(minDist2, dot(feature, feature));
            }
        }
    }

    return saturate(1.0 - sqrt(minDist2) * 1.12);
}

float smokePeriodicPerlinFbm(const float3 uvw)
{
    float sum = 0.0;
    sum += 0.48 * smokePeriodicValue3D(uvw, 4, 11u);
    sum += 0.27 * smokePeriodicValue3D(uvw, 8, 37u);
    sum += 0.16 * smokePeriodicValue3D(uvw, 16, 73u);
    sum += 0.09 * smokePeriodicValue3D(uvw, 32, 131u);
    return saturate(sum);
}

float smokeCurlPotential(const float3 uvw, const uint seed)
{
    return smokePeriodicValue3D(uvw, 4, seed) +
           0.4 * smokePeriodicValue3D(uvw, 8, seed + 19u);
}

float smokeRemap(const float val, const float low, const float high, const float newLow, const float newHigh)
{
    return newLow + saturate((val - low) / max(high - low, 1e-4)) * (newHigh - newLow);
}

[numthreads(4, 4, 4)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (dispatchThreadID.x >= SMOKE_NOISE_3D_SIZE ||
        dispatchThreadID.y >= SMOKE_NOISE_3D_SIZE ||
        dispatchThreadID.z >= SMOKE_NOISE_3D_SIZE)
    {
        return;
    }

    const float3 uvw = (float3(dispatchThreadID) + (float3)0.5) / float(SMOKE_NOISE_3D_SIZE);

    const float perlinFbm = smokePeriodicPerlinFbm(uvw);
    const float worleyLow = smokePeriodicWorley3D(uvw, 4, 101u);
    const float worleyMed = smokePeriodicWorley3D(uvw, 8, 211u);
    const float worleyHigh = smokePeriodicWorley3D(uvw, 16, 307u);
    const float value32 = smokePeriodicValue3D(uvw, 32, 353u);

    const float worleyFbm = saturate(worleyLow * 0.52 + worleyMed * 0.32 + worleyHigh * 0.16);
    const float billow = saturate(smokeRemap(perlinFbm, (1.0 - worleyFbm) * 0.50, 1.0, 0.0, 1.0));
    const float wisp = saturate(worleyMed * 0.35 + worleyHigh * 0.40 + value32 * 0.25);

    const float eps = 1.0 / float(SMOKE_NOISE_3D_SIZE);
    const float invTwoEps = 0.5 / eps;
    const float px = (smokeCurlPotential(uvw + float3(eps, 0.0, 0.0), 401u) -
                      smokeCurlPotential(uvw - float3(eps, 0.0, 0.0), 401u)) * invTwoEps;
    const float py = (smokeCurlPotential(uvw + float3(0.0, eps, 0.0), 503u) -
                      smokeCurlPotential(uvw - float3(0.0, eps, 0.0), 503u)) * invTwoEps;
    const float pz = (smokeCurlPotential(uvw + float3(0.0, 0.0, eps), 601u) -
                      smokeCurlPotential(uvw - float3(0.0, 0.0, eps), 601u)) * invTwoEps;

    const float curlX = saturate(0.5 + clamp((py - pz) * 0.055, -0.5, 0.5));
    const float curlY = saturate(0.5 + clamp((pz - px) * 0.055, -0.5, 0.5));

    outNoise3D[dispatchThreadID] = float4(billow, wisp, curlX, curlY);
}
