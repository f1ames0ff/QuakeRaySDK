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

struct EffectColorTint_PushConst
{
    float intensity;
    float r;
    float g;
    float b;
};

#define EFFECT_PUSH_CONST_T EffectColorTint_PushConst
#include "EfSimple.hlsli"
#include "ColorCompositing.hlsli"

float3 applyTint(float3 color)
{
    const float3 tint = float3(push.custom.r, push.custom.g, push.custom.b);
    const float safeIntensity = isfinite(push.custom.intensity) ? max(push.custom.intensity, 0.0) : 0.0;
    const float safeColorLum = isfinite(getLuminance(color)) ? getLuminance(color) : 0.0;

    const float t = safeIntensity * clamp(safeColorLum, 0.05, 1.0) * getProgress();
    return colorApplyTint(color, tint, t);
}

#define APPLY_RADIAL_OFFSET 1

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.x, dispatchThreadID.y);

    if (!effect_isPixValid(pix))
    {
        return;
    }

    const float2 c = effect_getCenteredFromPix(pix);
#if APPLY_RADIAL_OFFSET
    const float2 zoomed = c * lerp(1.0, 0.985, getProgress());
    const float3 baseColor = effect_sampleFromSourceBilinear_Centered(c);
    const float3 zoomedColor = effect_sampleFromSourceBilinear_Centered(zoomed);
    const float3 rgb = lerp(baseColor, applyTint(zoomedColor), saturate(0.5 * dot(c, c)));
#else
    const float3 rgb = applyTint(effect_sampleFromSourceBilinear_Centered(c));
#endif

    effect_storeToTarget(colorLimitPreserveHue(rgb, 1.0), pix);
}
