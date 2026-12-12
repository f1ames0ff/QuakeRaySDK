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

struct CmCloudWeatherParams_BT
{
    uint4 texConfig; // x = size, y = unused, z = seed, w = unused
};

[[vk::binding(0, 0), vk::image_format("rgba8")]] RWTexture2D<float4> weatherOut;
[[vk::binding(1, 0)]] ConstantBuffer<CmCloudWeatherParams_BT> params;

static const float2 CLOUD_GRAD2[8] =
{
    float2( 1.0,        0.0),
    float2(-1.0,        0.0),
    float2( 0.0,        1.0),
    float2( 0.0,       -1.0),
    float2( 0.70710678, 0.70710678),
    float2(-0.70710678, 0.70710678),
    float2( 0.70710678,-0.70710678),
    float2(-0.70710678,-0.70710678),
};

uint2 cloudWeatherWrapCell(const int2 cell, const int period)
{
    int2 w = cell % period;
    w.x = w.x < 0 ? w.x + period : w.x;
    w.y = w.y < 0 ? w.y + period : w.y;
    return uint2(w);
}

uint cloudWeatherHashU2(const uint2 p, const uint seed)
{
    uint h = p.x * 374761393u + p.y * 668265263u + seed * 1597334677u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float2 cloudWeatherHash2(const uint2 p, const uint seed)
{
    const uint h0 = cloudWeatherHashU2(p, seed);
    const uint h1 = cloudWeatherHashU2(p, seed + 31u);
    return float2(
        float(h0 & 0xFFFFu) / 65535.0,
        float(h1 & 0xFFFFu) / 65535.0);
}

float cloudPeriodicPerlin2D(const float2 uv, const int period, const uint seed)
{
    const float2 p = uv * float(period);
    const int2 baseCell = int2(floor(p));
    const float2 f = p - float2(baseCell);
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    float accum = 0.0;
    [unroll]
    for (int dy = 0; dy <= 1; dy++)
    {
        const float wy = dy == 0 ? (1.0 - u.y) : u.y;
        [unroll]
        for (int dx = 0; dx <= 1; dx++)
        {
            const float wx = dx == 0 ? (1.0 - u.x) : u.x;
            const uint2 cell = cloudWeatherWrapCell(baseCell + int2(dx, dy), period);
            const float2 grad = CLOUD_GRAD2[cloudWeatherHashU2(cell, seed) & 7u];
            const float2 rel = f - float2(dx, dy);
            accum += dot(grad, rel) * (wx * wy);
        }
    }
    return saturate(accum * 0.78 + 0.5);
}

float cloudPeriodicWorley2D(const float2 uv, const int period, const uint seed)
{
    const float2 p = uv * float(period);
    const int2 baseCell = int2(floor(p));
    const float2 f = p - float2(baseCell);

    float minDist2 = 10.0;
    for (int dy = -1; dy <= 1; dy++)
    {
        for (int dx = -1; dx <= 1; dx++)
        {
            const int2 neighbor = baseCell + int2(dx, dy);
            const uint2 wrapped = cloudWeatherWrapCell(neighbor, period);
            const float2 feature = float2(dx, dy) + 0.15 + 0.70 * cloudWeatherHash2(wrapped, seed) - f;
            minDist2 = min(minDist2, dot(feature, feature));
        }
    }

    const float dist = sqrt(minDist2);
    return saturate(lerp(1.0 - dist * 1.15, 1.0 - dist * dist * 1.35, 0.5));
}

float cloudWeatherStreamPsi(const float2 uv, const uint seed)
{
    return 0.65 * cloudPeriodicPerlin2D(uv, 4, seed + 809u) +
           0.35 * cloudPeriodicPerlin2D(uv, 8, seed + 907u);
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint size = params.texConfig.x;
    if (dispatchThreadID.x >= size || dispatchThreadID.y >= size)
    {
        return;
    }

    const float2 uv = (float2(dispatchThreadID.xy) + 0.5) / float(max(size, 1u));
    const uint seed = params.texConfig.z;

    const float2 warp = float2(
        cloudPeriodicPerlin2D(uv, 3, seed + 17u) - 0.5,
        cloudPeriodicPerlin2D(uv, 3, seed + 41u) - 0.5) * 0.13;
    const float2 wuv = frac(uv + warp);

    const float macroRaw = saturate(
        cloudPeriodicWorley2D(wuv, 3, seed + 103u) * 0.34 +
        cloudPeriodicWorley2D(wuv, 5, seed + 197u) * 0.24 +
        cloudPeriodicPerlin2D(wuv, 3, seed + 251u) * 0.20 +
        cloudPeriodicPerlin2D(wuv, 6, seed + 337u) * 0.14 +
        cloudPeriodicPerlin2D(wuv, 12, seed + 421u) * 0.08);
    const float macroIslands = smoothstep(0.36, 0.84, macroRaw);

    const float satRaw = saturate(
        cloudPeriodicPerlin2D(wuv, 4, seed + 523u) * 0.50 +
        cloudPeriodicWorley2D(wuv, 7, seed + 619u) * 0.34 +
        cloudPeriodicPerlin2D(wuv, 12, seed + 701u) * 0.16);
    const float cloudTypeAndSat = smoothstep(0.30, 0.84, satRaw);

    const float eps = 1.0 / float(max(size, 1u));
    const float dPsiDx = (cloudWeatherStreamPsi(frac(uv + float2(eps, 0.0)), seed) -
                          cloudWeatherStreamPsi(frac(uv - float2(eps, 0.0)), seed)) / (2.0 * eps);
    const float dPsiDy = (cloudWeatherStreamPsi(frac(uv + float2(0.0, eps)), seed) -
                          cloudWeatherStreamPsi(frac(uv - float2(0.0, eps)), seed)) / (2.0 * eps);
    const float2 curl = clamp(float2(dPsiDy, -dPsiDx) * 0.22, -1.0, 1.0);

    weatherOut[dispatchThreadID.xy] = float4(
        macroIslands,
        cloudTypeAndSat,
        0.5 + 0.5 * curl.x,
        0.5 + 0.5 * curl.y);
}
