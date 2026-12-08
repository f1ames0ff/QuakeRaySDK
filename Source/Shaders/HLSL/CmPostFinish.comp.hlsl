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
#include "ColorCompositing.hlsli"
#include "Random.hlsli"

struct PostFinishParams_BT
{
    float4 casAndVignette;    // x=sharpenStrength, y=vignetteIntensity, z=vignetteStart, w=vignetteEnd
    float4 vignetteAndGrain;  // x=vignetteRoundness, y=grainIntensity, z=grainSize, w=grainChroma
    float4 feedback0;         // x=damage, y=pickup, z=pickupHeight, w=flags (bit0=cas, bit1=grading, bit2=vignette, bit3=feedback, bit4=grain)
    float4 pickupColor;       // rgb
    float4 gradeBasic;        // x=temperature, y=tint, z=contrast, w=contrastPivot
    float4 gradeSat;          // x=saturation, y=vibrance
    float4 gradeLift;         // rgb
    float4 gradeGamma;        // rgb
    float4 gradeGain;         // rgb
};

[[vk::binding(0, 2)]] ConstantBuffer<PostFinishParams_BT> finishParams;

float3 sanitizeFinishColor(float3 color)
{
    if (any(isnan(color)) || any(isinf(color)))
    {
        return (float3)0.0;
    }
    return max(color, (float3)0.0);
}

float casAmplitude(float mn, float mx)
{
    return sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-5)));
}

groupshared float3 s_casPerceptual[18][18];
groupshared float4 s_grainCells[14][14];

float3 loadPerceptualCasTap(uint3 groupThreadID, int2 offset)
{
    return s_casPerceptual[groupThreadID.y + 1u + uint(offset.y)][groupThreadID.x + 1u + uint(offset.x)];
}

float3 applyPerceptualCas(uint3 groupThreadID, float3 centerLinear, float3 center, float strength)
{
    const float3 up = loadPerceptualCasTap(groupThreadID, int2(0, -1));
    const float3 left = loadPerceptualCasTap(groupThreadID, int2(-1, 0));
    const float3 right = loadPerceptualCasTap(groupThreadID, int2(1, 0));
    const float3 down = loadPerceptualCasTap(groupThreadID, int2(0, 1));
    const float3 upLeft = loadPerceptualCasTap(groupThreadID, int2(-1, -1));
    const float3 upRight = loadPerceptualCasTap(groupThreadID, int2(1, -1));
    const float3 downLeft = loadPerceptualCasTap(groupThreadID, int2(-1, 1));
    const float3 downRight = loadPerceptualCasTap(groupThreadID, int2(1, 1));

    const float3 mnCross = min(min(left, center), min(right, min(up, down)));
    const float3 mxCross = max(max(left, center), max(right, max(up, down)));
    const float3 mnDiag = min(mnCross, min(min(upLeft, upRight), min(downLeft, downRight)));
    const float3 mxDiag = max(mxCross, max(max(upLeft, upRight), max(downLeft, downRight)));
    const float3 mn = 0.5 * (mnCross + mnDiag);
    const float3 mx = 0.5 * (mxCross + mxDiag);

    const float peak = -1.0 / lerp(8.0, 5.0, saturate(strength));
    const float amp = min(casAmplitude(mn.r, mx.r), min(casAmplitude(mn.g, mx.g), casAmplitude(mn.b, mx.b)));
    const float amount = peak * amp;
    const float weight = 1.0 / max(1.0 + 4.0 * amount, 1e-4);
    const float3 residual = ((up - center) + (left - center) + (right - center) + (down - center)) * (amount * weight);
    const float3 sharpened = saturate(center + residual);
    const float3 result = sharpened * sharpened + max(centerLinear - saturate(centerLinear), (float3)0.0);

    return lerp(result, centerLinear, (float3)(mx - mn <= (float3)1e-6));
}

float3 applyColorGrading(float3 color)
{
    color = max(color, (float3)0.0);

    const float temp = clamp(finishParams.gradeBasic.x, -1.0, 1.0);
    const float tint = clamp(finishParams.gradeBasic.y, -1.0, 1.0);
    if (abs(temp) > 1e-5 || abs(tint) > 1e-5)
    {
        const float3 wbWeights = exp2(float3(
            0.45 * temp + 0.20 * tint,
            -0.35 * tint,
            -0.45 * temp + 0.20 * tint));
        const float wbLum = max(getLuminance(wbWeights), 1e-4);
        color *= wbWeights / wbLum;
    }

    const float contrast = max(finishParams.gradeBasic.z, 0.0);
    const float pivot = clamp(finishParams.gradeBasic.w, 0.01, 1.0);
    if (abs(contrast - 1.0) > 1e-5)
    {
        if (contrast <= 1e-4)
        {
            color = (float3)pivot;
        }
        else
        {
            const float logPivot = log2(pivot);
            const float3 logColor = log2(max(color, (float3)1e-5));
            const float3 contrasted = exp2((logColor - logPivot) * contrast + logPivot);
            const float3 blackMask = saturate(color * 1000.0);
            color = contrasted * blackMask;
        }
    }

    const float sat = max(finishParams.gradeSat.x, 0.0);
    const float vib = clamp(finishParams.gradeSat.y, -1.0, 2.0);
    if (abs(sat - 1.0) > 1e-5)
    {
        const float lum = getLuminance(color);
        color = max(lerp((float3)lum, color, sat), (float3)0.0);
    }
    if (abs(vib) > 1e-5)
    {
        const float maxC = max(color.r, max(color.g, color.b));
        const float minC = min(color.r, min(color.g, color.b));
        const float chroma = (maxC - minC) / max(maxC, 1e-4);
        const float vibScale = max(1.0 + vib * (1.0 - saturate(chroma)), 0.0);
        const float lum = getLuminance(color);
        color = max(lerp((float3)lum, color, vibScale), (float3)0.0);
    }

    const float3 lift = clamp(finishParams.gradeLift.rgb, -1.0, 1.0);
    const float3 gamma = clamp(finishParams.gradeGamma.rgb, 0.1, 4.0);
    const float3 gain = max(finishParams.gradeGain.rgb, (float3)0.0);

    color = max(color * gain + lift * (1.0 - saturate(color)), (float3)0.0);
    if (any(abs(gamma - 1.0) > 1e-5))
    {
        const float3 safeBase = max(color, (float3)1e-6);
        const float3 powered = pow(safeBase, 1.0 / gamma);
        color = lerp((float3)0.0, powered, (float3)(color > (float3)0.0));
    }

    return max(color, (float3)0.0);
}

float vignetteTriangularFromUint(uint r)
{
    const float a = float(r & 0xFFFFu) / 65535.0;
    const float b = float(r >> 16) / 65535.0;
    return (a + b) - 1.0;
}

float3 applyVignette(int2 pix, float3 color)
{
    const float intensity = saturate(finishParams.casAndVignette.y);
    if (intensity <= 0.0)
    {
        return color;
    }

    const int2 size = effect_getFramebufSize();
    const float aspect = float(size.x) / max(float(size.y), 1.0);
    const float roundness = saturate(finishParams.vignetteAndGrain.x);
    const float2 shape = lerp(float2(1.0, 1.0), float2(aspect, 1.0), roundness);
    const float2 centered = (effect_getFramebufUV(pix) - 0.5) * 2.0 * shape;
    const float distance = length(centered) / max(length(shape), 1e-4);

    const float start = clamp(finishParams.casAndVignette.z, 0.0, 0.99);
    const float end = max(finishParams.casAndVignette.w, start + 1e-4);
    const float fade = smoothstep(start, end, distance);
    const float3 vignetted = color * (1.0 - intensity * fade);
    if (fade <= 0.0)
    {
        return vignetted;
    }

    // Subtle R11G11B10 TPDF dither applied strictly where vignette attenuates to suppress banding.
    const uint3 h = murmurHash33(uint3(uint2(pix), globalUniform.frameId ^ 0x517cc1b7u));
    const float3 tpdf = float3(
        vignetteTriangularFromUint(h.x),
        vignetteTriangularFromUint(h.y),
        vignetteTriangularFromUint(h.z));
    const float3 stepSize = asfloat(asuint(max(vignetted, (float3)1e-5)) & 0x7F800000u) *
                            float3(1.0 / 64.0, 1.0 / 64.0, 1.0 / 32.0);
    const float3 dither = tpdf * (0.5 * stepSize * smoothstep(0.0, 0.02, intensity * fade));
    return clamp(vignetted + dither, (float3)0.0, color);
}

float gameplayFeedbackEdgeMask(float2 uv)
{
    const float distanceFromCenter = length((uv - 0.5) * 2.0);
    const float inner = 0.85;
    const float softness = 3.0;
    const float t = saturate((distanceFromCenter - inner) / (1.0 - inner));
    return pow(t, softness);
}

float gameplayFeedbackPulse()
{
    const float TWO_PI = 6.28318530718;
    const float HZ = 1.0;
    const float MIN_BRIGHTNESS = 0.5;
    return lerp(MIN_BRIGHTNESS, 1.0, 0.5 + 0.5 * sin(globalUniform.time * TWO_PI * HZ));
}

float3 applyGameplayFeedback(int2 pix, float3 color)
{
    const float2 uv = effect_getFramebufUV(pix);
    const float damage = saturate(finishParams.feedback0.x);
    if (damage > 0.0)
    {
        const float edgeMask = gameplayFeedbackEdgeMask(uv);
        color = colorApplyTint(color, float3(1.0, 0.15, 0.10),
                               0.12 * damage * edgeMask * gameplayFeedbackPulse());
    }

    const float pickup = saturate(finishParams.feedback0.y);
    const float pickupHeight = saturate(finishParams.feedback0.z);
    if (pickup > 0.0 && pickupHeight > 1e-4)
    {
        const float bottomMask = pow(smoothstep(1.0 - pickupHeight, 1.0, uv.y), 1.7);
        const float edgeX = smoothstep(0.55, 1.0, abs(uv.x * 2.0 - 1.0));
        const float lowerBias = pow(smoothstep(1.0 - min(pickupHeight * 1.25, 0.99), 1.0, uv.y), 1.5);
        const float pickupMask = saturate(max(bottomMask, edgeX * lowerBias * 0.35));
        const float amount = pickup * pickupMask;
        const float3 warmColor = colorLimitPreserveHue(finishParams.pickupColor.rgb, 1.0);
        const float3 lifted = color * lerp((float3)1.0, (float3)1.0 + warmColor * 0.22, amount);
        const float3 softGlow = warmColor * (0.045 * amount) * (1.0 - saturate(color) * 0.75);
        color = lifted + softGlow;
    }

    return max(color, (float3)0.0);
}

float filmTriangularFromUint(uint r)
{
    const float a = float(r & 0xFFFFu) / 65535.0;
    const float b = float(r >> 16) / 65535.0;
    return (a + b) - 1.0;
}

float4 sampleEmulsionCell(uint2 cell, uint frameId)
{
    const uint3 h = murmurHash33(uint3(cell.x, cell.y, frameId));
    const float luma = filmTriangularFromUint(h.x);
    const float3 chromaRaw = float3(
        filmTriangularFromUint(h.y),
        filmTriangularFromUint(h.z),
        filmTriangularFromUint(wellonsLowBias32(h.y ^ h.z)));
    const float3 chroma = chromaRaw - (float3)getLuminance(chromaRaw);
    return float4(luma, chroma);
}

float4 sampleFilmEmulsion(int2 pix, float effectiveSize, bool useGrainLds, int2 grainBaseCell)
{
    const uint2 pixelCell = uint2(pix);
    if (effectiveSize <= 1.0)
    {
        return sampleEmulsionCell(pixelCell, globalUniform.frameId);
    }

    const float2 coord = (float2(pix) + 0.5) / effectiveSize - 0.5;
    const int2 cellBase = int2(floor(coord));
    const float2 f = frac(coord);
    const float2 u = f * f * (3.0 - 2.0 * f);

    float4 n00;
    float4 n10;
    float4 n01;
    float4 n11;
    if (useGrainLds)
    {
        const int2 localCell = cellBase - grainBaseCell;
        n00 = s_grainCells[localCell.y][localCell.x];
        n10 = s_grainCells[localCell.y][localCell.x + 1];
        n01 = s_grainCells[localCell.y + 1][localCell.x];
        n11 = s_grainCells[localCell.y + 1][localCell.x + 1];
    }
    else
    {
        const uint2 c00 = uint2(cellBase);
        n00 = sampleEmulsionCell(c00, globalUniform.frameId);
        n10 = sampleEmulsionCell(c00 + uint2(1u, 0u), globalUniform.frameId);
        n01 = sampleEmulsionCell(c00 + uint2(0u, 1u), globalUniform.frameId);
        n11 = sampleEmulsionCell(c00 + uint2(1u, 1u), globalUniform.frameId);
    }

    const float4 blended = lerp(lerp(n00, n10, u.x), lerp(n01, n11, u.x), u.y);
    const float varNorm = rsqrt(max(((1.0 - u.x) * (1.0 - u.x) + u.x * u.x) *
                                    ((1.0 - u.y) * (1.0 - u.y) + u.y * u.y), 0.25));
    const float4 micro = sampleEmulsionCell(pixelCell, globalUniform.frameId ^ 0x9e3779b9u);
    const float4 coarse = blended * varNorm * 0.80 + micro * 0.20;
    if (effectiveSize >= 1.5)
    {
        return coarse;
    }

    const float4 fine = sampleEmulsionCell(pixelCell, globalUniform.frameId);
    return lerp(fine, coarse, smoothstep(1.0, 1.5, effectiveSize));
}

float3 applyFilmGrain(int2 pix, float3 color, float effectiveSize, bool useGrainLds, int2 grainBaseCell)
{
    const float intensity = saturate(finishParams.vignetteAndGrain.y);
    if (intensity <= 0.0 || all(color <= (float3)0.0))
    {
        return max(color, (float3)0.0);
    }

    const float grainChroma = saturate(finishParams.vignetteAndGrain.w);
    const float4 emulsion = sampleFilmEmulsion(pix, effectiveSize, useGrainLds, grainBaseCell);
    const float3 grain = (float3)emulsion.x + emulsion.yzw * grainChroma;

    const float lum = getLuminance(color);
    const float3 perc = sqrt(max(color, (float3)0.0));
    const float percLuma = getLuminance(perc);
    const float shadowRamp = smoothstep(0.0, 0.08, percLuma);
    const float midtoneBias = 0.65 + 0.35 * (1.0 - smoothstep(0.15, 0.75, percLuma));
    const float highlightRolloff = (1.0 - 0.65 * smoothstep(0.55, 1.0, percLuma)) *
                                   (1.0 - smoothstep(0.92, 1.35, lum));
    const float amplitude = intensity * 0.065 * shadowRamp * midtoneBias * highlightRolloff;

    const float3 grainedPerc = max(perc + grain * amplitude, (float3)0.0);
    return grainedPerc * grainedPerc;
}

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID,
          uint groupIndex : SV_GroupIndex, uint3 groupID : SV_GroupID)
{
    const int2 pix = int2(dispatchThreadID.x, dispatchThreadID.y);
    const uint flags = (uint)round(max(finishParams.feedback0.w, 0.0));
    const bool casActive = ((flags & 1u) != 0u && finishParams.casAndVignette.x > 0.0);
    const bool grainActive = ((flags & 16u) != 0u && finishParams.vignetteAndGrain.y > 0.0);

    const int2 frameSize = effect_getFramebufSize();
    const float grainSize = clamp(finishParams.vignetteAndGrain.z, 0.25, 8.0);
    const float grainEffectiveSize = max(1.0, grainSize * (frameSize.y >= 256 ? float(frameSize.y) / 1080.0 : 1.0));
    const int2 grainBaseCell = int2(floor((float2(int2(groupID.xy) * 16) + 0.5) / grainEffectiveSize - 0.5));
    const int2 grainMaxCell = int2(floor((float2(int2(groupID.xy) * 16 + int2(15, 15)) + 0.5) / grainEffectiveSize - 0.5)) + int2(1, 1);
    const int2 grainSpan = grainMaxCell - grainBaseCell + int2(1, 1);
    const bool useGrainLds = grainActive && (grainEffectiveSize >= 1.35) &&
                             (grainSpan.x > 0 && grainSpan.y > 0 && grainSpan.x <= 14 && grainSpan.y <= 14);

    const float3 centerLinear = sanitizeFinishColor(effect_loadFromSource(pix));
    float3 centerPerceptual = (float3)0.0;
    if (casActive)
    {
        centerPerceptual = sqrt(saturate(centerLinear));
        s_casPerceptual[groupThreadID.y + 1u][groupThreadID.x + 1u] = centerPerceptual;
        if (groupIndex < 68u)
        {
            uint lx;
            uint ly;
            if (groupIndex < 18u)
            {
                lx = groupIndex;
                ly = 0u;
            }
            else if (groupIndex < 36u)
            {
                lx = groupIndex - 18u;
                ly = 17u;
            }
            else if (groupIndex < 52u)
            {
                lx = 0u;
                ly = (groupIndex - 36u) + 1u;
            }
            else
            {
                lx = 17u;
                ly = (groupIndex - 52u) + 1u;
            }
            const int2 groupBase = int2(groupID.xy) * 16 - int2(1, 1);
            s_casPerceptual[ly][lx] = sqrt(saturate(sanitizeFinishColor(
                effect_loadFromSource(groupBase + int2(int(lx), int(ly))))));
        }
    }

    if (useGrainLds)
    {
        const uint totalCells = uint(grainSpan.x * grainSpan.y);
        if (groupIndex < totalCells)
        {
            const uint cx = groupIndex % uint(grainSpan.x);
            const uint cy = groupIndex / uint(grainSpan.x);
            s_grainCells[cy][cx] = sampleEmulsionCell(
                uint2(grainBaseCell + int2(int(cx), int(cy))), globalUniform.frameId);
        }
    }

    if (casActive || useGrainLds)
    {
        GroupMemoryBarrierWithGroupSync();
    }

    if (!effect_isPixValid(pix))
    {
        return;
    }

    float3 color = centerLinear;
    if (casActive)
    {
        color = applyPerceptualCas(groupThreadID, centerLinear, centerPerceptual, finishParams.casAndVignette.x);
    }

    if ((flags & 2u) != 0u)
    {
        color = applyColorGrading(color);
    }

    if ((flags & 4u) != 0u && finishParams.casAndVignette.y > 0.0)
    {
        color = applyVignette(pix, color);
    }

    if ((flags & 8u) != 0u)
    {
        color = applyGameplayFeedback(pix, color);
    }

    if (grainActive)
    {
        color = applyFilmGrain(pix, color, grainEffectiveSize, useGrainLds, grainBaseCell);
    }

    effect_storeToTarget(sanitizeFinishColor(color), pix);
}
