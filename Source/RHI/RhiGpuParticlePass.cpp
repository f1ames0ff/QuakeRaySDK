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

#include "RhiGpuParticlePass.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../SpatialFrame.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureTable.h"

namespace qray
{

namespace
{

constexpr const char *SPAWN_SHADER_NAME = "CmParticleSpawn.comp.spv";
constexpr const char *SIM_SHADER_NAME = "CmParticleSim.comp.spv";
constexpr const char *SHATTER_SHADER_NAME = "CmParticleShatter.comp.spv";
constexpr const char *DRAW_VERT_SHADER_NAME = "RsGpuParticle.vert.spv";
constexpr const char *DRAW_FRAG_SHADER_NAME = "RsGpuParticle.frag.spv";
constexpr const char *FLUID_FIELD_VERT_SHADER_NAME = "RsGpuFluidField.vert.spv";
constexpr const char *FLUID_FIELD_FRAG_SHADER_NAME = "RsGpuFluidField.frag.spv";
constexpr const char *FULLSCREEN_QUAD_VERT_SHADER_NAME = "RsFullscreenQuad.vert.spv";
constexpr const char *FLUID_RESOLVE_FRAG_SHADER_NAME = "RsGpuFluidResolve.frag.spv";
constexpr uint32_t FLUID_BUCKET_INDEX = 6u;
constexpr uint32_t SIM_FLAG_ENABLE_COLLISION = 1u << 0;
constexpr uint32_t SIM_FLAG_INVALIDATE_STATIC_ATTACH = 1u << 1;
constexpr uint32_t SIM_FLAG_LIQUID_WAVES = 1u << 2;

constexpr uint32_t kInitialIndirectArgs[RhiGpuParticlePass::DRAW_BUCKET_COUNT * 4u] = {
    6u,  0u, 0u, 0u,
    6u,  0u, 0u, 0u,
    6u,  0u, 0u, 0u,
    6u,  0u, 0u, 0u,
    24u, 0u, 0u, 0u,
    12u, 0u, 0u, 0u,
    6u,  0u, 0u, 0u,
};

template <typename T>
void RetireSlotHandle(rhi::RhiFrameContext *frameContext, T &handle)
{
    if (handle != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(handle);
    }
    handle = nullptr;
}

constexpr uint32_t kVertexDataBindings[8] = {
    BINDING_VERTEX_BUFFER_STATIC,
    BINDING_VERTEX_BUFFER_DYNAMIC,
    BINDING_INDEX_BUFFER_STATIC,
    BINDING_INDEX_BUFFER_DYNAMIC,
    BINDING_GEOMETRY_INSTANCES,
    BINDING_GEOMETRY_INSTANCES_MATCH_PREV,
    BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
    BINDING_PREV_INDEX_BUFFER_DYNAMIC,
};

void LogMsg(const RhiGpuParticlePass::PrintFunction &print, const std::string &msg)
{
    if (print)
    {
        print(msg.c_str());
    }
}

uint16_t FloatToHalfBits(float value)
{
    if (!std::isfinite(value))
    {
        return 0u;
    }

    const float clamped = std::clamp(value, -65504.0f, 65504.0f);
    const uint32_t bits = std::bit_cast<uint32_t>(clamped);
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x7FFFFFu;

    if (exp <= 0)
    {
        if (exp < -10)
        {
            return static_cast<uint16_t>(sign);
        }
        mant = (mant | 0x800000u) >> (14 - exp);
        return static_cast<uint16_t>(sign | mant);
    }

    if (exp >= 31)
    {
        return static_cast<uint16_t>(sign | 0x7BFFu);
    }

    return static_cast<uint16_t>(sign | (uint32_t(exp) << 10u) | (mant >> 13u));
}

float HalfBitsToFloat(uint16_t h)
{
    const uint32_t sign = (uint32_t(h & 0x8000u)) << 16u;
    const uint32_t exp = (h >> 10u) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    if (exp == 0u)
    {
        return std::ldexp(static_cast<float>(mant), -24) * (sign != 0u ? -1.0f : 1.0f);
    }
    if (exp == 31u)
    {
        return 0.0f;
    }
    const uint32_t bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
    return std::bit_cast<float>(bits);
}

uint32_t FloatToUnorm8(float value)
{
    const float clamped = std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, 1.0f);
    return static_cast<uint32_t>(std::lround(clamped * 255.0f)) & 0xFFu;
}

void PackMediumResponse(const QrParticleMediumResponse &r, float outResp[4])
{
    outResp[0] = std::isfinite(r.buoyancy) ? r.buoyancy : 0.0f;
    if (!std::isfinite(r.dragScale) || r.dragScale == 0.0f)
    {
        outResp[1] = 1.0f;
    }
    else
    {
        outResp[1] = std::max(r.dragScale, 0.0f);
    }
    outResp[2] = std::isfinite(r.quenchRate) ? std::max(r.quenchRate, 0.0f) : 0.0f;

    const float hazard = std::isfinite(r.hazardDecayRate)
                             ? std::clamp(std::max(r.hazardDecayRate, 0.0f), 0.0f, 65000.0f)
                             : 0.0f;
    float retention = 0.35f;
    if (std::isfinite(r.entrySpeedRetention))
    {
        if (r.entrySpeedRetention < 0.0f)
        {
            retention = 1.0f;
        }
        else if (r.entrySpeedRetention > 0.0f)
        {
            retention = std::min(r.entrySpeedRetention, 1.0f);
        }
    }
    const float turbNorm = std::isfinite(r.turbulenceScale)
                               ? (std::clamp(r.turbulenceScale, 0.0f, 4.0f) * 0.25f)
                               : 0.0f;

    const uint32_t packed = uint32_t(FloatToHalfBits(hazard)) |
                            (FloatToUnorm8(retention) << 16u) |
                            (FloatToUnorm8(turbNorm) << 24u);
    outResp[3] = std::bit_cast<float>(packed);
}

struct MediumKindDefaults
{
    float density;
    float viscosity;
    float quench;
    float hazard;
    float turbStr;
    float turbFreq;
    bool passThrough;
};

constexpr MediumKindDefaults kMediumKindDefaults[5] = {
    { 0.0f,  0.0f,  0.0f, 0.0f,  0.0f,  0.0f, false },
    { 1.0f,  4.0f,  1.0f, 0.0f,  0.45f, 1.2f, false },
    { 1.35f, 7.5f,  0.7f, 0.35f, 0.25f, 0.9f, false },
    { 2.4f,  12.0f, 0.0f, 1.5f,  0.20f, 0.8f, true  },
    { 0.0f,  0.0f,  0.0f, 0.0f,  0.0f,  0.0f, false },
};

float ResolveMediumScalar(float value, float kindDefault)
{
    if (!std::isfinite(value) || value == 0.0f)
    {
        return kindDefault;
    }
    return value < 0.0f ? 0.0f : value;
}

float ResolveMediumGravityMultiplier(const QrMediumVolume &v)
{
    if ((v.flags & QR_MEDIUM_VOLUME_OVERRIDE_GRAVITY_BIT) != 0u)
    {
        return std::isfinite(v.gravityMultiplier) ? v.gravityMultiplier : 1.0f;
    }
    if (!std::isfinite(v.gravityMultiplier) || v.gravityMultiplier == 0.0f)
    {
        return 1.0f;
    }
    return v.gravityMultiplier;
}

void InvertAffine3x4(const QrTransform &m, float outInv[3][4], float outRot[3][3], float outCenter[3])
{
    const float a00 = m.matrix[0][0], a01 = m.matrix[0][1], a02 = m.matrix[0][2];
    const float a10 = m.matrix[1][0], a11 = m.matrix[1][1], a12 = m.matrix[1][2];
    const float a20 = m.matrix[2][0], a21 = m.matrix[2][1], a22 = m.matrix[2][2];

    outCenter[0] = m.matrix[0][3];
    outCenter[1] = m.matrix[1][3];
    outCenter[2] = m.matrix[2][3];

    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a02 * a21 - a01 * a22;
    const float c02 = a01 * a12 - a02 * a11;
    const float c10 = a12 * a20 - a10 * a22;
    const float c11 = a00 * a22 - a02 * a20;
    const float c12 = a02 * a10 - a00 * a12;
    const float c20 = a10 * a21 - a11 * a20;
    const float c21 = a01 * a20 - a00 * a21;
    const float c22 = a00 * a11 - a01 * a10;
    const float det = a00 * c00 + a01 * c10 + a02 * c20;

    if (std::abs(det) < 1e-12f)
    {
        std::memset(outInv, 0, sizeof(float) * 12);
        std::memset(outRot, 0, sizeof(float) * 9);
        outInv[0][0] = outInv[1][1] = outInv[2][2] = 1.0f;
        outRot[0][0] = outRot[1][1] = outRot[2][2] = 1.0f;
        return;
    }

    const float invDet = 1.0f / det;
    const float inv[3][3] = {
        { c00 * invDet, c01 * invDet, c02 * invDet },
        { c10 * invDet, c11 * invDet, c12 * invDet },
        { c20 * invDet, c21 * invDet, c22 * invDet },
    };

    for (int r = 0; r < 3; r++)
    {
        outInv[r][0] = inv[r][0];
        outInv[r][1] = inv[r][1];
        outInv[r][2] = inv[r][2];
        outInv[r][3] = -(inv[r][0] * outCenter[0] + inv[r][1] * outCenter[1] + inv[r][2] * outCenter[2]);
    }

    for (int c = 0; c < 3; c++)
    {
        const float len = std::sqrt(m.matrix[0][c] * m.matrix[0][c] +
                                    m.matrix[1][c] * m.matrix[1][c] +
                                    m.matrix[2][c] * m.matrix[2][c]);
        const float s = len > 1e-6f ? (1.0f / len) : 1.0f;
        outRot[0][c] = m.matrix[0][c] * s;
        outRot[1][c] = m.matrix[1][c] * s;
        outRot[2][c] = m.matrix[2][c] * s;
    }
}

void SampleGridTrilinear(const QrVectorFieldCreateInfo &src, float u, float v, float w, float outVec[3])
{
    const float fx = std::clamp(u, 0.0f, 1.0f) * float(src.width - 1u);
    const float fy = std::clamp(v, 0.0f, 1.0f) * float(src.height - 1u);
    const float fz = std::clamp(w, 0.0f, 1.0f) * float(src.depth - 1u);

    const uint32_t x0 = static_cast<uint32_t>(std::floor(fx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(fy));
    const uint32_t z0 = static_cast<uint32_t>(std::floor(fz));
    const uint32_t x1 = std::min(x0 + 1u, src.width - 1u);
    const uint32_t y1 = std::min(y0 + 1u, src.height - 1u);
    const uint32_t z1 = std::min(z0 + 1u, src.depth - 1u);

    const float tx = fx - float(x0);
    const float ty = fy - float(y0);
    const float tz = fz - float(z0);

    const auto at = [&](uint32_t x, uint32_t y, uint32_t z, uint32_t c)
    {
        const size_t idx = (size_t(z) * src.height + y) * src.width + x;
        return src.pVectorsXYZ[idx * 3u + c];
    };

    for (uint32_t c = 0; c < 3u; c++)
    {
        const float c00 = at(x0, y0, z0, c) * (1.0f - tx) + at(x1, y0, z0, c) * tx;
        const float c10 = at(x0, y1, z0, c) * (1.0f - tx) + at(x1, y1, z0, c) * tx;
        const float c01 = at(x0, y0, z1, c) * (1.0f - tx) + at(x1, y0, z1, c) * tx;
        const float c11 = at(x0, y1, z1, c) * (1.0f - tx) + at(x1, y1, z1, c) * tx;
        const float c0 = c00 * (1.0f - ty) + c10 * ty;
        const float c1 = c01 * (1.0f - ty) + c11 * ty;
        outVec[c] = c0 * (1.0f - tz) + c1 * tz;
    }
}

bool VertexDataReady(const rhi::RhiAccelStructs::VertexDataBuffers &vb)
{
    return vb.staticVertices != nullptr && vb.dynamicVertices != nullptr &&
           vb.staticIndices != nullptr && vb.dynamicIndices != nullptr &&
           vb.geometryInstances != nullptr && vb.geometryInstancesMatchPrev != nullptr &&
           vb.previousDynamicVertices != nullptr && vb.previousDynamicIndices != nullptr;
}

bool VertexDataMatches(const rhi::RhiAccelStructs::VertexDataBuffers &vb, nvrhi::IBuffer *const refs[8])
{
    return refs[0] == vb.staticVertices && refs[1] == vb.dynamicVertices &&
           refs[2] == vb.staticIndices && refs[3] == vb.dynamicIndices &&
           refs[4] == vb.geometryInstances && refs[5] == vb.geometryInstancesMatchPrev &&
           refs[6] == vb.previousDynamicVertices && refs[7] == vb.previousDynamicIndices;
}

nvrhi::BufferHandle CreateStructuredBuffer(nvrhi::IDevice *pDevice, uint64_t byteSize, uint32_t stride,
                                           bool uav, bool indirectArgs, nvrhi::ResourceStates state,
                                           const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = stride;
    desc.canHaveUAVs = uav;
    desc.isDrawIndirectArgs = indirectArgs;
    desc.keepInitialState = true;
    desc.initialState = state;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, name);
}

nvrhi::BufferHandle CreateConstantBuffer(nvrhi::IDevice *pDevice, uint64_t byteSize, const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.isConstantBuffer = true;
    desc.isVolatile = false;
    desc.keepInitialState = true;
    desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, name);
}

void ConfigureModeBlendAndDepth(uint32_t bucket, nvrhi::GraphicsPipelineDesc &desc)
{
    nvrhi::BlendState::RenderTarget rt0;
    rt0.setBlendOp(nvrhi::BlendOp::Add).setBlendOpAlpha(nvrhi::BlendOp::Add).setColorWriteMask(nvrhi::ColorMask::All);

    if (bucket == 0u || bucket == 2u)
    {
        rt0.setBlendEnable(true)
            .setSrcBlend(nvrhi::BlendFactor::One)
            .setDestBlend(nvrhi::BlendFactor::One)
            .setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
            .setDestBlendAlpha(nvrhi::BlendFactor::One);
        desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false);
    }
    else
    {
        const bool writeDepth = (bucket >= 4u);
        rt0.setBlendEnable(true)
            .setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
            .setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
            .setSrcBlendAlpha(nvrhi::BlendFactor::One)
            .setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha);
        desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(writeDepth);
    }

    nvrhi::BlendState::RenderTarget rt1;
    rt1.setColorWriteMask(nvrhi::ColorMask::All);
    rt1.setBlendEnable(true)
        .setSrcBlend(nvrhi::BlendFactor::Zero)
        .setDestBlend(nvrhi::BlendFactor::One)
        .setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
        .setDestBlendAlpha(nvrhi::BlendFactor::One);

    desc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::LessOrEqual).setStencilEnable(false);
    desc.renderState.blendState.setRenderTarget(0, rt0);
    desc.renderState.blendState.setRenderTarget(1, rt1);
}

bool HasValidEmitterStyle(const QrParticleEmitterInfo &emitter,
                          const RhiGpuParticlePass::LightStyleTableView &lightStyles,
                          float &outStyleValue)
{
    if (emitter.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_NONE || lightStyles.scales == nullptr ||
        emitter.lightStyleIndex >= lightStyles.count)
    {
        return false;
    }
    const float raw = lightStyles.scales[emitter.lightStyleIndex];
    outStyleValue = std::isfinite(raw) ? std::max(raw, 0.0f) : 1.0f;
    return true;
}

void EmitContinuousRate(const QrParticleEmitterInfo &emitter, uint32_t textureIndex, float dt,
                        float effectiveRate, float emissionScale,
                        RhiGpuParticlePass::EmitterRuntimeState &ioState,
                        std::vector<RhiGpuParticlePass::SpawnSubmission> &outSpawns)
{
    if (effectiveRate <= 0.0f)
    {
        return;
    }
    ioState.accumulator += effectiveRate * dt;
    const uint32_t emitCount = static_cast<uint32_t>(std::floor(ioState.accumulator));
    if (emitCount == 0u)
    {
        return;
    }
    ioState.accumulator -= float(emitCount);
    QrParticleBurstInfo burst = emitter.burst;
    burst.count = emitCount;
    burst.emission *= std::max(emissionScale, 0.0f);
    outSpawns.push_back({ burst, textureIndex });
}

void StepFlickerBurst(const QrParticleEmitterInfo &emitter, uint32_t textureIndex, float dt,
                      float styleVal, RhiGpuParticlePass::EmitterRuntimeState &ioState,
                      std::vector<RhiGpuParticlePass::SpawnSubmission> &outSpawns)
{
    if (ioState.prevLightStyleScale >= 0.0f)
    {
        const float delta = std::abs(styleVal - ioState.prevLightStyleScale);
        const float threshold =
            emitter.lightStyleThreshold > 0.0f ? emitter.lightStyleThreshold : 0.18f;
        if (delta >= threshold && ioState.lightStyleCooldownLeft <= 0.0f &&
            emitter.burst.count > 0u)
        {
            QrParticleBurstInfo burst = emitter.burst;
            burst.emission *= std::clamp(0.80f + delta * 0.45f, 0.80f, 1.60f);
            outSpawns.push_back({ burst, textureIndex });
            ioState.lightStyleCooldownLeft = std::max(0.0f, emitter.lightStyleCooldown);
        }
    }
    ioState.prevLightStyleScale = styleVal;
    if (emitter.spawnRate > 0.0f && styleVal > 0.01f)
    {
        EmitContinuousRate(emitter, textureIndex, dt, emitter.spawnRate, 1.0f, ioState, outSpawns);
    }
}

uint32_t PackUnorm16(float value)
{
    return static_cast<uint32_t>(std::round(std::clamp(value, 0.0f, 1.0f) * 65535.0f));
}

uint32_t PackUnorm8(float value)
{
    return static_cast<uint32_t>(std::round(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

struct StainKindDefaults
{
    QrSurfaceStainKind kind;
    float opacity;
    float wetness;
    float heat;
    float color[3];
};

constexpr StainKindDefaults kStainKindDefaults[] = {
    // The pure red tone absorbs green/blue instead of repeating the sprite colour.
    { QR_SURFACE_STAIN_BLOOD, 0.55f, 0.85f, 0.0f, { 0.045f, 0.0f, 0.0f } },
    // Dark olive acid; the bright chartreuse belongs to the live spray only.
    { QR_SURFACE_STAIN_ACID, 0.45f, 0.80f, 0.0f, { 0.009f, 0.0375f, 0.0025f } },
    { QR_SURFACE_STAIN_LAVA, 0.42f, 0.0f, 0.95f, { 0.065f, 0.058f, 0.052f } },
    { QR_SURFACE_STAIN_SCORCH, 0.75f, 0.0f, 0.0f, { 0.022f, 0.020f, 0.018f } },
};

const StainKindDefaults *FindStainKindDefaults(QrSurfaceStainKind kind)
{
    for (const StainKindDefaults &defaults : kStainKindDefaults)
    {
        if (defaults.kind == kind)
        {
            return &defaults;
        }
    }
    return nullptr;
}

void ResolveStainSurfaceParams(const QrParticleBurstInfo &b,
                               uint32_t &kind,
                               float &opacity,
                               float &wetness,
                               float &heat,
                               float color[3])
{
    const bool allSurfaceZero = opacity <= 0.0f && wetness <= 0.0f && heat <= 0.0f;
    const bool colorZero = color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f;
    const StainKindDefaults *defaults = FindStainKindDefaults(b.stain.kind);

    if (b.stain.kind == QR_SURFACE_STAIN_WATER)
    {
        opacity = 0.0f;
        if (wetness <= 0.0f)
        {
            wetness = 0.75f;
        }
        return;
    }

    if (defaults != nullptr)
    {
        if (allSurfaceZero)
        {
            opacity = defaults->opacity;
            wetness = defaults->wetness;
            heat = defaults->heat;
        }
        if (colorZero)
        {
            std::copy_n(defaults->color, 3, color);
        }
        return;
    }

    if (kind == QR_SURFACE_STAIN_NONE)
    {
        kind = QR_SURFACE_STAIN_CUSTOM;
    }
    if (allSurfaceZero)
    {
        opacity = 0.70f;
        wetness = 0.45f;
        heat = 0.0f;
    }
    if (colorZero)
    {
        color[0] = b.colorStart.data[0];
        color[1] = b.colorStart.data[1];
        color[2] = b.colorStart.data[2];
    }
}

void PackParticleStainConfig(const QrParticleBurstInfo &b, float outConfig[4])
{
    std::fill_n(outConfig, 4, 0.0f);
    if ((b.flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) == 0u)
    {
        if (b.stain.kind != QR_SURFACE_STAIN_NONE)
        {
            outConfig[2] = std::bit_cast<float>((static_cast<uint32_t>(b.stain.kind) & 0xFFu) << 16u);
        }
        return;
    }

    uint32_t kind = static_cast<uint32_t>(b.stain.kind);
    float opacity = b.stain.opacity;
    float wetness = b.stain.wetness;
    float heat = b.stain.heat;
    float color[3] = {
        b.stain.color.data[0],
        b.stain.color.data[1],
        b.stain.color.data[2],
    };
    ResolveStainSurfaceParams(b, kind, opacity, wetness, heat, color);

    const float radius = b.stain.radius > 0.0f ? std::clamp(b.stain.radius, 0.015f, 0.45f) : 0.0f;
    const uint32_t c1 = PackUnorm16(opacity) | (PackUnorm16(wetness) << 16u);
    const uint32_t c2 = PackUnorm16(heat) | ((kind & 0xFFu) << 16u);
    const uint32_t c3 = PackUnorm8(std::sqrt(std::clamp(color[0], 0.0f, 1.0f))) |
                        (PackUnorm8(std::sqrt(std::clamp(color[1], 0.0f, 1.0f))) << 8u) |
                        (PackUnorm8(std::sqrt(std::clamp(color[2], 0.0f, 1.0f))) << 16u) |
                        (0xFFu << 24u);

    outConfig[0] = radius;
    outConfig[1] = std::bit_cast<float>(c1);
    outConfig[2] = std::bit_cast<float>(c2);
    outConfig[3] = std::bit_cast<float>(c3);
}
void ApplyBubbleMediumDefaults(const QrParticleBurstInfo &b,
                               QrParticleMediumResponse &medResp,
                               float &gravityScale)
{
    if (b.renderMode != QR_GPU_PARTICLE_RENDER_BUBBLE)
    {
        return;
    }
    if (medResp.buoyancy == 0.0f)
    {
        medResp.buoyancy = 0.85f;
        if (medResp.dragScale == 0.0f)
        {
            medResp.dragScale = 1.2f;
        }
    }
    if (b.gravityScale == 0.0f)
    {
        gravityScale = -0.16f;
    }
}

void PackScreenAndCoreFlags(const QrParticleBurstInfo &b, float stainConfig[4])
{
    uint32_t sc2 = std::bit_cast<uint32_t>(stainConfig[2]);
    if ((b.flags & QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT) != 0u)
    {
        sc2 |= (1u << 24u);
    }
    if ((b.flags & QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT) != 0u)
    {
        sc2 |= (1u << 25u);
    }
    const uint32_t corePreserveQuant =
        static_cast<uint32_t>(std::lround(std::clamp(b.coreColorPreserve, 0.0f, 1.0f) * 31.0f)) & 0x1Fu;
    sc2 = (sc2 & ~(0x1Fu << 26u)) | (corePreserveQuant << 26u);
    stainConfig[2] = std::bit_cast<float>(sc2);
}

void UpdateBurstRemainingLifetimes(const QrParticleBurstInfo &b,
                                   float lifeMax,
                                   float &remainingMax,
                                   float &remainingLiquid,
                                   float &remainingStain,
                                   float &remainingShatter)
{
    const float baseEnd = lifeMax + 0.1f;
    const bool isLiquid = (b.renderMode == QR_GPU_PARTICLE_RENDER_LIQUID);
    const bool leavesStain = (b.flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) != 0u;

    remainingMax = std::max(remainingMax, baseEnd);
    if (isLiquid)
    {
        remainingLiquid = std::max(remainingLiquid, baseEnd);
    }
    if (leavesStain)
    {
        remainingStain = std::max(remainingStain, baseEnd);
    }
    if ((b.flags & QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT) != 0u)
    {
        const float shatterEnd = lifeMax + 0.35f;
        remainingMax = std::max(remainingMax, shatterEnd);
        remainingShatter = std::max(remainingShatter, shatterEnd);
        if (isLiquid)
        {
            remainingLiquid = std::max(remainingLiquid, shatterEnd);
        }
        if (leavesStain)
        {
            remainingStain = std::max(remainingStain, shatterEnd);
        }
    }
    if (b.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
        (b.flags & QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT) != 0u)
    {
        const float popEnd = lifeMax + 0.75f;
        remainingMax = std::max(remainingMax, popEnd);
        remainingShatter = std::max(remainingShatter, popEnd);
        remainingLiquid = std::max(remainingLiquid, popEnd);
    }
}

} // namespace

RhiGpuParticlePass::RhiGpuParticlePass() = default;
RhiGpuParticlePass::~RhiGpuParticlePass()
{
    ReleaseTargets();
}

void RhiGpuParticlePass::ResampleVectorFieldToBrick(const QrVectorFieldCreateInfo &src,
                                                    const SpatialFrame &spatial,
                                                    std::vector<uint16_t> &outHalfRgba)
{
    constexpr uint32_t res = VECTOR_FIELD_BRICK_RES;
    outHalfRgba.assign(size_t(res) * res * res * 4u, 0u);
    if (src.width == 0u || src.height == 0u || src.depth == 0u || src.pVectorsXYZ == nullptr)
    {
        return;
    }

    for (uint32_t z = 0u; z < res; z++)
    {
        const float w = std::clamp((float(z) - 0.5f) / float(VECTOR_FIELD_INTERIOR_RES), 0.0f, 1.0f);
        for (uint32_t y = 0u; y < res; y++)
        {
            const float v = std::clamp((float(y) - 0.5f) / float(VECTOR_FIELD_INTERIOR_RES), 0.0f, 1.0f);
            for (uint32_t x = 0u; x < res; x++)
            {
                const float u = std::clamp((float(x) - 0.5f) / float(VECTOR_FIELD_INTERIOR_RES), 0.0f, 1.0f);
                float hostVec[3] = {};
                float sceneVec[3] = {};
                SampleGridTrilinear(src, u, v, w, hostVec);
                spatial.VectorFieldVelocity(hostVec, sceneVec);

                const size_t dst = ((size_t(z) * res + y) * res + x) * 4u;
                outHalfRgba[dst + 0u] = FloatToHalfBits(sceneVec[0]);
                outHalfRgba[dst + 1u] = FloatToHalfBits(sceneVec[1]);
                outHalfRgba[dst + 2u] = FloatToHalfBits(sceneVec[2]);
                outHalfRgba[dst + 3u] = FloatToHalfBits(1.0f);
            }
        }
    }
}

void RhiGpuParticlePass::StepEmitterSpawns(const QrParticleEmitterInfo &emitter,
                                           uint32_t textureIndex,
                                           float dt,
                                           const LightStyleTableView &lightStyles,
                                           EmitterRuntimeState &ioState,
                                           std::vector<SpawnSubmission> &outSpawns)
{
    if (dt <= 0.0f)
    {
        return;
    }

    ioState.lightStyleCooldownLeft = std::max(0.0f, ioState.lightStyleCooldownLeft - dt);

    float styleVal = 1.0f;
    if (!HasValidEmitterStyle(emitter, lightStyles, styleVal))
    {
        EmitContinuousRate(emitter, textureIndex, dt, emitter.spawnRate, 1.0f, ioState, outSpawns);
        return;
    }

    if (emitter.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST)
    {
        StepFlickerBurst(emitter, textureIndex, dt, styleVal, ioState, outSpawns);
        return;
    }

    ioState.prevLightStyleScale = styleVal;
    if (emitter.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_MODULATE)
    {
        EmitContinuousRate(emitter, textureIndex, dt, emitter.spawnRate * styleVal,
                           std::clamp(styleVal, 0.0f, 2.0f), ioState, outSpawns);
        return;
    }

    const float threshold = emitter.lightStyleThreshold > 0.0f ? emitter.lightStyleThreshold : 0.5f;
    const bool active = emitter.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_ON_LOW
                            ? (styleVal <= threshold)
                            : (styleVal >= threshold);
    if (active)
    {
        EmitContinuousRate(emitter, textureIndex, dt, emitter.spawnRate, 1.0f, ioState, outSpawns);
    }
}

bool RhiGpuParticlePass::Create(const CreateInfo &info)
{
    ReleaseTargets();
    device = info.pDevice;
    frameContext = info.pFrameContext;
    textureTable = info.pTextureTable;
    shaderFolderPath = info.pShaderFolderPath != nullptr ? info.pShaderFolderPath : "";
    print = info.pfnPrint;

    const uint32_t req = info.maxParticles != 0u ? info.maxParticles : DEFAULT_MAX_PARTICLES;
    maxParticles = std::clamp(req, 1024u, MAX_PARTICLES_LIMIT);
    shatterPoolCapacity = std::min(MAX_SHATTER_POOL, maxParticles / 8u);
    primaryPoolCapacity = maxParticles - shatterPoolCapacity;

    if (device == nullptr || frameContext == nullptr || textureTable == nullptr ||
        !textureTable->IsCreated() || shaderFolderPath.empty())
    {
        return false;
    }

    if (!LoadShaders() || !CreateLayouts() || !CreateSharedBuffers())
    {
        ReleaseTargets();
        return false;
    }

    created = true;
    return true;
}

void RhiGpuParticlePass::SetBorrowedLayouts(nvrhi::IBindingLayout *pLightLayout,
                                              nvrhi::IBindingLayout *pRayStatsLayout)
{
    borrowedLightLayout = pLightLayout;
    borrowedRayStatsLayout = pRayStatsLayout;
}

bool RhiGpuParticlePass::LoadShaders()
{
    spawnShader = rhi::loadShader(device, shaderFolderPath + SPAWN_SHADER_NAME,
                                  nvrhi::ShaderType::Compute, "RhiGpuParticle spawn");
    simShader = rhi::loadShader(device, shaderFolderPath + SIM_SHADER_NAME,
                                nvrhi::ShaderType::Compute, "RhiGpuParticle sim");
    shatterShader = rhi::loadShader(device, shaderFolderPath + SHATTER_SHADER_NAME,
                                    nvrhi::ShaderType::Compute, "RhiGpuParticle shatter");
    drawVertShader = rhi::loadShader(device, shaderFolderPath + DRAW_VERT_SHADER_NAME,
                                     nvrhi::ShaderType::Vertex, "RhiGpuParticle vert");
    drawFragShader = rhi::loadShader(device, shaderFolderPath + DRAW_FRAG_SHADER_NAME,
                                     nvrhi::ShaderType::Pixel, "RhiGpuParticle frag");
    if (spawnShader == nullptr || simShader == nullptr || shatterShader == nullptr ||
        drawVertShader == nullptr || drawFragShader == nullptr)
    {
        LogMsg(print, "Warning: RHI: failed to load GPU particle shaders");
        return false;
    }

    fluidFieldVertShader = rhi::loadShader(device, shaderFolderPath + FLUID_FIELD_VERT_SHADER_NAME,
                                           nvrhi::ShaderType::Vertex, "RhiGpuFluidField vert");
    fluidFieldFragShader = rhi::loadShader(device, shaderFolderPath + FLUID_FIELD_FRAG_SHADER_NAME,
                                           nvrhi::ShaderType::Pixel, "RhiGpuFluidField frag");
    fullscreenQuadVertShader = rhi::loadShader(device, shaderFolderPath + FULLSCREEN_QUAD_VERT_SHADER_NAME,
                                               nvrhi::ShaderType::Vertex, "RhiGpuFluidQuad vert");
    fluidResolveFragShader = rhi::loadShader(device, shaderFolderPath + FLUID_RESOLVE_FRAG_SHADER_NAME,
                                             nvrhi::ShaderType::Pixel, "RhiGpuFluidResolve frag");
    if (fluidFieldVertShader == nullptr || fluidFieldFragShader == nullptr ||
        fullscreenQuadVertShader == nullptr || fluidResolveFragShader == nullptr)
    {
        LogMsg(print, "Warning: RHI: GPU liquid fluid shaders missing, liquid mode disabled");
    }
    return true;
}

bool RhiGpuParticlePass::CreateFluidLayout()
{
    const auto zeroOffsets = nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);

    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Pixel;
        d.setBindingOffsets(zeroOffsets);
        for (uint32_t b = 0u; b < 12u; b++)
        {
            d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        d.addItem(nvrhi::BindingLayoutItem::Sampler(12u));
        fluidResolveLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Pixel;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        for (uint32_t binding : kVertexDataBindings)
        {
            d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(binding));
        }
        fluidVertexDataLayout = device->createBindingLayout(d);
    }
    return fluidResolveLayout != nullptr && fluidVertexDataLayout != nullptr;
}

bool RhiGpuParticlePass::CreateDrawLayouts()
{
    const auto zeroOffsets = nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);

    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::AllGraphics;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(DrawPush)));
        drawSetLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::AllGraphics;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
        drawUniformLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Pixel;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                .setShaderResourceOffset(ShFramebuffers_Count)
                                .setSamplerOffset(ShFramebuffers_Count * 2u));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_DEPTH_WORLD));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_Q2_GLASS_FILTER));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(FB_IMAGE_INDEX_DEPTH_WORLD));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(FB_IMAGE_INDEX_Q2_GLASS_FILTER));
        drawFramebuffersLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::AllGraphics;
        d.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(0));
        drawTlasLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Pixel;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        drawTonemappingLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Pixel;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0u));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1u));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        drawGiLayout = device->createBindingLayout(d);
    }

    return drawSetLayout != nullptr && drawUniformLayout != nullptr &&
           drawFramebuffersLayout != nullptr && drawTlasLayout != nullptr &&
           drawTonemappingLayout != nullptr && drawGiLayout != nullptr &&
           CreateFluidLayout();
}

bool RhiGpuParticlePass::CreateLayouts()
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
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        spawnLayout = device->createBindingLayout(d);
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
        d.addItem(nvrhi::BindingLayoutItem::Sampler(5));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(7));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(8));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(9));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(10));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(11));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(12));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(13));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(14));
        simLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(6));
        shatterLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
        simUniformLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(0));
        simTlasLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        for (uint32_t binding : kVertexDataBindings)
        {
            d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(binding));
        }
        simVertexDataLayout = device->createBindingLayout(d);
    }

    if (spawnLayout == nullptr || simLayout == nullptr || shatterLayout == nullptr ||
        simUniformLayout == nullptr || simTlasLayout == nullptr || simVertexDataLayout == nullptr ||
        !CreateDrawLayouts())
    {
        return false;
    }

    {
        nvrhi::ComputePipelineDesc p;
        p.CS = spawnShader;
        p.addBindingLayout(spawnLayout);
        p.addBindingLayout(simUniformLayout);
        p.addBindingLayout(simTlasLayout);
        p.addBindingLayout(simVertexDataLayout);
        p.addBindingLayout(textureTable->GetLayout());
        spawnPipeline = rhi::createComputePipeline(device, p, "RhiGpuParticle spawn pipeline");
    }
    {
        nvrhi::ComputePipelineDesc p;
        p.CS = simShader;
        p.addBindingLayout(simLayout);
        p.addBindingLayout(simUniformLayout);
        p.addBindingLayout(simTlasLayout);
        p.addBindingLayout(simVertexDataLayout);
        simPipeline = rhi::createComputePipeline(device, p, "RhiGpuParticle sim pipeline");
    }
    {
        nvrhi::ComputePipelineDesc p;
        p.CS = shatterShader;
        p.addBindingLayout(shatterLayout);
        shatterPipeline = rhi::createComputePipeline(device, p, "RhiGpuParticle shatter pipeline");
    }
    return spawnPipeline != nullptr && simPipeline != nullptr && shatterPipeline != nullptr;
}

bool RhiGpuParticlePass::CreateSharedBuffers()
{
    particlePoolBuffer = CreateStructuredBuffer(
        device, uint64_t(maxParticles) * sizeof(ShGpuParticle), sizeof(ShGpuParticle),
        true, false, nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle pool");
    {
        nvrhi::BufferDesc aabbDesc;
        aabbDesc.byteSize = uint64_t(maxParticles) * 24u;
        aabbDesc.structStride = 24u;
        aabbDesc.canHaveUAVs = true;
        aabbDesc.isAccelStructBuildInput = true;
        aabbDesc.keepInitialState = true;
        aabbDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        aabbDesc.debugName = "RhiGpuParticle AABBs";
        particleAabbBuffer = rhi::createBuffer(device, aabbDesc, aabbDesc.debugName);
    }
    shatterCountersBuffer = CreateStructuredBuffer(
        device, sizeof(uint32_t) * 2u, sizeof(uint32_t),
        true, false, nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle shatterCounters");

    nvrhi::TextureDesc atlasDesc;
    atlasDesc.width = VECTOR_FIELD_BRICK_RES;
    atlasDesc.height = VECTOR_FIELD_BRICK_RES;
    atlasDesc.depth = VECTOR_FIELD_ATLAS_DEPTH;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture3D;
    atlasDesc.format = nvrhi::Format::RGBA16_FLOAT;
    atlasDesc.isShaderResource = true;
    atlasDesc.keepInitialState = true;
    atlasDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    vectorFieldAtlas = rhi::createTexture(device, atlasDesc, "RhiGpuParticle vectorFieldAtlas");

    vectorFieldSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "RhiGpuParticle vectorFieldSampler");

    nvrhi::TextureDesc dummyDesc;
    dummyDesc.width = 1u;
    dummyDesc.height = 1u;
    dummyDesc.dimension = nvrhi::TextureDimension::Texture2D;
    dummyDesc.format = nvrhi::Format::RGBA16_FLOAT;
    dummyDesc.isShaderResource = true;
    dummyDesc.keepInitialState = true;
    dummyDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    dummyZeroTexture = rhi::createTexture(device, dummyDesc, "RhiGpuParticle dummyZero2D");

    nvrhi::TextureDesc dummyUintDesc;
    dummyUintDesc.width = 1u;
    dummyUintDesc.height = 1u;
    dummyUintDesc.dimension = nvrhi::TextureDimension::Texture2D;
    dummyUintDesc.format = nvrhi::Format::R32_UINT;
    dummyUintDesc.isShaderResource = true;
    dummyUintDesc.keepInitialState = true;
    dummyUintDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    dummyZeroUintTexture = rhi::createTexture(device, dummyUintDesc, "RhiGpuParticle dummyZeroUint2D");

    nvrhi::TextureDesc dummyCubeDesc;
    dummyCubeDesc.width = 1u;
    dummyCubeDesc.height = 1u;
    dummyCubeDesc.arraySize = 6u;
    dummyCubeDesc.mipLevels = 1u;
    dummyCubeDesc.dimension = nvrhi::TextureDimension::TextureCube;
    dummyCubeDesc.format = nvrhi::Format::RGBA16_FLOAT;
    dummyCubeDesc.isShaderResource = true;
    dummyCubeDesc.keepInitialState = true;
    dummyCubeDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    dummyZeroCubeTexture = rhi::createTexture(device, dummyCubeDesc, "RhiGpuParticle dummyZeroCube");

    dummySampler = rhi::createSampler(device, nvrhi::SamplerDesc(), "RhiGpuParticle dummySampler");
    dummyTonemappingBuffer = CreateStructuredBuffer(
        device, sizeof(ShTonemapping), sizeof(uint32_t), false, false,
        nvrhi::ResourceStates::ShaderResource, "RhiGpuParticle dummyTonemapping");
    dummyStainCountersBuffer = CreateStructuredBuffer(
        device, 64u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle dummyStainCounters");
    dummyStainEventBuffer = CreateStructuredBuffer(
        device, 80u, 80u, true, false,
        nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle dummyStainEvents");
    dummyWaveImpulseCounterBuffer = CreateStructuredBuffer(
        device, 16u, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle dummyWaveCounters");
    dummyWaveImpulseBuffer = CreateStructuredBuffer(
        device, 48u, 48u, true, false,
        nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle dummyWaveImpulses");

    {
        std::lock_guard<std::mutex> vfLock(vectorFieldMutex);
        atlasCpu.assign(size_t(VECTOR_FIELD_BRICK_RES) * VECTOR_FIELD_BRICK_RES * VECTOR_FIELD_ATLAS_DEPTH * 4u, 0u);
        atlasDirty = true;
        slotInUse.fill(false);
    }
    pendingPoolReset = true;
    lastSimulatedAabbCount = 0u;

    return particlePoolBuffer != nullptr && particleAabbBuffer != nullptr &&
           shatterCountersBuffer != nullptr &&
           vectorFieldAtlas != nullptr && vectorFieldSampler != nullptr &&
           dummyZeroTexture != nullptr && dummyZeroUintTexture != nullptr &&
           dummyZeroCubeTexture != nullptr &&
           dummySampler != nullptr && dummyTonemappingBuffer != nullptr &&
           dummyStainCountersBuffer != nullptr && dummyStainEventBuffer != nullptr &&
           dummyWaveImpulseCounterBuffer != nullptr && dummyWaveImpulseBuffer != nullptr;
}

uint32_t RhiGpuParticlePass::AllocateVectorFieldSlot(const std::vector<uint16_t> &brickHalfRgba)
{
    std::lock_guard<std::mutex> vfLock(vectorFieldMutex);
    const size_t expected = size_t(VECTOR_FIELD_BRICK_RES) * VECTOR_FIELD_BRICK_RES * VECTOR_FIELD_BRICK_RES * 4u;
    if (brickHalfRgba.size() != expected || atlasCpu.size() < expected * MAX_VECTOR_FIELD_SLOTS)
    {
        return UINT32_MAX;
    }

    for (uint32_t slot = 0u; slot < MAX_VECTOR_FIELD_SLOTS; slot++)
    {
        if (!slotInUse[slot])
        {
            slotInUse[slot] = true;
            std::memcpy(atlasCpu.data() + size_t(slot) * expected, brickHalfRgba.data(), expected * sizeof(uint16_t));
            atlasDirty = true;
            return slot;
        }
    }
    return UINT32_MAX;
}

void RhiGpuParticlePass::FreeVectorFieldSlot(uint32_t slot)
{
    std::lock_guard<std::mutex> vfLock(vectorFieldMutex);
    if (slot < MAX_VECTOR_FIELD_SLOTS)
    {
        slotInUse[slot] = false;
    }
}

void RhiGpuParticlePass::RequestReset()
{
    pendingPoolReset = true;
    pendingStaticAttachInvalidate = false;
    activeSlotLimit = 0u;
    lastSimulatedAabbCount = 0u;
    ringWriteCursor = 0u;
    remainingMaxLifetime = 0.0f;
    remainingLiquidLifetime = 0.0f;
    remainingShatterLifetime = 0.0f;
    remainingStainLifetime = 0.0f;
    ranStainSimThisFrame = false;
    screenHitResetEpoch.fetch_add(1u, std::memory_order_release);
    pendingBloodHits.store(0u, std::memory_order_relaxed);
    pendingAcidHits.store(0u, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lwLock(liquidWaterMutex);
        pendingLiquidWaterEvents.clear();
    }
}

void RhiGpuParticlePass::NotifyStaticGeometryChanged()
{
    if (!pendingPoolReset)
    {
        pendingStaticAttachInvalidate = true;
    }
}

void RhiGpuParticlePass::ConsumeScreenHits(uint32_t &outBloodHits, uint32_t &outAcidHits)
{
    outBloodHits = pendingBloodHits.exchange(0u, std::memory_order_relaxed);
    outAcidHits = pendingAcidHits.exchange(0u, std::memory_order_relaxed);
}

void RhiGpuParticlePass::ConsumeLiquidWaterEvents(std::vector<LiquidWaterEvent> &outEvents)
{
    std::lock_guard<std::mutex> lwLock(liquidWaterMutex);
    outEvents.swap(pendingLiquidWaterEvents);
    pendingLiquidWaterEvents.clear();
}

bool RhiGpuParticlePass::AllocateSlotBuffers(FrameResources &slot, uint32_t frameIndex)
{
    const std::string tag = " frame " + std::to_string(frameIndex);
    slot.spawnParamsBuffer = CreateConstantBuffer(device, 16u, "RhiGpuParticle spawnParams" + tag);
    slot.spawnCmdBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_SPAWN_CMDS_PER_FRAME) * sizeof(ShParticleBurstCmd),
        sizeof(ShParticleBurstCmd), false, false, nvrhi::ResourceStates::ShaderResource,
        "RhiGpuParticle spawnCmds" + tag);
    slot.simParamsBuffer = CreateConstantBuffer(device, sizeof(SimParams), "RhiGpuParticle simParams" + tag);
    slot.indirectArgsBuffer = CreateStructuredBuffer(
        device, sizeof(kInitialIndirectArgs), sizeof(uint32_t), true, true,
        nvrhi::ResourceStates::IndirectArgument, "RhiGpuParticle indirectArgs" + tag);
    slot.renderIndicesBuffer = CreateStructuredBuffer(
        device, uint64_t(maxParticles) * DRAW_BUCKET_COUNT * sizeof(uint32_t), sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::ShaderResource, "RhiGpuParticle renderIndices" + tag);
    slot.mediumVolumesBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_MEDIUM_VOLUMES) * sizeof(ShMediumVolume), sizeof(ShMediumVolume), false, false,
        nvrhi::ResourceStates::ShaderResource, "RhiGpuParticle mediumVolumes" + tag);
    slot.shatterParamsBuffer = CreateConstantBuffer(device, sizeof(ShatterParams), "RhiGpuParticle shatterParams" + tag);
    slot.shatterEventsBuffer = CreateStructuredBuffer(
        device, uint64_t(MAX_SHATTER_EVENTS) * sizeof(ShParticleShatterEvent),
        sizeof(ShParticleShatterEvent), true, false, nvrhi::ResourceStates::UnorderedAccess,
        "RhiGpuParticle shatterEvents" + tag);
    slot.screenHitCounterBuffer = CreateStructuredBuffer(
        device, sizeof(uint32_t) * SCREEN_HIT_BUFFER_UINTS, sizeof(uint32_t), true, false,
        nvrhi::ResourceStates::UnorderedAccess, "RhiGpuParticle screenHitCounters" + tag);
    {
        nvrhi::BufferDesc readbackDesc;
        readbackDesc.byteSize = sizeof(uint32_t) * SCREEN_HIT_BUFFER_UINTS;
        readbackDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
        readbackDesc.debugName = "RhiGpuParticle screenHitReadback" + tag;
        slot.screenHitReadbackBuffer = rhi::createBuffer(device, readbackDesc, readbackDesc.debugName);
    }

    return slot.spawnParamsBuffer != nullptr && slot.spawnCmdBuffer != nullptr &&
           slot.simParamsBuffer != nullptr && slot.indirectArgsBuffer != nullptr &&
           slot.renderIndicesBuffer != nullptr && slot.mediumVolumesBuffer != nullptr &&
           slot.shatterParamsBuffer != nullptr && slot.shatterEventsBuffer != nullptr &&
           slot.screenHitCounterBuffer != nullptr && slot.screenHitReadbackBuffer != nullptr;
}

bool RhiGpuParticlePass::CreateSlotBindingSets(FrameResources &slot)
{
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, slot.spawnParamsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, slot.spawnCmdBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, particlePoolBuffer));
        slot.spawnSet = device->createBindingSet(d, spawnLayout);
    }
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, slot.shatterParamsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, slot.shatterEventsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, shatterCountersBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, particlePoolBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, slot.indirectArgsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, slot.renderIndicesBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(6, particleAabbBuffer));
        slot.shatterSet = device->createBindingSet(d, shatterLayout);
    }
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, particlePoolBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, slot.renderIndicesBuffer));
        d.addItem(nvrhi::BindingSetItem::PushConstants(0, sizeof(DrawPush)));
        slot.drawSet = device->createBindingSet(d, drawSetLayout);
    }

    return slot.spawnSet != nullptr && slot.shatterSet != nullptr && slot.drawSet != nullptr;
}

bool RhiGpuParticlePass::EnsureFrameBuffers(FrameResources &slot, uint32_t frameIndex)
{
    if (slot.spawnSet != nullptr && slot.shatterSet != nullptr && slot.drawSet != nullptr)
    {
        return true;
    }

    return AllocateSlotBuffers(slot, frameIndex) && CreateSlotBindingSets(slot);
}

bool RhiGpuParticlePass::EnsureSimMainSet(FrameResources &slot, const SimInputs &inputs)
{
    nvrhi::IBuffer *stainCountersBuf =
        inputs.pStainCountersBuffer != nullptr ? inputs.pStainCountersBuffer : dummyStainCountersBuffer.Get();
    nvrhi::IBuffer *stainEventsBuf =
        inputs.pStainEventBuffer != nullptr ? inputs.pStainEventBuffer : dummyStainEventBuffer.Get();
    nvrhi::IBuffer *waveCountersBuf =
        inputs.pWaveImpulseCounterBuffer != nullptr
            ? inputs.pWaveImpulseCounterBuffer
            : dummyWaveImpulseCounterBuffer.Get();
    nvrhi::IBuffer *waveImpulsesBuf =
        inputs.pWaveImpulseBuffer != nullptr
            ? inputs.pWaveImpulseBuffer
            : dummyWaveImpulseBuffer.Get();
    if (slot.simSet == nullptr || slot.simStainCountersRef != stainCountersBuf ||
        slot.simStainEventRef != stainEventsBuf || slot.simWaveCountersRef != waveCountersBuf ||
        slot.simWaveImpulsesRef != waveImpulsesBuf)
    {
        if (slot.simSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.simSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, slot.simParamsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, particlePoolBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, slot.indirectArgsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, slot.renderIndicesBuffer));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(4, vectorFieldAtlas));
        d.addItem(nvrhi::BindingSetItem::Sampler(5, vectorFieldSampler));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, slot.mediumVolumesBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(7, slot.shatterEventsBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(8, shatterCountersBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(9, stainCountersBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(10, stainEventsBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(11, slot.screenHitCounterBuffer));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(12, waveCountersBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(13, waveImpulsesBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(14, particleAabbBuffer));
        slot.simSet = device->createBindingSet(d, simLayout);
        slot.simStainCountersRef = stainCountersBuf;
        slot.simStainEventRef = stainEventsBuf;
        slot.simWaveCountersRef = waveCountersBuf;
        slot.simWaveImpulsesRef = waveImpulsesBuf;
    }
    return slot.simSet != nullptr;
}

bool RhiGpuParticlePass::EnsureSimVertexDataSet(FrameResources &slot, const SimInputs &inputs)
{
    if (slot.simVertexDataSet == nullptr || !VertexDataMatches(inputs.vertexData, slot.vertexDataRefs))
    {
        if (slot.simVertexDataSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.simVertexDataSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_VERTEX_BUFFER_STATIC, inputs.vertexData.staticVertices));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_VERTEX_BUFFER_DYNAMIC, inputs.vertexData.dynamicVertices));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_INDEX_BUFFER_STATIC, inputs.vertexData.staticIndices));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_INDEX_BUFFER_DYNAMIC, inputs.vertexData.dynamicIndices));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_GEOMETRY_INSTANCES, inputs.vertexData.geometryInstances));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_GEOMETRY_INSTANCES_MATCH_PREV, inputs.vertexData.geometryInstancesMatchPrev));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_PREV_POSITIONS_BUFFER_DYNAMIC, inputs.vertexData.previousDynamicVertices));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_PREV_INDEX_BUFFER_DYNAMIC, inputs.vertexData.previousDynamicIndices));
        slot.simVertexDataSet = device->createBindingSet(d, simVertexDataLayout);
        slot.vertexDataRefs[0] = inputs.vertexData.staticVertices;
        slot.vertexDataRefs[1] = inputs.vertexData.dynamicVertices;
        slot.vertexDataRefs[2] = inputs.vertexData.staticIndices;
        slot.vertexDataRefs[3] = inputs.vertexData.dynamicIndices;
        slot.vertexDataRefs[4] = inputs.vertexData.geometryInstances;
        slot.vertexDataRefs[5] = inputs.vertexData.geometryInstancesMatchPrev;
        slot.vertexDataRefs[6] = inputs.vertexData.previousDynamicVertices;
        slot.vertexDataRefs[7] = inputs.vertexData.previousDynamicIndices;
    }
    return slot.simVertexDataSet != nullptr;
}

bool RhiGpuParticlePass::EnsureSimBindingSets(FrameResources &slot, const SimInputs &inputs)
{
    if (!EnsureSimMainSet(slot, inputs) || !EnsureSimVertexDataSet(slot, inputs))
    {
        return false;
    }
    if (slot.simUniformSet == nullptr || slot.simUniformRef != inputs.pUniformBuffer)
    {
        if (slot.simUniformSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.simUniformSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, inputs.pUniformBuffer));
        slot.simUniformSet = device->createBindingSet(d, simUniformLayout);
        slot.simUniformRef = inputs.pUniformBuffer;
    }

    if (slot.simTlasSet == nullptr || slot.simTlasRef != inputs.pTopLevel)
    {
        if (slot.simTlasSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.simTlasSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, inputs.pTopLevel));
        slot.simTlasSet = device->createBindingSet(d, simTlasLayout);
        slot.simTlasRef = inputs.pTopLevel;
    }

    return slot.simUniformSet != nullptr && slot.simTlasSet != nullptr;
}

bool RhiGpuParticlePass::EnsureDrawUniformAndTlasSets(FrameResources &slot, const RenderInputs &inputs)
{
    if (slot.drawUniformSet == nullptr || slot.drawUniformRef != inputs.pUniformBuffer)
    {
        if (slot.drawUniformSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.drawUniformSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, inputs.pUniformBuffer));
        slot.drawUniformSet = device->createBindingSet(d, drawUniformLayout);
        slot.drawUniformRef = inputs.pUniformBuffer;
    }

    if (slot.drawTlasSet == nullptr || slot.drawTlasRef != inputs.pTopLevel)
    {
        if (slot.drawTlasSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.drawTlasSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, inputs.pTopLevel));
        slot.drawTlasSet = device->createBindingSet(d, drawTlasLayout);
        slot.drawTlasRef = inputs.pTopLevel;
    }

    return slot.drawUniformSet != nullptr && slot.drawTlasSet != nullptr;
}

bool RhiGpuParticlePass::EnsureDrawTonemappingSet(FrameResources &slot, const RenderInputs &inputs)
{
    nvrhi::IBuffer *tmBuf = inputs.pTonemappingBuffer != nullptr
                                ? inputs.pTonemappingBuffer
                                : dummyTonemappingBuffer.Get();
    if (slot.drawTonemappingSet == nullptr || slot.drawTonemappingRef != tmBuf)
    {
        if (slot.drawTonemappingSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(slot.drawTonemappingSet);
        }
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tmBuf));
        slot.drawTonemappingSet = device->createBindingSet(d, drawTonemappingLayout);
        slot.drawTonemappingRef = tmBuf;
    }

    return slot.drawTonemappingSet != nullptr;
}

namespace
{

template <typename T>
T *SelectOrFallback(T *ptr, T *fallback)
{
    return ptr != nullptr ? ptr : fallback;
}

} // namespace

bool RhiGpuParticlePass::EnsureDrawFramebuffersSet(FrameResources &slot, const RenderInputs &inputs)
{
    nvrhi::ITexture *depthWorldTex = SelectOrFallback(inputs.pDepthWorldTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *shTex = SelectOrFallback(inputs.pPingLfShTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *cocgTex = SelectOrFallback(inputs.pPingLfCocgTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *pongHfTex = SelectOrFallback(inputs.pPongHfTexture, dummyZeroUintTexture.Get());
    nvrhi::ITexture *glassFilterTex = SelectOrFallback(inputs.pQ2GlassFilterTexture, dummyZeroTexture.Get());
    const std::array<const void *, 5> nextRefs = {
        depthWorldTex, shTex, cocgTex, pongHfTex, glassFilterTex,
    };
    const std::array<const void *, 5> cachedRefs = {
        slot.depthWorldRef, slot.pingLfShRef, slot.pingLfCocgRef, slot.pongHfRef, slot.drawQ2GlassFilterRef,
    };
    if (slot.drawFramebuffersSet != nullptr && nextRefs == cachedRefs)
    {
        return true;
    }

    RetireSlotHandle(frameContext, slot.drawFramebuffersSet);
    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_DEPTH_WORLD, depthWorldTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H, shTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, cocgTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F, pongHfTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_Q2_GLASS_FILTER, glassFilterTex));
    d.addItem(nvrhi::BindingSetItem::Sampler(FB_IMAGE_INDEX_DEPTH_WORLD, dummySampler));
    d.addItem(nvrhi::BindingSetItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H, dummySampler));
    d.addItem(nvrhi::BindingSetItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, dummySampler));
    d.addItem(nvrhi::BindingSetItem::Sampler(FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F, dummySampler));
    d.addItem(nvrhi::BindingSetItem::Sampler(FB_IMAGE_INDEX_Q2_GLASS_FILTER, dummySampler));
    slot.drawFramebuffersSet = device->createBindingSet(d, drawFramebuffersLayout);
    slot.depthWorldRef = depthWorldTex;
    slot.pingLfShRef = shTex;
    slot.pingLfCocgRef = cocgTex;
    slot.pongHfRef = pongHfTex;
    slot.drawQ2GlassFilterRef = glassFilterTex;
    return slot.drawFramebuffersSet != nullptr;
}

bool RhiGpuParticlePass::EnsureDrawGiSet(FrameResources &slot, const RenderInputs &inputs)
{
    nvrhi::ITexture *giDiffTex = SelectOrFallback(inputs.pGiDiffuseTexture, dummyZeroUintTexture.Get());
    nvrhi::ITexture *ssdoTex = SelectOrFallback(inputs.pSsdoTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *preFinalTex = SelectOrFallback(inputs.pPreFinalTexture, dummyZeroTexture.Get());
    if (slot.drawGiSet != nullptr && slot.drawGiDiffuseRef == giDiffTex &&
        slot.drawSsdoRef == ssdoTex && slot.drawPreFinalRef == preFinalTex)
    {
        return true;
    }

    RetireSlotHandle(frameContext, slot.drawGiSet);
    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, giDiffTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, ssdoTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, preFinalTex));
    slot.drawGiSet = device->createBindingSet(d, drawGiLayout);
    slot.drawGiDiffuseRef = giDiffTex;
    slot.drawSsdoRef = ssdoTex;
    slot.drawPreFinalRef = preFinalTex;
    return slot.drawGiSet != nullptr;
}

bool RhiGpuParticlePass::EnsureDrawBindingSets(FrameResources &slot, const RenderInputs &inputs)
{
    return EnsureDrawUniformAndTlasSets(slot, inputs) &&
           EnsureDrawTonemappingSet(slot, inputs) &&
           EnsureDrawFramebuffersSet(slot, inputs) &&
           EnsureDrawGiSet(slot, inputs);
}

void RhiGpuParticlePass::BuildSpawnCommands(const SpawnSubmission *pSpawns, uint32_t spawnCount,
                                            std::vector<ShParticleBurstCmd> &outCmds, uint32_t &outTotalSpawn)
{
    outCmds.clear();
    outTotalSpawn = 0u;
    if (pSpawns == nullptr || spawnCount == 0u)
    {
        return;
    }

    const uint32_t cappedCmds = std::min(spawnCount, MAX_SPAWN_CMDS_PER_FRAME);
    outCmds.reserve(cappedCmds);

    for (uint32_t i = 0u; i < cappedCmds; i++)
    {
        const QrParticleBurstInfo &b = pSpawns[i].burst;
        if (b.count == 0u || outTotalSpawn >= primaryPoolCapacity)
        {
            continue;
        }

        const uint32_t count = std::min(b.count, primaryPoolCapacity - outTotalSpawn);
        ShParticleBurstCmd cmd = {};
        cmd.spawnRange[0] = outTotalSpawn;
        cmd.spawnRange[1] = outTotalSpawn + count;
        cmd.spawnRange[2] = (uint32_t(b.renderMode) & 0xFFu) | ((b.flags & 0xFFFFFu) << 8u);
        cmd.spawnRange[3] = pSpawns[i].textureIndex;
        cmd.originAndJitter[0] = b.origin.data[0];
        cmd.originAndJitter[1] = b.origin.data[1];
        cmd.originAndJitter[2] = b.origin.data[2];
        cmd.originAndJitter[3] = std::max(b.originJitterRadius, 0.0f);
        cmd.dirAndCone[0] = b.direction.data[0];
        cmd.dirAndCone[1] = b.direction.data[1];
        cmd.dirAndCone[2] = b.direction.data[2];
        cmd.dirAndCone[3] = std::max(b.coneHalfAngleRadians, 0.0f);
        cmd.speedAndSize[0] = std::max(b.speedMin, 0.0f);
        cmd.speedAndSize[1] = std::max(b.speedMax, cmd.speedAndSize[0]);
        cmd.speedAndSize[2] = std::max(b.sizeStartMin, 0.001f);
        cmd.speedAndSize[3] = std::max(b.sizeStartMax, cmd.speedAndSize[2]);
        cmd.lifeAndScale[0] = std::max(b.lifetimeMin, 0.01f);
        cmd.lifeAndScale[1] = std::max(b.lifetimeMax, cmd.lifeAndScale[0]);
        cmd.lifeAndScale[2] = std::max(b.sizeEndScale, 0.0f);
        cmd.lifeAndScale[3] = std::max(b.velocityStretch, 0.0f);
        cmd.physics[0] = b.gravityScale;
        cmd.physics[1] = std::max(b.drag, 0.0f);
        cmd.physics[2] = std::clamp(b.restitution, 0.0f, 1.0f);
        cmd.physics[3] = std::clamp(b.friction, 0.0f, 1.0f);
        std::memcpy(cmd.colorStart, b.colorStart.data, sizeof(cmd.colorStart));
        std::memcpy(cmd.colorEnd, b.colorEnd.data, sizeof(cmd.colorEnd));
        cmd.emissionSpinClusterSeed[0] = std::max(b.emission, 0.0f);
        cmd.emissionSpinClusterSeed[1] = b.spinSpeed;
        cmd.emissionSpinClusterSeed[2] = std::bit_cast<float>(b.cluster);
        cmd.emissionSpinClusterSeed[3] = std::bit_cast<float>(frameSeedCounter++);
        QrParticleMediumResponse medResp = b.mediumResponse;
        ApplyBubbleMediumDefaults(b, medResp, cmd.physics[0]);
        PackMediumResponse(medResp, cmd.mediumResponse);
        cmd.spawnBoxAndPad[0] = std::max(b.spawnBoxHalfExtents.data[0], 0.0f);
        cmd.spawnBoxAndPad[1] = std::max(b.spawnBoxHalfExtents.data[1], 0.0f);
        cmd.spawnBoxAndPad[2] = std::max(b.spawnBoxHalfExtents.data[2], 0.0f);
        cmd.spawnBoxAndPad[3] = 0.0f;
        PackParticleStainConfig(b, cmd.stainConfig);
        PackScreenAndCoreFlags(b, cmd.stainConfig);
        outTotalSpawn += count;
        UpdateBurstRemainingLifetimes(
            b, cmd.lifeAndScale[1],
            remainingMaxLifetime, remainingLiquidLifetime,
            remainingStainLifetime, remainingShatterLifetime);
        outCmds.push_back(cmd);
    }
}

void RhiGpuParticlePass::BuildSimParams(const SimInputs &inputs, uint32_t activeLimit, SimParams &outParams) const
{
    outParams = {};
    outParams.worldUpAndDt[0] = inputs.worldUp[0];
    outParams.worldUpAndDt[1] = inputs.worldUp[1];
    outParams.worldUpAndDt[2] = inputs.worldUp[2];
    outParams.worldUpAndDt[3] = std::clamp(inputs.dt, 0.0f, 0.1f);

    const uint32_t volumeCount = inputs.pVolumes != nullptr
        ? std::min(inputs.volumeCount, MAX_VECTOR_FIELD_SLOTS)
        : 0u;
    const uint32_t mediumCount = inputs.pMediumVolumes != nullptr
        ? std::min(inputs.mediumVolumeCount, MAX_MEDIUM_VOLUMES)
        : 0u;
    outParams.counts[0] = maxParticles;
    outParams.counts[1] = activeLimit;
    outParams.counts[2] = (volumeCount & 0xFFFFu) | ((mediumCount & 0xFFFFu) << 16u);
    uint32_t simFlags = inputs.enableCollision ? SIM_FLAG_ENABLE_COLLISION : 0u;
    if (pendingStaticAttachInvalidate)
    {
        simFlags |= SIM_FLAG_INVALIDATE_STATIC_ATTACH;
    }
    if (inputs.pWaveImpulseCounterBuffer != nullptr && inputs.pWaveImpulseBuffer != nullptr)
    {
        simFlags |= SIM_FLAG_LIQUID_WAVES;
    }
    outParams.counts[3] = simFlags;

    outParams.timeAndGravity[0] = inputs.time;
    outParams.timeAndGravity[1] = 9.81f;
    outParams.timeAndGravity[2] = 0.22f;
    outParams.timeAndGravity[3] =
        (inputs.pStainCountersBuffer != nullptr && inputs.pStainEventBuffer != nullptr) ? 1.0f : 0.0f;

    const bool shatterActive = remainingShatterLifetime > 0.0f && shatterPoolCapacity > 0u;
    outParams.shatterInfo[0] = primaryPoolCapacity;
    outParams.shatterInfo[1] = shatterPoolCapacity;
    outParams.shatterInfo[2] = shatterActive ? MAX_SHATTER_EVENTS : 0u;
    outParams.shatterInfo[3] = activeLimit + (shatterActive ? shatterPoolCapacity : 0u);

    for (uint32_t i = 0u; i < volumeCount; i++)
    {
        const VolumeSubmission &sub = inputs.pVolumes[i];
        const QrVectorFieldVolume &v = sub.volume;
        ShVectorFieldVolume &dst = outParams.volumes[i];

        float inv[3][4] = {};
        float rot[3][3] = {};
        float center[3] = {};
        InvertAffine3x4(v.worldFromLocal, inv, rot, center);

        std::memcpy(dst.worldToLocalRow0, inv[0], sizeof(float) * 4);
        std::memcpy(dst.worldToLocalRow1, inv[1], sizeof(float) * 4);
        std::memcpy(dst.worldToLocalRow2, inv[2], sizeof(float) * 4);
        dst.localToWorldRotRow0[0] = rot[0][0];
        dst.localToWorldRotRow0[1] = rot[0][1];
        dst.localToWorldRotRow0[2] = rot[0][2];
        dst.localToWorldRotRow0[3] = center[0];
        dst.localToWorldRotRow1[0] = rot[1][0];
        dst.localToWorldRotRow1[1] = rot[1][1];
        dst.localToWorldRotRow1[2] = rot[1][2];
        dst.localToWorldRotRow1[3] = center[1];
        dst.localToWorldRotRow2[0] = rot[2][0];
        dst.localToWorldRotRow2[1] = rot[2][1];
        dst.localToWorldRotRow2[2] = rot[2][2];
        dst.localToWorldRotRow2[3] = center[2];
        dst.params0[0] = v.intensity;
        dst.params0[1] = v.maxSpeed;
        dst.params0[2] = std::clamp(v.tightness, 0.0f, 1.0f);
        dst.params0[3] = std::clamp(v.edgeFalloff, 0.0f, 1.0f);
        dst.params1[0] = v.curlFrequency;
        dst.params1[1] = v.curlScrollSpeed;
        dst.params1[2] = float(uint32_t(v.kind));
        dst.params1[3] = float(sub.atlasSlot);
        dst.axisAndPad[0] = v.axis.data[0];
        dst.axisAndPad[1] = v.axis.data[1];
        dst.axisAndPad[2] = v.axis.data[2];
        dst.axisAndPad[3] = 0.0f;
    }
}

void RhiGpuParticlePass::BuildMediumVolumes(const QrMediumVolume *pVolumes, uint32_t count,
                                            std::vector<ShMediumVolume> &outGpu)
{
    outGpu.clear();
    if (pVolumes == nullptr || count == 0u)
    {
        return;
    }
    const uint32_t capped = std::min(count, MAX_MEDIUM_VOLUMES);
    outGpu.resize(capped);
    for (uint32_t i = 0u; i < capped; i++)
    {
        const QrMediumVolume &v = pVolumes[i];
        ShMediumVolume &dst = outGpu[i];

        float inv[3][4] = {};
        float rot[3][3] = {};
        float center[3] = {};
        InvertAffine3x4(v.worldFromLocal, inv, rot, center);
        std::memcpy(dst.worldToLocalRow0, inv[0], sizeof(float) * 4);
        std::memcpy(dst.worldToLocalRow1, inv[1], sizeof(float) * 4);
        std::memcpy(dst.worldToLocalRow2, inv[2], sizeof(float) * 4);

        const uint32_t kindIdx = uint32_t(v.kind) < 5u ? uint32_t(v.kind) : uint32_t(QR_PARTICLE_MEDIUM_CUSTOM);
        const MediumKindDefaults &def = kMediumKindDefaults[kindIdx];

        dst.flowAndTurb[0] = std::isfinite(v.flowVelocity.data[0]) ? v.flowVelocity.data[0] : 0.0f;
        dst.flowAndTurb[1] = std::isfinite(v.flowVelocity.data[1]) ? v.flowVelocity.data[1] : 0.0f;
        dst.flowAndTurb[2] = std::isfinite(v.flowVelocity.data[2]) ? v.flowVelocity.data[2] : 0.0f;
        dst.flowAndTurb[3] = ResolveMediumScalar(v.turbulenceStrength, def.turbStr);

        dst.physParams[0] = ResolveMediumScalar(v.density, def.density);
        dst.physParams[1] = ResolveMediumScalar(v.viscosity, def.viscosity);
        dst.physParams[2] = ResolveMediumGravityMultiplier(v);
        dst.physParams[3] = ResolveMediumScalar(v.turbulenceFrequency, def.turbFreq);

        dst.decayAndMeta[0] = ResolveMediumScalar(v.quenchStrength, def.quench);
        dst.decayAndMeta[1] = ResolveMediumScalar(v.hazardStrength, def.hazard);
        dst.decayAndMeta[2] = std::bit_cast<float>(v.priority);

        const bool passThrough = ((v.flags & QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT) != 0u) ||
                                 (def.passThrough && (v.flags & QR_MEDIUM_VOLUME_SOLID_SURFACE_BIT) == 0u);
        const uint32_t packedKindAndFlags = (kindIdx & 0xFu) | (passThrough ? (1u << 8u) : 0u);
        dst.decayAndMeta[3] = std::bit_cast<float>(packedKindAndFlags);
    }
}

void RhiGpuParticlePass::UploadDirtyAtlas(nvrhi::ICommandList *pCommandList)
{
    std::lock_guard<std::mutex> vfLock(vectorFieldMutex);
    if (!atlasDirty || vectorFieldAtlas == nullptr || atlasCpu.empty())
    {
        return;
    }
    const size_t rowPitch = size_t(VECTOR_FIELD_BRICK_RES) * 8u;
    const size_t depthPitch = rowPitch * VECTOR_FIELD_BRICK_RES;
    pCommandList->writeTexture(vectorFieldAtlas, 0u, 0u, atlasCpu.data(), rowPitch, depthPitch);
    atlasDirty = false;
}

void RhiGpuParticlePass::ResetPoolIfPending(nvrhi::ICommandList *pCommandList)
{
    if (!pendingPoolReset)
    {
        return;
    }
    pCommandList->clearBufferUInt(particlePoolBuffer, 0u);
    pCommandList->clearBufferUInt(particleAabbBuffer, 0x7FC00000u);
    const uint32_t kZeroCounters[2] = { 0u, 0u };
    pCommandList->writeBuffer(shatterCountersBuffer, kZeroCounters, sizeof(kZeroCounters), 0u);
    pCommandList->clearBufferUInt(dummyStainCountersBuffer, 0u);
    pCommandList->clearBufferUInt(dummyStainEventBuffer, 0u);
    const uint16_t kZeroHalf[4] = {};
    pCommandList->writeTexture(dummyZeroTexture, 0u, 0u, kZeroHalf, sizeof(kZeroHalf));
    const uint32_t kZeroUint = 0u;
    pCommandList->writeTexture(dummyZeroUintTexture, 0u, 0u, &kZeroUint, sizeof(kZeroUint));
    const std::vector<uint8_t> kZeroTm(sizeof(ShTonemapping), 0u);
    pCommandList->writeBuffer(dummyTonemappingBuffer, kZeroTm.data(), kZeroTm.size());
    ringWriteCursor = 0u;
    activeSlotLimit = 0u;
    lastSimulatedAabbCount = 0u;
    remainingMaxLifetime = 0.0f;
    remainingLiquidLifetime = 0.0f;
    remainingShatterLifetime = 0.0f;
    remainingStainLifetime = 0.0f;
    pendingPoolReset = false;
    pendingStaticAttachInvalidate = false;
}

void RhiGpuParticlePass::DispatchSpawnBatch(nvrhi::ICommandList *pCommandList,
                                              FrameResources &slot,
                                              const std::vector<ShParticleBurstCmd> &cmds,
                                              uint32_t totalSpawn)
{
    if (totalSpawn == 0u)
    {
        return;
    }

    const uint32_t spawnHeader[4] = {
        totalSpawn,
        static_cast<uint32_t>(cmds.size()),
        ringWriteCursor,
        primaryPoolCapacity,
    };
    pCommandList->writeBuffer(slot.spawnParamsBuffer, spawnHeader, sizeof(spawnHeader));
    pCommandList->writeBuffer(slot.spawnCmdBuffer, cmds.data(), cmds.size() * sizeof(ShParticleBurstCmd));

    nvrhi::ComputeState cs;
    cs.pipeline = spawnPipeline;
    cs.addBindingSet(slot.spawnSet);
    cs.addBindingSet(slot.simUniformSet);
    cs.addBindingSet(slot.simTlasSet);
    cs.addBindingSet(slot.simVertexDataSet);
    cs.addBindingSet(textureTable->GetTable());
    pCommandList->setComputeState(cs);
    pCommandList->dispatch((totalSpawn + 63u) / 64u, 1u, 1u);

    ringWriteCursor = (ringWriteCursor + totalSpawn) % primaryPoolCapacity;
    activeSlotLimit = std::min(primaryPoolCapacity, activeSlotLimit + totalSpawn);
}

void RhiGpuParticlePass::DispatchSimulation(nvrhi::ICommandList *pCommandList, FrameResources &slot,
                                              const SimInputs &inputs)
{
    if (activeSlotLimit == 0u)
    {
        return;
    }
    ranStainSimThisFrame = (remainingStainLifetime > 0.0f) &&
                           (inputs.pStainCountersBuffer != nullptr && inputs.pStainEventBuffer != nullptr);
    const uint32_t mediumCount = inputs.pMediumVolumes != nullptr
        ? std::min(inputs.mediumVolumeCount, MAX_MEDIUM_VOLUMES)
        : 0u;
    if (mediumCount > 0u)
    {
        std::vector<ShMediumVolume> gpuMedia;
        BuildMediumVolumes(inputs.pMediumVolumes, mediumCount, gpuMedia);
        pCommandList->writeBuffer(slot.mediumVolumesBuffer, gpuMedia.data(),
                                  gpuMedia.size() * sizeof(ShMediumVolume));
    }

    const bool shatterActive = remainingShatterLifetime > 0.0f && shatterPoolCapacity > 0u;
    if (shatterActive)
    {
        const uint32_t zeroCount = 0u;
        pCommandList->writeBuffer(shatterCountersBuffer, &zeroCount, sizeof(zeroCount), 0u);
    }

    const uint32_t kZeroScreenHits[4] = { 0u, 0u, 0u, 0u };
    pCommandList->writeBuffer(slot.screenHitCounterBuffer, kZeroScreenHits, sizeof(kZeroScreenHits), 0u);

    SimParams simParams = {};
    BuildSimParams(inputs, activeSlotLimit, simParams);
    pCommandList->writeBuffer(slot.simParamsBuffer, &simParams, sizeof(simParams));

    nvrhi::ComputeState cs;
    cs.pipeline = simPipeline;
    cs.addBindingSet(slot.simSet);
    cs.addBindingSet(slot.simUniformSet);
    cs.addBindingSet(slot.simTlasSet);
    cs.addBindingSet(slot.simVertexDataSet);
    pCommandList->setComputeState(cs);
    pCommandList->dispatch((simParams.shatterInfo[3] + 63u) / 64u, 1u, 1u);
    pendingStaticAttachInvalidate = false;

    pCommandList->copyBuffer(slot.screenHitReadbackBuffer, 0u, slot.screenHitCounterBuffer, 0u,
                             sizeof(uint32_t) * SCREEN_HIT_BUFFER_UINTS);
    slot.screenHitReadbackValid = true;
    slot.screenHitEpoch = screenHitResetEpoch.load(std::memory_order_acquire);

    if (shatterActive && shatterPipeline != nullptr)
    {
        ShatterParams sp = {};
        sp.worldUpAndPad[0] = inputs.worldUp[0];
        sp.worldUpAndPad[1] = inputs.worldUp[1];
        sp.worldUpAndPad[2] = inputs.worldUp[2];
        sp.shatterRange[0] = primaryPoolCapacity;
        sp.shatterRange[1] = shatterPoolCapacity;
        sp.shatterRange[2] = MAX_SHATTER_EVENTS;
        sp.shatterRange[3] = maxParticles;
        sp.cameraPosAndPad[0] = inputs.cameraPos[0];
        sp.cameraPosAndPad[1] = inputs.cameraPos[1];
        sp.cameraPosAndPad[2] = inputs.cameraPos[2];
        sp.cameraPosAndPad[3] = 0.0f;
        pCommandList->writeBuffer(slot.shatterParamsBuffer, &sp, sizeof(sp));

        nvrhi::ComputeState shCs;
        shCs.pipeline = shatterPipeline;
        shCs.addBindingSet(slot.shatterSet);
        pCommandList->setComputeState(shCs);
        pCommandList->dispatch((MAX_SHATTER_EVENTS * 2u + 63u) / 64u, 1u, 1u);
    }

    lastSimulatedAabbCount = shatterActive ? maxParticles : activeSlotLimit;
}

void RhiGpuParticlePass::ConsumePendingScreenHitReadback(FrameResources &slot)
{
    if (!slot.screenHitReadbackValid)
    {
        return;
    }

    if (slot.screenHitEpoch == screenHitResetEpoch.load(std::memory_order_acquire) &&
        slot.screenHitReadbackBuffer != nullptr)
    {
        const void *mapped = device->mapBuffer(slot.screenHitReadbackBuffer, nvrhi::CpuAccessMode::Read);
        if (mapped != nullptr)
        {
            uint32_t words[SCREEN_HIT_BUFFER_UINTS] = {};
            std::memcpy(words, mapped, sizeof(words));
            device->unmapBuffer(slot.screenHitReadbackBuffer);
            pendingBloodHits.fetch_add(words[0], std::memory_order_relaxed);
            pendingAcidHits.fetch_add(words[1], std::memory_order_relaxed);

            const uint32_t lwCount = std::min(words[2], MAX_LIQUID_WATER_EVENTS);
            if (lwCount > 0u)
            {
                std::lock_guard<std::mutex> lwLock(liquidWaterMutex);
                for (uint32_t i = 0u; i < lwCount; i++)
                {
                    const uint32_t base = 4u + i * 4u;
                    const float px = std::bit_cast<float>(words[base + 0u]);
                    const float py = std::bit_cast<float>(words[base + 1u]);
                    const float pz = std::bit_cast<float>(words[base + 2u]);
                    const uint32_t packed = words[base + 3u];
                    const uint32_t kind = packed & 0x3u;
                    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz) || kind == 0u)
                    {
                        continue;
                    }
                    LiquidWaterEvent ev;
                    ev.kind = kind;
                    ev.position[0] = px;
                    ev.position[1] = py;
                    ev.position[2] = pz;
                    ev.size = HalfBitsToFloat(static_cast<uint16_t>(packed >> 16u));
                    ev.tint[0] = static_cast<float>((packed >> 4u) & 0x3Fu) / 63.0f;
                    ev.tint[1] = static_cast<float>((packed >> 10u) & 0x3Fu) / 63.0f;
                    pendingLiquidWaterEvents.push_back(ev);
                }
            }
        }
    }
    slot.screenHitReadbackValid = false;
}

bool RhiGpuParticlePass::Simulate(nvrhi::ICommandList *pCommandList, const SimInputs &inputs)
{
    ranStainSimThisFrame = false;
    lastSimulatedAabbCount = 0u;
    if (!created || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        inputs.pUniformBuffer == nullptr || inputs.pTopLevel == nullptr ||
        !VertexDataReady(inputs.vertexData))
    {
        return false;
    }

    FrameResources &slot = frameSlots[inputs.frameIndex];
    if (!EnsureFrameBuffers(slot, inputs.frameIndex) || !EnsureSimBindingSets(slot, inputs))
    {
        return false;
    }

    ConsumePendingScreenHitReadback(slot);
    ResetPoolIfPending(pCommandList);

    UploadDirtyAtlas(pCommandList);

    std::vector<ShParticleBurstCmd> cmds;
    uint32_t totalSpawn = 0u;
    BuildSpawnCommands(inputs.pSpawns, inputs.spawnCount, cmds, totalSpawn);

    if (totalSpawn == 0u && activeSlotLimit == 0u)
    {
        pendingStaticAttachInvalidate = false;
        return true;
    }

    pCommandList->writeBuffer(slot.indirectArgsBuffer, kInitialIndirectArgs, sizeof(kInitialIndirectArgs));
    DispatchSpawnBatch(pCommandList, slot, cmds, totalSpawn);
    DispatchSimulation(pCommandList, slot, inputs);

    const float clampedDt = std::clamp(inputs.dt, 0.0f, 0.1f);
    remainingMaxLifetime = std::max(0.0f, remainingMaxLifetime - clampedDt);
    remainingLiquidLifetime = std::max(0.0f, remainingLiquidLifetime - clampedDt);
    remainingShatterLifetime = std::max(0.0f, remainingShatterLifetime - clampedDt);
    remainingStainLifetime = std::max(0.0f, remainingStainLifetime - clampedDt);
    if (remainingMaxLifetime <= 0.0f)
    {
        activeSlotLimit = 0u;
        lastSimulatedAabbCount = 0u;
        ringWriteCursor = 0u;
        remainingLiquidLifetime = 0.0f;
        remainingShatterLifetime = 0.0f;
        remainingStainLifetime = 0.0f;
        pendingPoolReset = true;
    }
    return true;
}

bool RhiGpuParticlePass::CreateFluidPipelines(nvrhi::Format color0Format, nvrhi::Format color1Format)
{
    RetireSlotHandle(frameContext, fluidFieldPipeline);
    RetireSlotHandle(frameContext, fluidResolvePipeline);

    if (fluidFieldVertShader == nullptr || fluidFieldFragShader == nullptr ||
        fullscreenQuadVertShader == nullptr || fluidResolveFragShader == nullptr ||
        fluidResolveLayout == nullptr || fluidVertexDataLayout == nullptr ||
        drawTlasLayout == nullptr || textureTable == nullptr || textureTable->GetLayout() == nullptr)
    {
        return true;
    }

    nvrhi::BlendState::RenderTarget addTarget;
    addTarget.setBlendEnable(true)
        .setSrcBlend(nvrhi::BlendFactor::One)
        .setDestBlend(nvrhi::BlendFactor::One)
        .setBlendOp(nvrhi::BlendOp::Add)
        .setSrcBlendAlpha(nvrhi::BlendFactor::One)
        .setDestBlendAlpha(nvrhi::BlendFactor::One)
        .setBlendOpAlpha(nvrhi::BlendOp::Add)
        .setColorWriteMask(nvrhi::ColorMask::All);

    nvrhi::GraphicsPipelineDesc fieldDesc;
    fieldDesc.setVertexShader(fluidFieldVertShader);
    fieldDesc.setPixelShader(fluidFieldFragShader);
    fieldDesc.primType = nvrhi::PrimitiveType::TriangleList;
    fieldDesc.renderState.rasterState.setFillSolid().setCullMode(nvrhi::RasterCullMode::None)
        .setFrontCounterClockwise(true).setDepthClipEnable(true);
    fieldDesc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false)
        .setDepthFunc(nvrhi::ComparisonFunc::LessOrEqual).setStencilEnable(false);
    fieldDesc.renderState.blendState.setRenderTarget(0, addTarget)
        .setRenderTarget(1, addTarget)
        .setRenderTarget(2, addTarget)
        .setRenderTarget(3, addTarget);
    fieldDesc.addBindingLayout(textureTable->GetLayout());
    fieldDesc.addBindingLayout(drawSetLayout);
    fieldDesc.addBindingLayout(drawUniformLayout);
    fieldDesc.addBindingLayout(drawTlasLayout);
    fieldDesc.addBindingLayout(borrowedLightLayout);
    fieldDesc.addBindingLayout(borrowedRayStatsLayout);
    fieldDesc.addBindingLayout(drawFramebuffersLayout);

    nvrhi::FramebufferInfo fieldFbInfo;
    fieldFbInfo.addColorFormat(nvrhi::Format::RGBA16_FLOAT);
    fieldFbInfo.addColorFormat(nvrhi::Format::RGBA16_FLOAT);
    fieldFbInfo.addColorFormat(nvrhi::Format::RGBA16_FLOAT);
    fieldFbInfo.addColorFormat(nvrhi::Format::RGBA16_FLOAT);
    fieldFbInfo.setDepthFormat(nvrhi::Format::D32);
    fieldFbInfo.setSampleCount(1);
    fluidFieldPipeline = rhi::createGraphicsPipeline(device, fieldDesc, fieldFbInfo, "RhiGpuFluidField");

    nvrhi::BlendState::RenderTarget resolveRt0;
    resolveRt0.setBlendEnable(true)
        .setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
        .setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
        .setBlendOp(nvrhi::BlendOp::Add)
        .setSrcBlendAlpha(nvrhi::BlendFactor::One)
        .setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha)
        .setBlendOpAlpha(nvrhi::BlendOp::Add)
        .setColorWriteMask(nvrhi::ColorMask::All);

    nvrhi::BlendState::RenderTarget resolveRt1;
    resolveRt1.setBlendEnable(true)
        .setSrcBlend(nvrhi::BlendFactor::Zero)
        .setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
        .setBlendOp(nvrhi::BlendOp::Add)
        .setSrcBlendAlpha(nvrhi::BlendFactor::Zero)
        .setDestBlendAlpha(nvrhi::BlendFactor::One)
        .setBlendOpAlpha(nvrhi::BlendOp::Add)
        .setColorWriteMask(nvrhi::ColorMask::All);

    nvrhi::GraphicsPipelineDesc resolveDesc;
    resolveDesc.setVertexShader(fullscreenQuadVertShader);
    resolveDesc.setPixelShader(fluidResolveFragShader);
    resolveDesc.primType = nvrhi::PrimitiveType::TriangleList;
    resolveDesc.renderState.rasterState.setFillSolid().setCullMode(nvrhi::RasterCullMode::None)
        .setFrontCounterClockwise(true).setDepthClipEnable(false);
    resolveDesc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false)
        .setStencilEnable(false);
    resolveDesc.renderState.blendState.setRenderTarget(0, resolveRt0).setRenderTarget(1, resolveRt1);
    resolveDesc.addBindingLayout(fluidResolveLayout);
    resolveDesc.addBindingLayout(drawUniformLayout);
    resolveDesc.addBindingLayout(borrowedLightLayout);
    resolveDesc.addBindingLayout(drawTlasLayout);
    resolveDesc.addBindingLayout(fluidVertexDataLayout);
    resolveDesc.addBindingLayout(textureTable->GetLayout());

    nvrhi::FramebufferInfo resolveFbInfo;
    resolveFbInfo.addColorFormat(color0Format);
    resolveFbInfo.addColorFormat(color1Format);
    resolveFbInfo.setDepthFormat(nvrhi::Format::D32);
    resolveFbInfo.setSampleCount(1);
    fluidResolvePipeline = rhi::createGraphicsPipeline(device, resolveDesc, resolveFbInfo, "RhiGpuFluidResolve");

    return fluidFieldPipeline != nullptr && fluidResolvePipeline != nullptr;
}

bool RhiGpuParticlePass::CreatePipelines(nvrhi::Format color0Format, nvrhi::Format color1Format)
{
    if (color0Format == nvrhi::Format::UNKNOWN || color1Format == nvrhi::Format::UNKNOWN ||
        borrowedLightLayout == nullptr || borrowedRayStatsLayout == nullptr)
    {
        return false;
    }

    if (drawPipelines[0] != nullptr && pipelineColor0Format == color0Format && pipelineColor1Format == color1Format)
    {
        return true;
    }

    for (uint32_t bucket = 0u; bucket < STANDARD_BUCKET_COUNT; bucket++)
    {
        RetireSlotHandle(frameContext, drawPipelines[bucket]);

        nvrhi::GraphicsPipelineDesc desc;
        desc.setVertexShader(drawVertShader);
        desc.setPixelShader(drawFragShader);
        desc.primType = nvrhi::PrimitiveType::TriangleList;
        desc.renderState.rasterState.setFillSolid().setCullMode(nvrhi::RasterCullMode::None)
            .setFrontCounterClockwise(true).setDepthClipEnable(true);
        ConfigureModeBlendAndDepth(bucket, desc);
        desc.addBindingLayout(textureTable->GetLayout());
        desc.addBindingLayout(drawUniformLayout);
        desc.addBindingLayout(drawSetLayout);
        desc.addBindingLayout(drawFramebuffersLayout);
        desc.addBindingLayout(drawTlasLayout);
        desc.addBindingLayout(borrowedLightLayout);
        desc.addBindingLayout(borrowedRayStatsLayout);
        desc.addBindingLayout(drawTonemappingLayout);
        desc.addBindingLayout(drawGiLayout);

        nvrhi::FramebufferInfo fbInfo;
        fbInfo.addColorFormat(color0Format);
        fbInfo.addColorFormat(color1Format);
        fbInfo.setDepthFormat(nvrhi::Format::D32);
        fbInfo.setSampleCount(1);

        drawPipelines[bucket] = rhi::createGraphicsPipeline(
            device, desc, fbInfo, "RhiGpuParticle bucket " + std::to_string(bucket));
        if (drawPipelines[bucket] == nullptr)
        {
            return false;
        }
    }

    if (!CreateFluidPipelines(color0Format, color1Format))
    {
        return false;
    }

    pipelineColor0Format = color0Format;
    pipelineColor1Format = color1Format;
    return true;
}

bool RhiGpuParticlePass::EnsureFluidTextures(FrameResources &slot, const RenderInputs &inputs)
{
    if (slot.fluidWidth == inputs.width && slot.fluidHeight == inputs.height &&
        slot.fluidFieldTex != nullptr && slot.fluidGeomTex != nullptr &&
        slot.fluidOpticsTex != nullptr && slot.fluidLightTex != nullptr)
    {
        return true;
    }

    RetireSlotHandle(frameContext, slot.fluidFramebuffer);
    RetireSlotHandle(frameContext, slot.fluidResolveSet);
    RetireSlotHandle(frameContext, slot.fluidFieldTex);
    RetireSlotHandle(frameContext, slot.fluidGeomTex);
    RetireSlotHandle(frameContext, slot.fluidOpticsTex);
    RetireSlotHandle(frameContext, slot.fluidLightTex);

    nvrhi::TextureDesc td;
    td.width = inputs.width;
    td.height = inputs.height;
    td.dimension = nvrhi::TextureDimension::Texture2D;
    td.format = nvrhi::Format::RGBA16_FLOAT;
    td.isRenderTarget = true;
    td.isShaderResource = true;
    td.keepInitialState = true;
    td.initialState = nvrhi::ResourceStates::ShaderResource;

    const std::string tag = " frame " + std::to_string(inputs.frameIndex);
    slot.fluidFieldTex = rhi::createTexture(device, td, "RhiGpuFluid field" + tag);
    slot.fluidGeomTex = rhi::createTexture(device, td, "RhiGpuFluid geom" + tag);
    slot.fluidOpticsTex = rhi::createTexture(device, td, "RhiGpuFluid optics" + tag);
    slot.fluidLightTex = rhi::createTexture(device, td, "RhiGpuFluid light" + tag);
    slot.fluidWidth = inputs.width;
    slot.fluidHeight = inputs.height;
    return slot.fluidFieldTex != nullptr && slot.fluidGeomTex != nullptr &&
           slot.fluidOpticsTex != nullptr && slot.fluidLightTex != nullptr;
}

void RhiGpuParticlePass::EnsureFluidFramebuffer(FrameResources &slot, const RenderInputs &inputs)
{
    if (slot.fluidFramebuffer != nullptr && slot.fluidDepthRef == inputs.pDepthTexture)
    {
        return;
    }

    RetireSlotHandle(frameContext, slot.fluidFramebuffer);
    nvrhi::FramebufferDesc fbDesc;
    fbDesc.addColorAttachment(slot.fluidFieldTex);
    fbDesc.addColorAttachment(slot.fluidGeomTex);
    fbDesc.addColorAttachment(slot.fluidOpticsTex);
    fbDesc.addColorAttachment(slot.fluidLightTex);
    fbDesc.setDepthAttachment(inputs.pDepthTexture);
    slot.fluidFramebuffer = device->createFramebuffer(fbDesc);
    slot.fluidDepthRef = inputs.pDepthTexture;
}

void RhiGpuParticlePass::EnsureFluidResolveSet(FrameResources &slot, const RenderInputs &inputs)
{
    nvrhi::ITexture *shTex = SelectOrFallback(inputs.pPingLfShTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *cocgTex = SelectOrFallback(inputs.pPingLfCocgTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *pongHfTex = SelectOrFallback(inputs.pPongHfTexture, dummyZeroUintTexture.Get());
    nvrhi::ITexture *depthWorldTex = SelectOrFallback(inputs.pDepthWorldTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *preFinalTex = SelectOrFallback(inputs.pPreFinalTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *giDiffTex = SelectOrFallback(inputs.pGiDiffuseTexture, dummyZeroUintTexture.Get());
    nvrhi::ITexture *ssdoTex = SelectOrFallback(inputs.pSsdoTexture, dummyZeroTexture.Get());
    nvrhi::ITexture *skyCubeTex = SelectOrFallback(inputs.pSkyCubemapTexture, dummyZeroCubeTexture.Get());
    nvrhi::ISampler *skyCubeSampler = SelectOrFallback(inputs.pSkyCubemapSampler, dummySampler.Get());

    const std::array<const void *, 9> nextRefs = {
        shTex, cocgTex, pongHfTex, depthWorldTex, preFinalTex,
        giDiffTex, ssdoTex, skyCubeTex, skyCubeSampler,
    };
    const std::array<const void *, 9> cachedRefs = {
        slot.fluidPingLfShRef, slot.fluidPingLfCocgRef, slot.fluidPongHfRef,
        slot.fluidDepthWorldRef, slot.fluidPreFinalRef, slot.fluidGiDiffuseRef,
        slot.fluidSsdoRef, slot.fluidSkyCubemapRef, slot.fluidSkySamplerRef,
    };
    if (slot.fluidResolveSet != nullptr && nextRefs == cachedRefs)
    {
        return;
    }

    RetireSlotHandle(frameContext, slot.fluidResolveSet);
    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, slot.fluidFieldTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, slot.fluidGeomTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, shTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, cocgTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, pongHfTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, depthWorldTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, preFinalTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, slot.fluidOpticsTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, slot.fluidLightTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, giDiffTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(10u, ssdoTex));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(11u, skyCubeTex));
    d.addItem(nvrhi::BindingSetItem::Sampler(12u, skyCubeSampler));
    slot.fluidResolveSet = device->createBindingSet(d, fluidResolveLayout);
    slot.fluidPingLfShRef = shTex;
    slot.fluidPingLfCocgRef = cocgTex;
    slot.fluidPongHfRef = pongHfTex;
    slot.fluidDepthWorldRef = depthWorldTex;
    slot.fluidPreFinalRef = preFinalTex;
    slot.fluidGiDiffuseRef = giDiffTex;
    slot.fluidSsdoRef = ssdoTex;
    slot.fluidSkyCubemapRef = skyCubeTex;
    slot.fluidSkySamplerRef = skyCubeSampler;
}

void RhiGpuParticlePass::EnsureFluidVertexDataSet(FrameResources &slot)
{
    for (nvrhi::IBuffer *buf : slot.vertexDataRefs)
    {
        if (buf == nullptr)
        {
            return;
        }
    }

    if (slot.fluidVertexDataSet != nullptr &&
        std::equal(std::begin(slot.vertexDataRefs), std::end(slot.vertexDataRefs),
                   std::begin(slot.fluidVertexDataRefs)))
    {
        return;
    }

    RetireSlotHandle(frameContext, slot.fluidVertexDataSet);
    nvrhi::BindingSetDesc d;
    for (size_t i = 0u; i < std::size(kVertexDataBindings); i++)
    {
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(kVertexDataBindings[i], slot.vertexDataRefs[i]));
        slot.fluidVertexDataRefs[i] = slot.vertexDataRefs[i];
    }
    slot.fluidVertexDataSet = device->createBindingSet(d, fluidVertexDataLayout);
}

bool RhiGpuParticlePass::EnsureFluidTargets(FrameResources &slot, const RenderInputs &inputs)
{
    if (!EnsureFluidTextures(slot, inputs))
    {
        return false;
    }

    EnsureFluidFramebuffer(slot, inputs);
    EnsureFluidResolveSet(slot, inputs);
    EnsureFluidVertexDataSet(slot);
    return slot.fluidFramebuffer != nullptr && slot.fluidResolveSet != nullptr &&
           slot.fluidVertexDataSet != nullptr;
}

void RhiGpuParticlePass::RenderFluidPass(nvrhi::ICommandList *pCommandList, FrameResources &slot,
                                         const RenderInputs &inputs, const nvrhi::Viewport &viewport,
                                         const nvrhi::Rect &scissor)
{
    if (remainingLiquidLifetime <= 0.0f || inputs.pDepthTexture == nullptr ||
        fluidFieldPipeline == nullptr || fluidResolvePipeline == nullptr ||
        slot.drawTlasSet == nullptr || textureTable == nullptr || textureTable->GetTable() == nullptr ||
        !EnsureFluidTargets(slot, inputs))
    {
        return;
    }

    pCommandList->clearTextureFloat(slot.fluidFieldTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(slot.fluidGeomTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(slot.fluidOpticsTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(slot.fluidLightTex, nvrhi::AllSubresources, nvrhi::Color(0.0f));

    nvrhi::GraphicsState fieldState;
    fieldState.pipeline = fluidFieldPipeline;
    fieldState.framebuffer = slot.fluidFramebuffer;
    fieldState.viewport.addViewport(viewport).addScissorRect(scissor);
    fieldState.indirectParams = slot.indirectArgsBuffer;
    fieldState.addBindingSet(textureTable->GetTable());
    fieldState.addBindingSet(slot.drawSet);
    fieldState.addBindingSet(slot.drawUniformSet);
    fieldState.addBindingSet(slot.drawTlasSet);
    fieldState.addBindingSet(inputs.pLightSet);
    fieldState.addBindingSet(inputs.pRayStatsSet);
    fieldState.addBindingSet(slot.drawFramebuffersSet);
    pCommandList->setGraphicsState(fieldState);

    DrawPush push = {};
    std::memcpy(push.viewProj, inputs.pViewProj, sizeof(push.viewProj));
    push.mode = FLUID_BUCKET_INDEX;
    push.maxParticles = maxParticles;
    push.renderSize[0] = inputs.width;
    push.renderSize[1] = inputs.height;
    pCommandList->setPushConstants(&push, sizeof(push));
    pCommandList->drawIndirect(FLUID_BUCKET_INDEX * 16u, 1u);

    nvrhi::GraphicsState resolveState;
    resolveState.pipeline = fluidResolvePipeline;
    resolveState.framebuffer = inputs.pFramebuffer;
    resolveState.viewport.addViewport(viewport).addScissorRect(scissor);
    resolveState.addBindingSet(slot.fluidResolveSet);
    resolveState.addBindingSet(slot.drawUniformSet);
    resolveState.addBindingSet(inputs.pLightSet);
    resolveState.addBindingSet(slot.drawTlasSet);
    resolveState.addBindingSet(slot.fluidVertexDataSet);
    resolveState.addBindingSet(textureTable->GetTable());
    pCommandList->setGraphicsState(resolveState);
    pCommandList->draw(nvrhi::DrawArguments().setVertexCount(3));
}

bool RhiGpuParticlePass::HasValidRenderInputs(const RenderInputs &inputs) const
{
    return created && activeSlotLimit > 0u && inputs.frameIndex < MAX_FRAMES_IN_FLIGHT &&
           inputs.pFramebuffer != nullptr && inputs.pUniformBuffer != nullptr &&
           inputs.pTopLevel != nullptr && inputs.pLightSet != nullptr &&
           inputs.pRayStatsSet != nullptr && inputs.pViewProj != nullptr &&
           inputs.width > 0u && inputs.height > 0u;
}

bool RhiGpuParticlePass::Render(nvrhi::ICommandList *pCommandList, const RenderInputs &inputs)
{
    if (pCommandList == nullptr || !HasValidRenderInputs(inputs))
    {
        return false;
    }

    FrameResources &slot = frameSlots[inputs.frameIndex];
    if (!EnsureFrameBuffers(slot, inputs.frameIndex) ||
        !EnsureDrawBindingSets(slot, inputs) ||
        !CreatePipelines(inputs.color0Format, inputs.color1Format))
    {
        return false;
    }

    const nvrhi::Viewport viewport(0.0f, float(inputs.width), float(inputs.height), 0.0f, 0.0f, 1.0f);
    const nvrhi::Rect scissor(0, static_cast<int>(inputs.width), 0, static_cast<int>(inputs.height));

    RenderFluidPass(pCommandList, slot, inputs, viewport, scissor);

    for (uint32_t bucket = 0u; bucket < STANDARD_BUCKET_COUNT; bucket++)
    {
        nvrhi::GraphicsState gs;
        gs.pipeline = drawPipelines[bucket];
        gs.framebuffer = inputs.pFramebuffer;
        gs.viewport.addViewport(viewport).addScissorRect(scissor);
        gs.indirectParams = slot.indirectArgsBuffer;
        gs.addBindingSet(textureTable->GetTable());
        gs.addBindingSet(slot.drawUniformSet);
        gs.addBindingSet(slot.drawSet);
        gs.addBindingSet(slot.drawFramebuffersSet);
        gs.addBindingSet(slot.drawTlasSet);
        gs.addBindingSet(inputs.pLightSet);
        gs.addBindingSet(inputs.pRayStatsSet);
        gs.addBindingSet(slot.drawTonemappingSet);
        gs.addBindingSet(slot.drawGiSet);
        pCommandList->setGraphicsState(gs);

        DrawPush push = {};
        std::memcpy(push.viewProj, inputs.pViewProj, sizeof(push.viewProj));
        push.mode = bucket;
        push.maxParticles = maxParticles;
        push.renderSize[0] = inputs.width;
        push.renderSize[1] = inputs.height;
        pCommandList->setPushConstants(&push, sizeof(push));
        pCommandList->drawIndirect(bucket * 16u, 1u);
    }

    return true;
}

void RhiGpuParticlePass::ReleaseScreenTargets()
{
    for (FrameResources &slot : frameSlots)
    {
        RetireSlotHandle(frameContext, slot.fluidFramebuffer);
        RetireSlotHandle(frameContext, slot.fluidResolveSet);
        RetireSlotHandle(frameContext, slot.fluidFieldTex);
        RetireSlotHandle(frameContext, slot.fluidGeomTex);
        RetireSlotHandle(frameContext, slot.fluidOpticsTex);
        RetireSlotHandle(frameContext, slot.fluidLightTex);
        RetireSlotHandle(frameContext, slot.drawFramebuffersSet);
        RetireSlotHandle(frameContext, slot.drawGiSet);
        slot.fluidWidth = 0u;
        slot.fluidHeight = 0u;
        slot.fluidDepthRef = nullptr;
        slot.fluidDepthWorldRef = nullptr;
        slot.fluidPreFinalRef = nullptr;
        slot.fluidPingLfShRef = nullptr;
        slot.fluidPingLfCocgRef = nullptr;
        slot.fluidPongHfRef = nullptr;
        slot.fluidGiDiffuseRef = nullptr;
        slot.fluidSsdoRef = nullptr;
        slot.fluidSkyCubemapRef = nullptr;
        slot.fluidSkySamplerRef = nullptr;
        slot.pingLfShRef = nullptr;
        slot.pingLfCocgRef = nullptr;
        slot.pongHfRef = nullptr;
        slot.depthWorldRef = nullptr;
        slot.drawQ2GlassFilterRef = nullptr;
        slot.drawGiDiffuseRef = nullptr;
        slot.drawSsdoRef = nullptr;
        slot.drawPreFinalRef = nullptr;
    }
}

void RhiGpuParticlePass::RetireFrameResources(FrameResources &slot)
{
    slot.spawnSet = nullptr;
    slot.simSet = nullptr;
    slot.shatterSet = nullptr;
    slot.simUniformSet = nullptr;
    slot.simTlasSet = nullptr;
    slot.simVertexDataSet = nullptr;
    slot.drawSet = nullptr;
    slot.drawUniformSet = nullptr;
    slot.drawFramebuffersSet = nullptr;
    slot.drawTlasSet = nullptr;
    slot.drawTonemappingSet = nullptr;
    slot.drawGiSet = nullptr;
    slot.fluidFramebuffer = nullptr;
    slot.fluidResolveSet = nullptr;
    slot.fluidVertexDataSet = nullptr;
    slot.fluidFieldTex = nullptr;
    slot.fluidGeomTex = nullptr;
    slot.fluidOpticsTex = nullptr;
    slot.fluidLightTex = nullptr;
    slot.spawnParamsBuffer = nullptr;
    slot.spawnCmdBuffer = nullptr;
    slot.simParamsBuffer = nullptr;
    slot.indirectArgsBuffer = nullptr;
    slot.renderIndicesBuffer = nullptr;
    slot.mediumVolumesBuffer = nullptr;
    slot.shatterParamsBuffer = nullptr;
    slot.shatterEventsBuffer = nullptr;
    slot.screenHitCounterBuffer = nullptr;
    slot.screenHitReadbackBuffer = nullptr;
    slot.screenHitReadbackValid = false;
    slot.screenHitEpoch = 0u;
    slot.simUniformRef = nullptr;
    slot.simTlasRef = nullptr;
    std::fill(std::begin(slot.vertexDataRefs), std::end(slot.vertexDataRefs), nullptr);
    std::fill(std::begin(slot.fluidVertexDataRefs), std::end(slot.fluidVertexDataRefs), nullptr);
    slot.simStainCountersRef = nullptr;
    slot.simStainEventRef = nullptr;
    slot.drawUniformRef = nullptr;
    slot.drawTlasRef = nullptr;
    slot.drawTonemappingRef = nullptr;
    slot.depthWorldRef = nullptr;
    slot.pingLfShRef = nullptr;
    slot.pingLfCocgRef = nullptr;
    slot.pongHfRef = nullptr;
    slot.drawQ2GlassFilterRef = nullptr;
    slot.drawGiDiffuseRef = nullptr;
    slot.drawSsdoRef = nullptr;
    slot.drawPreFinalRef = nullptr;
    slot.fluidDepthRef = nullptr;
    slot.fluidDepthWorldRef = nullptr;
    slot.fluidPreFinalRef = nullptr;
    slot.fluidPingLfShRef = nullptr;
    slot.fluidPingLfCocgRef = nullptr;
    slot.fluidPongHfRef = nullptr;
    slot.fluidGiDiffuseRef = nullptr;
    slot.fluidSsdoRef = nullptr;
    slot.fluidSkyCubemapRef = nullptr;
    slot.fluidSkySamplerRef = nullptr;
    slot.fluidWidth = 0u;
    slot.fluidHeight = 0u;
}

void RhiGpuParticlePass::ReleaseTargets()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }
    for (FrameResources &slot : frameSlots)
    {
        RetireFrameResources(slot);
    }
    for (nvrhi::GraphicsPipelineHandle &p : drawPipelines)
    {
        p = nullptr;
    }
    fluidFieldPipeline = nullptr;
    fluidResolvePipeline = nullptr;
    spawnPipeline = nullptr;
    simPipeline = nullptr;
    shatterPipeline = nullptr;
    pipelineColor0Format = nvrhi::Format::UNKNOWN;
    pipelineColor1Format = nvrhi::Format::UNKNOWN;
    particlePoolBuffer = nullptr;
    particleAabbBuffer = nullptr;
    lastSimulatedAabbCount = 0u;
    shatterCountersBuffer = nullptr;
    vectorFieldAtlas = nullptr;
    vectorFieldSampler = nullptr;
    {
        std::lock_guard<std::mutex> vfLock(vectorFieldMutex);
        atlasCpu.clear();
        slotInUse.fill(false);
        atlasDirty = false;
    }
    dummyZeroTexture = nullptr;
    dummyZeroUintTexture = nullptr;
    dummyZeroCubeTexture = nullptr;
    dummySampler = nullptr;
    dummyTonemappingBuffer = nullptr;
    dummyStainCountersBuffer = nullptr;
    dummyStainEventBuffer = nullptr;
    dummyWaveImpulseCounterBuffer = nullptr;
    dummyWaveImpulseBuffer = nullptr;
    spawnShader = nullptr;
    simShader = nullptr;
    shatterShader = nullptr;
    drawVertShader = nullptr;
    drawFragShader = nullptr;
    fluidFieldVertShader = nullptr;
    fluidFieldFragShader = nullptr;
    fullscreenQuadVertShader = nullptr;
    fluidResolveFragShader = nullptr;
    spawnLayout = nullptr;
    simLayout = nullptr;
    shatterLayout = nullptr;
    simUniformLayout = nullptr;
    simTlasLayout = nullptr;
    simVertexDataLayout = nullptr;
    drawSetLayout = nullptr;
    drawUniformLayout = nullptr;
    drawFramebuffersLayout = nullptr;
    drawTlasLayout = nullptr;
    drawTonemappingLayout = nullptr;
    drawGiLayout = nullptr;
    fluidResolveLayout = nullptr;
    fluidVertexDataLayout = nullptr;
    created = false;
}

} // namespace qray
