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

#define DESC_SET_TEXTURES         0
#define DESC_SET_PARTICLE_DRAW    1
#define DESC_SET_GLOBAL_UNIFORM   2
#define SMOKE_LIGHT_EXTERNAL_TLAS 1
#define DESC_SET_LIGHT_SOURCES    4
#define SMOKE_RAY_STATS_SET       5

[[vk::binding(0, 3)]] RaytracingAccelerationStructure topLevelAS;

#include "ShaderCommonHLSLFunc.hlsli"
#include "Random.hlsli"
#include "Smoke.hlsli"
#include "Light.hlsli"
#include "Q2ClusterLights.hlsli"
#include "SmokeLight.hlsli"
#include "GpuParticles.hlsli"
#include "LiquidOptics.hlsli"

struct GpuParticleDrawPush_BT
{
    float4x4 viewProj;
    uint     mode;
    uint     maxParticles;
    uint2    renderSize;
};

[[vk::push_constant]] ConstantBuffer<GpuParticleDrawPush_BT> drawPush;
[[vk::binding(0, DESC_SET_PARTICLE_DRAW)]] StructuredBuffer<ShGpuParticle> particlePool;
[[vk::binding(1, DESC_SET_PARTICLE_DRAW)]] StructuredBuffer<uint> renderIndices;

static const float2 kQuadCorners[6] =
{
    float2(-1.0, -1.0),
    float2( 1.0, -1.0),
    float2( 1.0,  1.0),
    float2(-1.0, -1.0),
    float2( 1.0,  1.0),
    float2(-1.0,  1.0),
};

void main(
    uint vertexId   : SV_VertexID,
    uint instanceId : SV_InstanceID,

    [[vk::location(0)]] out float4 outColor     : COLOR0,
    [[vk::location(1)]] out float2 outUv        : TEXCOORD0,
    [[vk::location(2)]] out float3 outNormal    : TEXCOORD1,
    [[vk::location(3)]] out float  outViewDepth   : TEXCOORD2,
    [[vk::location(4)]] out float2 outMeta        : TEXCOORD3,
    [[vk::location(5)]] out float4 outOptics      : TEXCOORD4,
    [[vk::location(6)]] out float4 outDirectLight : TEXCOORD5,
    out float4 outPosition : SV_Position)
{
    const uint bucket = drawPush.mode;
    const uint slot   = renderIndices[bucket * drawPush.maxParticles + instanceId];
    const ShGpuParticle p = particlePool[slot];

    const uint flags = p.meta.x >> 8u;
    const bool isResting = (flags & GPU_PARTICLE_FLAG_RESTING) != 0u;
    const bool isStaticRest =
        isResting && (flags & (GPU_PARTICLE_FLAG_RESTING_MOVABLE | GPU_PARTICLE_FLAG_RESTING_DYNAMIC)) == 0u;
    const uint curMedium = gpuParticleGetMedium(flags);
    const bool isInLiquid =
        (curMedium != GPU_PARTICLE_MEDIUM_AIR) && (curMedium != GPU_PARTICLE_MEDIUM_UNINITIALIZED);
    const bool isFloatingInLiquid = ((flags & GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE) != 0u) && isInLiquid;

    const float lifeFrac = saturate(p.posAndAge.w / max(p.velAndLife.w, 1e-4));
    const bool hasStain = (flags & GPU_PARTICLE_FLAG_LEAVE_STAIN) != 0u;
    const bool stainedOnce = (asuint(p.stainConfig.z) & GPU_PARTICLE_STAIN_EMITTED_BIT) != 0u;
    const bool settledStain = hasStain && (((flags & GPU_PARTICLE_FLAG_RESTING) != 0u) || stainedOnce);
    const float endFade = isFloatingInLiquid
        ? smoothstep(1.0, 0.15, lifeFrac)
        : (settledStain ? smoothstep(1.0, 0.55, lifeFrac) : smoothstep(1.0, 0.85, lifeFrac));
    const float floatSpread =
        lerp(1.0, 1.25, smoothstep(0.0, 0.40, lifeFrac)) * lerp(1.0, 0.40, smoothstep(0.40, 1.0, lifeFrac));
    const float sizeFade = isFloatingInLiquid
        ? floatSpread
        : (settledStain ? lerp(1.0, 0.25, smoothstep(0.60, 1.0, lifeFrac)) : 1.0);
    const float curSize  = max(lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, lifeFrac) * sizeFade, 1e-4);

    float4 col = lerp(p.colorStart, p.colorEnd, lifeFrac);
    col.a *= endFade;

    const float3 camRight   = getColumn(globalUniform.invView, 0).xyz;
    const float3 camForward = -getColumn(globalUniform.invView, 2).xyz;
    const float3 camPos     = globalUniform.cameraPosition.xyz;

    float3 worldPos = p.posAndAge.xyz;
    const float3 particleCenter = worldPos;
    const float distToCam = max(dot(worldPos - camPos, camForward), 0.08);
    const float3 toCam = safeNormalize(camPos - worldPos);
    const float2 corner = kQuadCorners[vertexId % 6u];

    const float3 fallbackUp = dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25
        ? safeNormalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const bool isSurfaceFloating =
        !isResting && isFloatingInLiquid && abs(dot(p.velAndLife.xyz, fallbackUp)) < 0.45;

    float3 worldNormal = toCam;
    if (isResting || isSurfaceFloating)
    {
        float3 floorNormal;
        if (isSurfaceFloating)
        {
            const float sideSign = (dot(toCam, fallbackUp) >= 0.0) ? 1.0 : -1.0;
            floorNormal = fallbackUp * sideSign;
        }
        else
        {
            floorNormal = (isStaticRest && dot(p.velAndLife.xyz, p.velAndLife.xyz) > 0.25)
                ? safeNormalize(p.velAndLife.xyz)
                : fallbackUp;
        }

        float3 tangentU, tangentV;
        gpuBuildOrthoBasis(floorNormal, tangentU, tangentV);

        uint rng = p.meta.w ^ 0xA511E9B3u;
        const float angle    = gpuRand01(rng) * 6.2831853;
        const float aspect   = lerp(0.82, 1.24, gpuRand01(rng));
        const float scaleVar = lerp(0.88, 1.24, gpuRand01(rng));

        const float c = cos(angle);
        const float s = sin(angle);
        const float2 rCorner = float2(
            (corner.x * c - corner.y * s) * aspect,
            (corner.x * s + corner.y * c) / aspect);

        const float radius = curSize * (isSurfaceFloating ? 2.6 : 2.8) * scaleVar;
        const float3 liftDir = safeNormalize(floorNormal * 0.5 + toCam * 0.5);
        if (isSurfaceFloating)
        {
            worldPos += (tangentU * rCorner.x + tangentV * rCorner.y) * radius +
                        floorNormal * 0.018 +
                        liftDir * min(0.016, 0.003 * distToCam);
        }
        else
        {
            worldPos += (tangentU * rCorner.x + tangentV * rCorner.y) * radius +
                        liftDir * min(0.012, 0.0025 * distToCam);
        }
        worldNormal = floorNormal;
    }
    else
    {
        const float3 vel        = p.velAndLife.xyz;
        const float  speed      = length(vel);
        const float3 viewVel    = vel - camForward * dot(vel, camForward);
        const float  viewVelLen = length(viewVel);
        const float3 tangent    = viewVelLen > 1e-3 ? (viewVel / viewVelLen) : camRight;
        const float3 perp       = safeNormalize(cross(camForward, tangent));

        const float minPixelRadius = 0.75 * distToCam / max(float(drawPush.renderSize.y), 1.0);
        const float baseRadius     = max(curSize * 1.45, minPixelRadius);
        const float stretchSec     = max(p.sizeAndStretch.z, 0.010);
        const float halfLen        = min(baseRadius * 3.2, max(baseRadius, baseRadius + 0.5 * speed * stretchSec));

        worldPos += tangent * (corner.x * halfLen) + perp * (corner.y * baseRadius);
        worldNormal = safeNormalize(toCam * 0.68 + tangent * (corner.x * 0.78) + perp * (corner.y * 0.78));
    }

    // The stain kind already travels with liquid bursts; use it as the medium id.
    // Custom liquids without stain data fall back to a colour-based inference.
    uint liquidKind = (asuint(p.stainConfig.z) >> 16u) & 0xFFu;
    float4 optics = liquidOpticsForKind(liquidKind, p.colorStart.rgb);
    if (uint(round(optics.x)) == LIQUID_KIND_LAVA)
    {
        const float heatWeight = settledStain
            ? lerp(0.96, 0.52, smoothstep(0.0, 1.0, lifeFrac))
            : lerp(1.00, 0.52, smoothstep(0.0, 1.0, lifeFrac));
        optics.w = heatWeight * saturate(p.sizeAndStretch.w / 6.0);
    }

    outPosition    = mul(drawPush.viewProj, float4(worldPos, 1.0));

    const float cullRadius = max(curSize * 3.5, length(worldPos - particleCenter) + max(curSize, 0.05));
    float sunVis3d = 0.0;
    float3 direct3d = (float3)0.0;
    if (!smokeSphereOutsideFrustum(drawPush.viewProj, particleCenter, cullRadius))
    {
        const uint cluster = p.meta.z;
        const uint safeCluster = (cluster != 0u && cluster != 0xFFFFFFFFu) ? cluster : 0xFFFFFFFFu;
        direct3d = smokeLightAtEx(particleCenter, safeCluster, 0.0, 0.55, 0.0, sunVis3d);
    }

    outColor       = col;
    outUv          = corner;
    outNormal      = worldNormal;
    outViewDepth   = max(dot(worldPos - camPos, camForward), 0.05);
    outMeta        = float2((isResting || isSurfaceFloating) ? 1.0 : 0.0, endFade);
    outOptics      = optics;
    outDirectLight = float4(direct3d, sunVis3d);
}
