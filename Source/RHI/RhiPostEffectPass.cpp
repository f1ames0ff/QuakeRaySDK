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

#include "RhiPostEffectPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../Utils.h"
#include <qray/effects_policy.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace qray;

namespace
{

const char *const COLOR_TINT_SHADER_FILE_NAME = "EfColorTint.comp.spv";
const char *const INVERSE_BW_SHADER_FILE_NAME = "EfInverseBW.comp.spv";
const char *const HUE_SHIFT_SHADER_FILE_NAME = "EfHueShift.comp.spv";
const char *const DISTORTED_SIDES_SHADER_FILE_NAME = "EfDistortedSides.comp.spv";
const char *const RADIAL_BLUR_SHADER_FILE_NAME = "EfRadialBlur.comp.spv";
const char *const POST_FINISH_SHADER_FILE_NAME = "CmPostFinish.comp.spv";
const char *const UNDERWATER_SHADER_FILE_NAME = "EfUnderwater.comp.spv";
const char *const WATER_DROPS_SHADER_FILE_NAME = "EfWaterDrops.comp.spv";
const char *const WIPE_SHADER_FILE_NAME = "EfWipe.comp.spv";

constexpr FramebufferImageIndex POST_EFFECT_FB_IMAGES[] =
{
    FB_IMAGE_INDEX_UPSCALED_PING,
    FB_IMAGE_INDEX_UPSCALED_PONG,
    FB_IMAGE_INDEX_ALBEDO,
    FB_IMAGE_INDEX_WIPE_EFFECT_SOURCE,
    FB_IMAGE_INDEX_DEPTH_WORLD,
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,
    FB_IMAGE_INDEX_GOD_RAYS_FILTERED,
};

static_assert(COMPUTE_EFFECT_GROUP_SIZE_X == 16 && COMPUTE_EFFECT_GROUP_SIZE_Y == 16,
              "the module's dispatch formula is written for the engine's 16 x 16 effect workgroup");
constexpr uint32_t EFFECT_GROUP_SIZE = COMPUTE_EFFECT_GROUP_SIZE_X;
constexpr uint32_t SPEC_CONSTANT_IS_SOURCE_PING = 0;

constexpr uint32_t FRAMEBUFFER_UAV_OFFSET = 0;
constexpr uint32_t FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;
constexpr uint32_t FRAMEBUFFER_SAMPLER_OFFSET = ShFramebuffers_Count * 2;
constexpr uint32_t EFFECT_LINEAR_SAMPLER_BINDING = 504;
constexpr uint32_t EFFECT_LINEAR_SAMPLER_SLOT = EFFECT_LINEAR_SAMPLER_BINDING - FRAMEBUFFER_SAMPLER_OFFSET;
static_assert(EFFECT_LINEAR_SAMPLER_BINDING >= FRAMEBUFFER_SAMPLER_OFFSET,
              "effectLinearSampler raw binding must sit above the generated sampler range");
static_assert(FB_IMAGE_INDEX_UPSCALED_PING == 29 && FB_IMAGE_INDEX_UPSCALED_PONG == 30 &&
              FB_IMAGE_INDEX_WIPE_EFFECT_SOURCE == 72 && FB_IMAGE_INDEX_ALBEDO == 0,
              "the module's raw-binding table is written for the engine's image indices");

constexpr uint32_t FRAMEBUFFER_UNIFORM_OFFSET = 0;

constexpr uint32_t POST_FINISH_FLAG_CAS = 1u << 0;
constexpr uint32_t POST_FINISH_FLAG_GRADING = 1u << 1;
constexpr uint32_t POST_FINISH_FLAG_VIGNETTE = 1u << 2;
constexpr uint32_t POST_FINISH_FLAG_FEEDBACK = 1u << 3;
constexpr uint32_t POST_FINISH_FLAG_GRAIN = 1u << 4;

struct EffectTransitionPush
{
    uint32_t transitionType;
    float transitionBeginTime;
    float transitionDuration;
};
static_assert(sizeof(EffectTransitionPush) == 12);
static_assert(offsetof(EffectTransitionPush, transitionType) == 0);
static_assert(offsetof(EffectTransitionPush, transitionBeginTime) == 4);
static_assert(offsetof(EffectTransitionPush, transitionDuration) == 8);

struct EffectBasePush
{
    EffectTransitionPush transition;
    uint32_t padding;
};
static_assert(sizeof(EffectBasePush) == 16);

struct EffectColorTintPush
{
    EffectTransitionPush transition;
    float intensity;
    float r;
    float g;
    float b;
};
static_assert(sizeof(EffectColorTintPush) == 28);
static_assert(offsetof(EffectColorTintPush, intensity) == 12);

struct EffectLiquidLayerUniform
{
    float pack0[4]; // { activeFlag, elapsed, intensity, density }
    float pack1[4]; // { flowSpeed, tintR, tintG, tintB }
};
static_assert(sizeof(EffectLiquidLayerUniform) == 32);

struct EffectScreenDropUniform
{
    float posAndRadius[4]; // { x, y, radius, trailLength }
    float params[4];       // { seed, surge, kindFloat, wiggleAmp }
};
static_assert(sizeof(EffectScreenDropUniform) == 32);

struct EffectWaterDropsUniform
{
    EffectLiquidLayerUniform water;
    EffectLiquidLayerUniform acidEmerge;
    float bloodMeta[4];      // { intensity, tintR, tintG, tintB }
    float acidSplashMeta[4]; // { intensity, tintR, tintG, tintB }
    uint32_t counts[4];      // { dropCount, 0, 0, 0 }
    float gravityMeta[4];    // { dirX, dirY, 0, 0 }
    EffectScreenDropUniform drops[QR_MAX_SCREEN_LIQUID_DROPS];
};
static_assert(sizeof(EffectWaterDropsUniform) == 128u + QR_MAX_SCREEN_LIQUID_DROPS * 32u);

struct EffectUnderwaterUniform
{
    float control[4]; // { blurStrength, particleIntensity, particleDensity, mediaKind (0=water, 1=acid) }
    float tint[4];    // { tintR, tintG, tintB, time }
};
static_assert(sizeof(EffectUnderwaterUniform) == 32u);

void LogMessage(const RhiPostEffectPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

float ClampFiniteOrDefault(float value, float minVal, float maxVal, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, minVal, maxVal) : fallback;
}

nvrhi::ComputePipelineHandle CreateEffectPipeline(nvrhi::IDevice *device,
                                                  nvrhi::IShader *shader,
                                                  bool sourceIsPing,
                                                  nvrhi::ShaderHandle &specializedShaderResult,
                                                  std::initializer_list<nvrhi::IBindingLayout *> layouts,
                                                  std::string_view debugName)
{
    specializedShaderResult = nullptr;

    if (device == nullptr || shader == nullptr)
    {
        return nullptr;
    }

    const nvrhi::ShaderSpecialization specialization =
        nvrhi::ShaderSpecialization::UInt32(SPEC_CONSTANT_IS_SOURCE_PING, sourceIsPing ? 1u : 0u);

    specializedShaderResult = device->createShaderSpecialization(shader, &specialization, 1);
    if (specializedShaderResult == nullptr)
    {
        return nullptr;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.setComputeShader(specializedShaderResult);

    for (nvrhi::IBindingLayout *pLayout : layouts)
    {
        if (pLayout == nullptr)
        {
            return nullptr;
        }

        desc.addBindingLayout(pLayout);
    }

    return rhi::createComputePipeline(device, desc, debugName);
}

uint32_t PopulatePostFinishSharpen(const QrDrawFramePostEffectsParams &params,
                                   QrRenderSharpenTechnique sharpenTechnique,
                                   float *casAndVignette)
{
    if (sharpenTechnique == QR_RENDER_SHARPEN_TECHNIQUE_NONE)
    {
        return 0u;
    }

    if (params.pSharpen != nullptr)
    {
        if (params.pSharpen->isActive && std::isfinite(params.pSharpen->strength) && params.pSharpen->strength > 0.0f)
        {
            casAndVignette[0] = std::clamp(params.pSharpen->strength, 0.0f, 1.0f);
            return POST_FINISH_FLAG_CAS;
        }
        return 0u;
    }

    if (sharpenTechnique == QR_RENDER_SHARPEN_TECHNIQUE_AMD_CAS)
    {
        casAndVignette[0] = 0.5f;
        return POST_FINISH_FLAG_CAS;
    }

    return 0u;
}

uint32_t PopulatePostFinishGrading(const QrPostEffectsColorGradingParams *pGrading,
                                   float *gradeBasic,
                                   float *gradeSat,
                                   float *gradeLift,
                                   float *gradeGamma,
                                   float *gradeGain)
{
    if (pGrading == nullptr || pGrading->isActive == 0)
    {
        return 0u;
    }

    gradeBasic[0] = ClampFiniteOrDefault(pGrading->temperature, -1.0f, 1.0f, 0.0f);
    gradeBasic[1] = ClampFiniteOrDefault(pGrading->tint, -1.0f, 1.0f, 0.0f);
    gradeBasic[2] = ClampFiniteOrDefault(pGrading->contrast, 0.0f, 3.0f, 1.0f);
    gradeBasic[3] = ClampFiniteOrDefault(pGrading->contrastPivot, 0.01f, 1.0f, 0.18f);
    gradeSat[0] = ClampFiniteOrDefault(pGrading->saturation, 0.0f, 3.0f, 1.0f);
    gradeSat[1] = ClampFiniteOrDefault(pGrading->vibrance, -1.0f, 2.0f, 0.0f);

    for (uint32_t c = 0; c < 3; c++)
    {
        gradeLift[c] = ClampFiniteOrDefault(pGrading->lift.data[c], -1.0f, 1.0f, 0.0f);
        gradeGamma[c] = ClampFiniteOrDefault(pGrading->gamma.data[c], 0.1f, 4.0f, 1.0f);
        gradeGain[c] = ClampFiniteOrDefault(pGrading->gain.data[c], 0.0f, 4.0f, 1.0f);
    }

    return POST_FINISH_FLAG_GRADING;
}

uint32_t PopulatePostFinishVignetteAndGrain(const QrDrawFramePostEffectsParams &params,
                                            float *casAndVignette,
                                            float *vignetteAndGrain)
{
    uint32_t flags = 0u;

    if (params.pVignette != nullptr && std::isfinite(params.pVignette->intensity) &&
        params.pVignette->intensity > 0.0f)
    {
        const float start = ClampFiniteOrDefault(params.pVignette->start, 0.0f, 0.99f, 0.45f);
        casAndVignette[1] = std::clamp(params.pVignette->intensity, 0.0f, 1.0f);
        casAndVignette[2] = start;
        casAndVignette[3] = ClampFiniteOrDefault(params.pVignette->end, start + 0.01f, 2.0f, 1.0f);
        vignetteAndGrain[0] = ClampFiniteOrDefault(params.pVignette->roundness, 0.0f, 1.0f, 0.35f);
        flags |= POST_FINISH_FLAG_VIGNETTE;
    }

    if (params.pFilmGrain != nullptr && std::isfinite(params.pFilmGrain->intensity) &&
        params.pFilmGrain->intensity > 0.0f)
    {
        vignetteAndGrain[1] = std::clamp(params.pFilmGrain->intensity, 0.0f, 1.0f);
        vignetteAndGrain[2] = ClampFiniteOrDefault(params.pFilmGrain->size, 0.25f, 8.0f, 2.5f);
        vignetteAndGrain[3] = 0.25f;
        flags |= POST_FINISH_FLAG_GRAIN;
    }

    return flags;
}

uint32_t PopulatePostFinishFeedback(const QrPostEffectsGameplayFeedback *pFeedback,
                                    float *feedback0,
                                    float *pickupColor)
{
    if (pFeedback == nullptr)
    {
        return 0u;
    }

    const float damage = ClampFiniteOrDefault(pFeedback->damage, 0.0f, 1.0f, 0.0f);
    const float pickup = ClampFiniteOrDefault(pFeedback->pickup, 0.0f, 1.0f, 0.0f);
    if (damage <= 0.0f && pickup <= 0.0f)
    {
        return 0u;
    }

    feedback0[0] = damage;
    feedback0[1] = pickup;
    feedback0[2] = ClampFiniteOrDefault(pFeedback->pickupHeight, 0.0f, 1.0f, 0.0f);
    for (uint32_t c = 0; c < 3; c++)
    {
        pickupColor[c] = ClampFiniteOrDefault(pFeedback->pickupColor.data[c], 0.0f, 1.0f, 0.0f);
    }

    return POST_FINISH_FLAG_FEEDBACK;
}

} // namespace

RhiPostEffectPass::RhiPostEffectPass() = default;

RhiPostEffectPass::~RhiPostEffectPass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (Effect &effect : effects)
    {
        effect.pipelines[0] = nullptr;
        effect.pipelines[1] = nullptr;
        effect.specializedShaders[0] = nullptr;
        effect.specializedShaders[1] = nullptr;
        effect.shader = nullptr;
    }

    for (Target &target : targets)
    {
        for (nvrhi::TextureHandle &texture : target.textures)
        {
            texture = nullptr;
        }

        target.simpleSet = nullptr;
        target.bilinearPingSet = nullptr;
        target.bilinearPongSet = nullptr;
        target.underwaterPingSet = nullptr;
        target.underwaterPongSet = nullptr;
        target.albedoSet = nullptr;
        target.wipeSet = nullptr;
        target.uniformSet = nullptr;
        target.uniformBuffer = nullptr;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        postFinishSets[i] = nullptr;
        postFinishUniforms[i] = nullptr;
        underwaterSets[i] = nullptr;
        underwaterUniforms[i] = nullptr;
        waterDropsSets[i] = nullptr;
        waterDropsUniforms[i] = nullptr;
    }

    dummySrvTexture = nullptr;
    dummyUavTexture = nullptr;
    linearSampler = nullptr;

    simpleFramebufferLayout = nullptr;
    bilinearFramebufferLayout = nullptr;
    underwaterFramebufferLayout = nullptr;
    albedoFramebufferLayout = nullptr;
    wipeFramebufferLayout = nullptr;
    uniformLayout = nullptr;
    postFinishParamsLayout = nullptr;
    pushConstantLayout = nullptr;
}

bool RhiPostEffectPass::CreateBindingLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PONG));
        simpleFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                                   .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT));
        bilinearFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                                   .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT));
        for (uint32_t i = 0; i < UNDERWATER_SRV_COUNT; i++)
        {
            const FramebufferImageIndex fbImg = POST_EFFECT_FB_IMAGES[UNDERWATER_SRV_SLOTS[i]];
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(
                ShFramebuffers_Sampled_Bindings[fbImg] - FRAMEBUFFER_SRV_OFFSET));
        }
        underwaterFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_ALBEDO));
        albedoFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PING));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_UPSCALED_PONG));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_WIPE_EFFECT_SOURCE));
        wipeFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(FRAMEBUFFER_UNIFORM_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
        uniformLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        postFinishParamsLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(EffectColorTintPush)));
        pushConstantLayout = device->createBindingLayout(desc);
    }

    if (simpleFramebufferLayout == nullptr || bilinearFramebufferLayout == nullptr ||
        underwaterFramebufferLayout == nullptr || albedoFramebufferLayout == nullptr ||
        wipeFramebufferLayout == nullptr || uniformLayout == nullptr ||
        postFinishParamsLayout == nullptr || pushConstantLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a post-effect pass binding layout");
        return false;
    }

    return true;
}

bool RhiPostEffectPass::CreateBilinearResources()
{
    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

    linearSampler = rhi::createSampler(device, samplerDesc, "RhiPostEffectPass linear sampler");

    nvrhi::TextureDesc uavDesc;
    uavDesc.dimension = nvrhi::TextureDimension::Texture2D;
    uavDesc.width = 1;
    uavDesc.height = 1;
    uavDesc.mipLevels = 1;
    uavDesc.format = nvrhi::Format::RGBA16_FLOAT;
    uavDesc.isUAV = true;
    uavDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    uavDesc.keepInitialState = true;
    uavDesc.debugName = "RhiPostEffectPass dummy UAV (1x1)";
    dummyUavTexture = rhi::createTexture(device, uavDesc, uavDesc.debugName);

    nvrhi::TextureDesc srvDesc = uavDesc;
    srvDesc.isShaderResource = true;
    srvDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    srvDesc.debugName = "RhiPostEffectPass dummy SRV (1x1)";
    dummySrvTexture = rhi::createTexture(device, srvDesc, srvDesc.debugName);

    if (linearSampler == nullptr || dummyUavTexture == nullptr || dummySrvTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create post-effect bilinear resources");
        return false;
    }

    dummyTexturesCleared = false;
    return true;
}

bool RhiPostEffectPass::CreatePerFrameUniformResources(size_t byteSize,
                                                     const char *debugPrefix,
                                                     nvrhi::BufferHandle *outBuffers,
                                                     nvrhi::BindingSetHandle *outSets)
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = byteSize;
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        desc.keepInitialState = true;
        desc.debugName = std::string(debugPrefix) + " " + std::to_string(i);

        outBuffers[i] = rhi::createBuffer(device, desc, desc.debugName);
        if (outBuffers[i] == nullptr)
        {
            LogMessage(print, std::string("Warning: RHI: failed to create uniform buffer: ") + debugPrefix);
            return false;
        }

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, outBuffers[i]));
        outSets[i] = device->createBindingSet(setDesc, postFinishParamsLayout);
        if (outSets[i] == nullptr)
        {
            LogMessage(print, std::string("Warning: RHI: failed to create uniform binding set: ") + debugPrefix);
            return false;
        }
    }

    return true;
}

bool RhiPostEffectPass::CreateWipePipeline()
{
    if (!wipeIsUsed)
    {
        return true;
    }

    nvrhi::ShaderHandle wipeShader;
    LoadShader(WIPE_SHADER_FILE_NAME, wipeShader);

    if (wipeShader != nullptr)
    {
        Effect &wipe = effects[EFFECT_WIPE];
        wipe.shader = std::move(wipeShader);

        for (uint32_t sourceIsPing = 0; sourceIsPing < 2; sourceIsPing++)
        {
            const std::string pipelineName =
                std::string("RhiPostEffectPass wipe ") + (sourceIsPing != 0 ? "(ping source)" : "(pong source)");

            wipe.pipelines[sourceIsPing] = CreateEffectPipeline(
                device, wipe.shader, sourceIsPing != 0, wipe.specializedShaders[sourceIsPing],
                { wipeFramebufferLayout, uniformLayout, pushConstantLayout },
                pipelineName);
        }

        wipeAvailable = wipe.pipelines[0] != nullptr && wipe.pipelines[1] != nullptr;
    }

    if (!wipeAvailable)
    {
        LogMessage(print, "Warning: RHI: the post-effect wipe is unavailable, the wipe path stays inert");
    }

    return true;
}

bool RhiPostEffectPass::CreateEffectPipelines()
{
    enum FramebufferKind : uint8_t
    {
        FB_SIMPLE = 0,
        FB_BILINEAR = 1,
        FB_ALBEDO = 2,
        FB_UNDERWATER = 3,
    };

    struct EffectDesc
    {
        EffectId id;
        const char *debugName;
        const char *fileName;
        FramebufferKind framebufferKind;
    };

    const EffectDesc descs[] =
    {
        { EFFECT_COLOR_TINT, "color tint", COLOR_TINT_SHADER_FILE_NAME, FB_BILINEAR },
        { EFFECT_INVERSE_BW, "inverse black and white", INVERSE_BW_SHADER_FILE_NAME, FB_ALBEDO },
        { EFFECT_HUE_SHIFT, "hue shift", HUE_SHIFT_SHADER_FILE_NAME, FB_ALBEDO },
        { EFFECT_DISTORTED_SIDES, "distorted sides", DISTORTED_SIDES_SHADER_FILE_NAME, FB_BILINEAR },
        { EFFECT_RADIAL_BLUR, "radial blur", RADIAL_BLUR_SHADER_FILE_NAME, FB_BILINEAR },
        { EFFECT_POST_FINISH, "post finish", POST_FINISH_SHADER_FILE_NAME, FB_SIMPLE },
        { EFFECT_UNDERWATER, "underwater", UNDERWATER_SHADER_FILE_NAME, FB_UNDERWATER },
        { EFFECT_WATER_DROPS, "water drops", WATER_DROPS_SHADER_FILE_NAME, FB_BILINEAR },
    };

    static_assert(std::size(descs) == EFFECT_COUNT - 1,
                  "the non-wipe effects of the chain have to cover every EffectId except wipe");

    for (const EffectDesc &desc : descs)
    {
        Effect &effect = effects[desc.id];
        if (!LoadShader(desc.fileName, effect.shader))
        {
            return false;
        }

        nvrhi::IBindingLayout *framebufferLayout = simpleFramebufferLayout.Get();
        if (desc.framebufferKind == FB_BILINEAR)
        {
            framebufferLayout = bilinearFramebufferLayout.Get();
        }
        else if (desc.framebufferKind == FB_ALBEDO)
        {
            framebufferLayout = albedoFramebufferLayout.Get();
        }
        else if (desc.framebufferKind == FB_UNDERWATER)
        {
            framebufferLayout = underwaterFramebufferLayout.Get();
        }

        nvrhi::IBindingLayout *thirdLayout = pushConstantLayout.Get();
        if (desc.id == EFFECT_POST_FINISH || desc.id == EFFECT_UNDERWATER || desc.id == EFFECT_WATER_DROPS)
        {
            thirdLayout = postFinishParamsLayout.Get();
        }

        for (uint32_t sourceIsPing = 0; sourceIsPing < 2; sourceIsPing++)
        {
            const std::string pipelineName = std::string("RhiPostEffectPass ") + desc.debugName +
                                             (sourceIsPing != 0 ? " (ping source)" : " (pong source)");

            effect.pipelines[sourceIsPing] = CreateEffectPipeline(
                device, effect.shader, sourceIsPing != 0, effect.specializedShaders[sourceIsPing],
                { framebufferLayout, uniformLayout, thirdLayout }, pipelineName);

            if (effect.pipelines[sourceIsPing] == nullptr)
            {
                LogMessage(print, std::string("Warning: RHI: failed to create the post-effect pipeline of \"") +
                                      desc.debugName + "\"");
                return false;
            }
        }
    }

    return true;
}

bool RhiPostEffectPass::Create(nvrhi::IDevice *pDevice,
                               rhi::RhiFrameContext *pFrameContext,
                               const char *pShaderFolderPath,
                               bool wipeIsUsed,
                               PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    frameContext = pFrameContext;
    this->wipeIsUsed = wipeIsUsed;

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the post-effect pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the post-effect pass needs the frame context of the RHI layer");
        return false;
    }

    if (!CreateBindingLayouts() || !CreateBilinearResources() ||
        !CreatePerFrameUniformResources(sizeof(PostFinishParams), "RhiPostEffectPass postFinishUniforms",
                                        postFinishUniforms, postFinishSets) ||
        !CreatePerFrameUniformResources(sizeof(EffectUnderwaterUniform), "RhiPostEffectPass underwaterUniforms",
                                        underwaterUniforms, underwaterSets) ||
        !CreatePerFrameUniformResources(sizeof(EffectWaterDropsUniform), "RhiPostEffectPass waterDropsUniforms",
                                        waterDropsUniforms, waterDropsSets))
    {
        return false;
    }

    CreateWipePipeline();

    if (!CreateEffectPipelines())
    {
        return false;
    }

    created = true;
    return true;
}

bool RhiPostEffectPass::TryPrepareTransition(EffectId effect,
                                             float currentTime,
                                             const TransitionInput &input,
                                             TransitionOutput &outTransition)
{
    if (!input.present)
    {
        SetupNull(effect);
        return false;
    }

    if (!SetupSimple(effect, currentTime, input.isActive, input.durationIn, input.durationOut))
    {
        return false;
    }

    outTransition = {
        effects[effect].transition.transitionType,
        effects[effect].transition.transitionBeginTime,
        effects[effect].transition.transitionDuration,
    };
    return true;
}

bool RhiPostEffectPass::BuildPostFinishParams(const QrDrawFramePostEffectsParams &params,
                                              QrRenderSharpenTechnique sharpenTechnique,
                                              PostFinishParams &outParams)
{
    outParams = {};
    uint32_t flags = 0u;

    flags |= PopulatePostFinishSharpen(params, sharpenTechnique, outParams.casAndVignette);
    flags |= PopulatePostFinishGrading(params.pColorGrading,
                                       outParams.gradeBasic,
                                       outParams.gradeSat,
                                       outParams.gradeLift,
                                       outParams.gradeGamma,
                                       outParams.gradeGain);
    flags |= PopulatePostFinishVignetteAndGrain(params, outParams.casAndVignette, outParams.vignetteAndGrain);
    flags |= PopulatePostFinishFeedback(params.pGameplayFeedback, outParams.feedback0, outParams.pickupColor);

    outParams.feedback0[3] = static_cast<float>(flags);
    return flags != 0u;
}

bool RhiPostEffectPass::EnsureTargetReady(RenderState &state)
{
    if (!state.prepareAttempted)
    {
        state.prepareAttempted = true;
        state.pTarget = PrepareFrame(state.inputs.frameIndex,
                                     state.inputs.pFramebuffers,
                                     state.inputs.renderWidth,
                                     state.inputs.renderHeight,
                                     state.inputs.upscaledWidth,
                                     state.inputs.upscaledHeight,
                                     state.inputs.pUniformBuffer);
        if (state.pTarget != nullptr)
        {
            AnnounceImage(state.inputs.pCommandList, *state.pTarget, IMAGE_PING);
            AnnounceImage(state.inputs.pCommandList, *state.pTarget, IMAGE_PONG);
            state.inputs.pCommandList->beginTrackingTextureState(
                state.pTarget->textures[IMAGE_ALBEDO], nvrhi::AllSubresources,
                nvrhi::ResourceStates::UnorderedAccess);

            if (!dummyTexturesCleared)
            {
                state.inputs.pCommandList->clearTextureFloat(dummyUavTexture, nvrhi::AllSubresources,
                                                             nvrhi::Color(0.f, 0.f, 0.f, 0.f));
                state.inputs.pCommandList->setTextureState(dummyUavTexture, nvrhi::AllSubresources,
                                                           nvrhi::ResourceStates::UnorderedAccess);
                state.inputs.pCommandList->clearTextureFloat(dummySrvTexture, nvrhi::AllSubresources,
                                                             nvrhi::Color(0.f, 0.f, 0.f, 0.f));
                state.inputs.pCommandList->setTextureState(dummySrvTexture, nvrhi::AllSubresources,
                                                           nvrhi::ResourceStates::NonPixelShaderResource);
                dummyTexturesCleared = true;
            }
        }
    }

    return state.pTarget != nullptr;
}

bool RhiPostEffectPass::DispatchReadyEffect(RenderState &state, EffectId effect, const void *pPush, uint32_t pushSize)
{
    if (!EnsureTargetReady(state))
    {
        return false;
    }

    const DispatchArgs args = {
        state.inputs.pCommandList,
        state.pTarget,
        state.inputs.frameIndex,
        effect,
        state.sourceIsPing,
        pPush,
        pushSize,
        state.groupsX,
        state.groupsY,
    };
    return DispatchEffect(args);
}

void RhiPostEffectPass::RecordColorTint(RenderState &state)
{
    TransitionOutput transition;
    if (!TryPrepareTransition(EFFECT_COLOR_TINT, state.inputs.currentTime,
                              MakeTransitionInput(state.inputs.params.pColorTint), transition))
    {
        return;
    }

    EffectColorTintPush push{};
    push.transition = {
        transition.transitionType,
        transition.transitionBeginTime,
        transition.transitionDuration,
    };
    push.intensity = state.inputs.params.pColorTint->intensity;
    push.r = state.inputs.params.pColorTint->color.data[0];
    push.g = state.inputs.params.pColorTint->color.data[1];
    push.b = state.inputs.params.pColorTint->color.data[2];

    if (DispatchReadyEffect(state, EFFECT_COLOR_TINT, &push, sizeof(push)))
    {
        state.sourceIsPing = !state.sourceIsPing;
        state.bilinearSampled = true;
    }
}

void RhiPostEffectPass::RecordBaseTransition(RenderState &state, EffectId effect, const TransitionInput &input,
                                             bool marksAlbedo, bool marksBilinear)
{
    TransitionOutput transition;
    if (!TryPrepareTransition(effect, state.inputs.currentTime, input, transition))
    {
        return;
    }

    EffectBasePush push{};
    push.transition = {
        transition.transitionType,
        transition.transitionBeginTime,
        transition.transitionDuration,
    };

    if (DispatchReadyEffect(state, effect, &push, sizeof(push)))
    {
        state.sourceIsPing = !state.sourceIsPing;
        state.albedoSampled = state.albedoSampled || marksAlbedo;
        state.bilinearSampled = state.bilinearSampled || marksBilinear;
    }
}

void RhiPostEffectPass::RecordPostFinish(RenderState &state)
{
    PostFinishParams finishParams{};
    if (!BuildPostFinishParams(state.inputs.params, state.inputs.sharpenTechnique, finishParams))
    {
        return;
    }

    if (!EnsureTargetReady(state))
    {
        return;
    }

    nvrhi::IBuffer *const paramsBuffer = postFinishUniforms[state.inputs.frameIndex].Get();
    if (paramsBuffer == nullptr)
    {
        return;
    }

    rhi::writeBuffer(state.inputs.pCommandList, paramsBuffer, &finishParams, sizeof(finishParams));

    state.inputs.timerSink.Begin(state.inputs.pCommandList, rhi::IDTECH8_TIMER_POST_FINISH);
    if (DispatchReadyEffect(state, EFFECT_POST_FINISH, nullptr, 0))
    {
        state.sourceIsPing = !state.sourceIsPing;
    }
    state.inputs.timerSink.End(state.inputs.pCommandList, rhi::IDTECH8_TIMER_POST_FINISH);
}

static bool BuildLiquidLayerUniform(const QrPostEffectsWaterDropsParams *pDrops,
                                    EffectLiquidLayerUniform &outUniform)
{
    outUniform = {};
    if (pDrops == nullptr || pDrops->isActive == 0)
    {
        return false;
    }

    const float wetness = ClampFiniteOrDefault(pDrops->wetness, 0.0f, 1.0f, 0.0f);
    const float intensity = ClampFiniteOrDefault(pDrops->intensity, 0.0f, 2.0f, 0.0f);
    if (wetness <= 1e-4f || intensity <= 1e-4f)
    {
        return false;
    }

    outUniform.pack0[0] = 1.0f;
    outUniform.pack0[1] = ClampFiniteOrDefault(pDrops->elapsed, 0.0f, 10000.0f, 0.0f);
    outUniform.pack0[2] = intensity;
    outUniform.pack0[3] = ClampFiniteOrDefault(pDrops->density, 0.25f, 2.0f, 1.0f);
    outUniform.pack1[0] = ClampFiniteOrDefault(pDrops->flowSpeed, 0.1f, 3.0f, 1.0f);
    outUniform.pack1[1] = ClampFiniteOrDefault(pDrops->tint.data[0], 0.0f, 2.0f, 1.0f);
    outUniform.pack1[2] = ClampFiniteOrDefault(pDrops->tint.data[1], 0.0f, 2.0f, 1.0f);
    outUniform.pack1[3] = ClampFiniteOrDefault(pDrops->tint.data[2], 0.0f, 2.0f, 1.0f);
    return true;
}

static uint32_t PopulateScreenDropsUniform(
    const QrPostEffectsScreenDropsParams *pScreen,
    EffectWaterDropsUniform &ubo)
{
    if (pScreen == nullptr || pScreen->isActive == 0 || pScreen->dropCount == 0u)
    {
        return 0u;
    }

    const float bloodIntensity = ClampFiniteOrDefault(pScreen->bloodIntensity, 0.0f, 2.0f, 0.0f);
    const float acidIntensity = ClampFiniteOrDefault(pScreen->acidIntensity, 0.0f, 2.0f, 0.0f);
    ubo.bloodMeta[0] = bloodIntensity;
    ubo.bloodMeta[1] = ClampFiniteOrDefault(pScreen->bloodTint.data[0], 0.0f, 2.0f, 0.85f);
    ubo.bloodMeta[2] = ClampFiniteOrDefault(pScreen->bloodTint.data[1], 0.0f, 2.0f, 0.032f);
    ubo.bloodMeta[3] = ClampFiniteOrDefault(pScreen->bloodTint.data[2], 0.0f, 2.0f, 0.018f);

    ubo.acidSplashMeta[0] = acidIntensity;
    ubo.acidSplashMeta[1] = ClampFiniteOrDefault(pScreen->acidTint.data[0], 0.0f, 2.0f, 0.1946f);
    ubo.acidSplashMeta[2] = ClampFiniteOrDefault(pScreen->acidTint.data[1], 0.0f, 2.0f, 0.2747f);
    ubo.acidSplashMeta[3] = ClampFiniteOrDefault(pScreen->acidTint.data[2], 0.0f, 2.0f, 0.0075f);

    uint32_t validDropCount = 0u;
    const uint32_t capped = std::min<uint32_t>(pScreen->dropCount, QR_MAX_SCREEN_LIQUID_DROPS);
    for (uint32_t i = 0u; i < capped; ++i)
    {
        const QrScreenLiquidDrop &src = pScreen->drops[i];
        const bool isAcid = (src.kind == QR_SCREEN_LIQUID_DROP_ACID);
        if ((isAcid && acidIntensity <= 1e-4f) || (!isAcid && bloodIntensity <= 1e-4f))
        {
            continue;
        }
        const float radius = ClampFiniteOrDefault(src.radius, 0.0f, 0.25f, 0.0f);
        if (radius <= 1e-4f)
        {
            continue;
        }
        EffectScreenDropUniform &dst = ubo.drops[validDropCount++];
        dst.posAndRadius[0] = ClampFiniteOrDefault(src.x, -2.5f, 2.5f, 0.0f);
        dst.posAndRadius[1] = ClampFiniteOrDefault(src.y, -2.5f, 2.5f, 0.0f);
        dst.posAndRadius[2] = radius;
        dst.posAndRadius[3] = ClampFiniteOrDefault(src.trailLength, 0.0f, 1.5f, 0.0f);
        dst.params[0] = ClampFiniteOrDefault(src.seed, -10000.0f, 10000.0f, 0.0f);
        dst.params[1] = ClampFiniteOrDefault(src.surge, 0.0f, 1.0f, 0.0f);
        dst.params[2] = isAcid ? 1.0f : 0.0f;
        dst.params[3] = ClampFiniteOrDefault(src.wiggleAmp, 0.0f, 2.5f, 0.6f);
    }
    ubo.gravityMeta[0] = ClampFiniteOrDefault(pScreen->gravityDirX, -1.0f, 1.0f, 0.0f);
    ubo.gravityMeta[1] = ClampFiniteOrDefault(pScreen->gravityDirY, -1.0f, 1.0f, 0.0f);
    return validDropCount;
}

static bool BuildUnderwaterUniform(const RhiPostEffectPass::RenderInputs &inputs,
                                   EffectUnderwaterUniform &outUniform)
{
    outUniform = {};
    const bool submerged =
        inputs.cameraMediaType == MEDIA_TYPE_WATER || inputs.cameraMediaType == MEDIA_TYPE_ACID;
    const bool ignoreCameraMedia =
        inputs.params.pScreenLiquids != nullptr &&
        (inputs.params.pScreenLiquids->flags & QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT) != 0u;
    if (!submerged || ignoreCameraMedia)
    {
        return false;
    }

    float blurStrength = QR_DEFAULT_UNDERWATER_BLUR_STRENGTH;
    float particleIntensity = QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY;
    float particleDensity = QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY;
    if (const auto *uw = inputs.params.pUnderwater)
    {
        if (uw->isActive == 0)
        {
            return false;
        }
        blurStrength = ClampFiniteOrDefault(uw->blurStrength, 0.0f, 2.0f, QR_DEFAULT_UNDERWATER_BLUR_STRENGTH);
        particleIntensity =
            ClampFiniteOrDefault(uw->particleIntensity, 0.0f, 2.0f, QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY);
        particleDensity =
            ClampFiniteOrDefault(uw->particleDensity, 0.0f, 2.0f, QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY);
    }

    if (blurStrength <= 1e-4f && (particleIntensity <= 1e-4f || particleDensity <= 1e-4f))
    {
        return false;
    }

    outUniform.control[0] = blurStrength;
    outUniform.control[1] = particleIntensity;
    outUniform.control[2] = particleDensity;
    outUniform.control[3] = (inputs.cameraMediaType == MEDIA_TYPE_ACID) ? 1.0f : 0.0f;
    outUniform.tint[0] = 1.0f;
    outUniform.tint[1] = 1.0f;
    outUniform.tint[2] = 1.0f;
    outUniform.tint[3] = std::isfinite(inputs.currentTime) ? inputs.currentTime : 0.0f;
    return true;
}

void RhiPostEffectPass::RecordUnderwater(RenderState &state)
{
    EffectUnderwaterUniform ubo{};
    if (!BuildUnderwaterUniform(state.inputs, ubo))
    {
        return;
    }

    if (!EnsureTargetReady(state))
    {
        return;
    }

    nvrhi::IBuffer *const paramsBuffer =
        (state.inputs.frameIndex < MAX_FRAMES_IN_FLIGHT) ? underwaterUniforms[state.inputs.frameIndex].Get() : nullptr;
    if (paramsBuffer == nullptr)
    {
        return;
    }

    for (uint32_t i = 0; i < UNDERWATER_SRV_COUNT; i++)
    {
        bool seen = false;
        for (uint32_t j = 0; j < i; j++)
        {
            if (state.pTarget->textures[UNDERWATER_SRV_SLOTS[j]] ==
                state.pTarget->textures[UNDERWATER_SRV_SLOTS[i]])
            {
                seen = true;
                break;
            }
        }
        if (seen)
        {
            continue;
        }
        state.inputs.pCommandList->beginTrackingTextureState(
            state.pTarget->textures[UNDERWATER_SRV_SLOTS[i]], nvrhi::AllSubresources,
            nvrhi::ResourceStates::UnorderedAccess);
    }

    rhi::writeBuffer(state.inputs.pCommandList, paramsBuffer, &ubo, sizeof(ubo));

    if (DispatchReadyEffect(state, EFFECT_UNDERWATER, nullptr, 0))
    {
        state.sourceIsPing = !state.sourceIsPing;
        state.bilinearSampled = true;
        state.underwaterSampled = true;
    }
}

void RhiPostEffectPass::RecordWaterDrops(RenderState &state)
{
    EffectWaterDropsUniform ubo{};
    const bool hasWater = BuildLiquidLayerUniform(state.inputs.params.pWaterDrops, ubo.water);
    const bool hasAcidEmerge = BuildLiquidLayerUniform(state.inputs.params.pAcidDrops, ubo.acidEmerge);

    const uint32_t validDropCount = PopulateScreenDropsUniform(state.inputs.params.pScreenDrops, ubo);
    ubo.counts[0] = validDropCount;

    if (!hasWater && !hasAcidEmerge && validDropCount == 0u)
    {
        return;
    }

    if (!EnsureTargetReady(state))
    {
        return;
    }

    nvrhi::IBuffer *const paramsBuffer =
        (state.inputs.frameIndex < MAX_FRAMES_IN_FLIGHT) ? waterDropsUniforms[state.inputs.frameIndex].Get() : nullptr;
    if (paramsBuffer == nullptr)
    {
        return;
    }

    rhi::writeBuffer(state.inputs.pCommandList, paramsBuffer, &ubo, sizeof(ubo));

    if (DispatchReadyEffect(state, EFFECT_WATER_DROPS, nullptr, 0))
    {
        state.sourceIsPing = !state.sourceIsPing;
        state.bilinearSampled = true;
    }
}

void RhiPostEffectPass::FinalizeRenderStates(const RenderState &state) const
{
    if (state.pTarget == nullptr)
    {
        return;
    }

    if (state.albedoSampled)
    {
        state.inputs.pCommandList->setTextureState(state.pTarget->textures[IMAGE_ALBEDO], nvrhi::AllSubresources,
                                                   nvrhi::ResourceStates::UnorderedAccess);
    }

    if (state.underwaterSampled)
    {
        for (uint32_t i = 0; i < UNDERWATER_SRV_COUNT; i++)
        {
            state.inputs.pCommandList->setTextureState(
                state.pTarget->textures[UNDERWATER_SRV_SLOTS[i]], nvrhi::AllSubresources,
                nvrhi::ResourceStates::UnorderedAccess);
        }
    }

    if (!state.sourceIsPing && !state.inputs.allowPongOutput)
    {
        state.inputs.timerSink.Begin(state.inputs.pCommandList, rhi::IDTECH8_TIMER_POST_COPY);
        CopyPongToPing(state.inputs.pCommandList, *state.pTarget);
        state.inputs.timerSink.End(state.inputs.pCommandList, rhi::IDTECH8_TIMER_POST_COPY);
    }
    else if (state.bilinearSampled || !state.sourceIsPing)
    {
        state.inputs.pCommandList->setTextureState(state.pTarget->textures[IMAGE_PING], nvrhi::AllSubresources,
                                                   nvrhi::ResourceStates::UnorderedAccess);
        state.inputs.pCommandList->setTextureState(state.pTarget->textures[IMAGE_PONG], nvrhi::AllSubresources,
                                                   nvrhi::ResourceStates::UnorderedAccess);
    }

    state.inputs.pCommandList->commitBarriers();
}

void RhiPostEffectPass::Render(const RenderInputs &inputs)
{
    if (!created || inputs.pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    lastOutputIsPong[inputs.frameIndex] = false;

    RenderState state{
        inputs,
        nullptr,
        false,
        true,
        false,
        false,
        false,
        Utils::GetWorkGroupCount(inputs.upscaledWidth, EFFECT_GROUP_SIZE),
        Utils::GetWorkGroupCount(inputs.upscaledHeight, EFFECT_GROUP_SIZE),
    };

    RecordColorTint(state);
    RecordBaseTransition(state, EFFECT_INVERSE_BW, MakeTransitionInput(inputs.params.pInverseBlackAndWhite), true, false);
    RecordBaseTransition(state, EFFECT_HUE_SHIFT, MakeTransitionInput(inputs.params.pHueShift), true, false);
    RecordPostFinish(state);
    RecordUnderwater(state);
    RecordBaseTransition(state, EFFECT_DISTORTED_SIDES, MakeTransitionInput(inputs.params.pDistortedSides), false, true);
    RecordBaseTransition(state, EFFECT_RADIAL_BLUR, MakeTransitionInput(inputs.params.pRadialBlur), false, true);
    RecordWaterDrops(state);

    FinalizeRenderStates(state);

    if (state.pTarget != nullptr && !state.sourceIsPing && state.inputs.allowPongOutput)
    {
        lastOutputIsPong[inputs.frameIndex] = true;
    }
}

void RhiPostEffectPass::Render(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               const Framebuffers *pFramebuffers,
                               uint32_t renderWidth,
                               uint32_t renderHeight,
                               uint32_t upscaledWidth,
                               uint32_t upscaledHeight,
                               float currentTime,
                               nvrhi::IBuffer *pUniformBuffer,
                               const QrDrawFramePostEffectsParams &params)
{
    const RenderInputs inputs = {
        pCommandList,
        frameIndex,
        pFramebuffers,
        renderWidth,
        renderHeight,
        upscaledWidth,
        upscaledHeight,
        currentTime,
        pUniformBuffer,
        params,
        QR_RENDER_SHARPEN_TECHNIQUE_NONE,
    };
    Render(inputs);
}

void RhiPostEffectPass::RenderPostUi(nvrhi::ICommandList *pCommandList,
                                     uint32_t frameIndex,
                                     const Framebuffers *pFramebuffers,
                                     uint32_t renderWidth,
                                     uint32_t renderHeight,
                                     uint32_t upscaledWidth,
                                     uint32_t upscaledHeight,
                                     float currentTime,
                                     nvrhi::IBuffer *pUniformBuffer,
                                     const QrDrawFramePostEffectsParams &params,
                                     uint32_t frameId)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const bool runWipe = params.pWipe != nullptr && wipeAvailable;
    if (!runWipe)
    {
        return;
    }

    Target *pTarget = PrepareFrame(frameIndex, pFramebuffers, renderWidth, renderHeight,
                                   upscaledWidth, upscaledHeight, pUniformBuffer);
    if (pTarget == nullptr)
    {
        return;
    }

    AnnounceImage(pCommandList, *pTarget, IMAGE_PING);
    AnnounceImage(pCommandList, *pTarget, IMAGE_PONG);

    bool sourceIsPing = true;
    const WipeArgs wipeArgs = {
        pCommandList,
        pTarget,
        frameIndex,
        params.pWipe,
        upscaledWidth,
        upscaledHeight,
        currentTime,
        frameId,
        sourceIsPing,
    };
    if (RecordWipe(wipeArgs))
    {
        sourceIsPing = !sourceIsPing;
    }

    if (!sourceIsPing)
    {
        CopyPongToPing(pCommandList, *pTarget);
    }

    pCommandList->commitBarriers();
}

void RhiPostEffectPass::ReleaseTargets()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        ReleaseTarget(targets[i]);
        lastOutputIsPong[i] = false;
    }
}

void RhiPostEffectPass::ResetLastOutput(uint32_t frameIndex)
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        lastOutputIsPong[frameIndex] = false;
    }
}

nvrhi::ITexture *RhiPostEffectPass::GetLastOutputTexture(uint32_t frameIndex) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT || !lastOutputIsPong[frameIndex])
    {
        return nullptr;
    }

    return targets[frameIndex].textures[IMAGE_PONG].Get();
}

bool RhiPostEffectPass::FetchAndValidateFramebuffers(uint32_t frameIndex,
                                                     const Framebuffers *pFramebuffers,
                                                     const TargetResolution &resolution,
                                                     FrameImageInfo &outInfo)
{
    const ResolutionState resolutionState = {
        resolution.renderWidth,
        resolution.renderHeight,
        resolution.upscaledWidth,
        resolution.upscaledHeight,
    };

    const VkExtent2D expectedExtents[IMAGE_COUNT] =
    {
        { resolution.upscaledWidth, resolution.upscaledHeight },
        { resolution.upscaledWidth, resolution.upscaledHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.upscaledWidth, resolution.upscaledHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.renderWidth, resolution.renderHeight },
        { resolution.renderWidth, resolution.renderHeight },
    };

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        if (i == IMAGE_WIPE_SOURCE && !wipeAvailable)
        {
            continue;
        }

        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(POST_EFFECT_FB_IMAGES[i], frameIndex, resolutionState);

        outInfo.handles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        outInfo.views[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        outInfo.formats[i] = format;
        outInfo.extents[i] = extent;

        if (outInfo.handles[i] == 0)
        {
            if (!warnedMissingFramebuffers)
            {
                warnedMissingFramebuffers = true;
                LogMessage(print, "Warning: RHI: the post-effect pass got no framebuffer image, the chain is skipped");
            }
            return false;
        }

        const bool isLazyStub = pFramebuffers->IsLazyStubImage(POST_EFFECT_FB_IMAGES[i]);
        if (!isLazyStub &&
            (extent.width != expectedExtents[i].width || extent.height != expectedExtents[i].height))
        {
            if (!warnedUnexpectedSize)
            {
                warnedUnexpectedSize = true;
                LogMessage(print, std::string("Warning: RHI: the post-effect pass got \"") +
                                      ShFramebuffers_DebugNames[POST_EFFECT_FB_IMAGES[i]] +
                                      "\", which is not sized as the module expects; the chain is skipped");
            }
            return false;
        }
    }

    return true;
}

bool RhiPostEffectPass::UpdateTargetImages(Target &target,
                                           uint32_t frameIndex,
                                           const TargetResolution &resolution,
                                           const FrameImageInfo &info)
{
    bool framebuffersChanged = target.renderWidth != resolution.renderWidth ||
                               target.renderHeight != resolution.renderHeight ||
                               target.upscaledWidth != resolution.upscaledWidth ||
                               target.upscaledHeight != resolution.upscaledHeight;

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != info.handles[i];
    }

    if (!framebuffersChanged)
    {
        return true;
    }

    ReleaseTarget(target);

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        if (info.handles[i] == 0)
        {
            continue;
        }

        uint32_t duplicateOf = IMAGE_COUNT;
        for (uint32_t j = 0; j < i; j++)
        {
            if (info.handles[j] == info.handles[i] && info.views[j] == info.views[i])
            {
                duplicateOf = j;
                break;
            }
        }
        if (duplicateOf < IMAGE_COUNT)
        {
            target.textures[i] = target.textures[duplicateOf];
            continue;
        }

        const std::string debugName = std::string("RhiPostEffectPass ") +
                                      ShFramebuffers_DebugNames[POST_EFFECT_FB_IMAGES[i]] +
                                      " frame " + std::to_string(frameIndex);

        target.textures[i] = rhi::wrapEngineStorageImage(
            device, info.handles[i], info.views[i], info.formats[i],
            info.extents[i].width, info.extents[i].height, debugName);

        if (target.textures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap a post-effect pass framebuffer image");
            ReleaseTarget(target);
            return false;
        }
    }

    std::memcpy(target.imageHandles, info.handles, sizeof(target.imageHandles));
    target.renderWidth = resolution.renderWidth;
    target.renderHeight = resolution.renderHeight;
    target.upscaledWidth = resolution.upscaledWidth;
    target.upscaledHeight = resolution.upscaledHeight;
    return true;
}

RhiPostEffectPass::Target *RhiPostEffectPass::PrepareFrame(uint32_t frameIndex,
                                                           const Framebuffers *pFramebuffers,
                                                           uint32_t renderWidth,
                                                           uint32_t renderHeight,
                                                           uint32_t upscaledWidth,
                                                           uint32_t upscaledHeight,
                                                           nvrhi::IBuffer *pUniformBuffer)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the post-effect pass got no engine framebuffers, the chain is skipped");
        }
        return nullptr;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the post-effect pass got no global uniform, the chain is skipped");
        }
        return nullptr;
    }

    if (upscaledWidth == 0 || upscaledHeight == 0)
    {
        return nullptr;
    }

    const TargetResolution resolution = { renderWidth, renderHeight, upscaledWidth, upscaledHeight };
    FrameImageInfo info;
    if (!FetchAndValidateFramebuffers(frameIndex, pFramebuffers, resolution, info))
    {
        return nullptr;
    }

    Target &target = targets[frameIndex];
    if (!UpdateTargetImages(target, frameIndex, resolution, info) ||
        !PrepareFramebufferSets(target) ||
        !PrepareUniformSet(target, pUniformBuffer))
    {
        return nullptr;
    }

    return &target;
}

bool RhiPostEffectPass::PrepareBilinearFramebufferSets(Target &target)
{
    if (target.bilinearPingSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), dummyUavTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), dummySrvTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT, linearSampler));

        target.bilinearPingSet = device->createBindingSet(setDesc, bilinearFramebufferLayout);
    }

    if (target.bilinearPongSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), dummyUavTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), dummySrvTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT, linearSampler));

        target.bilinearPongSet = device->createBindingSet(setDesc, bilinearFramebufferLayout);
    }

    if (target.bilinearPingSet == nullptr || target.bilinearPongSet == nullptr)
    {
        if (!warnedFailedSet)
        {
            warnedFailedSet = true;
            LogMessage(print, "Warning: RHI: failed to create the post-effect bilinear set, the chain is skipped");
        }
        return false;
    }

    return true;
}

void RhiPostEffectPass::AddUnderwaterFramebufferSrvs(nvrhi::BindingSetDesc &setDesc, const nvrhi::TextureHandle *textures)
{
    static_assert(std::size(POST_EFFECT_FB_IMAGES) == IMAGE_COUNT,
                  "POST_EFFECT_FB_IMAGES must match RhiPostEffectPass::ImageSlot count");
    for (uint32_t i = 0; i < UNDERWATER_SRV_COUNT; i++)
    {
        const uint32_t slot = UNDERWATER_SRV_SLOTS[i];
        const FramebufferImageIndex fbImg = POST_EFFECT_FB_IMAGES[slot];
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            ShFramebuffers_Sampled_Bindings[fbImg] - FRAMEBUFFER_SRV_OFFSET, textures[slot]));
    }
}

bool RhiPostEffectPass::PrepareUnderwaterFramebufferSets(Target &target)
{
    if (target.underwaterPingSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), dummyUavTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), dummySrvTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT, linearSampler));
        AddUnderwaterFramebufferSrvs(setDesc, target.textures);
        target.underwaterPingSet = device->createBindingSet(setDesc, underwaterFramebufferLayout);
    }

    if (target.underwaterPongSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), dummyUavTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), dummySrvTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(EFFECT_LINEAR_SAMPLER_SLOT, linearSampler));
        AddUnderwaterFramebufferSrvs(setDesc, target.textures);
        target.underwaterPongSet = device->createBindingSet(setDesc, underwaterFramebufferLayout);
    }

    if (target.underwaterPingSet == nullptr || target.underwaterPongSet == nullptr)
    {
        if (!warnedMissingUnderwater)
        {
            warnedMissingUnderwater = true;
            LogMessage(print, "Warning: RHI: failed to create the post-effect underwater binding set, the pass is skipped");
        }
        return false;
    }

    return true;
}

bool RhiPostEffectPass::PrepareFramebufferSets(Target &target)
{
    if (target.simpleSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));

        target.simpleSet = device->createBindingSet(setDesc, simpleFramebufferLayout);

        if (target.simpleSet == nullptr)
        {
            if (!warnedFailedSet)
            {
                warnedFailedSet = true;
                LogMessage(print, "Warning: RHI: failed to create the post-effect framebuffer set, the chain is skipped");
            }
            return false;
        }
    }

    if (!PrepareBilinearFramebufferSets(target) || !PrepareUnderwaterFramebufferSets(target))
    {
        return false;
    }

    if (target.albedoSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_ALBEDO), target.textures[IMAGE_ALBEDO]));

        target.albedoSet = device->createBindingSet(setDesc, albedoFramebufferLayout);

        if (target.albedoSet == nullptr && !warnedMissingAlbedo)
        {
            warnedMissingAlbedo = true;
            LogMessage(print, "Warning: RHI: failed to create the post-effect ALBEDO set, the inverse-BW and hue-shift effects are skipped");
        }
    }

    if (wipeAvailable && target.wipeSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            static_cast<uint32_t>(FB_IMAGE_INDEX_WIPE_EFFECT_SOURCE), target.textures[IMAGE_WIPE_SOURCE]));

        target.wipeSet = device->createBindingSet(setDesc, wipeFramebufferLayout);

        if (target.wipeSet == nullptr && !warnedMissingWipe)
        {
            warnedMissingWipe = true;
            LogMessage(print, "Warning: RHI: failed to create the post-effect wipe set, the wipe is skipped");
        }
    }

    return true;
}

bool RhiPostEffectPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the post-effect pass needs the global uniform as a static constant-buffer wrap");
        }
        return false;
    }

    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }
    target.uniformSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));

    target.uniformSet = device->createBindingSet(setDesc, uniformLayout);

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the post-effect uniform set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiPostEffectPass::SetupSimple(EffectId effect, float currentTime, bool isActive,
                                    float transitionDurationIn, float transitionDurationOut)
{
    Transition &transition = effects[effect].transition;
    const float safeTime = std::isfinite(currentTime) ? currentTime : 0.0f;
    const float safeIn = ClampFiniteOrDefault(transitionDurationIn, 0.0f, 1e6f, 0.0f);
    const float safeOut = ClampFiniteOrDefault(transitionDurationOut, 0.0f, 1e6f, 0.0f);

    const bool wasActivePreviously = transition.isCurrentlyActive;
    transition.isCurrentlyActive = isActive;

    if (wasActivePreviously != transition.isCurrentlyActive)
    {
        transition.transitionType = transition.isCurrentlyActive ? 0u : 1u;
        transition.transitionBeginTime = safeTime;
        transition.transitionDuration = transition.isCurrentlyActive ? safeIn : safeOut;
    }

    if (safeTime < transition.transitionBeginTime)
    {
        if (!transition.isCurrentlyActive)
        {
            transition = {};
            return false;
        }
        transition.transitionBeginTime = safeTime;
    }

    if (transition.isCurrentlyActive)
    {
        return true;
    }

    if (transition.transitionType == 1 && transition.transitionDuration > 0.0f &&
        (safeTime - transition.transitionBeginTime) < transition.transitionDuration)
    {
        return true;
    }

    transition = {};
    return false;
}

void RhiPostEffectPass::SetupNull(EffectId effect)
{
    effects[effect].transition = {};
}

nvrhi::IBindingSet *RhiPostEffectPass::SelectFramebufferBindingSet(const Target &target,
                                                                   EffectId effect,
                                                                   bool sourceIsPing)
{
    if (effect == EFFECT_COLOR_TINT || effect == EFFECT_DISTORTED_SIDES ||
        effect == EFFECT_RADIAL_BLUR || effect == EFFECT_WATER_DROPS)
    {
        return sourceIsPing ? target.bilinearPingSet.Get() : target.bilinearPongSet.Get();
    }
    if (effect == EFFECT_UNDERWATER)
    {
        return sourceIsPing ? target.underwaterPingSet.Get() : target.underwaterPongSet.Get();
    }
    if (effect == EFFECT_INVERSE_BW || effect == EFFECT_HUE_SHIFT)
    {
        return target.albedoSet;
    }
    if (effect == EFFECT_WIPE)
    {
        return target.wipeSet;
    }
    return target.simpleSet;
}

bool RhiPostEffectPass::BindEffectResources(const DispatchArgs &args, nvrhi::ComputeState &computeState) const
{
    Target &target = *args.pTarget;
    const Effect &state = effects[args.effect];

    nvrhi::IComputePipeline *pipeline = state.pipelines[args.sourceIsPing ? 1 : 0];
    nvrhi::IBindingSet *framebufferSet = SelectFramebufferBindingSet(target, args.effect, args.sourceIsPing);
    if (pipeline == nullptr || target.uniformSet == nullptr || framebufferSet == nullptr)
    {
        return false;
    }

    computeState.setPipeline(pipeline);
    computeState.addBindingSet(framebufferSet);
    computeState.addBindingSet(target.uniformSet);

    if (args.effect == EFFECT_POST_FINISH || args.effect == EFFECT_UNDERWATER || args.effect == EFFECT_WATER_DROPS)
    {
        const nvrhi::BindingSetHandle *sets = waterDropsSets;
        if (args.effect == EFFECT_POST_FINISH)
        {
            sets = postFinishSets;
        }
        else if (args.effect == EFFECT_UNDERWATER)
        {
            sets = underwaterSets;
        }
        nvrhi::IBindingSet *paramSet =
            (args.frameIndex < MAX_FRAMES_IN_FLIGHT) ? sets[args.frameIndex].Get() : nullptr;
        if (paramSet == nullptr)
        {
            return false;
        }
        computeState.addBindingSet(paramSet);
    }

    return true;
}

bool RhiPostEffectPass::DispatchEffect(const DispatchArgs &args) const
{
    if (args.pCommandList == nullptr || args.pTarget == nullptr || args.effect >= EFFECT_COUNT)
    {
        return false;
    }

    nvrhi::ComputeState computeState;
    if (!BindEffectResources(args, computeState))
    {
        return false;
    }

    if (args.effect == EFFECT_WIPE)
    {
        args.pCommandList->beginTrackingTextureState(args.pTarget->textures[IMAGE_WIPE_SOURCE],
                                                     nvrhi::AllSubresources,
                                                     nvrhi::ResourceStates::UnorderedAccess);
    }

    args.pCommandList->setComputeState(computeState);

    if (args.pPushConstant != nullptr && args.pushConstantSize > 0)
    {
        args.pCommandList->setPushConstants(args.pPushConstant, args.pushConstantSize);
    }

    args.pCommandList->dispatch(args.groupsX, args.groupsY, 1);

    const ImageSlot targetSlot = args.sourceIsPing ? IMAGE_PONG : IMAGE_PING;
    args.pCommandList->setTextureState(args.pTarget->textures[targetSlot],
                                       nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);

    return true;
}

bool RhiPostEffectPass::RecordWipe(const WipeArgs &args)
{
    if (args.pTarget == nullptr || args.pParams == nullptr)
    {
        return false;
    }

    wipePush.stripWidthInPixels =
        static_cast<uint32_t>(static_cast<float>(args.upscaledWidth) *
                              std::clamp(args.pParams->stripWidth, 0.0f, 1.0f));

    if (args.pParams->beginNow)
    {
        wipePush.startFrameId = args.currentFrameId;
        wipePush.beginTime = args.currentTime;
        wipePush.endTime = args.currentTime + args.pParams->duration;
    }

    if (args.currentTime < wipePush.beginTime)
    {
        wipePush.beginTime = 0.0f;
        wipePush.endTime = 0.0f;
        return false;
    }

    if (wipePush.stripWidthInPixels == 0 ||
        wipePush.beginTime >= wipePush.endTime ||
        args.currentTime >= wipePush.endTime)
    {
        return false;
    }

    if (args.pParams->beginNow)
    {
        if (!warnedWipeCapture)
        {
            warnedWipeCapture = true;
            LogMessage(print, "Warning: RHI: the post-effect wipe asked for its beginNow capture, which the RHI module does not record; the wipe is skipped");
        }
        return false;
    }

    const DispatchArgs dispatchArgs = {
        args.pCommandList,
        args.pTarget,
        args.frameIndex,
        EFFECT_WIPE,
        args.sourceIsPing,
        &wipePush,
        sizeof(wipePush),
        Utils::GetWorkGroupCount(args.upscaledWidth, EFFECT_GROUP_SIZE),
        Utils::GetWorkGroupCount(args.upscaledHeight, EFFECT_GROUP_SIZE),
    };
    return DispatchEffect(dispatchArgs);
}

void RhiPostEffectPass::AnnounceImage(nvrhi::ICommandList *pCommandList, Target &target, ImageSlot image) const
{
    pCommandList->beginTrackingTextureState(target.textures[image], nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(target.textures[image], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
}

void RhiPostEffectPass::CopyPongToPing(nvrhi::ICommandList *pCommandList, Target &target) const
{
    pCommandList->copyTexture(target.textures[IMAGE_PING], nvrhi::TextureSlice(),
                              target.textures[IMAGE_PONG], nvrhi::TextureSlice());

    pCommandList->setTextureState(target.textures[IMAGE_PING], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(target.textures[IMAGE_PONG], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
}

void RhiPostEffectPass::ReleaseFramebufferSets(Target &target)
{
    if (frameContext != nullptr)
    {
        nvrhi::BindingSetHandle *const sets[] =
        {
            std::addressof(target.simpleSet),
            std::addressof(target.bilinearPingSet),
            std::addressof(target.bilinearPongSet),
            std::addressof(target.underwaterPingSet),
            std::addressof(target.underwaterPongSet),
            std::addressof(target.albedoSet),
            std::addressof(target.wipeSet),
        };
        for (nvrhi::BindingSetHandle *set : sets)
        {
            if (*set != nullptr)
            {
                frameContext->Retire(*set);
            }
        }
    }

    target.simpleSet = nullptr;
    target.bilinearPingSet = nullptr;
    target.bilinearPongSet = nullptr;
    target.underwaterPingSet = nullptr;
    target.underwaterPongSet = nullptr;
    target.albedoSet = nullptr;
    target.wipeSet = nullptr;
}

void RhiPostEffectPass::ReleaseTarget(Target &target)
{
    ReleaseFramebufferSets(target);

    if (frameContext != nullptr)
    {
        for (uint32_t i = 0; i < IMAGE_COUNT; i++)
        {
            if (target.textures[i] == nullptr)
            {
                continue;
            }
            bool seen = false;
            for (uint32_t j = 0; j < i; j++)
            {
                if (target.textures[j] == target.textures[i])
                {
                    seen = true;
                    break;
                }
            }
            if (!seen)
            {
                frameContext->Retire(target.textures[i]);
            }
        }

        if (target.uniformSet != nullptr)
        {
            frameContext->Retire(target.uniformSet);
        }
    }

    for (nvrhi::TextureHandle &texture : target.textures)
    {
        texture = nullptr;
    }

    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.renderWidth = 0;
    target.renderHeight = 0;
    target.upscaledWidth = 0;
    target.upscaledHeight = 0;

    if (&target >= targets && &target < targets + MAX_FRAMES_IN_FLIGHT)
    {
        lastOutputIsPong[&target - targets] = false;
    }
}

bool RhiPostEffectPass::LoadShader(const char *pFileName, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    result = rhi::loadShader(device, path, nvrhi::ShaderType::Compute, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the post-effect pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
