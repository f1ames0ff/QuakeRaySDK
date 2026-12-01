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
    const float r2 = dot(radial, radial);
    const float2 warped = c * (1.0 - 0.14 * getProgress() * r2);

    float3 rgb = effect_sampleFromSourceBilinear_Centered(warped);
    if (any(isnan(rgb)) || any(isinf(rgb)))
    {
        rgb = (float3)0.0;
    }
    effect_storeToTarget(max(rgb, (float3)0.0), pix);
}
