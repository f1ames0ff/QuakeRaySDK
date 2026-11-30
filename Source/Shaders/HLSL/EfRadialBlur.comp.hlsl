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

#include "EfSimple.hlsli"

float effectRadialBlurIgn(float2 p)
{
    const float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(p, magic.xy)));
}

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.x, dispatchThreadID.y);

    if (!effect_isPixValid(pix))
    {
        return;
    }

    const int2 size = effect_getFramebufSize();
    const float aspect = float(size.x) / max(float(size.y), 1.0);
    const float2 c = effect_getCenteredFromPix(pix);
    const float2 radial = float2(c.x * aspect, c.y) / max(aspect, 1.0);
    const float2 offset = 0.1 * getProgress() * c * length(radial);

    const int TAP_COUNT = 12;
    const float invTapCount = 1.0 / float(TAP_COUNT);
    const float jitter = effectRadialBlurIgn(float2(pix) + 0.5 + float(globalUniform.frameId & 63u) * 5.588238);

    float3 color = (float3)0.0;

    for (int i = 0; i < TAP_COUNT; i++)
    {
        const float t = (float(i) + jitter) * invTapCount;
        color += effect_sampleFromSourceBilinear_Centered(c - offset * t);
    }

    float3 result = color * invTapCount;
    if (any(isnan(result)) || any(isinf(result)))
    {
        result = (float3)0.0;
    }
    effect_storeToTarget(max(result, (float3)0.0), pix);
}
