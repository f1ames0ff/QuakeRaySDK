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

#include "RhiSurfaceStainPass.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

#include "../DecalManager.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

namespace qray
{

static_assert(RhiSurfaceStainPass::MAX_TRACED_DECALS == DecalManager::MAX_TRACED_DECALS,
              "Traced decal capacity mismatch");

namespace
{

constexpr const char *EXPAND_SHADER_NAME = "CmSurfaceStainExpand.comp.spv";
constexpr const char *DECAY_SHADER_NAME = "CmSurfaceStainDecay.comp.spv";
constexpr const char *ALLOC_SHADER_NAME = "CmSurfaceStainAlloc.comp.spv";
constexpr const char *STAMP_SHADER_NAME = "CmSurfaceStainStamp.comp.spv";
constexpr const char *MIPGEN_SHADER_NAME = "CmSurfaceStainMipGen.comp.spv";

void LogMsg(const RhiSurfaceStainPass::PrintFunction &print, const std::string &msg)
{
    if (print)
    {
        print(msg.c_str());
    }
}

uint32_t Hash2D(int32_t x, int32_t y, uint32_t seed)
{
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float ValueNoise2D(float x, float y, uint32_t seed)
{
    const int32_t ix = int32_t(std::floor(x));
    const int32_t iy = int32_t(std::floor(y));
    const float fx = x - float(ix);
    const float fy = y - float(iy);
    const float ux = fx * fx * (3.0f - 2.0f * fx);
    const float uy = fy * fy * (3.0f - 2.0f * fy);

    auto valAt = [&](int32_t cx, int32_t cy) {
        return float(Hash2D(cx, cy, seed) & 0xFFFFu) / 65535.0f;
    };

    const float v00 = valAt(ix, iy);
    const float v10 = valAt(ix + 1, iy);
    const float v01 = valAt(ix, iy + 1);
    const float v11 = valAt(ix + 1, iy + 1);
    const float nx0 = v00 + (v10 - v00) * ux;
    const float nx1 = v01 + (v11 - v01) * ux;
    return nx0 + (nx1 - nx0) * uy;
}

float Fbm2D(float x, float y, uint32_t seed)
{
    float sum = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    for (int i = 0; i < 4; i++)
    {
        sum += amp * ValueNoise2D(x * freq, y * freq, seed + uint32_t(i) * 97u);
        freq *= 2.07f;
        amp *= 0.5f;
    }
    return sum;
}

float SmoothStep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

uint8_t FloatToUnorm8(float v)
{
    return static_cast<uint8_t>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0L, 255L));
}

nvrhi::BufferHandle CreateStructuredBuffer(nvrhi::IDevice *pDevice,
                                           uint64_t byteSize,
                                           uint32_t stride,
                                           bool uav,
                                           bool indirectArgs,
                                           nvrhi::ResourceStates state,
                                           const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = stride;
    desc.canHaveUAVs = uav;
    desc.isDrawIndirectArgs = indirectArgs;
    desc.initialState = state;
    desc.keepInitialState = true;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, name);
}

void ResolveNormalizedWorldUp(const float worldUp[3], float outUp[3])
{
    if (worldUp != nullptr)
    {
        const float lenSq = worldUp[0] * worldUp[0] + worldUp[1] * worldUp[1] + worldUp[2] * worldUp[2];
        if (std::isfinite(lenSq) && lenSq > 1e-4f)
        {
            const float invLen = 1.0f / std::sqrt(lenSq);
            outUp[0] = worldUp[0] * invLen;
            outUp[1] = worldUp[1] * invLen;
            outUp[2] = worldUp[2] * invLen;
            return;
        }
    }
    outUp[0] = 0.0f;
    outUp[1] = 0.0f;
    outUp[2] = 1.0f;
}

bool BuildWaterWetVolumeEntry(const QrMediumVolume &v,
                              const float up[3],
                              RhiSurfaceStainPass::ShWaterWetVolume &out)
{
    if (v.kind != QR_PARTICLE_MEDIUM_WATER && v.kind != QR_PARTICLE_MEDIUM_SLIME)
    {
        return false;
    }

    const QrTransform &m = v.worldFromLocal;
    if (!DecalManager::InvertAffineRows(m, out.invRow0, out.invRow1, out.invRow2))
    {
        return false;
    }

    const float capH = (v.kind == QR_PARTICLE_MEDIUM_WATER) ? 0.16f : 0.13f;
    const float wetStrength = (v.kind == QR_PARTICLE_MEDIUM_WATER) ? 1.0f : 0.90f;
    constexpr float kPad = 0.025f;
    for (int r = 0; r < 3; r++)
    {
        const float halfExt = std::abs(m.matrix[r][0]) + std::abs(m.matrix[r][1]) + std::abs(m.matrix[r][2]);
        out.aabbMin[r] = m.matrix[r][3] - halfExt - kPad - std::max(-up[r] * capH, 0.0f);
        out.aabbMax[r] = m.matrix[r][3] + halfExt + kPad + std::max(up[r] * capH, 0.0f);
    }
    out.aabbMin[3] = capH;
    out.aabbMax[3] = wetStrength;
    return true;
}

template <typename EntryT>
void FinalizeUnionHeader(std::vector<EntryT> &entries)
{
    if (entries.size() <= 1u)
    {
        entries.resize(1u);
        entries[0] = {};
        return;
    }

    float uMin[3] = {
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
    };
    float uMax[3] = {
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
    };
    for (size_t i = 1u; i < entries.size(); i++)
    {
        for (int r = 0; r < 3; r++)
        {
            uMin[r] = std::min(uMin[r], entries[i].aabbMin[r]);
            uMax[r] = std::max(uMax[r], entries[i].aabbMax[r]);
        }
    }

    entries[0] = {};
    std::memcpy(entries[0].aabbMin, uMin, sizeof(uMin));
    std::memcpy(entries[0].aabbMax, uMax, sizeof(uMax));
    entries[0].aabbMin[3] = std::bit_cast<float>(uint32_t(entries.size() - 1u));
}

nvrhi::BufferHandle CreateConstantBuffer(nvrhi::IDevice *pDevice, uint64_t byteSize, const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.isConstantBuffer = true;
    desc.isVolatile = false;
    desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    desc.keepInitialState = true;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, name);
}

} // namespace

RhiSurfaceStainPass::RhiSurfaceStainPass() = default;

RhiSurfaceStainPass::~RhiSurfaceStainPass()
{
    ReleaseTargets();
}

void RhiSurfaceStainPass::GenerateBrushAtlas(std::vector<uint8_t> &outRgba)
{
    outRgba.assign(size_t(BRUSH_ATLAS_RES) * BRUSH_ATLAS_RES * 4u, 0u);

    struct Satellite
    {
        float u;
        float v;
        float rad;
    };
    static constexpr Satellite kBloodSatellites[7] = {
        { 0.72f, 0.16f, 0.072f },
        { -0.64f, 0.46f, 0.068f },
        { 0.26f, -0.74f, 0.062f },
        { -0.74f, -0.26f, 0.058f },
        { 0.48f, 0.62f, 0.054f },
        { -0.22f, -0.76f, 0.060f },
        { 0.76f, -0.30f, 0.052f },
    };

    static constexpr Satellite kStreakSatellites[2] = {
        { 0.66f, 0.06f, 0.080f },
        { 0.78f, -0.05f, 0.055f },
    };

    const float invHalf = 2.0f / float(BRUSH_ATLAS_RES - 1u);

    for (uint32_t y = 0u; y < BRUSH_ATLAS_RES; y++)
    {
        for (uint32_t x = 0u; x < BRUSH_ATLAS_RES; x++)
        {
            const size_t idx = (size_t(y) * BRUSH_ATLAS_RES + x) * 4u;
            if (x < 2u || x >= BRUSH_ATLAS_RES - 2u || y < 2u || y >= BRUSH_ATLAS_RES - 2u)
            {
                outRgba[idx + 0u] = 0u;
                outRgba[idx + 1u] = 0u;
                outRgba[idx + 2u] = 0u;
                outRgba[idx + 3u] = 0u;
                continue;
            }

            const float u = float(x) * invHalf - 1.0f;
            const float v = float(y) * invHalf - 1.0f;
            const float r = std::hypot(u, v);
            const float ang = std::atan2(v, u);
            const float radialFade = 1.0f - SmoothStep(0.86f, 0.96f, r);

            const float nLow = Fbm2D((u + 2.0f) * 3.2f, (v + 2.0f) * 3.2f, 101u);
            const float nHigh = Fbm2D((u + 2.0f) * 7.5f, (v + 2.0f) * 7.5f, 307u);

            // R: Asymmetric organic liquid droplet/splash with rounded rim and dome thickness profile.
            const float bloodLobe = 0.66f +
                                    0.05f * std::sin(ang * 2.0f + 0.3f) +
                                    0.04f * std::cos(ang * 3.0f - 0.7f) +
                                    0.12f * (nLow - 0.5f) +
                                    0.05f * (nHigh - 0.5f);
            float blood = 1.0f - SmoothStep(bloodLobe * 0.35f, bloodLobe, r);
            blood = std::pow(std::clamp(blood, 0.0f, 1.0f), 0.65f);
            for (size_t si = 0; si < std::size(kBloodSatellites); si++)
            {
                const Satellite &sat = kBloodSatellites[si];
                const float dx = (u - sat.u) * (si % 2u == 0u ? 1.0f : 1.18f);
                const float dy = (v - sat.v) * (si % 2u == 0u ? 1.15f : 0.92f);
                const float sd = std::hypot(dx, dy) + 0.015f * (nHigh - 0.5f);
                const float drop = 1.0f - SmoothStep(sat.rad * 0.32f, sat.rad, sd);
                blood = std::max(blood, std::pow(std::clamp(drop, 0.0f, 1.0f), 0.70f));
            }
            blood *= radialFade;

            // G: Soft wet water puddle with smooth inner falloff.
            const float puddleRad = 0.86f + 0.06f * std::sin(ang * 3.0f - 0.5f) + 0.10f * (nLow - 0.5f);
            float water = 1.0f - SmoothStep(0.18f, puddleRad, r);
            water = std::pow(std::clamp(water, 0.0f, 1.0f), 0.75f) * radialFade;

            // B: Oblique directional streak (+u tail) with rounded liquid dome profile.
            const float su = (u + 0.16f) * (u >= -0.16f ? 0.92f : 2.15f);
            const float taper = std::clamp(1.0f - std::max(u + 0.16f, 0.0f) * 0.58f, 0.25f, 1.0f);
            const float sv = (v / taper) * 2.25f;
            const float streakDist = std::hypot(su, sv) + 0.12f * (nHigh - 0.5f);
            float streak = 1.0f - SmoothStep(0.24f, 0.78f, streakDist);
            streak = std::pow(std::clamp(streak, 0.0f, 1.0f), 0.68f);
            for (const Satellite &sat : kStreakSatellites)
            {
                const float sd = std::hypot((u - sat.u) * 0.7f, (v - sat.v) * 1.4f);
                const float drop = 1.0f - SmoothStep(sat.rad * 0.32f, sat.rad, sd);
                streak = std::max(streak, std::pow(std::clamp(drop, 0.0f, 1.0f), 0.72f));
            }
            streak *= radialFade;

            // A: Jagged charred scorch / cooling lava crust.
            const float scorchRad = 0.80f + 0.30f * (nHigh - 0.5f) + 0.14f * (nLow - 0.5f);
            float scorch = 1.0f - SmoothStep(0.22f, scorchRad, r);
            scorch *= radialFade;

            outRgba[idx + 0u] = FloatToUnorm8(blood);
            outRgba[idx + 1u] = FloatToUnorm8(water);
            outRgba[idx + 2u] = FloatToUnorm8(streak);
            outRgba[idx + 3u] = FloatToUnorm8(scorch);
        }
    }
}

bool RhiSurfaceStainPass::Create(const CreateInfo &info)
{
    ReleaseTargets();
    device = info.pDevice;
    frameContext = info.pFrameContext;
    shaderFolderPath = info.pShaderFolderPath != nullptr ? info.pShaderFolderPath : "";
    print = info.pfnPrint;

    if (device == nullptr || frameContext == nullptr || shaderFolderPath.empty())
    {
        return false;
    }

    if (!LoadShaders() || !CreateLayouts() || !CreatePlaceholderResources() || !CreatePipelines())
    {
        ReleaseTargets();
        return false;
    }

    created = true;
    fullResourcesAllocated = false;
    placeholderInitialized = false;
    initialized = false;
    pendingClear = false;
    lastFrameDispatchedWork = false;
    cachedHasAnyStains = false;
    stainClockSeconds = 0.0;
    decayCursor = 0u;
    decayGraceSeconds = 0.0f;
    remainingDecaySweepFrames = 0u;
    pendingStatsFrames = 0u;
    cachedDirtyTilesLastFrame = 0u;
    cachedStats = { 0u, MAX_TILES };
    hasUploadedWaterWet = false;
    uploadedWaterWetVersion = 0u;
    uploadedWaterWetWorldUp[0] = 0.0f;
    uploadedWaterWetWorldUp[1] = 0.0f;
    uploadedWaterWetWorldUp[2] = 1.0f;
    lastUploadedTracedDecalCount = 0u;
    return true;
}

bool RhiSurfaceStainPass::LoadShaders()
{
    expandShader = rhi::loadShader(device, shaderFolderPath + EXPAND_SHADER_NAME,
                                   nvrhi::ShaderType::Compute, "RhiSurfaceStain expand");
    decayShader = rhi::loadShader(device, shaderFolderPath + DECAY_SHADER_NAME,
                                  nvrhi::ShaderType::Compute, "RhiSurfaceStain decay");
    allocShader = rhi::loadShader(device, shaderFolderPath + ALLOC_SHADER_NAME,
                                  nvrhi::ShaderType::Compute, "RhiSurfaceStain alloc");
    stampShader = rhi::loadShader(device, shaderFolderPath + STAMP_SHADER_NAME,
                                  nvrhi::ShaderType::Compute, "RhiSurfaceStain stamp");
    mipGenShader = rhi::loadShader(device, shaderFolderPath + MIPGEN_SHADER_NAME,
                                   nvrhi::ShaderType::Compute, "RhiSurfaceStain mipgen");

    if (expandShader == nullptr || decayShader == nullptr || allocShader == nullptr ||
        stampShader == nullptr || mipGenShader == nullptr)
    {
        LogMsg(print, "Warning: RHI: failed to load surface stain compute shaders");
        return false;
    }
    return true;
}

bool RhiSurfaceStainPass::CreateLayouts()
{
    const auto zeroOffsets = nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);

    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4));
        expandLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(5));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(6));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(7));
        decayLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        for (uint32_t b = 1u; b <= 9u; b++)
        {
            d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(b));
        }
        allocLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(5));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(6));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(7));
        stampLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        for (uint32_t b = 3u; b <= 8u; b++)
        {
            d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(b));
        }
        mipGenLayout = device->createBindingLayout(d);
    }

    return expandLayout != nullptr && decayLayout != nullptr && allocLayout != nullptr &&
           stampLayout != nullptr && mipGenLayout != nullptr;
}

void RhiSurfaceStainPass::SetOnResourcesAllocated(std::function<void()> callback)
{
    onResourcesAllocated = std::move(callback);
}

bool RhiSurfaceStainPass::CreatePlaceholderResources()
{
    nvrhi::TextureDesc poolDesc;
    poolDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    poolDesc.width = 1u;
    poolDesc.height = 1u;
    poolDesc.arraySize = 1u;
    poolDesc.mipLevels = 1u;
    poolDesc.format = nvrhi::Format::RGBA8_UNORM;
    poolDesc.isUAV = true;
    poolDesc.isShaderResource = true;
    poolDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    poolDesc.keepInitialState = true;
    stainAlbedoTex = rhi::createTexture(device, poolDesc, "Surface stain placeholder albedo");

    poolDesc.format = nvrhi::Format::RG8_UNORM;
    stainSurfaceTex = rhi::createTexture(device, poolDesc, "Surface stain placeholder surface");

    nvrhi::TextureDesc atlasDesc;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture2D;
    atlasDesc.width = 1u;
    atlasDesc.height = 1u;
    atlasDesc.format = nvrhi::Format::RGBA8_UNORM;
    atlasDesc.isShaderResource = true;
    atlasDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    atlasDesc.keepInitialState = true;
    stainBrushAtlasTex = rhi::createTexture(device, atlasDesc, "Surface stain placeholder brush atlas");

    stainSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc()
            .setMinFilter(true)
            .setMagFilter(true)
            .setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "Surface stain sampler");

    countersBuffer = CreateStructuredBuffer(
        device, COUNTER_UINTS * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain placeholder counters");
    hashTableBuffer = CreateStructuredBuffer(
        device, sizeof(ShStainHashEntry), sizeof(ShStainHashEntry), true, false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain placeholder hash table");
    gpuEventBuffer = CreateStructuredBuffer(
        device, sizeof(ShSurfaceStainEvent), sizeof(ShSurfaceStainEvent), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder GPU events");
    expandedStampsBuffer = CreateStructuredBuffer(
        device, sizeof(ShExpandedTileStamp), sizeof(ShExpandedTileStamp), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder expanded stamps");
    tileMetaBuffer = CreateStructuredBuffer(
        device, sizeof(ShStainTileMeta), sizeof(ShStainTileMeta), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder tile meta");
    tileHeadBuffer = CreateStructuredBuffer(
        device, 16u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder tile head");
    dirtyTileListBuffer = CreateStructuredBuffer(
        device, 16u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder dirty list");
    pendingFreeListBuffer = CreateStructuredBuffer(
        device, 16u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder pending free list");
    freeTileStackBuffer = CreateStructuredBuffer(
        device, 16u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain placeholder free tile stack");
    dispatchArgsBuffer = CreateStructuredBuffer(
        device, 8u * sizeof(uint32_t), sizeof(uint32_t), true, true,
        nvrhi::ResourceStates::IndirectArgument, "Surface stain placeholder dispatch args");
    waterWetVolumesBuffer = CreateStructuredBuffer(
        device, sizeof(ShWaterWetVolume), sizeof(ShWaterWetVolume),
        false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain placeholder water wet volumes");
    tracedDecalsBuffer = CreateStructuredBuffer(
        device, sizeof(ShTracedDecal), sizeof(ShTracedDecal),
        false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain placeholder traced decals");

    if (!CreateSlotResources())
    {
        return false;
    }

    const nvrhi::IBuffer *const coreBuffers[] = {
        countersBuffer.Get(),
        hashTableBuffer.Get(),
        gpuEventBuffer.Get(),
        expandedStampsBuffer.Get(),
        tileMetaBuffer.Get(),
        tileHeadBuffer.Get(),
        dirtyTileListBuffer.Get(),
        pendingFreeListBuffer.Get(),
        freeTileStackBuffer.Get(),
        dispatchArgsBuffer.Get(),
        waterWetVolumesBuffer.Get(),
        tracedDecalsBuffer.Get(),
    };
    const bool allBuffersValid = std::all_of(
        std::begin(coreBuffers), std::end(coreBuffers),
        [](const nvrhi::IBuffer *b) { return b != nullptr; });

    return stainAlbedoTex != nullptr && stainSurfaceTex != nullptr &&
           stainBrushAtlasTex != nullptr && stainSampler != nullptr &&
           allBuffersValid;
}

bool RhiSurfaceStainPass::EnsureFullResourcesAllocated(nvrhi::ICommandList *pCommandList)
{
    if (!created || pCommandList == nullptr)
    {
        return false;
    }
    if (fullResourcesAllocated)
    {
        return true;
    }

    auto retireTex = [this](nvrhi::TextureHandle &h) {
        if (h != nullptr)
        {
            if (frameContext != nullptr)
            {
                frameContext->Retire(h);
            }
            h = nullptr;
        }
    };
    auto retireBuf = [this](nvrhi::BufferHandle &h) {
        if (h != nullptr)
        {
            if (frameContext != nullptr)
            {
                frameContext->Retire(h);
            }
            h = nullptr;
        }
    };

    retireTex(stainAlbedoTex);
    retireTex(stainSurfaceTex);
    retireTex(stainBrushAtlasTex);
    retireBuf(countersBuffer);
    retireBuf(hashTableBuffer);
    retireBuf(gpuEventBuffer);
    retireBuf(expandedStampsBuffer);
    retireBuf(tileMetaBuffer);
    retireBuf(tileHeadBuffer);
    retireBuf(dirtyTileListBuffer);
    retireBuf(pendingFreeListBuffer);
    retireBuf(freeTileStackBuffer);
    retireBuf(dispatchArgsBuffer);
    retireBuf(waterWetVolumesBuffer);
    retireBuf(tracedDecalsBuffer);
    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        retireBuf(cpuEventBuffers[slot]);
    }

    if (!CreateResources() || !CreateBindingSets())
    {
        ReleaseTargets();
        return false;
    }

    fullResourcesAllocated = true;
    initialized = false;
    pendingClear = false;
    PrepareForFrame(pCommandList);

    if (onResourcesAllocated)
    {
        onResourcesAllocated();
    }
    return true;
}

bool RhiSurfaceStainPass::CreateResources()
{
    nvrhi::TextureDesc poolDesc;
    poolDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    poolDesc.width = TILE_RES;
    poolDesc.height = TILE_RES;
    poolDesc.arraySize = MAX_TILES;
    poolDesc.mipLevels = MIP_COUNT;
    poolDesc.format = nvrhi::Format::RGBA8_UNORM;
    poolDesc.isUAV = true;
    poolDesc.isShaderResource = true;
    poolDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    poolDesc.keepInitialState = true;
    stainAlbedoTex = rhi::createTexture(device, poolDesc, "Surface stain albedo pool");

    poolDesc.format = nvrhi::Format::RG8_UNORM;
    stainSurfaceTex = rhi::createTexture(device, poolDesc, "Surface stain surface pool");

    nvrhi::TextureDesc atlasDesc;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture2D;
    atlasDesc.width = BRUSH_ATLAS_RES;
    atlasDesc.height = BRUSH_ATLAS_RES;
    atlasDesc.format = nvrhi::Format::RGBA8_UNORM;
    atlasDesc.isShaderResource = true;
    atlasDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    atlasDesc.keepInitialState = true;
    stainBrushAtlasTex = rhi::createTexture(device, atlasDesc, "Surface stain brush atlas");

    if (stainSampler == nullptr)
    {
        stainSampler = rhi::createSampler(
            device,
            nvrhi::SamplerDesc()
                .setMinFilter(true)
                .setMagFilter(true)
                .setMipFilter(true)
                .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
            "Surface stain sampler");
    }

    countersBuffer = CreateStructuredBuffer(
        device, COUNTER_UINTS * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain counters");
    hashTableBuffer = CreateStructuredBuffer(
        device, uint64_t(HASH_CAPACITY) * sizeof(ShStainHashEntry), sizeof(ShStainHashEntry), true, false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain hash table");
    gpuEventBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_GPU_EVENTS) * sizeof(ShSurfaceStainEvent), sizeof(ShSurfaceStainEvent), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain GPU events");
    expandedStampsBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILE_STAMPS) * sizeof(ShExpandedTileStamp), sizeof(ShExpandedTileStamp), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain expanded stamps");
    tileMetaBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILES) * sizeof(ShStainTileMeta), sizeof(ShStainTileMeta), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain tile meta");
    tileHeadBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILES) * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain tile head");
    dirtyTileListBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILES) * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain dirty list");
    pendingFreeListBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILES) * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain pending free list");
    freeTileStackBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TILES) * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "Surface stain free tile stack");
    dispatchArgsBuffer = CreateStructuredBuffer(
        device, 8u * sizeof(uint32_t), sizeof(uint32_t), true, true,
        nvrhi::ResourceStates::IndirectArgument, "Surface stain dispatch args");
    waterWetVolumesBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_WATER_WET_VOLUMES + 1u) * sizeof(ShWaterWetVolume), sizeof(ShWaterWetVolume),
        false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain water wet volumes");
    tracedDecalsBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_TRACED_DECALS + 1u) * sizeof(ShTracedDecal), sizeof(ShTracedDecal),
        false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain traced decals");

    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        const std::string tag = " slot " + std::to_string(slot);
        cpuEventBuffers[slot] = CreateStructuredBuffer(
            device, uint64_t(MAX_CPU_EVENTS) * sizeof(ShSurfaceStainEvent), sizeof(ShSurfaceStainEvent),
            false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain CPU events" + tag);
        if (cpuEventBuffers[slot] == nullptr || updateParamsBuffers[slot] == nullptr ||
            statsReadbackBuffers[slot] == nullptr)
        {
            return false;
        }
    }

    const nvrhi::IBuffer *const coreBuffers[] = {
        countersBuffer.Get(),
        hashTableBuffer.Get(),
        gpuEventBuffer.Get(),
        expandedStampsBuffer.Get(),
        tileMetaBuffer.Get(),
        tileHeadBuffer.Get(),
        dirtyTileListBuffer.Get(),
        pendingFreeListBuffer.Get(),
        freeTileStackBuffer.Get(),
        dispatchArgsBuffer.Get(),
        waterWetVolumesBuffer.Get(),
        tracedDecalsBuffer.Get(),
    };
    const bool allBuffersValid = std::all_of(
        std::begin(coreBuffers), std::end(coreBuffers),
        [](const nvrhi::IBuffer *b) { return b != nullptr; });

    return stainAlbedoTex != nullptr && stainSurfaceTex != nullptr &&
           stainBrushAtlasTex != nullptr && stainSampler != nullptr &&
           allBuffersValid;
}

bool RhiSurfaceStainPass::CreateSlotResources()
{
    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        const std::string tag = " slot " + std::to_string(slot);
        updateParamsBuffers[slot] = updateParamsBuffers[slot] != nullptr
            ? updateParamsBuffers[slot]
            : CreateConstantBuffer(device, sizeof(UpdateParams), "Surface stain update params" + tag);
        cpuEventBuffers[slot] = CreateStructuredBuffer(
            device, sizeof(ShSurfaceStainEvent), sizeof(ShSurfaceStainEvent),
            false, false, nvrhi::ResourceStates::NonPixelShaderResource, "Surface stain placeholder CPU events" + tag);

        if (statsReadbackBuffers[slot] == nullptr)
        {
            nvrhi::BufferDesc rbDesc;
            rbDesc.byteSize = 32u;
            rbDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
            rbDesc.initialState = nvrhi::ResourceStates::CopyDest;
            rbDesc.keepInitialState = true;
            rbDesc.debugName = "Surface stain stats readback" + tag;
            statsReadbackBuffers[slot] = rhi::createBuffer(device, rbDesc, rbDesc.debugName);
        }
        statsReadbackPending[slot] = false;

        if (updateParamsBuffers[slot] == nullptr || cpuEventBuffers[slot] == nullptr ||
            statsReadbackBuffers[slot] == nullptr)
        {
            return false;
        }
    }

    return true;
}

bool RhiSurfaceStainPass::CreatePipelines()
{
    auto makeCompute = [&](nvrhi::IShader *cs, nvrhi::IBindingLayout *layout, const char *name) {
        nvrhi::ComputePipelineDesc d;
        d.CS = cs;
        d.bindingLayouts.push_back(layout);
        return rhi::createComputePipeline(device, d, name);
    };

    expandPipeline = makeCompute(expandShader, expandLayout, "RhiSurfaceStainExpand");
    decayPipeline = makeCompute(decayShader, decayLayout, "RhiSurfaceStainDecay");
    allocPipeline = makeCompute(allocShader, allocLayout, "RhiSurfaceStainAlloc");
    stampPipeline = makeCompute(stampShader, stampLayout, "RhiSurfaceStainStamp");
    mipGenPipeline = makeCompute(mipGenShader, mipGenLayout, "RhiSurfaceStainMipGen");

    return expandPipeline != nullptr && decayPipeline != nullptr && allocPipeline != nullptr &&
           stampPipeline != nullptr && mipGenPipeline != nullptr;
}

bool RhiSurfaceStainPass::CreateBindingSets()
{
    const auto mipSub = [](uint32_t mip) {
        return nvrhi::TextureSubresourceSet(
            nvrhi::MipLevel(mip), nvrhi::MipLevel(1),
            nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);
    };

    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, updateParamsBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, gpuEventBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, cpuEventBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, countersBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, expandedStampsBuffer));
            expandSets[slot] = device->createBindingSet(d, expandLayout);
        }
        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, updateParamsBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, countersBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, tileMetaBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, pendingFreeListBuffer));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(
                4, stainAlbedoTex, nvrhi::Format::RGBA8_UNORM, nvrhi::AllSubresources,
                nvrhi::TextureDimension::Texture2DArray));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(
                5, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(0u),
                nvrhi::TextureDimension::Texture2DArray));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(
                6, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(1u),
                nvrhi::TextureDimension::Texture2DArray));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(
                7, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(2u),
                nvrhi::TextureDimension::Texture2DArray));
            decaySets[slot] = device->createBindingSet(d, decayLayout);
        }
        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, updateParamsBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, countersBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, hashTableBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, expandedStampsBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, tileMetaBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, tileHeadBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(6, dirtyTileListBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(7, pendingFreeListBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(8, freeTileStackBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(9, dispatchArgsBuffer));
            allocSets[slot] = device->createBindingSet(d, allocLayout);
        }
        if (expandSets[slot] == nullptr || decaySets[slot] == nullptr || allocSets[slot] == nullptr)
        {
            return false;
        }
    }

    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, dirtyTileListBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, tileHeadBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, tileMetaBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, expandedStampsBuffer));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(4, stainBrushAtlasTex));
        d.addItem(nvrhi::BindingSetItem::Sampler(5, stainSampler));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            6, stainAlbedoTex, nvrhi::Format::RGBA8_UNORM, mipSub(0u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            7, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(0u),
            nvrhi::TextureDimension::Texture2DArray));
        stampSet = device->createBindingSet(d, stampLayout);
    }
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, dirtyTileListBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, tileMetaBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, tileHeadBuffer));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            3, stainAlbedoTex, nvrhi::Format::RGBA8_UNORM, mipSub(0u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            4, stainAlbedoTex, nvrhi::Format::RGBA8_UNORM, mipSub(1u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            5, stainAlbedoTex, nvrhi::Format::RGBA8_UNORM, mipSub(2u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            6, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(0u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            7, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(1u),
            nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            8, stainSurfaceTex, nvrhi::Format::RG8_UNORM, mipSub(2u),
            nvrhi::TextureDimension::Texture2DArray));
        mipGenSet = device->createBindingSet(d, mipGenLayout);
    }

    return stampSet != nullptr && mipGenSet != nullptr;
}

void RhiSurfaceStainPass::RequestClear()
{
    pendingClear = true;
    cachedDirtyTilesLastFrame = 0u;
    cachedStats = { 0u, MAX_TILES };
    cachedHasAnyStains = false;
    decayGraceSeconds = 0.0f;
    remainingDecaySweepFrames = 0u;
    pendingStatsFrames = 0u;
    for (bool &flag : statsReadbackPending)
    {
        flag = false;
    }
}

void RhiSurfaceStainPass::InitializePlaceholderResources(nvrhi::ICommandList *pCommandList)
{
    const uint8_t zeroTexel[4] = { 0u, 0u, 0u, 0u };
    pCommandList->writeTexture(stainBrushAtlasTex, 0u, 0u, zeroTexel, 4u);
    pCommandList->setTextureState(stainBrushAtlasTex, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);

    pCommandList->clearTextureFloat(stainAlbedoTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(stainSurfaceTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->setTextureState(stainAlbedoTex, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(stainSurfaceTex, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);

    pCommandList->clearBufferUInt(countersBuffer, 0u);
    pCommandList->clearBufferUInt(hashTableBuffer, 0u);
    pCommandList->clearBufferUInt(gpuEventBuffer, 0u);
    pCommandList->clearBufferUInt(expandedStampsBuffer, 0u);
    pCommandList->clearBufferUInt(tileMetaBuffer, 0u);
    pCommandList->clearBufferUInt(dirtyTileListBuffer, 0u);
    pCommandList->clearBufferUInt(pendingFreeListBuffer, 0u);
    pCommandList->clearBufferUInt(freeTileStackBuffer, 0u);
    pCommandList->clearBufferUInt(dispatchArgsBuffer, 0u);
    pCommandList->clearBufferUInt(tileHeadBuffer, 0xFFFFFFFFu);
    pCommandList->clearBufferUInt(waterWetVolumesBuffer, 0u);
    pCommandList->clearBufferUInt(tracedDecalsBuffer, 0u);

    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(waterWetVolumesBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(tracedDecalsBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(gpuEventBuffer, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    placeholderInitialized = true;
    pendingClear = false;
}

void RhiSurfaceStainPass::PrepareForFrame(nvrhi::ICommandList *pCommandList)
{
    if (!created || pCommandList == nullptr)
    {
        return;
    }

    if (!fullResourcesAllocated)
    {
        if (!placeholderInitialized)
        {
            InitializePlaceholderResources(pCommandList);
        }
        return;
    }

    if (!initialized)
    {
        std::vector<uint8_t> atlas;
        GenerateBrushAtlas(atlas);
        pCommandList->writeTexture(stainBrushAtlasTex, 0u, 0u, atlas.data(), size_t(BRUSH_ATLAS_RES) * 4u);
        pCommandList->setTextureState(stainBrushAtlasTex, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);

        pCommandList->clearTextureFloat(stainAlbedoTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        pCommandList->clearTextureFloat(stainSurfaceTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        pCommandList->setTextureState(stainAlbedoTex, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setTextureState(stainSurfaceTex, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);

        pCommandList->clearBufferUInt(countersBuffer, 0u);
        pCommandList->clearBufferUInt(hashTableBuffer, 0u);
        pCommandList->clearBufferUInt(gpuEventBuffer, 0u);
        pCommandList->clearBufferUInt(expandedStampsBuffer, 0u);
        pCommandList->clearBufferUInt(tileMetaBuffer, 0u);
        pCommandList->clearBufferUInt(dirtyTileListBuffer, 0u);
        pCommandList->clearBufferUInt(pendingFreeListBuffer, 0u);
        pCommandList->clearBufferUInt(freeTileStackBuffer, 0u);
        pCommandList->clearBufferUInt(dispatchArgsBuffer, 0u);
        pCommandList->clearBufferUInt(tileHeadBuffer, 0xFFFFFFFFu);
        pCommandList->clearBufferUInt(waterWetVolumesBuffer, 0u);
        pCommandList->clearBufferUInt(tracedDecalsBuffer, 0u);

        pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setBufferState(waterWetVolumesBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setBufferState(tracedDecalsBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setBufferState(gpuEventBuffer, nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();

        hasUploadedWaterWet = false;
        lastUploadedTracedDecalCount = 0u;
        initialized = true;
        pendingClear = false;
        return;
    }

    if (pendingClear)
    {
        pCommandList->clearBufferUInt(countersBuffer, 0u);
        pCommandList->clearBufferUInt(hashTableBuffer, 0u);
        pCommandList->clearBufferUInt(tileMetaBuffer, 0u);
        pCommandList->clearBufferUInt(pendingFreeListBuffer, 0u);
        pCommandList->clearBufferUInt(freeTileStackBuffer, 0u);
        pCommandList->clearBufferUInt(dispatchArgsBuffer, 0u);
        pCommandList->clearBufferUInt(tileHeadBuffer, 0xFFFFFFFFu);

        pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->commitBarriers();

        stainClockSeconds = 0.0;
        decayCursor = 0u;
        decayGraceSeconds = 0.0f;
        remainingDecaySweepFrames = 0u;
        pendingStatsFrames = 0u;
        cachedHasAnyStains = false;
        cachedDirtyTilesLastFrame = 0u;
        cachedStats = { 0u, MAX_TILES };
        for (bool &flag : statsReadbackPending)
        {
            flag = false;
        }
        pendingClear = false;
    }
}

void RhiSurfaceStainPass::ReadCompletedStats(uint32_t slotIndex)
{
    if (!statsReadbackPending[slotIndex] || statsReadbackBuffers[slotIndex] == nullptr || device == nullptr)
    {
        return;
    }

    const void *mapped = device->mapBuffer(statsReadbackBuffers[slotIndex], nvrhi::CpuAccessMode::Read);
    if (mapped != nullptr)
    {
        uint32_t words[8] = {};
        std::memcpy(words, mapped, sizeof(words));
        device->unmapBuffer(statsReadbackBuffers[slotIndex]);

        cachedDirtyTilesLastFrame = words[2];
        cachedStats.activeTiles = words[4];
        cachedStats.maxTiles = MAX_TILES;
        cachedHasAnyStains = (words[5] != 0u);
    }
    statsReadbackPending[slotIndex] = false;
}

namespace
{

uint32_t BuildCpuStainEvents(const RhiSurfaceStainPass::UpdateInputs &inputs,
                             uint32_t maxCpuEvents,
                             uint32_t &seedCounter,
                             std::vector<RhiSurfaceStainPass::ShSurfaceStainEvent> &outEvents,
                             bool &outHasDynamic)
{
    outEvents.clear();
    outHasDynamic = false;
    if (inputs.pCpuStains == nullptr || inputs.cpuStainCount == 0u)
    {
        return 0u;
    }

    const uint32_t cpuCount = std::min(inputs.cpuStainCount, maxCpuEvents);
    outEvents.resize(cpuCount);
    for (uint32_t i = 0u; i < cpuCount; i++)
    {
        const QrSurfaceStainInfo &src = inputs.pCpuStains[i];
        RhiSurfaceStainPass::ShSurfaceStainEvent &dst = outEvents[i];
        const float wetness = std::clamp(src.wetness, 0.0f, 1.0f);
        const float heat = std::clamp(src.heat, 0.0f, 1.0f);
        if (wetness > 0.002f || heat > 0.002f)
        {
            outHasDynamic = true;
        }

        dst.posAndRadius[0] = src.position.data[0];
        dst.posAndRadius[1] = src.position.data[1];
        dst.posAndRadius[2] = src.position.data[2];
        dst.posAndRadius[3] = std::clamp(src.radius, 0.015f, 0.45f);

        dst.normalAndSeed[0] = src.normal.data[0];
        dst.normalAndSeed[1] = src.normal.data[1];
        dst.normalAndSeed[2] = src.normal.data[2];
        dst.normalAndSeed[3] = std::bit_cast<float>(seedCounter++);

        dst.velAndKind[0] = src.velocity.data[0];
        dst.velAndKind[1] = src.velocity.data[1];
        dst.velAndKind[2] = src.velocity.data[2];
        dst.velAndKind[3] = std::bit_cast<float>(static_cast<uint32_t>(src.kind));

        dst.colorAndOpacity[0] = std::clamp(src.color.data[0], 0.0f, 1.0f);
        dst.colorAndOpacity[1] = std::clamp(src.color.data[1], 0.0f, 1.0f);
        dst.colorAndOpacity[2] = std::clamp(src.color.data[2], 0.0f, 1.0f);
        dst.colorAndOpacity[3] = std::clamp(src.opacity, 0.0f, 1.0f);

        dst.surfaceProps[0] = wetness;
        dst.surfaceProps[1] = heat;
        dst.surfaceProps[2] = 1.0f;
        dst.surfaceProps[3] = 0.0f;
    }
    return cpuCount;
}

} // namespace

void RhiSurfaceStainPass::FlushPendingStatsReadback(nvrhi::ICommandList *pCommandList, uint32_t slot)
{
    if (pendingStatsFrames == 0u)
    {
        return;
    }
    pCommandList->copyBuffer(statsReadbackBuffers[slot], 0u, countersBuffer, 0u, 32u);
    statsReadbackPending[slot] = true;
    pendingStatsFrames--;
    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
}

bool RhiSurfaceStainPass::EvaluateDecayRun(const UpdateInputs &inputs,
                                           uint32_t cpuCount,
                                           bool cpuHasDynamic,
                                           float dtClamped,
                                           uint32_t &outTilesPerFrame)
{
    outTilesPerFrame = std::clamp(inputs.decayTilesPerFrame, 1u, MAX_TILES);
    const uint32_t fullSweepFrames = (MAX_TILES + outTilesPerFrame - 1u) / outTilesPerFrame;
    if (inputs.hasGpuStainCandidates || cpuHasDynamic)
    {
        const float minRate = std::max(std::min(inputs.wetDecayRate, inputs.heatDecayRate), 0.005f);
        decayGraceSeconds = std::max(decayGraceSeconds, std::min(1.0f / minRate + 15.0f, 180.0f));
        remainingDecaySweepFrames = std::max(remainingDecaySweepFrames, fullSweepFrames);
    }
    if (inputs.hasGpuStainCandidates || cpuCount > 0u)
    {
        pendingStatsFrames = MAX_FRAMES_IN_FLIGHT + 1u;
    }

    const bool hasNewEventsPossible = inputs.hasGpuStainCandidates || (cpuCount > 0u);
    const bool mayHaveTiles = (cachedStats.activeTiles > 0u) || cachedHasAnyStains ||
                              (pendingStatsFrames > 0u) || hasNewEventsPossible;
    return mayHaveTiles && (dtClamped > 0.0f) &&
           (decayGraceSeconds > 0.0f || remainingDecaySweepFrames > 0u);
}

bool RhiSurfaceStainPass::Update(nvrhi::ICommandList *pCommandList, const UpdateInputs &inputs)
{
    if (!created || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (!fullResourcesAllocated)
    {
        if (inputs.cpuStainCount == 0u && !inputs.hasGpuStainCandidates)
        {
            PrepareForFrame(pCommandList);
            lastFrameDispatchedWork = false;
            return true;
        }
        if (!EnsureFullResourcesAllocated(pCommandList))
        {
            return false;
        }
    }

    PrepareForFrame(pCommandList);
    const uint32_t slot = inputs.frameIndex;
    ReadCompletedStats(slot);

    const float dtClamped = std::clamp(inputs.dt, 0.0f, 2.0f);
    stainClockSeconds += double(dtClamped);

    bool cpuHasDynamic = false;
    std::vector<ShSurfaceStainEvent> cpuEvents;
    const uint32_t cpuCount =
        BuildCpuStainEvents(inputs, MAX_CPU_EVENTS, seedCounter, cpuEvents, cpuHasDynamic);

    uint32_t tilesPerFrame = MAX_TILES;
    const bool runDecay = EvaluateDecayRun(inputs, cpuCount, cpuHasDynamic, dtClamped, tilesPerFrame);
    const bool hasNewEventsPossible = inputs.hasGpuStainCandidates || (cpuCount > 0u);

    if (!hasNewEventsPossible && !runDecay)
    {
        FlushPendingStatsReadback(pCommandList, slot);
        lastFrameDispatchedWork = false;
        return true;
    }

    lastFrameDispatchedWork = true;

    UpdateParams params = {};
    params.cpuEventCount = cpuCount;
    params.decayCursor = decayCursor;
    params.decayTileCount = runDecay ? tilesPerFrame : 0u;
    params.simTime = static_cast<float>(stainClockSeconds);
    params.wetDecayRate = std::max(inputs.wetDecayRate, 0.0f);
    params.heatDecayRate = std::max(inputs.heatDecayRate, 0.0f);
    params.minDecayStepSec = std::clamp(inputs.minDecayStepSec, 0.001f, 5.0f);
    params.minHeatDecayStepSec = std::clamp(inputs.minHeatDecayStepSec, 0.001f, 5.0f);
    rhi::writeBuffer(pCommandList, updateParamsBuffers[slot], &params, sizeof(params));

    if (cpuCount > 0u)
    {
        rhi::writeBuffer(pCommandList, cpuEventBuffers[slot], cpuEvents.data(),
                         cpuEvents.size() * sizeof(ShSurfaceStainEvent));
    }

    DispatchStainWork(pCommandList, slot, hasNewEventsPossible, runDecay, tilesPerFrame, dtClamped);
    return true;
}

void RhiSurfaceStainPass::DispatchStainWork(nvrhi::ICommandList *pCommandList,
                                            uint32_t slot,
                                            bool hasNewEventsPossible,
                                            bool runDecay,
                                            uint32_t tilesPerFrame,
                                            float dtClamped)
{
    if (hasNewEventsPossible)
    {
        nvrhi::ComputeState cs;
        cs.pipeline = expandPipeline;
        cs.addBindingSet(expandSets[slot]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch((MAX_GPU_EVENTS + MAX_CPU_EVENTS + 63u) / 64u, 1u, 1u);
    }

    if (runDecay)
    {
        nvrhi::ComputeState cs;
        cs.pipeline = decayPipeline;
        cs.addBindingSet(decaySets[slot]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch(tilesPerFrame, 1u, 1u);

        decayCursor = (decayCursor + tilesPerFrame) % MAX_TILES;
        decayGraceSeconds = std::max(0.0f, decayGraceSeconds - dtClamped);
        if (decayGraceSeconds <= 0.0f && remainingDecaySweepFrames > 0u)
        {
            remainingDecaySweepFrames--;
        }
        if (pendingStatsFrames == 0u)
        {
            pendingStatsFrames = 1u;
        }
    }

    {
        nvrhi::ComputeState cs;
        cs.pipeline = allocPipeline;
        cs.addBindingSet(allocSets[slot]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch(1u, 1u, 1u);
    }

    if (hasNewEventsPossible)
    {
        nvrhi::ComputeState stampCs;
        stampCs.pipeline = stampPipeline;
        stampCs.addBindingSet(stampSet);
        stampCs.indirectParams = dispatchArgsBuffer.Get();
        pCommandList->setComputeState(stampCs);
        pCommandList->dispatchIndirect(0u);

        nvrhi::ComputeState mipCs;
        mipCs.pipeline = mipGenPipeline;
        mipCs.addBindingSet(mipGenSet);
        mipCs.indirectParams = dispatchArgsBuffer.Get();
        pCommandList->setComputeState(mipCs);
        pCommandList->dispatchIndirect(16u);
    }

    pCommandList->copyBuffer(statsReadbackBuffers[slot], 0u, countersBuffer, 0u, 32u);
    statsReadbackPending[slot] = true;
    if (pendingStatsFrames > 0u)
    {
        pendingStatsFrames--;
    }

    pCommandList->setTextureState(stainAlbedoTex, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(stainSurfaceTex, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
}

namespace
{
bool IsWaterWetWorldUpEqual(const float a[3], const float b[3])
{
    return std::abs(a[0] - b[0]) < 1e-4f &&
           std::abs(a[1] - b[1]) < 1e-4f &&
           std::abs(a[2] - b[2]) < 1e-4f;
}

void PopulateWaterWetVolumeBuffer(const QrMediumVolume *pVolumes,
                                  uint32_t count,
                                  const float up[3],
                                  std::vector<RhiSurfaceStainPass::ShWaterWetVolume> &gpuVols)
{
    gpuVols.resize(1u);
    if (pVolumes == nullptr || count == 0u)
    {
        return;
    }
    const uint32_t clamped = std::min(count, RhiSurfaceStainPass::MAX_WATER_WET_VOLUMES);
    gpuVols.reserve(size_t(clamped) + 1u);
    for (uint32_t i = 0u; i < clamped; i++)
    {
        RhiSurfaceStainPass::ShWaterWetVolume entry = {};
        if (BuildWaterWetVolumeEntry(pVolumes[i], up, entry))
        {
            gpuVols.push_back(entry);
        }
    }
}
} // namespace

void RhiSurfaceStainPass::UpdateWaterWetVolumes(nvrhi::ICommandList *pCommandList,
                                                  const QrMediumVolume *pVolumes,
                                                  uint32_t count,
                                                  const float worldUp[3],
                                                  uint64_t version)
{
    if (!created || pCommandList == nullptr || waterWetVolumesBuffer == nullptr)
    {
        return;
    }

    float up[3] = {};
    ResolveNormalizedWorldUp(worldUp, up);

    const bool upMatches = IsWaterWetWorldUpEqual(up, uploadedWaterWetWorldUp);
    if (hasUploadedWaterWet && version == uploadedWaterWetVersion && upMatches)
    {
        return;
    }

    std::vector<ShWaterWetVolume> gpuVols;
    PopulateWaterWetVolumeBuffer(pVolumes, count, up, gpuVols);

    if (!fullResourcesAllocated)
    {
        if (gpuVols.size() <= 1u)
        {
            return;
        }
        if (!EnsureFullResourcesAllocated(pCommandList))
        {
            return;
        }
    }

    FinalizeUnionHeader(gpuVols);
    rhi::writeBuffer(pCommandList, waterWetVolumesBuffer, gpuVols.data(),
                     gpuVols.size() * sizeof(ShWaterWetVolume));
    pCommandList->setBufferState(waterWetVolumesBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();

    hasUploadedWaterWet = true;
    uploadedWaterWetVersion = version;
    std::memcpy(uploadedWaterWetWorldUp, up, sizeof(up));
}

void RhiSurfaceStainPass::UpdateTracedDecals(nvrhi::ICommandList *pCommandList,
                                             const ShTracedDecal *pDecals,
                                             uint32_t count)
{
    if (!created || pCommandList == nullptr || tracedDecalsBuffer == nullptr)
    {
        return;
    }

    const uint32_t clamped = (pDecals != nullptr) ? std::min(count, MAX_TRACED_DECALS) : 0u;
    if (clamped == 0u && lastUploadedTracedDecalCount == 0u)
    {
        return;
    }

    if (!fullResourcesAllocated)
    {
        if (clamped == 0u)
        {
            return;
        }
        if (!EnsureFullResourcesAllocated(pCommandList))
        {
            return;
        }
    }

    std::vector<ShTracedDecal> gpuDecals(size_t(clamped) + 1u);
    if (clamped > 0u)
    {
        std::memcpy(gpuDecals.data() + 1u, pDecals, size_t(clamped) * sizeof(ShTracedDecal));
    }

    FinalizeUnionHeader(gpuDecals);
    rhi::writeBuffer(pCommandList, tracedDecalsBuffer, gpuDecals.data(),
                     gpuDecals.size() * sizeof(ShTracedDecal));
    pCommandList->setBufferState(tracedDecalsBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    lastUploadedTracedDecalCount = clamped;
}

void RhiSurfaceStainPass::ReleaseTargets()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    stampSet = nullptr;
    mipGenSet = nullptr;
    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        expandSets[slot] = nullptr;
        decaySets[slot] = nullptr;
        allocSets[slot] = nullptr;
        updateParamsBuffers[slot] = nullptr;
        cpuEventBuffers[slot] = nullptr;
        statsReadbackBuffers[slot] = nullptr;
        statsReadbackPending[slot] = false;
    }

    tracedDecalsBuffer = nullptr;
    waterWetVolumesBuffer = nullptr;
    dispatchArgsBuffer = nullptr;
    freeTileStackBuffer = nullptr;
    pendingFreeListBuffer = nullptr;
    dirtyTileListBuffer = nullptr;
    tileHeadBuffer = nullptr;
    tileMetaBuffer = nullptr;
    expandedStampsBuffer = nullptr;
    gpuEventBuffer = nullptr;
    hashTableBuffer = nullptr;
    countersBuffer = nullptr;

    stainSampler = nullptr;
    stainBrushAtlasTex = nullptr;
    stainSurfaceTex = nullptr;
    stainAlbedoTex = nullptr;

    mipGenPipeline = nullptr;
    stampPipeline = nullptr;
    allocPipeline = nullptr;
    decayPipeline = nullptr;
    expandPipeline = nullptr;

    mipGenLayout = nullptr;
    stampLayout = nullptr;
    allocLayout = nullptr;
    decayLayout = nullptr;
    expandLayout = nullptr;

    mipGenShader = nullptr;
    stampShader = nullptr;
    allocShader = nullptr;
    decayShader = nullptr;
    expandShader = nullptr;

    device = nullptr;
    frameContext = nullptr;
    created = false;
    fullResourcesAllocated = false;
    placeholderInitialized = false;
    initialized = false;
    pendingClear = false;
    lastFrameDispatchedWork = false;
    hasUploadedWaterWet = false;
    uploadedWaterWetVersion = 0u;
    lastUploadedTracedDecalCount = 0u;
}

} // namespace qray
