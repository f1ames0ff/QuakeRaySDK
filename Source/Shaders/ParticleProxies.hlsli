// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

// The traced half of the particle-through-glass feature, for the Q2 reflect/refract raygen only
// (the resource declaration is what pins the set-5 layout of that pipeline): one inline ray query
// along the segment the raygen already traced, the intersection of the frame's stand-ins (the
// classic sprite's ray-facing triangle and the FTE effects' exact world-space triangles) and the
// shading of the raster copy, folded into `q2Transparent` with the operator the raster copy's
// blend state implies. The raster sprite stays the primary visibility source; the raster discard
// (RsParticle.frag, RsWorld.frag) hides the copy that lies behind a pane.

#ifndef PARTICLE_PROXIES_HLSLI_
#define PARTICLE_PROXIES_HLSLI_

#if defined(Q2_REFL_REFR_SHADER)

// `topLevelAS` is RaygenCommon.hlsli's set-0 declaration, which every include site of this header
// has already pulled in; SmokeLight.hlsli must not declare its own.
#define SMOKE_LIGHT_EXTERNAL_TLAS

#include "Smoke.hlsli"
#include "Q2ClusterLights.hlsli"
#include "SmokeLight.hlsli"
#include "TransparencyFroxels.hlsli"
#include "VolumetricSmokeCommon.hlsli"
#include "GpuParticles.hlsli"
#include "LiquidOptics.hlsli"
#include "LightVolumeGpu.hlsli"
#include "WaterMurkCommon.hlsli"

// Like DESC_SET_RANDOM in RaygenPrimary.hlsli this is the position itself: the reflect/refract
// pipeline's fifth layout is this module's proxy/smoke/GPU-particle layout.
#define DESC_SET_PARTICLE_PROXIES 5

// The tenth layout carries the engine's tonemapping array, for the unlit stand-ins' exposure.
#define DESC_SET_PARTICLE_TONEMAPPING 10

// The kinds and blend operators of ParticleProxies.h, mirrored field for field.
#define PARTICLE_PROXY_KIND_BILLBOARD 0u
#define PARTICLE_PROXY_KIND_TRIANGLE 1u
#define PARTICLE_BLEND_ALPHA_OVER 0u
#define PARTICLE_BLEND_PREMUL 1u
#define PARTICLE_BLEND_ADD_ALPHA 2u
#define PARTICLE_BLEND_ADD_COLOR 3u
#define PARTICLE_BLEND_MUL_INV_ALPHA 4u

struct ShParticleProxy
{
    float3 center;
    float  radius;
    float  legRight;
    float  legUp;
    uint   packedColor;
    uint   textureIndex;
    uint   cluster;
    float  direct;
    float  gain;
    float  lightFloor;
    float3 v0;
    uint   blendOp;
    float3 edge1;
    uint   kind;
    float3 edge2;
    uint   colorB;
    float2 uv0;
    float2 uv1;
    float2 uv2;
    uint   colorC;
    float  materialAlpha;
};

[[vk::binding(0, DESC_SET_PARTICLE_PROXIES)]] StructuredBuffer<ShParticleProxy> particleProxies;
[[vk::binding(1, DESC_SET_PARTICLE_PROXIES)]] ConstantBuffer<VolumetricSmokeParams_BT> smokeReflParams;
[[vk::binding(2, DESC_SET_PARTICLE_PROXIES)]] StructuredBuffer<ShVolumetricSmokePuff> smokeReflPuffs;
[[vk::binding(3, DESC_SET_PARTICLE_PROXIES)]] StructuredBuffer<ShVolumetricSmokeLit> smokeReflLit;
[[vk::binding(4, DESC_SET_PARTICLE_PROXIES)]] Texture3D<float4> smokeReflNoise3D;
[[vk::binding(5, DESC_SET_PARTICLE_PROXIES)]] SamplerState smokeReflNoiseSampler;
[[vk::binding(6, DESC_SET_PARTICLE_PROXIES)]] StructuredBuffer<ShGpuParticle> gpuParticlePool;

[[vk::binding(0, DESC_SET_PARTICLE_TONEMAPPING)]] StructuredBuffer<ShTonemapping> particleTonemapping;

float4 unpackParticleColor(const uint packed)
{
    const uint4 bytes = uint4(packed & 0xFFu, (packed >> 8u) & 0xFFu,
                              (packed >> 16u) & 0xFFu, (packed >> 24u) & 0xFFu);
    return float4(bytes) / 255.0;
}

// The sprite the record describes is the raster triangle r_part.c emits: its centroid, a right
// isoceles triangle with the two legs (UV corners (0,0), (1,0) and (0,1) at the leg ends). The
// reconstruction turns it to face the ray: the plane is the one through the centroid whose normal
// is the direction, the two legs lie in a basis built from the direction and a world-up hint, and
// the local triangle coordinates are the same thirds of the legs the capture stored - so a sprite
// seen through a pane or a mirror shows its front, whatever direction the ray came from.
bool intersectParticleBillboard(const ShParticleProxy proxy, const float3 origin, const float3 dir,
                                const float tMin, const float tMax, out float tHit, out float2 uv)
{
    tHit = 0.0;
    uv = (float2)0.0;

    if (dot(dir, dir) < 1e-8)
    {
        return false;
    }

    const float3 d = normalize(dir);
    const float planeT = dot(proxy.center - origin, d);

    if (planeT < tMin || planeT > tMax)
    {
        return false;
    }

    const float3 upHint = abs(d.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    const float3 legBasisR = normalize(cross(d, upHint));
    const float3 legBasisU = cross(legBasisR, d);

    const float3 rel = origin + planeT * d - proxy.center;
    const float2 local = float2(dot(rel, legBasisR) / max(proxy.legRight, 2.5e-6),
                                dot(rel, legBasisU) / max(proxy.legUp, 2.5e-6));

    // The centroid sits a third of each leg from the right-angle corner: the triangle is the
    // (0,0)-(1,0)-(0,1) affine image of the local basis, so the UVs are the affine coordinates.
    const float a = local.x + (1.0 / 3.0);
    const float b = local.y + (1.0 / 3.0);

    if (a < 0.0 || b < 0.0 || a + b > 1.0)
    {
        return false;
    }

    tHit = planeT;
    uv = float2(a, b);
    return true;
}

// The FTE effects are exact world-space triangles, so the ray meets the stored geometry itself -
// the same shape the raster draw shows, seen from the ray's own direction. The material is
// two-sided (the raster overlay draws with culling off), and the barycentrics carry the per-vertex
// UVs and palette colours.
bool intersectParticleTriangle(const ShParticleProxy proxy, const float3 origin, const float3 dir,
                               const float tMin, const float tMax, out float tHit, out float3 bary)
{
    tHit = 0.0;
    bary = (float3)0.0;

    const float3 h = cross(dir, proxy.edge2);
    const float det = dot(proxy.edge1, h);

    if (abs(det) < 1e-8)
    {
        return false;
    }

    const float invDet = 1.0 / det;
    const float3 s = origin - proxy.v0;
    const float u = dot(s, h) * invDet;

    if (u < 0.0 || u > 1.0)
    {
        return false;
    }

    const float3 q = cross(s, proxy.edge1);
    const float v = dot(dir, q) * invDet;

    if (v < 0.0 || u + v > 1.0)
    {
        return false;
    }

    const float t = dot(proxy.edge2, q) * invDet;

    if (t < tMin || t > tMax)
    {
        return false;
    }

    tHit = t;
    bary = float3(1.0 - u - v, u, v);
    return true;
}

// The screen-space ambient of the raster fragments (the LF ping at the pane's pixel) - the
// indirect half of the fallback lighting. The froxel is not folded in here: the callers replace
// direct + this ambient with the froxel exactly once (TransparencyFroxels.hlsli).
float3 particleProxyAmbient(const int2 cbPix)
{
    float3 ambient = (float3)0.0;
    if (globalUniform.finalGatherParams.x == 0u)
    {
        const int2 lfPix = int2(clamp(cbPix / Q2_GRAD_DWN, (int2)0,
                                      int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN -
                                          (int2)1));

        Q2SH lf;
        lf.shY = framebufQ2AtrousPingLF_SH_Sampled.Load(int3(lfPix, 0));
        lf.CoCg = framebufQ2AtrousPingLF_COCG_Sampled.Load(int3(lfPix, 0)).xy;
        lf.shY /= Q2_STORAGE_SCALE_LF;
        lf.CoCg /= Q2_STORAGE_SCALE_LF;

        ambient = q2SHToIrradiance(lf, (float3)0.0) * SMOKE_AMBIENT_GAIN;
    }
    return ambient;
}

#define PARTICLE_HIT_KIND_CPU 0u
#define PARTICLE_HIT_KIND_GPU 1u
#define MAX_SEGMENT_PARTICLE_HITS 4u
#define MAX_SEGMENT_SMOKE_PUFFS 12u
#define MAX_PARTICLE_QUERY_CANDIDATES 160u

struct ShGpuObbDesc
{
    float3 center;
    float3 axisX;
    float3 axisY;
    float3 axisZ;
    float3 halfExtents;
};

struct ShGpuGeomHit
{
    float  t;
    float2 uv;
    float3 normal;
    float  alphaScale;
    bool   hit;
};

struct ShGpuVisualState
{
    uint   mode;
    uint   flags;
    float4 col;
    float  curSize;
    float  lifeFrac;
    bool   isResting;
    bool   isFloatingInLiquid;
    bool   valid;
};

struct ShRayFrame
{
    float3 origin;
    float3 d;
    float3 basisR;
    float3 basisU;
    float3 worldUp;
    float2 rangeT;
};

struct ShSegmentParticleHit
{
    float t;
    uint  kindAndIndex;
    uint  packedUv;
    uint  packedNormal;
};

struct ShSegmentMediaDesc
{
    uint   mediaType;
    float3 waterColor;
    float  waterDensity;
};

struct ShSegmentCompositeState
{
    float3 rgb;
    float  trans;
    uint   nextHit;
    uint   hitCount;
};

struct ShSegmentSmokeList
{
    uint  puffs[MAX_SEGMENT_SMOKE_PUFFS];
    uint  count;
    float segMin;
    float segMax;
    float minRad;
};

uint q2PackUnorm2x16(const float2 v)
{
    const uint2 q = uint2(clamp(round(saturate(v) * 65535.0), 0.0, 65535.0));
    return q.x | (q.y << 16u);
}

float2 q2UnpackUnorm2x16(const uint packed)
{
    return float2(float(packed & 0xFFFFu), float(packed >> 16u)) / 65535.0;
}

uint q2PackOctNormal(const float3 n)
{
    const float3 nn = safeNormalize(n);
    const float l1 = abs(nn.x) + abs(nn.y) + abs(nn.z);
    float2 oct = nn.xy / max(l1, 1e-6);
    if (nn.z < 0.0)
    {
        const float2 signs = float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
        oct = (1.0 - abs(oct.yx)) * signs;
    }
    return q2PackUnorm2x16(oct * 0.5 + 0.5);
}

float3 q2UnpackOctNormal(const uint packed)
{
    const float2 oct = q2UnpackUnorm2x16(packed) * 2.0 - 1.0;
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0)
    {
        const float2 signs = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * signs;
    }
    return safeNormalize(n);
}

ShGpuGeomHit q2MakeMissGpuHit()
{
    ShGpuGeomHit res;
    res.t = 0.0;
    res.uv = (float2)0.0;
    res.normal = float3(0.0, 0.0, 1.0);
    res.alphaScale = 1.0;
    res.hit = false;
    return res;
}

float3 q2EvalSegmentMediaTransmittance(const ShSegmentMediaDesc media, const float dist)
{
    if (dist <= 0.0)
    {
        return (float3)1.0;
    }
    if (media.mediaType == MEDIA_TYPE_WATER)
    {
        const float3 ext = -log(max(media.waterColor, (float3)MEDIA_EXTINCTION_MIN_COLOR));
        return exp(-dist * ext * max(media.waterDensity, 0.0));
    }
    return getMediaTransmittance(media.mediaType, dist);
}

void q2EvalSegmentForegroundVisibility(const ShSegmentMediaDesc media,
                                       const float              dist,
                                       out float3               outTotalTrans,
                                       out float                outCoverageScale)
{
    // CmWaterMurk (framebufQ2FogAccum) already applies foreground murk attenuation over
    // q2Transparent when the camera is dry; only Beer-Lambert applies along the segment.
    outTotalTrans = q2EvalSegmentMediaTransmittance(media, dist);
    outCoverageScale = 1.0;
}

float3 q2EvalUnderwaterLightAtten(const ShSegmentMediaDesc media, const float hitDist)
{
    if (media.mediaType != MEDIA_TYPE_WATER && media.mediaType != MEDIA_TYPE_ACID)
    {
        return (float3)1.0;
    }
    return q2EvalSegmentMediaTransmittance(media, hitDist * 0.65) *
           q2EvalWaterMurkTransmittance(media.mediaType, hitDist);
}

float3 q2RotateAroundAxis(const float3 v, const float3 axis, const float angle)
{
    const float c = cos(angle);
    const float s = sin(angle);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

ShGpuGeomHit q2IntersectObb(const float3 origin,
                            const float3 dir,
                            const ShGpuObbDesc box,
                            const float2 rangeT)
{
    ShGpuGeomHit res = q2MakeMissGpuHit();
    const float3 rel = origin - box.center;
    const float3 ro = float3(dot(rel, box.axisX), dot(rel, box.axisY), dot(rel, box.axisZ));
    const float3 rd = float3(dot(dir, box.axisX), dot(dir, box.axisY), dot(dir, box.axisZ));

    float tNear = rangeT.x;
    float tFar = rangeT.y;
    int hitAxis = -1;
    float hitSign = 1.0;

    [unroll]
    for (int axis = 0; axis < 3; axis++)
    {
        const float rdi = rd[axis];
        const float roi = ro[axis];
        const float he = max(box.halfExtents[axis], 1e-5);
        if (abs(rdi) < 1e-8)
        {
            if (abs(roi) > he)
            {
                return res;
            }
        }
        else
        {
            const float invD = 1.0 / rdi;
            const float s0 = (-he - roi) * invD;
            const float s1 = ( he - roi) * invD;
            const float sMin = min(s0, s1);
            const float sMax = max(s0, s1);
            if (sMin > tNear)
            {
                tNear = sMin;
                hitAxis = axis;
                hitSign = rdi > 0.0 ? -1.0 : 1.0;
            }
            tFar = min(tFar, sMax);
            if (tNear > tFar)
            {
                return res;
            }
        }
    }

    if (tNear < rangeT.x || tNear > rangeT.y)
    {
        return res;
    }

    const float3 localHit = ro + rd * tNear;
    float3 worldN = -safeNormalize(dir);
    float2 uv = float2(0.5, 0.5);
    if (hitAxis == 0)
    {
        worldN = box.axisX * hitSign;
        uv = clamp(0.5 + 0.5 * localHit.yz / max(box.halfExtents.yz, (float2)1e-5), 0.0, 1.0);
    }
    else if (hitAxis == 1)
    {
        worldN = box.axisY * hitSign;
        uv = clamp(0.5 + 0.5 * localHit.xz / max(box.halfExtents.xz, (float2)1e-5), 0.0, 1.0);
    }
    else if (hitAxis == 2)
    {
        worldN = box.axisZ * hitSign;
        uv = clamp(0.5 + 0.5 * localHit.xy / max(box.halfExtents.xy, (float2)1e-5), 0.0, 1.0);
    }

    res.hit = true;
    res.t = tNear;
    res.normal = worldN;
    res.uv = uv;
    return res;
}

ShGpuGeomHit q2IntersectOrientedQuad(const float3 origin,
                                     const float3 d,
                                     const float3 center,
                                     const float3 axisX,
                                     const float3 axisY,
                                     const float2 halfExtents,
                                     const float2 rangeT)
{
    ShGpuGeomHit res = q2MakeMissGpuHit();
    const float planeT = dot(center - origin, d);
    if (planeT < rangeT.x || planeT > rangeT.y)
    {
        return res;
    }

    const float3 rel = origin + d * planeT - center;
    const float2 local = float2(
        dot(rel, axisX) / max(halfExtents.x, 1e-6),
        dot(rel, axisY) / max(halfExtents.y, 1e-6));
    if (any(abs(local) > 1.0))
    {
        return res;
    }

    res.hit = true;
    res.t = planeT;
    res.uv = local * 0.5 + 0.5;
    res.normal = -d;
    return res;
}

ShGpuVisualState q2EvalGpuVisualState(const ShGpuParticle p)
{
    ShGpuVisualState v;
    v.mode = min(p.meta.x & 0xFFu, GPU_PARTICLE_MODE_COUNT - 1u);
    v.flags = p.meta.x >> 8u;
    v.isResting = (v.flags & GPU_PARTICLE_FLAG_RESTING) != 0u;
    v.isFloatingInLiquid = false;
    v.col = (float4)0.0;
    v.curSize = 0.0;
    v.lifeFrac = 0.0;
    v.valid = false;

    if (p.velAndLife.w <= 0.0 || p.posAndAge.w >= p.velAndLife.w ||
        !all(isfinite(p.posAndAge.xyz)) || !all(isfinite(p.velAndLife.xyz)))
    {
        return v;
    }

    const uint curMedium = gpuParticleGetMedium(v.flags);
    const bool isInLiquid =
        (curMedium != GPU_PARTICLE_MEDIUM_AIR) && (curMedium != GPU_PARTICLE_MEDIUM_UNINITIALIZED);
    v.isFloatingInLiquid = ((v.flags & GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE) != 0u) && isInLiquid;
    const bool stainedOnce = (asuint(p.stainConfig.z) & GPU_PARTICLE_STAIN_EMITTED_BIT) != 0u;
    const bool settledStain =
        v.mode == GPU_PARTICLE_MODE_RETRO_SQUARE &&
        (v.flags & GPU_PARTICLE_FLAG_LEAVE_STAIN) != 0u &&
        (v.isResting || stainedOnce);

    v.lifeFrac = saturate(p.posAndAge.w / max(p.velAndLife.w, 1e-4));
    const float endFade = v.isFloatingInLiquid
        ? smoothstep(1.0, 0.15, v.lifeFrac)
        : (settledStain ? smoothstep(1.0, 0.35, v.lifeFrac) : smoothstep(1.0, 0.78, v.lifeFrac));
    v.col = lerp(p.colorStart, p.colorEnd, v.lifeFrac);
    v.col.a *= endFade;
    if (v.col.a <= 1e-4 || !isfinite(v.col.a))
    {
        return v;
    }

    const float sizeFade = settledStain ? lerp(1.0, 0.35, smoothstep(0.45, 1.0, v.lifeFrac)) : 1.0;
    v.curSize = max(lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, v.lifeFrac) * sizeFade, 1e-4);
    v.valid = isfinite(v.curSize);
    return v;
}

ShRayFrame q2MakeRayFrame(const float3 origin, const float3 d, const float2 rangeT)
{
    ShRayFrame rf;
    rf.origin = origin;
    rf.d = d;
    rf.worldUp = dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25
        ? safeNormalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float3 refHint = abs(dot(d, rf.worldUp)) < 0.99 ? rf.worldUp : float3(1.0, 0.0, 0.0);
    rf.basisR = safeNormalize(cross(d, refHint));
    rf.basisU = cross(rf.basisR, d);
    rf.rangeT = rangeT;
    return rf;
}

ShGpuGeomHit q2IntersectGpuSpark(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    const float3 vel = v.isResting ? (float3)0.0 : p.velAndLife.xyz;
    const float camDist = max(length(p.posAndAge.xyz - globalUniform.cameraPosition.xyz), 0.1);
    const float baseRadius = 0.5 * v.curSize;
    const float halfThick = max(baseRadius, min(camDist / max(float(globalUniform.renderHeight), 1.0), 0.05));
    const float alphaScale = saturate(baseRadius / halfThick);
    const float velLen = length(vel);
    const float halfLen = max(halfThick, baseRadius + 0.5 * velLen * max(p.sizeAndStretch.z, 0.0));

    if (velLen <= 1e-3)
    {
        ShGpuGeomHit res = q2IntersectOrientedQuad(
            rf.origin, rf.d, p.posAndAge.xyz, rf.basisR, rf.basisU, float2(halfThick, halfThick), rf.rangeT);
        res.alphaScale = alphaScale;
        return res;
    }

    const float3 axis = vel / velLen;
    const float3 perpRaw = cross(rf.d, axis);
    const float perpLen2 = dot(perpRaw, perpRaw);
    if (perpLen2 < 1e-4)
    {
        ShGpuGeomHit res = q2IntersectOrientedQuad(
            rf.origin, rf.d, p.posAndAge.xyz, rf.basisR, rf.basisU, float2(halfThick, halfThick), rf.rangeT);
        res.alphaScale = alphaScale;
        return res;
    }

    const float3 perp = perpRaw * rsqrt(perpLen2);
    const float3 planeN = cross(axis, perp);
    const float denom = dot(rf.d, planeN);
    ShGpuGeomHit res = q2MakeMissGpuHit();
    if (abs(denom) < 1e-5)
    {
        return res;
    }

    const float planeT = dot(p.posAndAge.xyz - rf.origin, planeN) / denom;
    if (planeT < rf.rangeT.x || planeT > rf.rangeT.y)
    {
        return res;
    }

    const float3 rel = rf.origin + rf.d * planeT - p.posAndAge.xyz;
    const float2 local = float2(
        dot(rel, axis) / max(halfLen, 1e-6),
        dot(rel, perp) / max(halfThick, 1e-6));
    if (any(abs(local) > 1.0))
    {
        return res;
    }

    res.hit = true;
    res.t = planeT;
    res.uv = local * 0.5 + 0.5;
    res.normal = denom < 0.0 ? planeN : -planeN;
    res.alphaScale = alphaScale;
    return res;
}

ShGpuGeomHit q2IntersectGpuBillboard(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    const float halfSize = 0.5 * v.curSize;
    ShGpuGeomHit res = q2MakeMissGpuHit();
    const float planeT = dot(p.posAndAge.xyz - rf.origin, rf.d);
    if (planeT < rf.rangeT.x || planeT > rf.rangeT.y)
    {
        return res;
    }

    const float3 rel = rf.origin + rf.d * planeT - p.posAndAge.xyz;
    const float2 local = float2(dot(rel, rf.basisR), dot(rel, rf.basisU)) / max(halfSize, 1e-6);
    const float c = cos(p.spinData.x);
    const float s = sin(p.spinData.x);
    const float2 corner = float2(local.x * c + local.y * s, -local.x * s + local.y * c);
    if (any(abs(corner) > 1.0))
    {
        return res;
    }

    res.hit = true;
    res.t = planeT;
    res.uv = corner * 0.5 + 0.5;
    res.normal = -rf.d;
    return res;
}

ShGpuGeomHit q2IntersectGpuRetroSquare(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    float3 center = p.posAndAge.xyz;
    float renderSize = v.curSize;
    if ((v.flags & GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE) != 0u)
    {
        const float camDist = max(length(center - globalUniform.cameraPosition.xyz), 0.1);
        const float distScale = (camDist < 0.5) ? 1.08 : (1.0 + camDist * 0.16);
        renderSize = v.curSize * distScale;
        if (v.isResting && renderSize > v.curSize)
        {
            center += rf.worldUp * (0.5 * (renderSize - v.curSize));
        }
    }
    if (v.isFloatingInLiquid)
    {
        const float sideSign = (dot(rf.origin - center, rf.worldUp) >= 0.0) ? 1.0 : -1.0;
        center += rf.worldUp * (0.018 * sideSign);
    }

    const float halfSize = 0.5 * renderSize;
    ShGpuGeomHit res = q2IntersectOrientedQuad(
        rf.origin, rf.d, center, rf.basisR, rf.basisU, float2(halfSize, halfSize), rf.rangeT);
    if (res.hit && v.isResting)
    {
        const bool isStaticRest =
            (v.flags & (GPU_PARTICLE_FLAG_RESTING_MOVABLE | GPU_PARTICLE_FLAG_RESTING_DYNAMIC)) == 0u;
        res.normal = (isStaticRest && dot(p.velAndLife.xyz, p.velAndLife.xyz) > 0.25)
            ? safeNormalize(p.velAndLife.xyz)
            : rf.worldUp;
    }
    return res;
}

ShGpuGeomHit q2IntersectGpuDebris3D(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    uint rng = p.meta.w ^ 0x9E3779B9u;
    const float3 spinAxis = gpuSampleConeDirection(float3(0.0, 0.0, 1.0), M_PI, rng);
    ShGpuObbDesc box;
    box.center = p.posAndAge.xyz;
    box.axisX = safeNormalize(q2RotateAroundAxis(float3(1.0, 0.0, 0.0), spinAxis, p.spinData.x));
    box.axisY = safeNormalize(q2RotateAroundAxis(float3(0.0, 1.0, 0.0), spinAxis, p.spinData.x));
    box.axisZ = cross(box.axisX, box.axisY);
    box.halfExtents = (0.5 * v.curSize) * float3(1.0, 0.85, 0.72);
    return q2IntersectObb(rf.origin, rf.d, box, rf.rangeT);
}

static const float3 kProxyNailVerts[4] =
{
    float3(-0.5000, -0.1037, -0.0925),
    float3( 0.5000, -0.0006,  0.0051),
    float3(-0.5000,  0.1002, -0.0903),
    float3(-0.5000, -0.0006,  0.0974),
};

static const uint3 kProxyNailFaces[4] =
{
    uint3(2u, 1u, 0u),
    uint3(1u, 3u, 0u),
    uint3(3u, 1u, 2u),
    uint3(0u, 3u, 2u),
};

static const float2 kProxyNailUvs[12] =
{
    float2(0.3681, 0.8750), float2(0.2569, 0.5250), float2(0.1458, 0.9250),
    float2(0.2569, 0.5250), float2(0.2569, 0.1250), float2(0.1458, 0.9250),
    float2(0.2569, 0.1250), float2(0.2569, 0.5250), float2(0.3681, 0.8750),
    float2(0.6458, 0.9250), float2(0.7569, 0.1250), float2(0.8681, 0.8750),
};

ShGpuGeomHit q2IntersectGpuNail3D(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    float3 axisX, axisY, axisZ;
    if (v.isResting)
    {
        const float3 floorN =
            ((v.flags & GPU_PARTICLE_FLAG_RESTING_MOVABLE) == 0u && dot(p.velAndLife.xyz, p.velAndLife.xyz) > 0.25)
                ? safeNormalize(p.velAndLife.xyz)
                : rf.worldUp;
        float3 tU, tV;
        gpuBuildOrthoBasis(floorN, tU, tV);
        const float yaw = p.spinData.x;
        axisX = tU * cos(yaw) + tV * sin(yaw);
        axisY = cross(floorN, axisX);
        axisZ = floorN;
    }
    else
    {
        const float3 fwd = dot(p.velAndLife.xyz, p.velAndLife.xyz) > 1e-6
            ? safeNormalize(p.velAndLife.xyz)
            : float3(1.0, 0.0, 0.0);
        float3 u, tV;
        gpuBuildOrthoBasis(fwd, u, tV);
        const float tumbleAngle = float(p.meta.w & 0xFFFFu) * (2.0 * M_PI / 65536.0);
        const float3 tumbleAxis = safeNormalize(u * cos(tumbleAngle) + tV * sin(tumbleAngle));
        const float ang = p.spinData.x;
        axisX = safeNormalize(q2RotateAroundAxis(fwd, tumbleAxis, ang));
        axisY = safeNormalize(q2RotateAroundAxis(u, tumbleAxis, ang));
        axisZ = cross(axisX, axisY);
    }

    const float invScale = 1.0 / max(v.curSize, 1e-4);
    const float3 relO = (rf.origin - p.posAndAge.xyz) * invScale;
    const float3 localO = float3(dot(relO, axisX), dot(relO, axisY), dot(relO, axisZ));
    const float3 localD = float3(dot(rf.d, axisX), dot(rf.d, axisY), dot(rf.d, axisZ)) * invScale;

    ShGpuGeomHit res = q2MakeMissGpuHit();
    float bestT = rf.rangeT.y;
    int hitFace = -1;
    float hitU = 0.0;
    float hitV = 0.0;

    [unroll]
    for (uint f = 0u; f < 4u; f++)
    {
        const uint3 fv = kProxyNailFaces[f];
        const float3 v0 = kProxyNailVerts[fv.x];
        const float3 e1 = kProxyNailVerts[fv.y] - v0;
        const float3 e2 = kProxyNailVerts[fv.z] - v0;
        const float3 pvec = cross(localD, e2);
        const float det = dot(e1, pvec);
        if (abs(det) < 1e-7)
        {
            continue;
        }
        const float invDet = 1.0 / det;
        const float3 tvec = localO - v0;
        const float u = dot(tvec, pvec) * invDet;
        if (u < 0.0 || u > 1.0)
        {
            continue;
        }
        const float3 qvec = cross(tvec, e1);
        const float vBary = dot(localD, qvec) * invDet;
        if (vBary < 0.0 || u + vBary > 1.0)
        {
            continue;
        }
        const float hitT = dot(e2, qvec) * invDet;
        if (hitT >= rf.rangeT.x && hitT <= bestT)
        {
            bestT = hitT;
            hitFace = int(f);
            hitU = u;
            hitV = vBary;
        }
    }

    if (hitFace >= 0)
    {
        const uint baseUv = uint(hitFace) * 3u;
        const float w = 1.0 - hitU - hitV;
        const uint3 fv = kProxyNailFaces[uint(hitFace)];
        const float3 e1 = kProxyNailVerts[fv.y] - kProxyNailVerts[fv.x];
        const float3 e2 = kProxyNailVerts[fv.z] - kProxyNailVerts[fv.x];
        const float3 localN = cross(e1, e2);
        float3 worldN = safeNormalize(axisX * localN.x + axisY * localN.y + axisZ * localN.z);
        if (dot(worldN, rf.d) > 0.0)
        {
            worldN = -worldN;
        }
        res.hit = true;
        res.t = bestT;
        res.uv = kProxyNailUvs[baseUv + 0u] * w +
                 kProxyNailUvs[baseUv + 1u] * hitU +
                 kProxyNailUvs[baseUv + 2u] * hitV;
        res.normal = worldN;
    }
    return res;
}

ShGpuGeomHit q2IntersectGpuLiquid(const ShGpuParticle p, const ShGpuVisualState v, const ShRayFrame rf)
{
    ShGpuGeomHit res = q2MakeMissGpuHit();
    const float sphRadius = max(0.55 * v.curSize, 0.006);
    const float3 oc = rf.origin - p.posAndAge.xyz;
    const float b = dot(oc, rf.d);
    const float c = dot(oc, oc) - sphRadius * sphRadius;
    const float disc = b * b - c;
    if (disc < 0.0)
    {
        return res;
    }

    const float root = sqrt(disc);
    float t = -b - root;
    if (t < rf.rangeT.x)
    {
        t = -b + root;
    }
    if (t < rf.rangeT.x || t > rf.rangeT.y)
    {
        return res;
    }

    const float3 hitPos = rf.origin + rf.d * t;
    const float3 nrm = safeNormalize(hitPos - p.posAndAge.xyz);
    res.hit = true;
    res.t = t;
    res.normal = nrm;
    res.uv = clamp(float2(dot(nrm, rf.basisR), dot(nrm, rf.basisU)) * 0.5 + 0.5, 0.0, 1.0);
    return res;
}

ShGpuGeomHit q2IntersectGpuParticle(const ShGpuParticle p,
                                    const ShGpuVisualState v,
                                    const ShRayFrame rf)
{
    if (!v.valid)
    {
        return q2MakeMissGpuHit();
    }
    if (v.mode == GPU_PARTICLE_MODE_SPARK)
    {
        return q2IntersectGpuSpark(p, v, rf);
    }
    if (v.mode == GPU_PARTICLE_MODE_BILLBOARD ||
        v.mode == GPU_PARTICLE_MODE_GLOW_ORB ||
        v.mode == GPU_PARTICLE_MODE_BUBBLE)
    {
        return q2IntersectGpuBillboard(p, v, rf);
    }
    if (v.mode == GPU_PARTICLE_MODE_RETRO_SQUARE)
    {
        return q2IntersectGpuRetroSquare(p, v, rf);
    }
    if (v.mode == GPU_PARTICLE_MODE_DEBRIS_3D)
    {
        return q2IntersectGpuDebris3D(p, v, rf);
    }
    if (v.mode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        return q2IntersectGpuNail3D(p, v, rf);
    }
    return q2IntersectGpuLiquid(p, v, rf);
}

void q2EvalParticleHdrGains(const float emission,
                            const float coreHotness,
                            const float coreWhiteness,
                            const float sceneExposure,
                            out float   outAdditiveGain,
                            out float   outSurfaceEmisGain)
{
    const float overbright = max(emission - 6.0, 0.0);
    const float haloCurve  = 0.55 + emission * 0.38 + overbright * overbright * 0.045;
    const float coreBoost  = 1.0 + coreHotness * coreWhiteness * (0.55 + overbright * 0.24);
    outAdditiveGain        = haloCurve * coreBoost * sceneExposure;
    outSurfaceEmisGain     = (emission * 0.38 + overbright * overbright * 0.045) * sceneExposure;
}

float3 q2EvalGpuParticleFallbackAmbient(const float3 worldPos,
                                        const float3 shNormal,
                                        const int2   cbPix,
                                        const float  ambientScale)
{
    if (globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(worldPos, lvSh))
        {
            return (q2EvalLightVolumeShIrradiance(lvSh, shNormal) / M_PI) * ambientScale;
        }
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - (int2)1, (int2)0);
        const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

        Q2SH lf;
        lf.shY  = framebufQ2AtrousPingLF_SH_Sampled.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
        lf.CoCg = framebufQ2AtrousPingLF_COCG_Sampled.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;
        return q2SHToIrradiance(lf, shNormal) * ambientScale;
    }
    return (float3)0.0;
}

struct ShGpuSampleDesc
{
    uint   renderMode;
    bool   isAdditive;
    bool   isGlowOrb;
    float2 uv;
    float  coreWhiteness;
};

float4 q2SampleProceduralBillboardTexel(const ShGpuSampleDesc s, out float outCoreHotness)
{
    outCoreHotness = 0.0;
    const float r = length(s.uv * 2.0 - 1.0);
    if (s.isGlowOrb)
    {
        const float body = smoothstep(0.72, 0.18, r);
        const float aura = exp(-3.4 * r * r) * smoothstep(1.0, 0.05, r);
        outCoreHotness = saturate(body * 0.95);
        return float4(1.0, 1.0, 1.0, saturate(body * 0.88 + aura * 0.45));
    }
    if (s.isAdditive)
    {
        const float edgeFade = smoothstep(1.0, 0.02, r);
        const float core = exp(-7.5 * r * r) * edgeFade;
        outCoreHotness = saturate(core);
        return float4(1.0, 1.0, 1.0, saturate(core * 0.80 + pow(edgeFade, 2.2) * 0.35));
    }
    return float4(1.0, 1.0, 1.0, pow(smoothstep(1.0, 0.05, r), 1.6));
}

float4 q2FetchGpuParticleTexel(const ShGpuParticle p, const ShGpuSampleDesc s, out float outCoreHotness)
{
    outCoreHotness = 0.0;
    if (p.meta.y != MATERIAL_NO_TEXTURE)
    {
        return getTextureSampleLod(p.meta.y, s.uv, 0.0);
    }
    if (s.renderMode == GPU_PARTICLE_MODE_SPARK)
    {
        const float2 q = s.uv * 2.0 - 1.0;
        const float headBias = lerp(0.30, 1.0, smoothstep(-1.0, 0.45, q.x));
        const float axialFade = smoothstep(1.0, 0.04, abs(q.x));
        const float perpDist = abs(q.y);
        const float core = exp(-9.5 * perpDist * perpDist) * axialFade * headBias;
        const float halo = exp(-3.0 * (perpDist * perpDist + 0.35 * q.x * q.x)) * axialFade * smoothstep(1.0, 0.08, perpDist);
        const float3 incand = lerp(float3(1.0, 1.0, 1.0), float3(1.0, 0.97, 0.88), 0.25 * s.coreWhiteness);
        outCoreHotness = saturate(core * 1.15);
        return float4(lerp((float3)1.0, incand, saturate(core * 1.2) * s.coreWhiteness), saturate(core * 0.86 + halo * 0.34));
    }
    if (s.renderMode == GPU_PARTICLE_MODE_BILLBOARD)
    {
        return q2SampleProceduralBillboardTexel(s, outCoreHotness);
    }
    if (s.renderMode == GPU_PARTICLE_MODE_LIQUID)
    {
        const float2 q = s.uv * 2.0 - 1.0;
        const float r = length(q);
        const float dome = 0.78 + 0.28 * saturate(1.0 - r * r) - 0.12 * q.y;
        return float4(dome, dome, dome, smoothstep(1.0, 0.42, r));
    }
    const uint seedLow = p.meta.w & 0xFFFFu;
    if (s.renderMode == GPU_PARTICLE_MODE_DEBRIS_3D)
    {
        const float shade = lerp(0.78, 1.12, smokeHash(float3(floor(s.uv * 8.0), float(seedLow))));
        return float4(shade, shade, shade, 1.0);
    }
    if (s.renderMode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        const float shade = lerp(0.88, 1.12, smokeHash(float3(floor(s.uv * 6.0), float(seedLow))));
        return float4(shade, shade, shade, 1.0);
    }
    return float4(1.0, 1.0, 1.0, 1.0);
}

float3 q2EvalGpuParticleDirectLight(const ShGpuParticle      p,
                                    const uint               renderMode,
                                    const uint               liquidKind,
                                    const ShSegmentMediaDesc media,
                                    const float              hitDist,
                                    const float3             hitPos,
                                    const float3             hitNormal,
                                    const float3             toViewer)
{
    const uint cluster = p.meta.z;
    const uint safeCluster = (cluster != 0u && cluster != 0xFFFFFFFFu) ? cluster : 0xFFFFFFFFu;
    const float3 direct = smokeLightAt(hitPos, safeCluster, 0.0, SMOKE_LIGHT_STRENGTH, 0.0);
    if (renderMode == GPU_PARTICLE_MODE_DEBRIS_3D)
    {
        const float3 keyDir = safeNormalize(float3(0.35, 0.25, 0.90));
        const float faceShade = lerp(0.28, 1.15, 0.5 + 0.5 * dot(hitNormal, keyDir));
        return direct * (0.45 * faceShade);
    }
    if (renderMode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        const bool inLiquidMedia = (media.mediaType == MEDIA_TYPE_WATER || media.mediaType == MEDIA_TYPE_ACID);
        const float3 nrm = safeNormalize(hitNormal);
        const float3 keyDir = safeNormalize(float3(0.35, 0.25, 0.90));
        const float3 halfDir = safeNormalize(keyDir + toViewer);
        const float diffShade = lerp(0.45, 1.15, 0.5 + 0.5 * dot(nrm, keyDir));
        const float specGlint = pow(saturate(dot(nrm, halfDir)), 20.0) * 0.75;
        const float nailGain = inLiquidMedia
            ? lerp(2.0 * diffShade + specGlint, 0.55 * diffShade, saturate(hitDist / 0.35))
            : (2.0 * diffShade + specGlint);
        return direct * nailGain;
    }
    const float dirGain = (renderMode == GPU_PARTICLE_MODE_RETRO_SQUARE && liquidKind == LIQUID_KIND_BLOOD) ? 0.25 : 0.45;
    return direct * dirGain;
}

float3 q2EvalGpuParticleLightFactor(const ShGpuParticle      p,
                                    const ShGpuVisualState   v,
                                    const uint               renderMode,
                                    const ShSegmentMediaDesc media,
                                    const float              hitDist,
                                    const float3             hitPos,
                                    const float3             hitNormal,
                                    const float3             toViewer,
                                    const int2               cbPix)
{
    const float3 underwaterLightAtten = q2EvalUnderwaterLightAtten(media, hitDist);
    const float3 shNormal =
        (renderMode == GPU_PARTICLE_MODE_DEBRIS_3D || renderMode == GPU_PARTICLE_MODE_NAIL_3D ||
         (renderMode == GPU_PARTICLE_MODE_RETRO_SQUARE && v.isResting))
            ? safeNormalize(hitNormal)
            : (float3)0.0;
    const float3 sdrFloor = (globalUniform.sdrLightingParams.x > 0.0)
        ? (float3)max(globalUniform.sdrLightingParams.w, 0.0)
        : (float3)0.0;
    const float froxelGain =
        (renderMode == GPU_PARTICLE_MODE_DEBRIS_3D || renderMode == GPU_PARTICLE_MODE_NAIL_3D) ? 0.85 : 0.75;

    float3 froxelIrr = (float3)0.0;
    float froxelBlend = 0.0;
    bool hasFroxel = false;
    bool debugGreen = false;
    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float froxelFade = 0.0;
        if (q2SampleTransparencyFroxel(hitPos, shNormal, froxelIrr, froxelFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                debugGreen = true;
            }
            else
            {
                hasFroxel = true;
                froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxelFade;
                if (froxelBlend >= SMOKE_FROXEL_SKIP_DIRECT)
                {
                    return max((froxelIrr / M_PI) * froxelGain + sdrFloor, (float3)0.0) * underwaterLightAtten;
                }
            }
        }
    }

    const uint liquidKind = (asuint(p.stainConfig.z) >> 16u) & 0xFFu;
    const float3 inLit = q2EvalGpuParticleDirectLight(p, renderMode, liquidKind, media, hitDist, hitPos, hitNormal, toViewer);
    const float ambientScale =
        (renderMode == GPU_PARTICLE_MODE_NAIL_3D && p.meta.y != MATERIAL_NO_TEXTURE) ? 0.85 :
        (renderMode == GPU_PARTICLE_MODE_DEBRIS_3D ? 0.85 : 0.75);
    const float3 fallbackAmbient = max(q2EvalGpuParticleFallbackAmbient(hitPos, shNormal, cbPix, ambientScale), (float3)0.0);

    float3 lightFactor = max(inLit + fallbackAmbient + sdrFloor, (float3)0.0);
    if (hasFroxel)
    {
        const float3 froxelLit = max((froxelIrr / M_PI) * froxelGain + sdrFloor, (float3)0.0);
        lightFactor = max(lerp(lightFactor, froxelLit, froxelBlend), (float3)0.0);
    }
    else if (debugGreen)
    {
        lightFactor = max(lightFactor + float3(0.0, 10.0, 0.0), (float3)0.0);
    }
    return lightFactor * underwaterLightAtten;
}

bool q2ShadeGpuParticle(const ShGpuParticle        p,
                        const ShSegmentParticleHit hit,
                        const ShSegmentMediaDesc   media,
                        const float3               rayOrigin,
                        const float3               normDir,
                        const int2                 cbPix,
                        out float3                 outPremulRgb,
                        out float                  outCoverage)
{
    outPremulRgb = (float3)0.0;
    outCoverage = 0.0;

    const ShGpuVisualState v = q2EvalGpuVisualState(p);
    if (!v.valid)
    {
        return false;
    }

    const uint bucket = gpuParticleSelectBucket(v.mode, v.flags);
    const uint renderMode = gpuParticleBucketToMode(bucket);
    const bool isAdditive = gpuParticleBucketIsAdditive(bucket);
    const bool isGlowOrb = v.mode == GPU_PARTICLE_MODE_GLOW_ORB;
    const bool selfLit = (renderMode == GPU_PARTICLE_MODE_SPARK) || ((v.flags & GPU_PARTICLE_FLAG_SELF_LIT) != 0u);
    const float coreWhiteness = 1.0 - float((asuint(p.stainConfig.z) >> 26u) & 0x1Fu) / 31.0;
    const float2 hitUv = q2UnpackUnorm2x16(hit.packedUv);
    if (v.mode == GPU_PARTICLE_MODE_BUBBLE)
    {
        const float2 q = hitUv * 2.0 - 1.0;
        const float r2 = dot(q, q);
        if (r2 >= 1.0)
        {
            return false;
        }
        const float r = sqrt(r2);
        const float circleMask = 1.0 - smoothstep(0.92, 1.0, r);
        const float hitAlpha = saturate(v.col.a) * circleMask;
        if (hitAlpha <= 1e-4)
        {
            return false;
        }

        const float domeZ = sqrt(max(1.0 - r2, 0.0));
        const float3 hitPos = rayOrigin + normDir * hit.t;
        const float3 hitNormal = q2UnpackOctNormal(hit.packedNormal);
        const float3 lightFactor = q2EvalGpuParticleLightFactor(
            p, v, GPU_PARTICLE_MODE_BILLBOARD, media, hit.t, hitPos, hitNormal, -normDir, cbPix);
        const float3 envCol = lightFactor / (1.0 + lightFactor * 0.25);

        const float3 worldUp = dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25
            ? safeNormalize(globalUniform.worldUpVector.xyz)
            : float3(0.0, 0.0, 1.0);
        const float3 refHint = abs(dot(normDir, worldUp)) < 0.99 ? worldUp : float3(1.0, 0.0, 0.0);
        const float3 basisR = safeNormalize(cross(normDir, refHint));
        const float3 basisU = cross(basisR, normDir);
        const float3 nWorld = safeNormalize(-normDir * domeZ + basisR * q.x + basisU * q.y);
        const float3 lGlint = safeNormalize(worldUp * 0.80 - basisR * 0.35 - normDir * 0.55);
        const float glint = pow(saturate(dot(nWorld, lGlint)), 42.0);
        const float fresnelRim = pow(1.0 - domeZ, 3.0);
        const float innerCaustic = exp(-28.0 * (r - 0.80) * (r - 0.80));

        const float3 bubbleTint = lerp((float3)1.0, clamp(v.col.rgb, (float3)0.55, (float3)1.0), 0.12);
        const float3 rimLight = envCol * bubbleTint;
        outPremulRgb = min(rimLight * (fresnelRim * 0.65 + glint * 0.70 + innerCaustic * 0.08), (float3)32000.0) * hitAlpha;
        outCoverage = hitAlpha * saturate(0.06 + fresnelRim * 0.55);
        return true;
    }

    float hitAlphaScale = 1.0;
    if (v.mode == GPU_PARTICLE_MODE_SPARK)
    {
        const float camDist = max(length(p.posAndAge.xyz - globalUniform.cameraPosition.xyz), 0.1);
        const float baseRadius = 0.5 * v.curSize;
        const float halfThick = max(baseRadius, min(camDist / max(float(globalUniform.renderHeight), 1.0), 0.05));
        hitAlphaScale = saturate(baseRadius / halfThick);
    }

    ShGpuSampleDesc sd;
    sd.renderMode = renderMode;
    sd.isAdditive = isAdditive;
    sd.isGlowOrb = isGlowOrb;
    sd.uv = hitUv;
    sd.coreWhiteness = coreWhiteness;

    float coreHotness = 0.0;
    const float4 texSample = q2FetchGpuParticleTexel(p, sd, coreHotness);
    const float alpha = saturate(v.col.a * hitAlphaScale * texSample.a);
    if (alpha <= 1e-4)
    {
        return false;
    }

    const float adaptedLum = (isfinite(particleTonemapping[0].adaptedLuminance) && particleTonemapping[0].adaptedLuminance > 0.0)
        ? particleTonemapping[0].adaptedLuminance
        : particleTonemapping[0].avgLuminance;
    const float sceneExposure = (isfinite(adaptedLum) && adaptedLum > 0.0)
        ? adaptedLum * exp2(2.0 - particleTonemapping[0].tmExposureBias)
        : 1.0;

    float additiveGain = 0.0;
    float surfaceEmisGain = 0.0;
    q2EvalParticleHdrGains(max(p.sizeAndStretch.w, 0.0), coreHotness, coreWhiteness, sceneExposure, additiveGain, surfaceEmisGain);

    const float3 baseRgb = v.col.rgb * texSample.rgb;
    if (isAdditive)
    {
        const float3 hotRgb = lerp(baseRgb, lerp(baseRgb, float3(1.0, 0.97, 0.90), 0.50), coreHotness * coreWhiteness);
        outPremulRgb = min(hotRgb * (additiveGain * alpha), (float3)32000.0);
        outCoverage = 0.0;
        return true;
    }

    if (selfLit)
    {
        outPremulRgb = min(baseRgb * (0.85 * sceneExposure + surfaceEmisGain), (float3)32000.0) * alpha;
        outCoverage = alpha;
        return true;
    }

    const float3 hitPos = rayOrigin + normDir * hit.t;
    const float3 hitNormal = q2UnpackOctNormal(hit.packedNormal);
    const float3 lightFactor = q2EvalGpuParticleLightFactor(p, v, renderMode, media, hit.t, hitPos, hitNormal, -normDir, cbPix);

    const uint liquidKind = liquidResolveKind((asuint(p.stainConfig.z) >> 16u) & 0xFFu, v.col.rgb);
    const bool isLiquidBlood =
        p.meta.y == MATERIAL_NO_TEXTURE &&
        liquidKind == LIQUID_KIND_BLOOD &&
        (renderMode == GPU_PARTICLE_MODE_RETRO_SQUARE || renderMode == GPU_PARTICLE_MODE_LIQUID);
    if (isLiquidBlood)
    {
        const float2 q = hitUv * 2.0 - 1.0;
        const float domeHeight = saturate(1.0 - 0.40 * saturate(dot(q, q)));
        const float opticalDepth = v.isResting ? lerp(0.55, 1.05, domeHeight) : lerp(0.45, 0.90, domeHeight);
        const float3 sigma = liquidSigmaForKind(LIQUID_KIND_BLOOD);
        const float3 bloodTrans = exp(-sigma * opticalDepth);
        const float dryDarken = v.isResting ? lerp(1.0, 0.35, smoothstep(0.15, 0.90, v.lifeFrac)) : 1.0;
        const float scatterWeight = (v.isResting ? 0.42 : 0.50) * dryDarken;
        const float3 scatterRgb = baseRgb * lightFactor * (scatterWeight * (1.0 - bloodTrans.r));
        const float avgTrans = dot(bloodTrans, float3(0.2126, 0.7152, 0.0722));
        outPremulRgb = min(scatterRgb, (float3)32000.0) * alpha;
        outCoverage = alpha * saturate(1.0 - avgTrans);
        return true;
    }

    const bool isClearLiquid =
        p.meta.y == MATERIAL_NO_TEXTURE &&
        renderMode == GPU_PARTICLE_MODE_LIQUID &&
        (liquidKind == LIQUID_KIND_WATER || liquidKind == LIQUID_KIND_ACID);
    if (isClearLiquid)
    {
        const float2 q = hitUv * 2.0 - 1.0;
        const float domeR2 = saturate(dot(q, q));
        const float domeHeight = 1.0 - domeR2;
        const float domeZ = sqrt(max(domeHeight, 0.0));
        const float opticalDepth = (liquidKind == LIQUID_KIND_ACID)
            ? (0.14 + domeHeight * 0.42)
            : (0.08 + domeHeight * 0.24);
        const float3 sigma = liquidSigmaForKind(liquidKind);
        const float3 liqTrans = exp(-sigma * opticalDepth);
        const float fresnelRim = pow(1.0 - domeZ, 4.0);
        const float litLum = getLuminance(lightFactor);
        const float compLum = litLum / (1.0 + litLum * 0.50);
        const float3 compLit = lightFactor * (compLum / max(litLum, 1e-5));
        const float opticsScatter = (liquidKind == LIQUID_KIND_ACID) ? 0.015 : 0.004;
        const float scatterVis = 1.0 - dot(liqTrans, float3(0.3333333, 0.3333333, 0.3333333));
        const float3 scatterRgb = baseRgb * compLit * (opticsScatter * scatterVis) +
                                  compLit * (fresnelRim * 0.14);
        const float avgTrans = dot(liqTrans, float3(0.2126, 0.7152, 0.0722));
        outPremulRgb = min(scatterRgb, (float3)32000.0) * alpha;
        outCoverage = alpha * saturate((1.0 - avgTrans) + fresnelRim * 0.28);
        return true;
    }

    float3 particleAlbedo = baseRgb;
    if (globalUniform.fixedAlbedo.x != 0.0)
    {
        const bool sdrActive = globalUniform.sdrLightingParams.x > 0.0;
        particleAlbedo = sdrActive
            ? (float3)min(globalUniform.fixedAlbedo.x * 0.14, 0.28)
            : (float3)globalUniform.fixedAlbedo.x;
    }

    const float3 litRgb = particleAlbedo * lightFactor + baseRgb * surfaceEmisGain;
    outPremulRgb = min(litRgb, (float3)32000.0) * alpha;
    outCoverage = alpha;
    return true;
}

void q2ShadeCpuProxyHit(const uint                 proxyIdx,
                         const ShSegmentParticleHit hit,
                         const ShSegmentMediaDesc   media,
                         const float3               rayOrigin,
                         const float3               normDir,
                         const int2                 cbPix,
                         out float3                 outPremulRgb,
                         out float                  outCoverage)
{
    const ShParticleProxy proxy = particleProxies[proxyIdx];
    const float2 unpackedUv = q2UnpackUnorm2x16(hit.packedUv);
    float2 uv;
    float4 vertexColor;
    if (proxy.kind == PARTICLE_PROXY_KIND_TRIANGLE)
    {
        const float3 bary = float3(unpackedUv.x, unpackedUv.y, saturate(1.0 - unpackedUv.x - unpackedUv.y));
        uv = proxy.uv0 * bary.x + proxy.uv1 * bary.y + proxy.uv2 * bary.z;
        vertexColor = unpackParticleColor(proxy.packedColor) * bary.x +
                      unpackParticleColor(proxy.colorB) * bary.y +
                      unpackParticleColor(proxy.colorC) * bary.z;
    }
    else
    {
        uv = unpackedUv;
        vertexColor = unpackParticleColor(proxy.packedColor);
    }

    const float4 texel = getTextureSampleLod(proxy.textureIndex, uv, 0.0);
    float3 rgb;
    if (proxy.gain < 0.0)
    {
        const float3 gamma = pow(vertexColor.rgb, (float3)2.2);
        const float adaptedLum = max(0.0, particleTonemapping[0].adaptedLuminance);
        const float exposure = adaptedLum > 0.0
            ? adaptedLum * exp2(2.0 - particleTonemapping[0].tmExposureBias)
            : 1.0;
        rgb = gamma * texel.rgb * exposure;
    }
    else
    {
        const float3 hitPos = rayOrigin + hit.t * normDir;
        const float3 toViewer = -normDir;
        float3 froxel;
        bool debugGreen;
        const float froxelBlend = smokeFroxelSample(hitPos, toViewer, froxel, debugGreen);
        float3 direct = (float3)0.0;
        if (froxelBlend < SMOKE_FROXEL_SKIP_DIRECT)
        {
            direct = smokeDirectLightAt(hitPos, proxy.cluster, 0.0, toViewer) * proxy.direct;
        }
        float3 lighting = lerp(direct + particleProxyAmbient(cbPix),
                               froxel * smokeFroxelGain(proxy.direct, SMOKE_AMBIENT_GAIN), froxelBlend);
        if (debugGreen)
        {
            lighting += float3(0.0, 10.0, 0.0);
        }
        const float3 factor = proxy.gain * max(lighting, (float3)proxy.lightFloor) *
                              q2EvalUnderwaterLightAtten(media, hit.t);
        rgb = texel.rgb * vertexColor.rgb * factor;
    }

    const float opacity = texel.a * vertexColor.a * proxy.materialAlpha;
    if (proxy.blendOp == PARTICLE_BLEND_ADD_ALPHA)
    {
        outPremulRgb = rgb * opacity;
        outCoverage = 0.0;
    }
    else if (proxy.blendOp == PARTICLE_BLEND_ADD_COLOR)
    {
        outPremulRgb = rgb * rgb;
        outCoverage = 0.0;
    }
    else if (proxy.blendOp == PARTICLE_BLEND_MUL_INV_ALPHA)
    {
        outPremulRgb = (float3)0.0;
        outCoverage = opacity;
    }
    else if (proxy.blendOp == PARTICLE_BLEND_PREMUL)
    {
        outPremulRgb = rgb;
        outCoverage = opacity;
    }
    else
    {
        outPremulRgb = rgb * opacity;
        outCoverage = opacity;
    }
}

bool q2InsertParticleHit(inout ShSegmentParticleHit hits[MAX_SEGMENT_PARTICLE_HITS],
                         inout uint                 hitCount,
                         const ShSegmentParticleHit cand)
{
    if (hitCount == MAX_SEGMENT_PARTICLE_HITS && cand.t >= hits[MAX_SEGMENT_PARTICLE_HITS - 1u].t)
    {
        return false;
    }

    uint pos = hitCount < MAX_SEGMENT_PARTICLE_HITS ? hitCount : (MAX_SEGMENT_PARTICLE_HITS - 1u);
    while (pos > 0u && cand.t < hits[pos - 1u].t)
    {
        hits[pos] = hits[pos - 1u];
        pos--;
    }
    hits[pos] = cand;
    if (hitCount < MAX_SEGMENT_PARTICLE_HITS)
    {
        hitCount++;
    }
    return true;
}

void q2ApplyOneParticleHit(const ShSegmentParticleHit    hit,
                           const float3                  rayOrigin,
                           const float3                  normDir,
                           const ShSegmentMediaDesc      media,
                           const int2                    cbPix,
                           inout ShSegmentCompositeState state)
{
    const uint hitKind = hit.kindAndIndex >> 31u;
    const uint hitIdx = hit.kindAndIndex & 0x7FFFFFFFu;
    float3 hitPremulRgb = (float3)0.0;
    float hitCoverage = 0.0;
    if (hitKind == PARTICLE_HIT_KIND_CPU)
    {
        q2ShadeCpuProxyHit(hitIdx, hit, media, rayOrigin, normDir, cbPix, hitPremulRgb, hitCoverage);
    }
    else
    {
        const ShGpuParticle p = gpuParticlePool[hitIdx];
        if (!q2ShadeGpuParticle(p, hit, media, rayOrigin, normDir, cbPix, hitPremulRgb, hitCoverage))
        {
            return;
        }
    }

    float3 totalTrans;
    float coverageScale;
    q2EvalSegmentForegroundVisibility(media, hit.t, totalTrans, coverageScale);
    state.rgb += state.trans * (hitPremulRgb * totalTrans);
    state.trans *= saturate(1.0 - saturate(hitCoverage) * coverageScale);
}

void q2ApplyOneSmokeStep(const ShRayFrame              rf,
                         const ShSegmentMediaDesc      media,
                         const ShSegmentSmokeList      smokeList,
                         const float                   dt,
                         const float                   tStep,
                         const float3                  reflGi,
                         inout ShSegmentCompositeState state)
{
    const float3 windDir = float3(smokeReflParams.windDirX, smokeReflParams.windDirY, smokeReflParams.windDirZ);
    const float3 toViewer = -rf.d;
    const float3 pos = rf.origin + rf.d * tStep;
    float totalSigmaT = 0.0;
    float3 weightedLight = (float3)0.0;

    for (uint j = 0u; j < smokeList.count; j++)
    {
        const uint pIdx = smokeList.puffs[j];
        const ShVolumetricSmokePuff puff = smokeReflPuffs[pIdx];
        float detailValue = 0.0;
        const float rho = smokeEvalPuffDensity(
            puff, pos, windDir, smokeReflParams.time,
            smokeReflNoise3D, smokeReflNoiseSampler, detailValue);
        if (rho <= 1e-5)
        {
            continue;
        }

        const float sigmaT = rho * max(smokeReflParams.extinctionScale, 0.05);
        const ShVolumetricSmokeLit lit = smokeReflLit[pIdx];
        const float3 rawSun = float3(
            lit.localColorAndParam[0].w,
            lit.localColorAndParam[1].w,
            lit.localColorAndParam[2].w);
        const float3 sunDir = dot(rawSun, rawSun) > 1e-6 ? normalize(rawSun) : float3(0.0, 0.0, 1.0);
        const float scatterAlbedo = max(smokeReflParams.scatterAlbedo, 0.05);
        const float legacyGiShare = 1.0 - saturate(lit.ambientIrradiance.w);
        const float3 extraIndirect = reflGi * (lerp(0.55, 1.15, detailValue) * legacyGiShare);
        const float3 stepRadiance = smokeShadePuffPoint(
            puff, lit, toViewer, sunDir, sigmaT * smokeList.minRad * 0.35, detailValue,
            smokeReflParams.anisotropyG, smokeReflParams.multiScatterAtten, scatterAlbedo, extraIndirect);
        totalSigmaT += sigmaT;
        weightedLight += stepRadiance * sigmaT;
    }

    if (totalSigmaT > 1e-4)
    {
        const float stepTrans = exp(-totalSigmaT * dt);
        const float stepOpacity = 1.0 - stepTrans;
        const float3 avgEmission = weightedLight / totalSigmaT;
        float3 totalTrans;
        float coverageScale;
        q2EvalSegmentForegroundVisibility(media, tStep, totalTrans, coverageScale);
        state.rgb += state.trans * (avgEmission * stepOpacity * totalTrans);
        state.trans *= saturate(1.0 - stepOpacity * coverageScale);
    }
}

void q2FoldSegmentParticleSmokeLayer(const float4 segLayer,
                                      const float3 throughput,
                                      const bool   routeToParticleLayer,
                                      inout float4 particleLayerAccum,
                                      inout float4 q2Transparent)
{
    if (segLayer.a <= 1e-5 && max(segLayer.r, max(segLayer.g, segLayer.b)) <= 1e-6)
    {
        return;
    }

    const float4 segWorld = float4(segLayer.rgb * throughput, segLayer.a);
    if (routeToParticleLayer)
    {
        particleLayerAccum = q2AlphaBlendPremultiplied(particleLayerAccum, segWorld);
    }
    else
    {
        q2Transparent = q2AlphaBlendPremultiplied(q2Transparent, segWorld);
    }
}

bool q2TryCollectCpuProxyCandidate(const uint                 pIdx,
                                   const ShRayFrame           rf,
                                   inout ShSegmentParticleHit hits[MAX_SEGMENT_PARTICLE_HITS],
                                   inout uint                 hitCount)
{
    const ShParticleProxy candidate = particleProxies[pIdx];
    float tHit = 0.0;
    float2 packedSrcUv = (float2)0.0;
    bool ok = false;
    if (candidate.kind == PARTICLE_PROXY_KIND_TRIANGLE)
    {
        float3 bary = (float3)0.0;
        ok = intersectParticleTriangle(candidate, rf.origin, rf.d, rf.rangeT.x, rf.rangeT.y, tHit, bary);
        packedSrcUv = bary.xy;
    }
    else
    {
        ok = intersectParticleBillboard(candidate, rf.origin, rf.d, rf.rangeT.x, rf.rangeT.y, tHit, packedSrcUv);
    }
    if (!ok)
    {
        return false;
    }

    ShSegmentParticleHit segHit;
    segHit.t = tHit;
    segHit.kindAndIndex = (PARTICLE_HIT_KIND_CPU << 31u) | (pIdx & 0x7FFFFFFFu);
    segHit.packedUv = q2PackUnorm2x16(packedSrcUv);
    segHit.packedNormal = 0u;
    return q2InsertParticleHit(hits, hitCount, segHit);
}

bool q2TryCollectGpuParticleCandidate(const uint                 pIdx,
                                      const ShRayFrame           rf,
                                      inout ShSegmentParticleHit hits[MAX_SEGMENT_PARTICLE_HITS],
                                      inout uint                 hitCount)
{
    const ShGpuParticle gp = gpuParticlePool[pIdx];
    const ShGpuVisualState vis = q2EvalGpuVisualState(gp);
    const ShGpuGeomHit gh = q2IntersectGpuParticle(gp, vis, rf);
    if (!gh.hit)
    {
        return false;
    }

    ShSegmentParticleHit segHit;
    segHit.t = gh.t;
    segHit.kindAndIndex = (PARTICLE_HIT_KIND_GPU << 31u) | (pIdx & 0x7FFFFFFFu);
    segHit.packedUv = q2PackUnorm2x16(gh.uv);
    segHit.packedNormal = q2PackOctNormal(gh.normal);
    return q2InsertParticleHit(hits, hitCount, segHit);
}

void q2TryCollectSmokeCandidate(const uint               pIdx,
                                const ShRayFrame         rf,
                                inout ShSegmentSmokeList smokeList)
{
    if (pIdx >= smokeReflParams.puffCount)
    {
        return;
    }

    const ShVolumetricSmokePuff puff = smokeReflPuffs[pIdx];
    float h0;
    float h1;
    if (!smokeIntersectSphere(rf.origin, rf.d, puff.centerRadius.xyz, puff.centerRadius.w, h0, h1))
    {
        return;
    }

    const float c0 = max(h0, rf.rangeT.x);
    const float c1 = min(h1, rf.rangeT.y);
    if (c1 <= c0)
    {
        return;
    }

    if (smokeList.count < MAX_SEGMENT_SMOKE_PUFFS)
    {
        smokeList.segMin = min(smokeList.segMin, c0);
        smokeList.segMax = max(smokeList.segMax, c1);
        smokeList.minRad = min(smokeList.minRad, puff.centerRadius.w);
        smokeList.puffs[smokeList.count++] = pIdx;
    }
}

float4 q2TraceSegmentParticlesAndSmoke(const float3 origin,
                                       const float3 dir,
                                       const float  tMax,
                                       const uint   mediaType,
                                       const float3 waterColor,
                                       const float  waterDensity,
                                       const int2   cbPix)
{
    const bool wantCpuProxies = (globalUniform.glassParticles & 1u) != 0u;
    const bool wantGpuParticles = (globalUniform.glassParticles & 2u) != 0u;
    const bool wantSmoke = smokeReflParams.puffCount > 0u;
    const float3 normDir = safeNormalize(dir);
    if ((!wantCpuProxies && !wantGpuParticles && !wantSmoke) ||
        !all(isfinite(origin)) || !all(isfinite(normDir)) || dot(normDir, normDir) < 0.25 ||
        !isfinite(tMax) || tMax <= 2.5e-4)
    {
        return (float4)0.0;
    }

    const ShRayFrame rf = q2MakeRayFrame(origin, normDir, float2(2.5e-4, tMax));

    // Particle proxies and volumetric smoke are procedural AABB geometry (INSTANCE_MASK_PARTICLE),
    // so this query must not skip procedural primitives.
    RayQuery<RAY_FLAG_NONE> query;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = normDir;
    ray.TMin = 2.5e-4;
    ray.TMax = tMax;
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, INSTANCE_MASK_PARTICLE, ray);
    rayStatsAdd(RAY_STATS_CATEGORY_PARTICLE, 1u);

    ShSegmentParticleHit hits[MAX_SEGMENT_PARTICLE_HITS];
    uint hitCount = 0u;
    ShSegmentSmokeList smokeList;
    smokeList.count = 0u;
    smokeList.segMin = tMax;
    smokeList.segMax = 0.0;
    smokeList.minRad = 100.0;

    float committedBound = tMax;
    uint candIter = 0u;

    while (query.Proceed())
    {
        if (++candIter > MAX_PARTICLE_QUERY_CANDIDATES)
        {
            query.Abort();
            break;
        }
        if (query.CandidateType() != CANDIDATE_PROCEDURAL_PRIMITIVE)
        {
            continue;
        }

        const uint instId = query.CandidateInstanceID();
        const uint pIdx = query.CandidatePrimitiveIndex();
        bool insertedHit = false;
        if (instId == 0u && wantCpuProxies)
        {
            insertedHit = q2TryCollectCpuProxyCandidate(pIdx, rf, hits, hitCount);
        }
        else if (instId == GPU_PARTICLE_TLAS_INSTANCE_ID && wantGpuParticles)
        {
            insertedHit = q2TryCollectGpuParticleCandidate(pIdx, rf, hits, hitCount);
        }
        else if (instId == SMOKE_TLAS_INSTANCE_ID && wantSmoke)
        {
            q2TryCollectSmokeCandidate(pIdx, rf, smokeList);
        }

        if (!wantSmoke && insertedHit && hitCount == MAX_SEGMENT_PARTICLE_HITS)
        {
            const float boundT = hits[MAX_SEGMENT_PARTICLE_HITS - 1u].t;
            if (boundT >= rf.rangeT.x && boundT < committedBound)
            {
                committedBound = boundT;
                query.CommitProceduralPrimitiveHit(boundT);
            }
        }
    }

    const bool hasSmoke = smokeList.count > 0u && smokeList.segMax > smokeList.segMin;
    if (hitCount == 0u && !hasSmoke)
    {
        return (float4)0.0;
    }

    ShSegmentMediaDesc media;
    media.mediaType = mediaType;
    media.waterColor = waterColor;
    media.waterDensity = waterDensity;

    ShSegmentCompositeState state;
    state.rgb = (float3)0.0;
    state.trans = 1.0;
    state.nextHit = 0u;
    state.hitCount = hitCount;

    const float span = hasSmoke ? (smokeList.segMax - smokeList.segMin) : 0.0;
    const uint stepCount = hasSmoke
        ? clamp(uint(ceil(span / max(smokeList.minRad * 0.45, 0.12))), 6u, 10u)
        : 0u;
    const float dt = hasSmoke ? (span / float(stepCount)) : 0.0;
    const float3 reflGi = hasSmoke ? particleProxyAmbient(cbPix) : (float3)0.0;
    uint smokeStep = 0u;

    while ((state.nextHit < state.hitCount || smokeStep < stepCount) && state.trans > 0.005)
    {
        const float nextSmokeT = (smokeStep < stepCount)
            ? (smokeList.segMin + (float(smokeStep) + 0.5) * dt)
            : 0.0;
        const bool doHit = (state.nextHit < state.hitCount) &&
                           (smokeStep >= stepCount || hits[state.nextHit].t <= nextSmokeT);
        if (doHit)
        {
            q2ApplyOneParticleHit(hits[state.nextHit++], origin, normDir, media, cbPix, state);
        }
        else if (smokeStep < stepCount)
        {
            if (state.trans < 0.02)
            {
                smokeStep = stepCount;
            }
            else
            {
                q2ApplyOneSmokeStep(rf, media, smokeList, dt, nextSmokeT, reflGi, state);
                smokeStep++;
            }
        }
        else
        {
            break;
        }
    }
    return float4(state.rgb, saturate(1.0 - state.trans));
}

#endif // Q2_REFL_REFR_SHADER

#endif // PARTICLE_PROXIES_HLSLI_
