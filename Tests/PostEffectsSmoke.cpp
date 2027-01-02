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

#include "VulkanTestContext.h"
#include "Matrix.h"
#include "RHI/RhiPipeline.h"
#include "RHI/RhiExposureHistory.h"
#include "Generated/ShaderCommonC.h"
#include "Generated/ShaderCommonCFramebuf.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numeric>

using namespace qray;

namespace
{

uint32_t UavBinding(FramebufferImageIndex image)
{
    return ShFramebuffers_Bindings[image];
}

uint32_t SrvBinding(FramebufferImageIndex image)
{
    return ShFramebuffers_Sampled_Bindings[image];
}

uint32_t SamplerBinding(FramebufferImageIndex image)
{
    const uint32_t binding = ShFramebuffers_Sampler_Bindings[image];
    Require(binding != FB_SAMPLER_INVALID_BINDING, "generated framebuffer sampler binding");
    return binding;
}

nvrhi::BindingLayoutHandle Layout(nvrhi::IDevice *device, std::initializer_list<nvrhi::BindingLayoutItem> items)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0)
        .setUnorderedAccessViewOffset(0).setConstantBufferOffset(0).setSamplerOffset(0));
    for (auto item : items) desc.addItem(item);
    auto layout = device->createBindingLayout(desc);
    Require(layout != nullptr, "create test layout");
    return layout;
}

nvrhi::ComputePipelineHandle Pipeline(nvrhi::IDevice *device, const std::string &path,
    std::initializer_list<nvrhi::IBindingLayout *> layouts)
{
    auto shader = rhi::loadShader(device, path, nvrhi::ShaderType::Compute, path);
    Require(shader != nullptr, "load " + path);
    nvrhi::ComputePipelineDesc desc;
    desc.CS = shader;
    for (auto layout : layouts) desc.addBindingLayout(layout);
    auto pipeline = device->createComputePipeline(desc);
    Require(pipeline != nullptr, "create " + path);
    return pipeline;
}

float Half(uint16_t bits)
{
    const unsigned exponent = (bits >> 10) & 31;
    const float value = exponent == 0 ? std::ldexp(float(bits & 1023), -24)
        : exponent == 31 ? std::bit_cast<float>(uint32_t(0x7f800000 | ((bits & 1023) << 13)))
        : std::ldexp(1.0f + float(bits & 1023) / 1024.0f, int(exponent) - 15);
    return bits & 0x8000 ? -value : value;
}

float UnsignedFloat(uint32_t bits, unsigned mantissaBits)
{
    const uint32_t mantissa = bits & ((1u << mantissaBits) - 1u);
    const uint32_t exponent = bits >> mantissaBits;
    return exponent == 0 ? std::ldexp(float(mantissa), -14 - int(mantissaBits))
        : exponent == 31 ? std::numeric_limits<float>::infinity()
        : std::ldexp(1.0f + float(mantissa) / float(1u << mantissaBits), int(exponent) - 15);
}

std::vector<float> ReadTexture(nvrhi::IDevice *device, nvrhi::ITexture *texture)
{
    auto desc = texture->getDesc();
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create readback texture");
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "wait for texture");
    size_t pitch = 0;
    auto data = static_cast<const uint8_t *>(device->mapStagingTexture(staging,
        nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(data != nullptr, "map texture");
    std::vector<float> values(size_t(desc.width) * desc.height);
    for (uint32_t y = 0; y < desc.height; y++)
        for (uint32_t x = 0; x < desc.width; x++)
        {
            if (desc.format == nvrhi::Format::RGBA16_FLOAT)
                values[size_t(y) * desc.width + x] = Half(reinterpret_cast<const uint16_t *>(data + y * pitch)[x * 4]);
            else
                values[size_t(y) * desc.width + x] = UnsignedFloat(
                    reinterpret_cast<const uint32_t *>(data + y * pitch)[x] & 0x7ffu, 6);
        }
    device->unmapStagingTexture(staging);
    return values;
}

std::vector<float> ReadTextureRGBA(nvrhi::IDevice *device, nvrhi::ITexture *texture)
{
    auto desc = texture->getDesc();
    Require(desc.format == nvrhi::Format::RGBA16_FLOAT || desc.format == nvrhi::Format::R11G11B10_FLOAT,
        "supported color readback format");
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create readback texture");
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "wait for texture");
    size_t pitch = 0;
    auto data = static_cast<const uint8_t *>(device->mapStagingTexture(staging,
        nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(data != nullptr, "map texture");
    std::vector<float> values(size_t(desc.width) * desc.height * 4);
    for (uint32_t y = 0; y < desc.height; y++)
        for (uint32_t x = 0; x < desc.width; x++)
        {
            const size_t pixel = (size_t(y) * desc.width + x) * 4;
            if (desc.format == nvrhi::Format::RGBA16_FLOAT)
            {
                for (uint32_t c = 0; c < 4; c++)
                    values[pixel + c] = Half(reinterpret_cast<const uint16_t *>(data + y * pitch)[x * 4 + c]);
            }
            else
            {
                const uint32_t bits = reinterpret_cast<const uint32_t *>(data + y * pitch)[x];
                values[pixel] = UnsignedFloat(bits & 0x7ffu, 6);
                values[pixel + 1] = UnsignedFloat((bits >> 11) & 0x7ffu, 6);
                values[pixel + 2] = UnsignedFloat(bits >> 22, 5);
            }
        }
    device->unmapStagingTexture(staging);
    return values;
}

class ExposureProbe
{
public:
    ExposureProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        histogramLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_PRE_FINAL))});
        emptyLayout = Layout(device, {});
        uniformLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        exposureLayout = Layout(device, {nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0)});
        histogram = Pipeline(device, shaders + "/CmLuminanceHistogram.comp.spv",
            {histogramLayout, uniformLayout, exposureLayout});
        average = Pipeline(device, shaders + "/CmLuminanceAvg.comp.spv",
            {emptyLayout, uniformLayout, exposureLayout});
        emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);

        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(ShGlobalUniform);
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        desc.keepInitialState = true;
        uniform = device->createBuffer(desc);
        uniformSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, uniform)), uniformLayout);
        desc = {};
        desc.byteSize = sizeof(ShTonemapping);
        desc.structStride = sizeof(ShTonemapping);
        desc.canHaveUAVs = true;
        desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        desc.keepInitialState = true;
        for (size_t i = 0; i < exposure.size(); i++)
        {
            exposure[i] = device->createBuffer(desc);
            exposureSets[i] = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
                nvrhi::BindingSetItem::StructuredBuffer_UAV(0, exposure[i])), exposureLayout);
            Require(exposure[i] != nullptr && exposureSets[i] != nullptr, "create exposure slot");
        }
        desc = {};
        desc.byteSize = sizeof(ShTonemapping);
        desc.cpuAccess = nvrhi::CpuAccessMode::Read;
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;
        readback = device->createBuffer(desc);
        Require(uniform != nullptr && uniformSet != nullptr && readback != nullptr && emptySet != nullptr,
            "create exposure probe resources");
    }

    struct ExposureRunConfig
    {
        bool reset = true;
        float dt = 1.0f / 60.0f;
        float low = 0.0f;
        float high = 100.0f;
        float minLuminance = 0.0001f;
        float maxLuminance = 64.0f;
        uint32_t tonemapType = 0u;
    };

    ShTonemapping Run(uint32_t width, uint32_t height, std::vector<float> &pixels,
        bool reset, float dt, float low = 0.0f, float high = 100.0f)
    {
        ExposureRunConfig cfg{};
        cfg.reset = reset;
        cfg.dt = dt;
        cfg.low = low;
        cfg.high = high;
        return RunWithConfig(width, height, pixels, cfg);
    }

    ShTonemapping RunWithConfig(uint32_t width, uint32_t height, const std::vector<float> &pixels,
        const ExposureRunConfig &cfg)
    {
        nvrhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = nvrhi::Format::RGBA32_FLOAT;
        desc.isShaderResource = true;
        desc.initialState = nvrhi::ResourceStates::ShaderResource;
        desc.keepInitialState = true;
        auto input = device->createTexture(desc);
        auto inputSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_PRE_FINAL), input)), histogramLayout);
        Require(input != nullptr && inputSet != nullptr, "create exposure input");

        ShGlobalUniform frame{};
        frame.renderWidth = width;
        frame.renderHeight = height;
        ShTonemapping settings{};
        settings.tmExposureSpeedUp = 3.0f;
        settings.tmExposureSpeedDown = 1.0f;
        settings.tmLowPercentile = cfg.low;
        settings.tmHighPercentile = cfg.high;
        settings.tmMinLuminance = cfg.minLuminance;
        settings.tmMaxLuminance = cfg.maxLuminance;
        settings.tmNoiseStops = -12.0f;
        settings.tmDynRangeStops = 7.0f;
        settings.tmNoiseBlend = 0.5f;
        settings.tmSlopeBlurSigma = 12.0f;
        settings.frameTime = cfg.dt;
        settings.resetCurve = cfg.reset ? 1u : 0u;
        settings.tonemapType = cfg.tonemapType;

        const uint32_t slot = serial % uint32_t(exposure.size());
        const uint32_t previous = (serial + uint32_t(exposure.size()) - 1) % uint32_t(exposure.size());
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(input, 0, 0, pixels.data(), size_t(width) * sizeof(float) * 4);
        cmd->writeBuffer(uniform, &frame, sizeof(frame));
        if (cfg.reset || serial == 0)
            cmd->writeBuffer(exposure[slot], &settings, sizeof(settings));
        else
        {
            cmd->writeBuffer(exposure[slot], &settings, offsetof(ShTonemapping, histogram));
            rhi::transferExposureHistory(cmd, exposure[previous], exposure[slot]);
        }
        nvrhi::ComputeState state;
        state.pipeline = histogram;
        state.addBindingSet(inputSet).addBindingSet(uniformSet).addBindingSet(exposureSets[slot]);
        cmd->setComputeState(state);
        cmd->dispatch((width + 15) / 16, (height + 15) / 16);
        cmd->setBufferState(exposure[slot], nvrhi::ResourceStates::UnorderedAccess);
        state = {};
        state.pipeline = average;
        state.addBindingSet(emptySet).addBindingSet(uniformSet).addBindingSet(exposureSets[slot]);
        cmd->setComputeState(state);
        cmd->dispatch(1, 1);
        cmd->copyBuffer(readback, 0, exposure[slot], 0, sizeof(settings));
        cmd->close();
        device->executeCommandList(cmd);
        Require(device->waitForIdle(), "wait for exposure");
        auto data = device->mapBuffer(readback, nvrhi::CpuAccessMode::Read);
        Require(data != nullptr, "map exposure");
        ShTonemapping output{};
        std::memcpy(&output, data, sizeof(output));
        device->unmapBuffer(readback);
        serial++;
        Require(std::isfinite(output.avgLuminance) && output.avgLuminance > 0.0f, "finite exposure");
        for (float v : output.curve) Require(std::isfinite(v), "finite tone curve");
        for (auto bin : output.histogram) Require(bin == 0, "histogram cleared");
        return output;
    }

private:
    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle histogramLayout, emptyLayout, uniformLayout, exposureLayout;
    nvrhi::ComputePipelineHandle histogram, average;
    nvrhi::BufferHandle uniform, readback;
    std::array<nvrhi::BufferHandle, 3> exposure;
    std::array<nvrhi::BindingSetHandle, 3> exposureSets;
    nvrhi::BindingSetHandle emptySet, uniformSet;
    uint32_t serial = 0;
};

constexpr uint32_t kPostFinishFlagCas = 1u << 0;
constexpr uint32_t kPostFinishFlagGrading = 1u << 1;
constexpr uint32_t kPostFinishFlagVignette = 1u << 2;
constexpr uint32_t kPostFinishFlagFeedback = 1u << 3;
constexpr uint32_t kPostFinishFlagGrain = 1u << 4;

std::vector<float> Image(uint32_t width, uint32_t height, float value)
{
    auto pixels = std::vector<float>(size_t(width) * height * 4, value);
    for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 1.0f;
    return pixels;
}

void FillRect(std::vector<float> &pixels, uint32_t stride,
              uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1, float value)
{
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = x0; x < x1; x++)
            for (size_t c = 0; c < 3; c++)
                pixels[(size_t(y) * stride + x) * 4 + c] = value;
}

void FillColoredRect(std::vector<float> &image,
                     uint32_t width,
                     uint32_t x0,
                     uint32_t x1,
                     uint32_t y0,
                     uint32_t y1,
                     const std::array<float, 3> &rgb)
{
    for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = x0; x < x1; ++x)
        {
            const size_t idx = (size_t(y) * width + x) * 4u;
            image[idx + 0u] = rgb[0];
            image[idx + 1u] = rgb[1];
            image[idx + 2u] = rgb[2];
        }
}

nvrhi::TextureHandle CreateTexture2D(nvrhi::IDevice *device, uint32_t width, uint32_t height,
                                     nvrhi::Format format, bool isUav)
{
    nvrhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = format;
    desc.isUAV = isUav;
    desc.initialState = isUav ? nvrhi::ResourceStates::UnorderedAccess
                              : nvrhi::ResourceStates::ShaderResource;
    desc.keepInitialState = true;
    auto texture = device->createTexture(desc);
    Require(texture != nullptr, "create 2D test texture");
    return texture;
}

uint16_t FloatToHalf(float value)
{
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const uint32_t absBits = bits & 0x7fffffffu;
    if (absBits >= 0x47800000u)
    {
        return static_cast<uint16_t>(sign | (absBits > 0x7f800000u ? 0x7e00u : 0x7c00u));
    }
    if (absBits < 0x38800000u)
    {
        return static_cast<uint16_t>(sign);
    }
    const uint32_t exp = ((absBits >> 23) - 112u) << 10;
    const uint32_t mant = (absBits & 0x7fffffu) >> 13;
    return static_cast<uint16_t>(sign | exp | mant);
}

std::vector<uint16_t> PackRGBA16F(const std::vector<float> &rgba)
{
    std::vector<uint16_t> packed(rgba.size());
    for (size_t i = 0; i < rgba.size(); i++)
    {
        packed[i] = FloatToHalf(rgba[i]);
    }
    return packed;
}

struct PostFinishTestParams
{
    std::array<float, 4> casAndVignette{0.0f, 0.0f, 0.45f, 1.0f};
    std::array<float, 4> vignetteAndGrain{0.35f, 0.0f, 1.0f, 0.0f};
    std::array<float, 4> feedback0{0.0f, 0.0f, 0.14f, 0.0f};
    std::array<float, 4> pickupColor{1.0f, 0.831373f, 0.482353f, 0.0f};
    std::array<float, 4> gradeBasic{0.0f, 0.0f, 1.0f, 0.18f};
    std::array<float, 4> gradeSat{1.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> gradeLift{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> gradeGamma{1.0f, 1.0f, 1.0f, 0.0f};
    std::array<float, 4> gradeGain{1.0f, 1.0f, 1.0f, 0.0f};
};
static_assert(sizeof(PostFinishTestParams) == 144);

class PostFinishProbe
{
public:
    PostFinishProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        imagesLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING)),
            nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG))});
        uniformLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        paramsLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        pipeline = Pipeline(device, shaders + "/CmPostFinish.comp.spv", {imagesLayout, uniformLayout, paramsLayout});

        nvrhi::BufferDesc uniformDesc;
        uniformDesc.byteSize = sizeof(ShGlobalUniform);
        uniformDesc.isConstantBuffer = true;
        uniformDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        uniformDesc.keepInitialState = true;
        uniform = device->createBuffer(uniformDesc);
        uniformSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, uniform)), uniformLayout);

        nvrhi::BufferDesc paramsDesc;
        paramsDesc.byteSize = sizeof(PostFinishTestParams);
        paramsDesc.isConstantBuffer = true;
        paramsDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        paramsDesc.keepInitialState = true;
        paramsBuffer = device->createBuffer(paramsDesc);
        paramsSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, paramsBuffer)), paramsLayout);

        Require(uniform != nullptr && uniformSet != nullptr && paramsBuffer != nullptr && paramsSet != nullptr,
            "create post finish probe resources");
    }

    std::vector<float> Run(uint32_t width, uint32_t height, float fill,
        const PostFinishTestParams &params, uint32_t frameId = 1u)
    {
        return RunImpl(width, height, fill, nullptr, params, frameId);
    }

    std::vector<float> RunPixels(uint32_t width, uint32_t height, const std::vector<float> &rgba,
        const PostFinishTestParams &params, uint32_t frameId = 1u)
    {
        return RunImpl(width, height, 0.0f, &rgba, params, frameId);
    }

private:
    std::vector<float> RunImpl(uint32_t width, uint32_t height, float fill, const std::vector<float> *rgba,
        const PostFinishTestParams &params, uint32_t frameId)
    {
        auto ping = CreateTexture2D(device, width, height, nvrhi::Format::RGBA16_FLOAT, true);
        auto pong = CreateTexture2D(device, width, height, nvrhi::Format::RGBA16_FLOAT, true);
        auto imageSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING), ping))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG), pong)),
            imagesLayout);
        Require(imageSet != nullptr, "create post finish image set");

        auto cmd = device->createCommandList();
        cmd->open();
        if (rgba != nullptr)
        {
            const auto packed = PackRGBA16F(*rgba);
            cmd->writeTexture(pong, 0, 0, packed.data(), size_t(width) * 4u * sizeof(uint16_t));
        }
        else
        {
            cmd->clearTextureFloat(pong, nvrhi::AllSubresources, nvrhi::Color(fill));
        }
        ShGlobalUniform frame{};
        frame.renderWidth = width;
        frame.renderHeight = height;
        frame.time = 0.25f;
        frame.frameId = frameId;
        cmd->writeBuffer(uniform, &frame, sizeof(frame));
        cmd->writeBuffer(paramsBuffer, &params, sizeof(params));
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(imageSet).addBindingSet(uniformSet).addBindingSet(paramsSet);
        cmd->setComputeState(state);
        cmd->dispatch((width + 15) / 16, (height + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);

        auto values = ReadTextureRGBA(device, ping);
        for (float v : values) Require(std::isfinite(v) && v >= 0.0f, "finite post finish output");
        return values;
    }

    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle imagesLayout, uniformLayout, paramsLayout;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::BufferHandle uniform, paramsBuffer;
    nvrhi::BindingSetHandle uniformSet, paramsSet;
};

void CheckVignette(nvrhi::IDevice *device, const std::string &shaders)
{
    PostFinishProbe probe(device, shaders);
    for (const auto size : {std::array<uint32_t, 2>{65, 37}, {37, 65}, {1, 1}})
    {
        for (float intensity : {0.0f, 0.5f})
        {
            PostFinishTestParams params{};
            params.casAndVignette = {0.0f, intensity, 0.45f, 1.0f};
            params.vignetteAndGrain = {0.35f, 0.0f, 1.0f, 0.0f};
            params.feedback0 = {0.0f, 0.0f, 0.14f, float(kPostFinishFlagVignette)};
            auto values = probe.Run(size[0], size[1], 0.5f, params);
            for (size_t i = 0; i < values.size(); i += 4)
                for (size_t c = 0; c < 3; c++)
                    Require(values[i + c] > 0.0f && values[i + c] <= 0.5f, "bounded vignette");
            const size_t center = (size_t(size[1] / 2) * size[0] + size[0] / 2) * 4;
            Require(std::abs(values[center] - 0.5f) < 0.01f, "vignette preserves center");
            if (intensity == 0.0f)
                for (size_t i = 0; i < values.size(); i += 4)
                    Require(std::abs(values[i] - 0.5f) < 0.01f, "vignette zero is identity");
            else if (size[0] > 1)
            {
                const size_t last = (size_t(size[0]) * size[1] - 1) * 4;
                Require(values[0] < 0.35f && std::abs(values[0] - values[last]) < 0.01f,
                    "vignette dims symmetric corners");
            }
        }
    }
}

template <typename RunFn, typename MatchFn>
void CheckNonAdditiveOpticalMode(const RunFn &run, const MatchFn &matches,
                                 uint32_t mode, float strength, const std::string &label)
{
    const nvrhi::Color base(0.3f, 0.2f, 0.1f, 1.0f);
    const nvrhi::Color halo(2.0f, 0.5f, 0.25f, 1.0f);
    const nvrhi::Color extreme(20.0f, 5.0f, 2.5f, 1.0f);
    const nvrhi::Color bright(0.9f, 0.85f, 0.8f, 1.0f);
    const nvrhi::Color darkGray(0.1f, 0.1f, 0.1f, 1.0f);
    const nvrhi::Color brightGray(0.8f, 0.8f, 0.8f, 1.0f);
    const nvrhi::Color nanColor(std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f, 1.0f);

    matches(run(mode, base, halo, 0.0f), {0.3f, 0.2f, 0.1f}, label + " disabled leaves scene unchanged");
    matches(run(mode, base, nvrhi::Color(0.0f), strength), {0.3f, 0.2f, 0.1f}, label + " zero layer is identity");
    matches(run(mode, base, nanColor, strength), {0.3f, 0.2f, 0.1f}, label + " NaN layer leaves scene unchanged");

    const auto extremeOut = run(mode, bright, extreme, strength);
    Require(extremeOut[0] > bright.r && extremeOut[1] > bright.g && extremeOut[2] > bright.b &&
        extremeOut[0] <= 1.0f && extremeOut[1] <= 1.0f && extremeOut[2] <= 1.0f,
        label + " lifts highlights while staying bounded");

    const auto darkOut = run(mode, darkGray, halo, strength);
    const auto brightOut = run(mode, brightGray, halo, strength);
    Require((brightOut[0] - brightGray.r) < (darkOut[0] - darkGray.r) * 0.35f,
        label + " screen attenuates lift over bright base");

    const auto blackHue = run(mode, nvrhi::Color(0.0f), nvrhi::Color(4.0f, 1.0f, 0.5f, 1.0f), strength);
    Require(blackHue[0] > 0.0f && blackHue[1] > 0.0f && blackHue[2] > 0.0f &&
        std::abs(blackHue[0] / blackHue[1] - 4.0f) < 0.02f &&
        std::abs(blackHue[1] / blackHue[2] - 2.0f) < 0.02f,
        label + " preserves optical source hue on black");
}

void CheckColorCompositing(nvrhi::IDevice *device, const std::string &probes)
{
    auto layout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_SRV(1), nvrhi::BindingLayoutItem::Texture_UAV(2)});
    auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
    auto pipeline = Pipeline(device, probes + "/ColorCompositingProbe.comp.spv", {layout, pushLayout});
    nvrhi::TextureDesc desc;
    desc.width = 17;
    desc.height = 9;
    desc.format = nvrhi::Format::RGBA32_FLOAT;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::ShaderResource;
    desc.keepInitialState = true;
    auto scene = device->createTexture(desc);
    auto bloom = device->createTexture(desc);
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    auto output = device->createTexture(desc);
    auto set = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, scene))
        .addItem(nvrhi::BindingSetItem::Texture_SRV(1, bloom))
        .addItem(nvrhi::BindingSetItem::Texture_UAV(2, output)), layout);
    Require(scene != nullptr && bloom != nullptr && output != nullptr && set != nullptr,
        "create color compositing probe");

    const auto run = [&](uint32_t mode, nvrhi::Color sceneColor, nvrhi::Color bloomColor = nvrhi::Color(0.0f),
                         float bloomStrength = 0.0f, bool thresholded = true) {
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->clearTextureFloat(scene, nvrhi::AllSubresources, sceneColor);
        cmd->clearTextureFloat(bloom, nvrhi::AllSubresources, bloomColor);
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(set);
        cmd->setComputeState(state);
        const uint32_t push[4] = {mode, thresholded ? 1u : 0u,
            std::bit_cast<uint32_t>(bloomStrength), 0};
        cmd->setPushConstants(push, sizeof(push));
        cmd->dispatch(2, 1);
        cmd->close();
        device->executeCommandList(cmd);
        auto values = ReadTextureRGBA(device, output);
        for (size_t i = 0; i < values.size(); i++)
            Require(std::isfinite(values[i]) && values[i] >= 0.0f, "finite color compositing output");
        return std::array<float, 3>{values[0], values[1], values[2]};
    };
    const auto matches = [](const std::array<float, 3> &value, const std::array<float, 3> &expected,
                            const std::string &name) {
        for (size_t channel = 0; channel < 3; channel++)
            Require(std::abs(value[channel] - expected[channel]) < 0.002f * std::max(1.0f, expected[channel]), name);
    };

    for (float peak : {0.25f, 0.5f, 4.0f, 4096.0f})
    {
        const nvrhi::Color input(peak, peak * 0.25f, peak * 0.0625f, 1.0f);
        const float bounded = std::min(peak, 1.0f);
        matches(run(0, input), {bounded, bounded * 0.25f, bounded * 0.0625f}, "display gamut preserves hue");
        const float radiance = std::min(peak, 256.0f);
        matches(run(1, input), {radiance, radiance * 0.25f, radiance * 0.0625f}, "radiance bound preserves hue");
        const auto shoulder = run(2, input);
        Require(shoulder[0] <= 1.0f && shoulder[0] > 0.0f, "bounded highlight shoulder");
        matches(shoulder, {shoulder[0], shoulder[0] * 0.25f, shoulder[0] * 0.0625f},
            "tone shoulder preserves hue");
        if (peak <= 0.6f)
            matches(shoulder, {peak, peak * 0.25f, peak * 0.0625f}, "tone shoulder leaves midtones unchanged");
    }
    matches(run(4, nvrhi::Color(120000.0f, 30000.0f, 7500.0f, 1.0f)),
        {60000.0f, 15000.0f, 3750.0f}, "HDR storage bound preserves hue");
    matches(run(0, nvrhi::Color(std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f, 1.0f)),
        {0.0f, 0.0f, 0.0f}, "invalid display color is black");
    matches(run(1, nvrhi::Color(std::numeric_limits<float>::infinity(), 1.0f, 0.0f, 1.0f)),
        {0.0f, 0.0f, 0.0f}, "invalid radiance input is black");
    const nvrhi::Color base(0.3f, 0.2f, 0.1f, 1.0f);
    const nvrhi::Color halo(2.0f, 0.5f, 0.25f, 1.0f);
    CheckNonAdditiveOpticalMode(run, matches, 3u, 0.2f, "bloom");
    matches(run(5, base, nvrhi::Color(1.0f, 0.15f, 0.1f, 1.0f), 0.5f),
        {0.3f, 0.115f, 0.055f}, "tint filters scene instead of adding a pale layer");
    matches(run(5, nvrhi::Color(0.0f), halo, 1.0f),
        {0.0f, 0.0f, 0.0f}, "tint cannot lift black");
    matches(run(5, base, nvrhi::Color(1.0f), 1.0f),
        {0.3f, 0.2f, 0.1f}, "neutral filter is identity");

    matches(run(7, nvrhi::Color(5.0f, 1.5f, 0.25f, 1.0f), nvrhi::Color(0.0f), 1.0f),
        {1.0f, 1.0f, 1.0f}, "gamut compress sends intense orange highlight to white");
    const auto warm = run(7, nvrhi::Color(2.0f, 0.4f, 0.05f, 1.0f), nvrhi::Color(0.0f), 1.0f);
    const float warmLuma = 0.2126f * warm[0] + 0.7152f * warm[1] + 0.0722f * warm[2];
    const float inputLuma = 0.2126f * 2.0f + 0.7152f * 0.4f + 0.0722f * 0.05f;
    Require(std::abs(warmLuma - inputLuma) < 0.01f && warm[1] > 0.55f,
        "gamut compress preserves luminance while shifting toward white");
    const auto hdrOrange = run(7, nvrhi::Color(5.0f, 1.5f, 0.25f, 1.0f), nvrhi::Color(0.0f), 5.0f);
    Require(hdrOrange[0] > 4.9f && hdrOrange[1] < 1.6f, "gamut compress keeps HDR headroom above 1.0");
}

class BilinearEffectProbe
{
public:
    static constexpr uint32_t kLinearSamplerSlot = 504u - ShFramebuffers_Count * 2u;

    explicit BilinearEffectProbe(nvrhi::IDevice *dev) : device(dev)
    {
        nvrhi::BindingLayoutDesc bilinearDesc;
        bilinearDesc.visibility = nvrhi::ShaderType::Compute;
        bilinearDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
            .setShaderResourceOffset(0)
            .setUnorderedAccessViewOffset(0)
            .setConstantBufferOffset(0)
            .setSamplerOffset(ShFramebuffers_Count * 2u));
        bilinearDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING)));
        bilinearDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG)));
        bilinearDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING)));
        bilinearDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PONG)));
        bilinearDesc.addItem(nvrhi::BindingLayoutItem::Sampler(kLinearSamplerSlot));
        imagesLayout = device->createBindingLayout(bilinearDesc);
        Require(imagesLayout != nullptr, "create bilinear effect layout");
        uniformLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        linearSampler = device->createSampler(nvrhi::SamplerDesc()
            .setMinFilter(true).setMagFilter(true).setMipFilter(false)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
        dummyUav = CreateTexture2D(device, 1, 1, nvrhi::Format::RGBA16_FLOAT, true);
        dummySrv = CreateTexture2D(device, 1, 1, nvrhi::Format::RGBA16_FLOAT, false);

        nvrhi::BufferDesc uniformDesc;
        uniformDesc.byteSize = sizeof(ShGlobalUniform);
        uniformDesc.isConstantBuffer = true;
        uniformDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        uniformDesc.keepInitialState = true;
        uniform = device->createBuffer(uniformDesc);
        uniformSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, uniform)), uniformLayout);
        Require(linearSampler != nullptr && uniform != nullptr && uniformSet != nullptr,
            "create bilinear effect probe resources");

        const uint64_t zeroPixel = 0u;
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(dummyUav, 0, 0, &zeroPixel, sizeof(zeroPixel));
        cmd->writeTexture(dummySrv, 0, 0, &zeroPixel, sizeof(zeroPixel));
        cmd->close();
        device->executeCommandList(cmd);
    }

    nvrhi::ComputePipelineHandle Load(const std::string &path, nvrhi::IBindingLayout *pushLayout) const
    {
        return Pipeline(device, path, {imagesLayout, uniformLayout, pushLayout});
    }

    std::vector<float> Run(nvrhi::IComputePipeline *pipeline, uint32_t width, uint32_t height,
        const std::vector<float> &rgba, const void *push, uint32_t pushSize)
    {
        const ProbeDispatchSpec spec{pipeline, nullptr, nullptr, 0u, push, pushSize, width, height};
        return DispatchProbe(spec, rgba);
    }

    std::vector<float> RunWithUniform(nvrhi::IComputePipeline *pipeline, nvrhi::IBindingLayout *paramsLayout,
        const void *paramsData, uint32_t paramsSize, uint32_t width, uint32_t height,
        const std::vector<float> &rgba)
    {
        const ProbeDispatchSpec spec{pipeline, paramsLayout, paramsData, paramsSize, nullptr, 0u, width, height};
        return DispatchProbe(spec, rgba);
    }

private:
    struct ProbeDispatchSpec
    {
        nvrhi::IComputePipeline *pipeline;
        nvrhi::IBindingLayout *paramsLayout;
        const void *paramsData;
        uint32_t paramsSize;
        const void *push;
        uint32_t pushSize;
        uint32_t width;
        uint32_t height;
    };

    std::vector<float> DispatchProbe(const ProbeDispatchSpec &spec, const std::vector<float> &rgba)
    {
        auto ping = CreateTexture2D(device, spec.width, spec.height, nvrhi::Format::RGBA16_FLOAT, true);
        auto pong = CreateTexture2D(device, spec.width, spec.height, nvrhi::Format::RGBA16_FLOAT, false);
        auto imageSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING), ping))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG), dummyUav))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING), dummySrv))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PONG), pong))
            .addItem(nvrhi::BindingSetItem::Sampler(kLinearSamplerSlot, linearSampler)),
            imagesLayout);
        Require(imageSet != nullptr, "create bilinear effect image set");

        nvrhi::BufferHandle paramBuf;
        nvrhi::BindingSetHandle paramSet;
        if (spec.paramsLayout != nullptr && spec.paramsData != nullptr && spec.paramsSize > 0u)
        {
            nvrhi::BufferDesc pd;
            pd.byteSize = spec.paramsSize;
            pd.isConstantBuffer = true;
            pd.initialState = nvrhi::ResourceStates::ConstantBuffer;
            pd.keepInitialState = true;
            paramBuf = device->createBuffer(pd);
            paramSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
                nvrhi::BindingSetItem::ConstantBuffer(0, paramBuf)), spec.paramsLayout);
            Require(paramBuf != nullptr && paramSet != nullptr, "create effect param UBO set");
        }

        const auto packed = PackRGBA16F(rgba);
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(pong, 0, 0, packed.data(), size_t(spec.width) * 4u * sizeof(uint16_t));
        ShGlobalUniform frame{};
        frame.renderWidth = spec.width;
        frame.renderHeight = spec.height;
        frame.time = 0.25f;
        frame.frameId = 1u;
        cmd->writeBuffer(uniform, &frame, sizeof(frame));
        if (paramBuf != nullptr)
            cmd->writeBuffer(paramBuf, spec.paramsData, spec.paramsSize);

        nvrhi::ComputeState state;
        state.pipeline = spec.pipeline;
        state.addBindingSet(imageSet).addBindingSet(uniformSet);
        if (paramSet != nullptr)
            state.addBindingSet(paramSet);
        cmd->setComputeState(state);
        if (spec.push != nullptr && spec.pushSize > 0u)
            cmd->setPushConstants(spec.push, spec.pushSize);
        cmd->dispatch((spec.width + 15) / 16, (spec.height + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);

        auto values = ReadTextureRGBA(device, ping);
        for (float v : values) Require(std::isfinite(v) && v >= 0.0f, "finite bilinear effect output");
        return values;
    }

    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle imagesLayout, uniformLayout;
    nvrhi::SamplerHandle linearSampler;
    nvrhi::TextureHandle dummyUav, dummySrv;
    nvrhi::BufferHandle uniform;
    nvrhi::BindingSetHandle uniformSet;
};

void CheckGameplayColor(nvrhi::IDevice *device, const std::string &shaders)
{
    PostFinishProbe finishProbe(device, shaders);
    BilinearEffectProbe bilinearProbe(device);
    auto tintPush = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 28)});
    auto tint = bilinearProbe.Load(shaders + "/EfColorTint.comp.spv", tintPush);

    const uint32_t width = 33, height = 17;
    const auto feedbackParams = [](float damage, float pickup) {
        PostFinishTestParams params{};
        params.feedback0 = {damage, pickup, 0.14f, float(kPostFinishFlagFeedback)};
        return params;
    };
    const auto at = [&](const std::vector<float> &values, uint32_t x, uint32_t y, uint32_t channel) {
        return values[(size_t(y) * width + x) * 4 + channel];
    };

    auto values = finishProbe.Run(width, height, 0.5f, feedbackParams(0.0f, 0.0f));
    Require(at(values, 0, 0, 0) == 0.5f && at(values, 0, 0, 1) == 0.5f && at(values, 0, 0, 2) == 0.5f,
        "disabled gameplay feedback is identity");
    values = finishProbe.Run(width, height, 0.5f, feedbackParams(1.0f, 0.0f));
    Require(at(values, 0, 0, 0) == 0.5f && std::abs(at(values, 0, 0, 1) - 0.449f) < 0.01f &&
        std::abs(at(values, 0, 0, 2) - 0.446f) < 0.01f, "damage is a blood-red transmission filter");
    Require(at(values, width / 2, height / 2, 1) == 0.5f, "damage protects the centre");
    values = finishProbe.Run(width, height, 0.5f, feedbackParams(0.0f, 1.0f));
    Require(at(values, width / 2, height - 1, 0) > 0.55f &&
        at(values, width / 2, height - 1, 0) < 0.72f &&
        at(values, width / 2, height - 1, 0) > at(values, width / 2, height - 1, 1) &&
        at(values, width / 2, height - 1, 1) > at(values, width / 2, height - 1, 2) &&
        at(values, width / 2, height - 1, 2) > 0.50f,
        "pickup illuminates and warms the bottom");
    Require(at(values, width / 2, 0, 1) == 0.5f && at(values, width / 2, height / 2, 1) == 0.5f,
        "pickup protects the top and center");
    values = finishProbe.Run(width, height, 0.0f, feedbackParams(1.0f, 0.0f));
    Require(at(values, 0, height - 1, 0) == 0.0f && at(values, 0, height - 1, 1) == 0.0f &&
        at(values, 0, height - 1, 2) == 0.0f, "damage leaves black black");
    values = finishProbe.Run(width, height, 0.0f, feedbackParams(0.0f, 1.0f));
    Require(at(values, width / 2, height - 1, 0) > at(values, width / 2, height - 1, 1) &&
        at(values, width / 2, height - 1, 1) > at(values, width / 2, height - 1, 2) &&
        at(values, width / 2, height - 1, 2) > 0.0f,
        "pickup glows warmly on dark surfaces");
    Require(at(values, width / 2, 0, 0) == 0.0f && at(values, width / 2, height / 2, 0) == 0.0f,
        "pickup glow stays out of top and center on black");

    const std::array<uint32_t, 7> legacyPush = {0u, 0u, 0u, std::bit_cast<uint32_t>(1.0f),
        std::bit_cast<uint32_t>(1.0f), std::bit_cast<uint32_t>(0.15f), std::bit_cast<uint32_t>(0.1f)};
    values = bilinearProbe.Run(tint, width, height, Image(width, height, 0.5f),
        legacyPush.data(), sizeof(legacyPush));
    Require(std::abs(at(values, 0, 0, 0) - 0.5f) < 0.01f && at(values, 0, 0, 1) < 0.35f &&
        at(values, 0, 0, 2) < 0.35f, "legacy color tint filters instead of replacing scene color");
    values = bilinearProbe.Run(tint, width, height, Image(width, height, 0.0f),
        legacyPush.data(), sizeof(legacyPush));
    Require(at(values, 0, 0, 0) == 0.0f, "legacy tint cannot lift black");
}

void CheckLdsChromaFilmGrain(PostFinishProbe &probe, uint32_t width, uint32_t height)
{
    PostFinishTestParams chromaParams{};
    chromaParams.vignetteAndGrain = {0.35f, 0.8f, 2.5f, 0.4f};
    chromaParams.feedback0 = {0.0f, 0.0f, 0.14f, float(kPostFinishFlagGrain)};
    auto chroma = probe.Run(width, height, 0.5f, chromaParams, 1u);
    float maxChromaDiff = 0.0f;
    double chromaMeanSum = 0.0;
    for (size_t i = 0; i < chroma.size(); i += 4)
    {
        Require(std::isfinite(chroma[i]) && std::isfinite(chroma[i + 1]) && std::isfinite(chroma[i + 2]),
            "LDS film grain channels stay finite");
        chromaMeanSum += 0.2126 * chroma[i] + 0.7152 * chroma[i + 1] + 0.0722 * chroma[i + 2];
        maxChromaDiff = std::max(maxChromaDiff, std::abs(chroma[i] - chroma[i + 1]));
    }
    Require(maxChromaDiff > 0.001f, "chroma film emulsion varies across channels");
    const double pixelCount = double(chroma.size()) / 4.0;
    Require(std::abs(chromaMeanSum / pixelCount - 0.5) < 0.015,
        "LDS chroma film grain preserves mean luminance");

    double boundaryDiffSum = 0.0;
    double interiorDiffSum = 0.0;
    size_t boundaryCount = 0;
    size_t interiorCount = 0;
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t bx : {16u, 32u, 48u})
        {
            if (bx < width)
            {
                const size_t iA = (size_t(y) * width + (bx - 1u)) * 4u;
                const size_t iB = (size_t(y) * width + bx) * 4u;
                boundaryDiffSum += std::abs(chroma[iB] - chroma[iA]);
                boundaryCount++;
            }
            if (bx >= 2u)
            {
                const size_t iP = (size_t(y) * width + (bx - 2u)) * 4u;
                const size_t iQ = (size_t(y) * width + (bx - 1u)) * 4u;
                interiorDiffSum += std::abs(chroma[iQ] - chroma[iP]);
                interiorCount++;
            }
        }
    }
    const double boundaryDiff = boundaryDiffSum / double(std::max<size_t>(boundaryCount, 1));
    const double interiorDiff = interiorDiffSum / double(std::max<size_t>(interiorCount, 1));
    Require(boundaryDiff < interiorDiff * 1.6 + 0.005,
        "LDS film grain has no 16px workgroup-boundary seam");
}

void CheckFilmGrain(nvrhi::IDevice *device, const std::string &shaders)
{
    PostFinishProbe probe(device, shaders);
    const uint32_t width = 64, height = 48;
    const auto grainParams = [](float intensity, float size, float chroma) {
        PostFinishTestParams params{};
        params.vignetteAndGrain = {0.35f, intensity, size, chroma};
        params.feedback0 = {0.0f, 0.0f, 0.14f, float(kPostFinishFlagGrain)};
        return params;
    };

    auto flat = probe.Run(width, height, 0.5f, grainParams(0.0f, 1.0f, 0.0f), 1u);
    for (size_t i = 0; i < flat.size(); i += 4)
        Require(flat[i] == 0.5f && flat[i + 1] == 0.5f && flat[i + 2] == 0.5f, "zero film grain is identity");

    auto grained = probe.Run(width, height, 0.5f, grainParams(0.6f, 1.0f, 0.0f), 1u);
    double sum = 0.0;
    float maxDelta = 0.0f;
    for (size_t i = 0; i < grained.size(); i += 4)
    {
        const float delta = grained[i] - 0.5f;
        sum += delta;
        maxDelta = std::max(maxDelta, std::abs(delta));
        Require(std::abs(delta - (grained[i + 1] - 0.5f)) < 0.01f &&
            std::abs(delta - (grained[i + 2] - 0.5f)) < 0.01f, "monochrome film grain at zero chroma");
    }
    Require(maxDelta > 0.005f, "film grain is visible");
    Require(std::abs(sum / double(grained.size() / 4)) < 0.01, "film grain preserves the mean colour");

    auto other = probe.Run(width, height, 0.5f, grainParams(0.6f, 1.0f, 0.0f), 2u);
    bool differs = false;
    for (size_t i = 0; i < grained.size() && !differs; i += 4) differs = grained[i] != other[i];
    Require(differs, "film grain is a new one every frame");

    auto strong = probe.Run(width, height, 0.5f, grainParams(1.0f, 1.0f, 0.0f), 1u);
    float strongDelta = 0.0f;
    for (size_t i = 0; i < strong.size(); i += 4)
        strongDelta = std::max(strongDelta, std::abs(strong[i] - 0.5f));
    Require(strongDelta > maxDelta, "film grain scales with its strength");

    CheckLdsChromaFilmGrain(probe, width, height);

    auto black = probe.Run(width, height, 0.0f, grainParams(1.0f, 1.0f, 0.4f), 1u);
    for (float v : black) Require(v == 0.0f, "film grain leaves black black");
}

void CheckCasSharpen(PostFinishProbe &probe)
{
    const uint32_t width = 16, height = 16;
    PostFinishTestParams casOn{};
    casOn.casAndVignette[0] = 0.8f;
    casOn.feedback0[3] = float(kPostFinishFlagCas);

    auto flat = probe.Run(width, height, 0.5f, casOn);
    for (size_t i = 0; i < flat.size(); i += 4)
        Require(std::abs(flat[i] - 0.5f) < 0.002f, "CAS preserves uniform color");

    auto edge = Image(width, height, 0.125f);
    FillRect(edge, width, width / 2, width, 0u, height, 0.75f);
    PostFinishTestParams casOff = casOn;
    casOff.casAndVignette[0] = 0.0f;
    auto neutral = probe.RunPixels(width, height, edge, casOff);
    const size_t leftEdge = (8u * width + 7u) * 4;
    const size_t rightEdge = (8u * width + 8u) * 4;
    const size_t interior = (8u * width + 2u) * 4;
    Require(std::abs(neutral[leftEdge] - 0.125f) < 0.002f &&
        std::abs(neutral[rightEdge] - 0.75f) < 0.002f, "zero CAS is identity");

    auto sharp = probe.RunPixels(width, height, edge, casOn);
    Require(sharp[leftEdge] < 0.12f && sharp[rightEdge] > 0.78f,
        "perceptual CAS increases local edge contrast");
    Require(std::abs(sharp[interior] - 0.125f) < 0.002f, "CAS leaves flat interior unchanged");

    auto hdrEdge = Image(width, height, 0.25f);
    FillRect(hdrEdge, width, width / 2, width, 0u, height, 4.0f);
    auto hdrSharp = probe.RunPixels(width, height, hdrEdge, casOn);
    Require(hdrSharp[rightEdge] > 3.5f, "perceptual CAS preserves HDR highlights above 1.0");
}

void CheckColorGrading(PostFinishProbe &probe)
{
    const uint32_t width = 16, height = 16;
    auto colored = Image(width, height, 0.5f);
    for (size_t i = 0; i < colored.size(); i += 4)
    {
        colored[i + 1] = 0.25f;
        colored[i + 2] = 0.125f;
    }

    PostFinishTestParams neutral{};
    neutral.feedback0[3] = float(kPostFinishFlagGrading);
    auto idOut = probe.RunPixels(width, height, colored, neutral);
    Require(std::abs(idOut[0] - 0.5f) < 0.002f && std::abs(idOut[1] - 0.25f) < 0.002f &&
        std::abs(idOut[2] - 0.125f) < 0.002f, "neutral color grading is identity");

    PostFinishTestParams warm = neutral;
    warm.gradeBasic[0] = 0.5f;
    auto warmOut = probe.Run(width, height, 0.5f, warm);
    Require(warmOut[0] > 0.53f && warmOut[2] < 0.46f, "warm temperature shifts gray toward red");

    PostFinishTestParams cool = neutral;
    cool.gradeBasic[0] = -0.5f;
    auto coolOut = probe.Run(width, height, 0.5f, cool);
    Require(coolOut[2] > coolOut[0] + 0.08f, "cool temperature shifts gray toward blue");

    PostFinishTestParams contrast = neutral;
    contrast.gradeBasic[2] = 1.6f;
    contrast.gradeBasic[3] = 0.18f;
    auto highOut = probe.Run(width, height, 0.5f, contrast);
    auto lowOut = probe.Run(width, height, 0.0625f, contrast);
    auto blackOut = probe.Run(width, height, 0.0f, contrast);
    Require(highOut[0] > 0.7f && lowOut[0] < 0.045f && blackOut[0] == 0.0f,
        "log contrast expands around pivot while preserving black");

    PostFinishTestParams desat = neutral;
    desat.gradeSat[0] = 0.0f;
    auto desatOut = probe.RunPixels(width, height, colored, desat);
    Require(std::abs(desatOut[0] - desatOut[1]) < 0.005f &&
        std::abs(desatOut[1] - desatOut[2]) < 0.005f &&
        std::abs(desatOut[0] - 0.294f) < 0.01f, "zero saturation collapses to Rec.709 luminance");

    PostFinishTestParams boost = neutral;
    boost.gradeSat[0] = 2.0f;
    auto boostOut = probe.RunPixels(width, height, colored, boost);
    Require(boostOut[0] - boostOut[2] > 0.65f, "saturation boost widens channel spread");
}

void CheckCasAndColorGrading(nvrhi::IDevice *device, const std::string &shaders)
{
    PostFinishProbe probe(device, shaders);
    CheckCasSharpen(probe);
    CheckColorGrading(probe);

    const uint32_t width = 48, height = 48;
    auto split = Image(width, height, 0.25f);
    FillRect(split, width, width / 2u, width, 0u, height, 0.75f);
    PostFinishTestParams fused{};
    fused.casAndVignette = {0.8f, 0.5f, 0.45f, 1.0f};
    fused.vignetteAndGrain = {0.35f, 0.6f, 2.0f, 0.3f};
    fused.feedback0[3] = float(kPostFinishFlagCas | kPostFinishFlagVignette | kPostFinishFlagGrain);
    auto fusedOut = probe.RunPixels(width, height, split, fused, 1u);
    PostFinishTestParams fusedOff = fused;
    fusedOff.casAndVignette[0] = 0.0f;
    auto fusedOffOut = probe.RunPixels(width, height, split, fusedOff, 1u);
    for (float v : fusedOut)
    {
        Require(std::isfinite(v), "fused CAS + Vignette + LDS grain stays finite");
    }
    const size_t leftEdge = (size_t(height / 2u) * width + (width / 2u - 1u)) * 4u;
    const size_t rightEdge = (size_t(height / 2u) * width + (width / 2u)) * 4u;
    const size_t corner = 0u;
    Require(fusedOut[rightEdge] > fusedOffOut[rightEdge] + 0.02f &&
            fusedOut[leftEdge] < fusedOffOut[leftEdge] - 0.01f,
        "fused CAS + LDS grain preserves edge contrast boost");
    Require(fusedOut[corner] < fusedOut[leftEdge] * 0.9f,
        "fused vignette darkens corners relative to center");
}

void CheckBilinearEffects(nvrhi::IDevice *device, const std::string &shaders)
{
    BilinearEffectProbe probe(device);
    auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
    auto radialBlur = probe.Load(shaders + "/EfRadialBlur.comp.spv", pushLayout);
    auto distortedSides = probe.Load(shaders + "/EfDistortedSides.comp.spv", pushLayout);

    const uint32_t width = 32, height = 32;
    auto edge = Image(width, height, 0.25f);
    FillRect(edge, width, 26u, width, 0u, height, 0.75f);
    const std::array<uint32_t, 4> activePush = {0u, 0u, std::bit_cast<uint32_t>(0.25f), 0u};
    const std::array<uint32_t, 4> zeroPush = {1u, 0u, std::bit_cast<uint32_t>(0.25f), 0u};
    const std::array<uint32_t, 4> staleFadeOutPush = {
        1u, std::bit_cast<uint32_t>(50.0f), std::bit_cast<uint32_t>(2.0f), 0u};

    for (auto *pipeline : {radialBlur.Get(), distortedSides.Get()})
    {
        auto flat = probe.Run(pipeline, width, height, Image(width, height, 0.5f),
            activePush.data(), sizeof(activePush));
        for (size_t i = 0; i < flat.size(); i += 4)
            Require(std::abs(flat[i] - 0.5f) < 0.002f, "bilinear effect preserves uniform color");

        auto idOut = probe.Run(pipeline, width, height, edge, zeroPush.data(), sizeof(zeroPush));
        Require(std::abs(idOut[(16u * width + 25u) * 4] - 0.25f) < 0.002f &&
            std::abs(idOut[(16u * width + 26u) * 4] - 0.75f) < 0.002f,
            "bilinear effect at zero progress is identity");

        auto staleOut = probe.Run(pipeline, width, height, edge,
            staleFadeOutPush.data(), sizeof(staleFadeOutPush));
        Require(std::abs(staleOut[(16u * width + 25u) * 4] - 0.25f) < 0.002f &&
            std::abs(staleOut[(16u * width + 26u) * 4] - 0.75f) < 0.002f,
            "bilinear effect stays identity after backward clock reset");
    }

    auto blurOut = probe.Run(radialBlur, width, height, edge, activePush.data(), sizeof(activePush));
    const float blurSample = blurOut[(2u * width + 26u) * 4];
    Require(blurSample > 0.30f && blurSample < 0.70f, "radial blur smoothly filters across edge");

    auto warpOut = probe.Run(distortedSides, width, height, edge, activePush.data(), sizeof(activePush));
    const float warpMidEdge = warpOut[(16u * width + 26u) * 4];
    const float warpCorner = warpOut[(2u * width + 26u) * 4];
    Require(warpMidEdge > 0.30f && warpMidEdge < 0.70f,
        "distorted sides uses bilinear sub-texel filtering");
    Require(warpCorner < 0.30f, "distorted sides radially pulls corner coordinates");
}

std::vector<float> BuildWaterDropsChecker(uint32_t width, uint32_t height)
{
    std::vector<float> pattern(width * height * 4u, 0.0f);
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            const size_t idx = (size_t(y) * width + x) * 4u;
            const bool checker = ((x / 8u + y / 8u) % 2u) == 0u;
            pattern[idx + 0] = checker ? 0.75f : 0.25f;
            pattern[idx + 1] = static_cast<float>(x >> 4u) * 0.25f;
            pattern[idx + 2] = static_cast<float>(y >> 4u) * 0.25f;
            pattern[idx + 3] = 1.0f;
        }
    }
    return pattern;
}

std::vector<float> BuildWaterDropsStripes(uint32_t width, uint32_t height)
{
    std::vector<float> stripes(width * height * 4u, 0.0f);
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            const size_t idx = (size_t(y) * width + x) * 4u;
            const bool alt = ((x / 6u + y / 6u) % 2u) == 0u;
            stripes[idx + 0] = alt ? 1.5f : 0.05f;
            stripes[idx + 1] = alt ? 0.2f : 1.2f;
            stripes[idx + 2] = (y % 8u < 4u) ? 1.4f : 0.1f;
            stripes[idx + 3] = 1.0f;
        }
    }
    return stripes;
}

float MaxRgbAbsDiff(const std::vector<float> &a, const std::vector<float> &b, uint32_t pixelCount)
{
    float maxDiff = 0.0f;
    for (uint32_t i = 0; i < pixelCount; ++i)
    {
        for (uint32_t c = 0; c < 3u; ++c)
            maxDiff = std::max(maxDiff, std::fabs(a[i * 4u + c] - b[i * 4u + c]));
    }
    return maxDiff;
}

static void DumpLiquidPreviewIfRequested(
    const char *name, uint32_t w, uint32_t h, const std::vector<float> &rgba)
{
    const char *dir = std::getenv("QR_DUMP_LIQUID_PREVIEW_DIR");
    if (dir == nullptr || dir[0] == '\0')
        return;
    std::filesystem::create_directories(dir);
    std::ofstream f(std::filesystem::path(dir) / (std::string(name) + ".ppm"), std::ios::binary);
    if (!f)
        return;
    f << "P6\n" << w << ' ' << h << "\n255\n";
    auto toSrgbByte = [](float c) -> uint8_t {
        const float clamped = std::clamp(std::isfinite(c) ? c : 0.0f, 0.0f, 1.0f);
        const float srgb = clamped <= 0.0031308f
            ? (12.92f * clamped)
            : (1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f);
        return static_cast<uint8_t>(std::clamp(std::lround(srgb * 255.0f), 0l, 255l));
    };
    for (uint32_t i = 0; i < w * h; ++i)
    {
        const uint8_t rgb[3] = {
            toSrgbByte(rgba[i * 4u + 0u]),
            toSrgbByte(rgba[i * 4u + 1u]),
            toSrgbByte(rgba[i * 4u + 2u]),
        };
        f.write(reinterpret_cast<const char *>(rgb), 3);
    }
}

struct LiquidLayerUniform
{
    float pack0[4]; // { activeFlag, elapsed, intensity, density }
    float pack1[4]; // { flowSpeed, tintR, tintG, tintB }
};

struct ScreenDropUniform
{
    float posAndRadius[4]; // { x, y, radius, trailLength }
    float params[4];       // { seed, surge, kindFloat, wiggleAmp }
};

struct WaterDropsUniform
{
    LiquidLayerUniform water;
    LiquidLayerUniform acidEmerge;
    float bloodMeta[4];
    float acidSplashMeta[4];
    uint32_t counts[4];
    float gravityMeta[4];
    ScreenDropUniform drops[64];
};

static_assert(sizeof(LiquidLayerUniform) == 32);
static_assert(sizeof(ScreenDropUniform) == 32);
static_assert(sizeof(WaterDropsUniform) == 128 + 64 * 32);

struct LiquidProbeCtx
{
    BilinearEffectProbe &probe;
    nvrhi::IComputePipeline *pipeline;
    nvrhi::IBindingLayout *uboLayout;
    uint32_t width;
    uint32_t height;
    std::vector<float> darkImg;
    std::vector<float> brightImg;
    std::vector<float> stripes;
};

ScreenDropUniform MakeScreenDrop(float x, float y, float r, float trail, float seed, float kind)
{
    return {{x, y, r, trail}, {seed, 0.45f, kind, 0.18f}};
}

void InitBloodMeta(WaterDropsUniform &ubo)
{
    ubo.bloodMeta[0] = 1.0f;
    ubo.bloodMeta[1] = 0.85f;
    ubo.bloodMeta[2] = 0.032f;
    ubo.bloodMeta[3] = 0.018f;
}

void InitAcidSplashMeta(WaterDropsUniform &ubo)
{
    ubo.acidSplashMeta[0] = 1.0f;
    ubo.acidSplashMeta[1] = 0.1946f;
    ubo.acidSplashMeta[2] = 0.2747f;
    ubo.acidSplashMeta[3] = 0.0075f;
}

float CenterStripMaxDiff(
    const std::vector<float> &img,
    const std::vector<float> &base,
    uint32_t width,
    uint32_t height)
{
    float maxDiff = 0.0f;
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            const float uvx = (float(x) + 0.5f) / float(width);
            if (std::fabs(uvx - 0.5f) >= 0.14f)
                continue;
            const size_t idx = (size_t(y) * width + x) * 4u;
            for (uint32_t c = 0; c < 3u; ++c)
                maxDiff = std::max(maxDiff, std::fabs(img[idx + c] - base[idx + c]));
        }
    }
    return maxDiff;
}

uint32_t CountRedPixels(
    const std::vector<float> &img,
    const std::vector<float> &base,
    uint32_t pixelCount,
    uint32_t &changedPx)
{
    uint32_t redPx = 0u;
    changedPx = 0u;
    for (uint32_t i = 0; i < pixelCount; ++i)
    {
        const float r = img[i * 4u + 0u], g = img[i * 4u + 1u], b = img[i * 4u + 2u];
        const float br = base[i * 4u + 0u], bg = base[i * 4u + 1u], bb = base[i * 4u + 2u];
        if (std::fabs(r - br) + std::fabs(g - bg) + std::fabs(b - bb) > 0.02f)
            ++changedPx;
        if (r > g * 2.5f && r > b * 2.5f && r > 0.02f)
            ++redPx;
    }
    return redPx;
}

WaterDropsUniform BuildBlood6Uniform()
{
    WaterDropsUniform ubo{};
    InitBloodMeta(ubo);
    ubo.counts[0] = 6u;
    for (uint32_t i = 0; i < 6u; ++i)
    {
        const float side = (i % 2u == 0u) ? 1.0f : -1.0f;
        const float bx = side * (0.24f + 0.10f * float(i >> 1u));
        const float by = -0.35f + 0.18f * (i % 3u) + ((i % 2u) ? 0.05f : -0.03f);
        ubo.drops[i] = MakeScreenDrop(bx, by, 0.025f, 0.45f + 0.16f * (i % 3u), 11.0f + i * 7.0f, 0.0f);
    }
    return ubo;
}

void CheckWaterAndAcidEmerge(LiquidProbeCtx &ctx, const std::vector<float> &flatPattern)
{
    const uint32_t flatW = 64u, flatH = 64u;
    WaterDropsUniform dryUbo{};
    dryUbo.water = {{0.0f, 0.25f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    const auto dryOut = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &dryUbo, sizeof(dryUbo), flatW, flatH, flatPattern);
    Require(MaxRgbAbsDiff(dryOut, flatPattern, flatW * flatH) < 2e-3f,
            "water drops inactive flag preserves source image");

    const std::vector<float> zeroImg = Image(flatW, flatH, 0.0f);
    WaterDropsUniform blackUbo{};
    blackUbo.water = {{1.0f, 0.75f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    const auto blackOut = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blackUbo, sizeof(blackUbo), flatW, flatH, zeroImg);
    Require(MaxRgbAbsDiff(blackOut, zeroImg, flatW * flatH) == 0.0f,
            "water drops black input preserves black");

    WaterDropsUniform dryStripesUbo{}, waterUboT0{}, waterUboT1{}, waterUboT2{}, waterUboDrained{};
    dryStripesUbo.water = {{0.0f, 0.0f, 1.2f, 1.2f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    waterUboT0.water = {{1.0f, 0.5f, 1.2f, 1.2f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    waterUboT1.water = {{1.0f, 1.7f, 1.2f, 1.2f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    waterUboT2.water = {{1.0f, 2.5f, 1.2f, 1.2f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    waterUboDrained.water = {{1.0f, 4.6f, 1.2f, 1.2f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    const auto dryStripesOut = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &dryStripesUbo, sizeof(dryStripesUbo), ctx.width, ctx.height, ctx.stripes);
    const auto outT0 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &waterUboT0, sizeof(waterUboT0), ctx.width, ctx.height, ctx.stripes);
    const auto outT1 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &waterUboT1, sizeof(waterUboT1), ctx.width, ctx.height, ctx.stripes);
    const auto outT2 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &waterUboT2, sizeof(waterUboT2), ctx.width, ctx.height, ctx.stripes);
    const auto outDrained = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &waterUboDrained, sizeof(waterUboDrained), ctx.width, ctx.height, ctx.stripes);

    const uint32_t pxCount = ctx.width * ctx.height;
    Require(MaxRgbAbsDiff(outT0, dryStripesOut, pxCount) > 0.02f, "water drops produce visible optical refraction");
    Require(MaxRgbAbsDiff(outT0, outT1, pxCount) > 0.02f, "water drops trickle downward over elapsed time");
    Require(MaxRgbAbsDiff(outDrained, dryStripesOut, pxCount) < 1e-4f, "water drops drain off bottom edge cleanly without opacity fade");

    uint32_t waterChangedPx = 0u;
    for (uint32_t i = 0; i < pxCount; ++i)
    {
        const float dr = std::fabs(outT0[i * 4u + 0u] - dryStripesOut[i * 4u + 0u]);
        const float dg = std::fabs(outT0[i * 4u + 1u] - dryStripesOut[i * 4u + 1u]);
        const float db = std::fabs(outT0[i * 4u + 2u] - dryStripesOut[i * 4u + 2u]);
        if (dr + dg + db > 0.015f)
            ++waterChangedPx;
    }
    Require(waterChangedPx > pxCount / 4u, "water emergence condensation fog and micro-droplets cover glass broadly before draining");

    WaterDropsUniform acidEmergeT0{}, acidEmergeT1{}, acidEmergeTex{}, acidEmergeDrained{};
    acidEmergeT0.acidEmerge = {{1.0f, 0.4f, 1.0f, 1.0f}, {1.0f, 0.1946f, 0.2747f, 0.0075f}};
    acidEmergeT1.acidEmerge = {{1.0f, 1.7f, 1.0f, 1.0f}, {1.0f, 0.1946f, 0.2747f, 0.0075f}};
    acidEmergeTex.acidEmerge = {{1.0f, 0.5f, 1.0f, 1.0f}, {1.0f, 0.1946f, 0.2747f, 0.0075f}};
    acidEmergeDrained.acidEmerge = {{1.0f, 4.6f, 1.0f, 1.0f}, {1.0f, 0.1946f, 0.2747f, 0.0075f}};
    const auto acidEmergeOut0 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidEmergeT0, sizeof(acidEmergeT0), ctx.width, ctx.height, ctx.brightImg);
    const auto acidEmergeOut1 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidEmergeT1, sizeof(acidEmergeT1), ctx.width, ctx.height, ctx.brightImg);
    const auto acidEmergeTextured = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidEmergeTex, sizeof(acidEmergeTex), ctx.width, ctx.height, ctx.stripes);
    const auto acidEmergeOutEnd = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidEmergeDrained, sizeof(acidEmergeDrained), ctx.width, ctx.height, ctx.brightImg);

    uint32_t acidChangedPx = 0u;
    for (uint32_t i = 0; i < pxCount; ++i)
    {
        const float dr = std::fabs(acidEmergeOut0[i * 4u + 0u] - ctx.brightImg[i * 4u + 0u]);
        const float dg = std::fabs(acidEmergeOut0[i * 4u + 1u] - ctx.brightImg[i * 4u + 1u]);
        const float db = std::fabs(acidEmergeOut0[i * 4u + 2u] - ctx.brightImg[i * 4u + 2u]);
        if (dr + dg + db > 0.015f)
            ++acidChangedPx;
    }
    Require(acidChangedPx > pxCount / 4u,
            "acid emerge condensation fog and micro-droplets cover glass broadly before draining");
    Require(MaxRgbAbsDiff(acidEmergeOut0, acidEmergeOut1, pxCount) > 0.02f &&
            MaxRgbAbsDiff(acidEmergeOutEnd, ctx.brightImg, pxCount) < 1e-4f,
            "acid emerge drains completely off bottom edge without opacity fade");

    DumpLiquidPreviewIfRequested("water_t0", ctx.width, ctx.height, outT0);
    DumpLiquidPreviewIfRequested("water_t1", ctx.width, ctx.height, outT1);
    DumpLiquidPreviewIfRequested("water_t2", ctx.width, ctx.height, outT2);
    DumpLiquidPreviewIfRequested("water_drained", ctx.width, ctx.height, outDrained);
    DumpLiquidPreviewIfRequested("acid_emerge_t0", ctx.width, ctx.height, acidEmergeOut0);
    DumpLiquidPreviewIfRequested("acid_emerge_t1", ctx.width, ctx.height, acidEmergeOut1);
    DumpLiquidPreviewIfRequested("acid_emerge_textured", ctx.width, ctx.height, acidEmergeTextured);
    DumpLiquidPreviewIfRequested("acid_emerge_drained", ctx.width, ctx.height, acidEmergeOutEnd);
}

std::vector<float> CheckBloodDiscreteDrops(LiquidProbeCtx &ctx, const WaterDropsUniform &blood6Ubo)
{
    WaterDropsUniform blood1Ubo{}, blood32UboT0{}, blood32UboT1{}, bloodExitedUbo{};
    InitBloodMeta(blood1Ubo);
    InitBloodMeta(blood32UboT0);
    InitBloodMeta(blood32UboT1);
    InitBloodMeta(bloodExitedUbo);
    blood1Ubo.counts[0] = 1u;
    blood1Ubo.drops[0] = MakeScreenDrop(0.41f, -0.18f, 0.024f, 0.42f, 17.3f, 0.0f);

    blood32UboT0.counts[0] = 32u;
    blood32UboT1.counts[0] = 32u;
    for (uint32_t i = 0; i < 32u; ++i)
    {
        const float h0 = std::fmod(std::sin(float(i + 1u) * 12.9898f) * 43758.5453f, 1.0f);
        const float u0 = (h0 < 0.0f) ? (h0 + 1.0f) : h0;
        const float h1 = std::fmod(std::sin(float(i + 1u) * 78.233f) * 24634.6345f, 1.0f);
        const float u1 = (h1 < 0.0f) ? (h1 + 1.0f) : h1;
        const float side = (i % 2u == 0u) ? -1.0f : 1.0f;
        const float lane = float(i >> 1u) / 15.0f;
        const float gx = side * std::clamp(0.23f + 0.23f * lane + (u0 - 0.5f) * 0.04f, 0.22f, 0.47f);
        const float gy = -0.32f + 0.54f * u1;
        const float r = 0.022f + 0.011f * u0;
        const float tr = 0.55f + 0.45f * u1;
        blood32UboT0.drops[i] = MakeScreenDrop(gx, gy, r, tr, 5.0f + i * 13.0f, 0.0f);
        blood32UboT1.drops[i] = MakeScreenDrop(gx, gy + 0.22f, r, std::min(tr + 0.10f, 1.00f), 5.0f + i * 13.0f, 0.0f);
    }

    bloodExitedUbo.counts[0] = 1u;
    bloodExitedUbo.drops[0] = MakeScreenDrop(0.0f, 1.70f, 0.025f, 1.00f, 17.3f, 0.0f);

    const auto blood1Bright = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood1Ubo, sizeof(blood1Ubo), ctx.width, ctx.height, ctx.brightImg);
    const auto blood1Dark = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood1Ubo, sizeof(blood1Ubo), ctx.width, ctx.height, ctx.darkImg);
    const auto blood6Bright = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood6Ubo, sizeof(blood6Ubo), ctx.width, ctx.height, ctx.brightImg);
    const auto blood32BrightT0 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood32UboT0, sizeof(blood32UboT0), ctx.width, ctx.height, ctx.brightImg);
    const auto blood32BrightT1 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood32UboT1, sizeof(blood32UboT1), ctx.width, ctx.height, ctx.brightImg);
    const auto bloodTextured = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &blood32UboT0, sizeof(blood32UboT0), ctx.width, ctx.height, ctx.stripes);
    const auto bloodExitedOut = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &bloodExitedUbo, sizeof(bloodExitedUbo), ctx.width, ctx.height, ctx.brightImg);

    const uint32_t pxCount = ctx.width * ctx.height;
    uint32_t changed1 = 0u, changed1Dark = 0u, changed32 = 0u;
    const uint32_t red1Bright = CountRedPixels(blood1Bright, ctx.brightImg, pxCount, changed1);
    const uint32_t red1Dark = CountRedPixels(blood1Dark, ctx.darkImg, pxCount, changed1Dark);
    const uint32_t red32Bright = CountRedPixels(blood32BrightT0, ctx.brightImg, pxCount, changed32);

    Require(red1Bright > 3u && red1Dark > 3u && changed1 < pxCount / 15u,
            "single light blood hit renders literally one small localized red droplet");
    Require(CenterStripMaxDiff(blood6Bright, ctx.brightImg, ctx.width, ctx.height) < 2e-3f &&
            CenterStripMaxDiff(blood32BrightT0, ctx.brightImg, ctx.width, ctx.height) < 2e-3f,
            "blood droplets keep screen aiming center clear");
    Require(changed32 > changed1 * 5u && red32Bright > red1Bright * 5u,
            "progressive blood droplets scale screen coverage monotonically");
    Require(MaxRgbAbsDiff(blood32BrightT0, blood32BrightT1, pxCount) > 0.05f,
            "discrete blood droplets trickle downward cleanly");
    Require(MaxRgbAbsDiff(bloodExitedOut, ctx.brightImg, pxCount) < 2e-3f,
            "blood droplets vanish cleanly once past bottom edge");

    DumpLiquidPreviewIfRequested("blood_1drop_bright", ctx.width, ctx.height, blood1Bright);
    DumpLiquidPreviewIfRequested("blood_1drop_dark", ctx.width, ctx.height, blood1Dark);
    DumpLiquidPreviewIfRequested("blood_6drops", ctx.width, ctx.height, blood6Bright);
    DumpLiquidPreviewIfRequested("blood_32drops_t0", ctx.width, ctx.height, blood32BrightT0);
    DumpLiquidPreviewIfRequested("blood_32drops_t1", ctx.width, ctx.height, blood32BrightT1);
    DumpLiquidPreviewIfRequested("blood_textured", ctx.width, ctx.height, bloodTextured);
    return blood6Bright;
}

void CheckTiltedDeadBloodDrops(LiquidProbeCtx &ctx)
{
    WaterDropsUniform bloodTiltedUboT0{}, bloodTiltedUboT1{};
    InitBloodMeta(bloodTiltedUboT0);
    InitBloodMeta(bloodTiltedUboT1);
    bloodTiltedUboT0.gravityMeta[0] = bloodTiltedUboT1.gravityMeta[0] = 0.98480775f;
    bloodTiltedUboT0.gravityMeta[1] = bloodTiltedUboT1.gravityMeta[1] = 0.17364818f;

    const float tiltedStep = 0.22f;
    bloodTiltedUboT0.counts[0] = 6u;
    bloodTiltedUboT1.counts[0] = 6u;
    for (uint32_t i = 0; i < 6u; ++i)
    {
        const float tx = -0.34f + 0.08f * float(i % 3u);
        const float ty = (i < 3u) ? (-0.42f + 0.05f * float(i)) : (0.34f + 0.05f * float(i - 3u));
        bloodTiltedUboT0.drops[i] = MakeScreenDrop(tx, ty, 0.025f, 0.48f, 33.0f + i * 7.0f, 0.0f);
        bloodTiltedUboT1.drops[i] = MakeScreenDrop(
            tx + (0.98480775f / (float(ctx.width) / float(ctx.height))) * tiltedStep,
            ty + 0.17364818f * tiltedStep,
            0.025f, 0.62f, 33.0f + i * 7.0f, 0.0f);
    }
    const auto out0 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &bloodTiltedUboT0, sizeof(bloodTiltedUboT0), ctx.width, ctx.height, ctx.brightImg);
    const auto out1 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &bloodTiltedUboT1, sizeof(bloodTiltedUboT1), ctx.width, ctx.height, ctx.brightImg);
    uint32_t changedTilt = 0u;
    Require(CountRedPixels(out0, ctx.brightImg, ctx.width * ctx.height, changedTilt) > 8u &&
            MaxRgbAbsDiff(out0, out1, ctx.width * ctx.height) > 0.05f,
            "tilted dead camera droplets render and trickle sideways toward floor");
    DumpLiquidPreviewIfRequested("blood_dead_tilted", ctx.width, ctx.height, out1);
}

void BuildWizardAcidUniforms(WaterDropsUniform &acidWizUboT0, WaterDropsUniform &acidWizUboT1)
{
    InitAcidSplashMeta(acidWizUboT0);
    InitAcidSplashMeta(acidWizUboT1);
    acidWizUboT0.counts[0] = 12u;
    acidWizUboT1.counts[0] = 12u;
    for (uint32_t i = 0; i < 12u; ++i)
    {
        const float side = (i % 2u == 0u) ? -1.0f : 1.0f;
        const float lane = float(i >> 1u) / 5.0f;
        const float gx = side * (0.23f + 0.23f * lane);
        const float gy = -0.34f + 0.15f * float(i % 3u);
        acidWizUboT0.drops[i] = MakeScreenDrop(gx, gy, 0.026f, 0.45f, 41.0f + float(i) * 9.0f, 1.0f);
        acidWizUboT1.drops[i] = MakeScreenDrop(gx, gy + 0.24f, 0.028f, 0.62f, 41.0f + float(i) * 9.0f, 1.0f);
    }
}

bool CheckWizardAcidPixelFlags(
    const std::vector<float> &acid1Bright,
    const std::vector<float> &acidWizDark,
    const std::vector<float> &acidWizBright0,
    uint32_t pxCount)
{
    bool sawAcid1 = false, sawAcidDark = false, sawAcidBright = false, sawAcidTransparent = false;
    for (uint32_t i = 0; i < pxCount; ++i)
    {
        const float r1 = acid1Bright[i * 4u + 0u], g1 = acid1Bright[i * 4u + 1u], b1 = acid1Bright[i * 4u + 2u];
        if (g1 > 0.25f && g1 > r1 && g1 > b1 * 2.0f) sawAcid1 = true;
        const float dr = acidWizDark[i * 4u + 0u], dg = acidWizDark[i * 4u + 1u], db = acidWizDark[i * 4u + 2u];
        if (dg > 0.016f && dg > dr && dg > db * 2.5f) sawAcidDark = true;
        const float br = acidWizBright0[i * 4u + 0u], bg = acidWizBright0[i * 4u + 1u], bb = acidWizBright0[i * 4u + 2u];
        if (bg > 0.25f && bg > br && bg > bb * 2.5f)
        {
            sawAcidBright = true;
            if (br > 0.18f) sawAcidTransparent = true;
        }
    }
    return sawAcid1 && sawAcidDark && sawAcidBright && sawAcidTransparent;
}

void CheckAcidAndCombinedDrops(
    LiquidProbeCtx &ctx,
    const WaterDropsUniform &blood6Ubo,
    const std::vector<float> &blood6Bright)
{
    WaterDropsUniform acid1Ubo{}, acidWizUboT0{}, acidWizUboT1{}, combinedUbo{};
    InitAcidSplashMeta(acid1Ubo);
    InitAcidSplashMeta(combinedUbo);
    acid1Ubo.counts[0] = 1u;
    acid1Ubo.drops[0] = MakeScreenDrop(-0.41f, -0.18f, 0.025f, 0.45f, 41.0f, 1.0f);
    BuildWizardAcidUniforms(acidWizUboT0, acidWizUboT1);

    const auto acid1Bright = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acid1Ubo, sizeof(acid1Ubo), ctx.width, ctx.height, ctx.brightImg);
    const auto acidWizDark = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidWizUboT0, sizeof(acidWizUboT0), ctx.width, ctx.height, ctx.darkImg);
    const auto acidWizBright0 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidWizUboT0, sizeof(acidWizUboT0), ctx.width, ctx.height, ctx.brightImg);
    const auto acidWizBright1 = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidWizUboT1, sizeof(acidWizUboT1), ctx.width, ctx.height, ctx.brightImg);
    const auto acidTextured = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &acidWizUboT0, sizeof(acidWizUboT0), ctx.width, ctx.height, ctx.stripes);

    const uint32_t pxCount = ctx.width * ctx.height;
    Require(CheckWizardAcidPixelFlags(acid1Bright, acidWizDark, acidWizBright0, pxCount),
            "wizard acid droplets render in Quake acid color in dark and bright scenes");
    Require(CenterStripMaxDiff(acid1Bright, ctx.brightImg, ctx.width, ctx.height) < 2e-3f &&
            CenterStripMaxDiff(acidWizBright0, ctx.brightImg, ctx.width, ctx.height) < 2e-3f,
            "acid droplets keep screen aiming center clear");
    Require(MaxRgbAbsDiff(acidWizBright0, acidWizBright1, pxCount) > 0.05f,
            "wizard acid droplets trickle downward over elapsed time");

    InitBloodMeta(combinedUbo);
    combinedUbo.counts[0] = 12u;
    for (uint32_t i = 0; i < 6u; ++i)
    {
        combinedUbo.drops[i * 2u + 0u] = blood6Ubo.drops[i];
        combinedUbo.drops[i * 2u + 1u] = acidWizUboT0.drops[i];
    }
    const auto combinedOut = ctx.probe.RunWithUniform(ctx.pipeline, ctx.uboLayout, &combinedUbo, sizeof(combinedUbo), ctx.width, ctx.height, ctx.brightImg);
    Require(MaxRgbAbsDiff(combinedOut, blood6Bright, pxCount) > 0.02f &&
            MaxRgbAbsDiff(combinedOut, acidWizBright0, pxCount) > 0.02f,
            "combined blood and acid discrete drops compose cleanly");

    DumpLiquidPreviewIfRequested("acid_1drop", ctx.width, ctx.height, acid1Bright);
    DumpLiquidPreviewIfRequested("acid_wizard_t0", ctx.width, ctx.height, acidWizBright0);
    DumpLiquidPreviewIfRequested("acid_wizard_textured", ctx.width, ctx.height, acidTextured);
    DumpLiquidPreviewIfRequested("combined_blood_acid", ctx.width, ctx.height, combinedOut);
}

void CheckWaterDrops(nvrhi::IDevice *device, const std::string &shaders)
{
    BilinearEffectProbe probe(device);
    auto uboLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
    auto pipeline = probe.Load(shaders + "/EfWaterDrops.comp.spv", uboLayout);

    const uint32_t width = 128u, height = 72u;
    LiquidProbeCtx ctx{
        probe,
        pipeline,
        uboLayout,
        width,
        height,
        Image(width, height, 0.01f),
        Image(width, height, 0.50f),
        BuildWaterDropsStripes(width, height),
    };

    const std::vector<float> flatPattern = BuildWaterDropsChecker(64u, 64u);
    CheckWaterAndAcidEmerge(ctx, flatPattern);

    const WaterDropsUniform blood6Ubo = BuildBlood6Uniform();
    const std::vector<float> blood6Bright = CheckBloodDiscreteDrops(ctx, blood6Ubo);
    CheckTiltedDeadBloodDrops(ctx);
    CheckAcidAndCombinedDrops(ctx, blood6Ubo, blood6Bright);

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    WaterDropsUniform nanUbo{};
    nanUbo.water = {{nanVal, infVal, nanVal, nanVal}, {infVal, nanVal, infVal, -nanVal}};
    nanUbo.bloodMeta[0] = nanVal;
    nanUbo.counts[0] = 999u;
    nanUbo.drops[0] = {{nanVal, infVal, nanVal, infVal}, {nanVal, infVal, nanVal, infVal}};
    const auto nanOut = probe.RunWithUniform(pipeline, uboLayout, &nanUbo, sizeof(nanUbo), 64u, 64u, flatPattern);
    for (float v : nanOut)
        Require(std::isfinite(v) && v >= 0.0f, "water drops sanitize non-finite UBO inputs");
}

void CheckNearDof(nvrhi::IDevice *device, const std::string &probes)
{
    auto layout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_SRV(1), nvrhi::BindingLayoutItem::Texture_SRV(2),
        nvrhi::BindingLayoutItem::Texture_UAV(3)});
    auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
    auto pipeline = Pipeline(device, probes + "/NearDofProbe.comp.spv", {layout, pushLayout});
    const auto run = [&](uint32_t width, uint32_t height, const std::vector<float> &pixels,
                         const std::vector<float> &depths, const std::vector<float> &surfaces,
                         float strength, float focus = 8.0f) {
        nvrhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = nvrhi::Format::RGBA32_FLOAT;
        desc.initialState = nvrhi::ResourceStates::ShaderResource;
        desc.keepInitialState = true;
        auto source = device->createTexture(desc);
        auto depth = device->createTexture(desc);
        auto surface = device->createTexture(desc);
        desc.format = nvrhi::Format::RGBA16_FLOAT;
        desc.isUAV = true;
        desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        auto output = device->createTexture(desc);
        auto set = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, source))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(1, depth))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, surface))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(3, output)), layout);
        Require(source != nullptr && depth != nullptr && surface != nullptr && output != nullptr && set != nullptr,
            "create near DOF targets");
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(source, 0, 0, pixels.data(), width * sizeof(float) * 4);
        cmd->writeTexture(depth, 0, 0, depths.data(), width * sizeof(float) * 4);
        cmd->writeTexture(surface, 0, 0, surfaces.data(), width * sizeof(float) * 4);
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(set);
        cmd->setComputeState(state);
        const float push[4] = {strength, focus, 6.0f, 1.0f};
        cmd->setPushConstants(push, sizeof(push));
        cmd->dispatch((width + 15) / 16, (height + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);
        auto values = ReadTextureRGBA(device, output);
        for (float value : values)
            Require(std::isfinite(value) && value >= 0.0f, "finite near DOF output");
        return values;
    };
    const auto metadata = [](uint32_t width, uint32_t height, uint32_t flags) {
        auto values = Image(width, height, 0.0f);
        for (size_t i = 3; i < values.size(); i += 4)
            values[i] = std::bit_cast<float>(flags);
        return values;
    };
    for (const auto size : {std::array<uint32_t, 2>{1, 1}, {17, 9}, {32, 32}})
    {
        const auto values = run(size[0], size[1], Image(size[0], size[1], 0.5f),
            Image(size[0], size[1], 2.0f), metadata(size[0], size[1], INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON), 1.0f);
        for (size_t i = 0; i < values.size(); i += 4)
            Require(std::abs(values[i] - 0.5f) < 0.001f, "near DOF conserves constant color at edges and tiny sizes");
    }
    const uint32_t size = 32;
    const size_t center = (16 * size + 16) * 4;
    auto pixels = Image(size, size, 0.0f);
    pixels[center] = 1.0f;
    pixels[center + 1] = 0.25f;
    pixels[center + 2] = 0.125f;
    auto depths = Image(size, size, 2.0f);
    auto surfaces = metadata(size, size, INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON);
    auto off = run(size, size, pixels, depths, surfaces, 0.0f);
    Require(off[center] == 1.0f && off[center + 4] == 0.0f, "zero near DOF is identity");
    auto subtle = run(size, size, pixels, depths, surfaces, 0.25f);
    auto strong = run(size, size, pixels, depths, surfaces, 1.0f);
    Require(subtle[center] < 0.95f && subtle[center] > strong[center] && strong[center + 4] > 0.0f,
        "near weapon blur grows with strength");
    Require(std::abs(strong[center + 1] / strong[center] - 0.25f) < 0.001f &&
        std::abs(strong[center + 2] / strong[center] - 0.125f) < 0.001f, "near DOF preserves channel ratios");
    auto scaled = run(size, size, pixels, Image(size, size, 1.0f), surfaces, 0.25f, 4.0f);
    Require(std::abs(scaled[center] - subtle[center]) < 0.001f, "near DOF is invariant to weapon scale");
    auto farther = run(size, size, pixels, Image(size, size, 5.0f), surfaces, 0.25f);
    Require(farther[center] > subtle[center], "farther weapon parts are sharper");
    auto focused = run(size, size, pixels, Image(size, size, 8.0f), surfaces, 1.0f);
    Require(focused[center] == 1.0f && focused[center + 4] == 0.0f, "focus plane and farther parts stay sharp");
    auto invalid = run(size, size, pixels, Image(size, size, std::numeric_limits<float>::quiet_NaN()), surfaces, 1.0f);
    Require(invalid[center] == 1.0f, "invalid depth cannot trigger DOF");
    auto world = run(size, size, pixels, depths, metadata(size, size, 0u), 1.0f);
    Require(world[center] == 1.0f && world[center + 4] == 0.0f, "near world geometry is never blurred");
    auto viewer = run(size, size, pixels, depths, metadata(size, size, INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER), 1.0f);
    Require(viewer[center] == 1.0f, "player body is not a first-person weapon");

    pixels = Image(size, size, 0.25f);
    surfaces = metadata(size, size, 0u);
    for (uint32_t y = 0; y < size; y++)
        for (uint32_t x = 0; x < size; x++)
        {
            const uint32_t cbx = ((x + y % 2) % 2) * (size / 2) + x / 2;
            if (x < 16)
                surfaces[(size_t(y) * size + cbx) * 4 + 3] = std::bit_cast<float>(uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON));
            else
                for (size_t channel = 0; channel < 3; channel++)
                    pixels[(size_t(y) * size + x) * 4 + channel] = 100.0f;
        }
    auto edge = run(size, size, pixels, depths, surfaces, 1.0f);
    Require(std::abs(edge[(16 * size + 15) * 4] - 0.25f) < 0.001f &&
        edge[(16 * size + 16) * 4] == 100.0f, "DOF cannot mix world color across the weapon silhouette");
    depths = Image(size, size, 2.0f);
    surfaces = metadata(size, size, INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON);
    for (uint32_t y = 0; y < size; y++)
        for (uint32_t x = 16; x < size; x++)
        {
            const uint32_t cbx = ((x + y % 2) % 2) * (size / 2) + x / 2;
            depths[(size_t(y) * size + cbx) * 4] = 10.0f;
        }
    auto focusEdge = run(size, size, pixels, depths, surfaces, 1.0f);
    Require(std::abs(focusEdge[(16 * size + 15) * 4] - 0.25f) < 0.001f &&
        focusEdge[(16 * size + 16) * 4] == 100.0f, "DOF cannot smear focused weapon parts into the near part");
}

void CheckLocalExposureExtent(nvrhi::IDevice *device, nvrhi::IComputePipeline *pipeline,
                              nvrhi::IBindingLayout *layout, nvrhi::ISampler *sampler,
                              uint32_t width, uint32_t height)
{
    nvrhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = nvrhi::Format::RGBA32_FLOAT;
    desc.initialState = nvrhi::ResourceStates::ShaderResource;
    desc.keepInitialState = true;
    auto input = device->createTexture(desc);
    desc.isUAV = true;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    auto output = device->createTexture(desc);
    auto set = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, input))
        .addItem(nvrhi::BindingSetItem::Sampler(1, sampler))
        .addItem(nvrhi::BindingSetItem::Texture_UAV(2, output)), layout);
    Require(input != nullptr, "create local exposure input");
    Require(output != nullptr, "create local exposure output");
    Require(set != nullptr, "create local exposure set");

    for (bool split : {false, true})
    {
        auto pixels = Image(width, height, 0.5f);
        if (split)
        {
            FillRect(pixels, width, 0u, width / 2u, 0u, height, 0.03125f);
            FillRect(pixels, width, width / 2u, width, 0u, height, 16.0f);
        }
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(input, 0, 0, pixels.data(), size_t(width) * sizeof(float) * 4);
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(set);
        cmd->setComputeState(state);
        cmd->dispatch((width + 15) / 16, (height + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);
        auto values = ReadTexture(device, output);
        for (float v : values)
        {
            Require(std::isfinite(v), "finite local EV");
            Require(std::abs(v) <= 1.0f, "bounded local EV");
        }
        if (!split)
        {
            for (float v : values) Require(std::abs(v) < 0.001f, "local exposure preserves constant scene");
        }
        else
        {
            const size_t midRow = size_t(height / 2) * width;
            Require(values[midRow + width / 2 - 1] > 0.99f, "local exposure dark side contrast");
            Require(values[midRow + width / 2] < -0.99f, "local exposure bright side contrast");
        }
    }
}

void CheckLocalExposure(nvrhi::IDevice *device, const std::string &probes)
{
    auto layout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(1), nvrhi::BindingLayoutItem::Texture_UAV(2)});
    auto pipeline = Pipeline(device, probes + "/LocalExposureProbe.comp.spv", {layout});
    auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
    Require(sampler != nullptr, "create local exposure sampler");
    CheckLocalExposureExtent(device, pipeline, layout, sampler, 32, 32);
    CheckLocalExposureExtent(device, pipeline, layout, sampler, 64, 32);
}

nvrhi::BufferHandle CreateUnitTonemappingBuffer(nvrhi::IDevice *device, float avgLuminance)
{
    nvrhi::BufferDesc tbuf;
    tbuf.byteSize = sizeof(ShTonemapping);
    tbuf.structStride = sizeof(ShTonemapping);
    tbuf.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    tbuf.keepInitialState = true;
    auto buffer = device->createBuffer(tbuf);
    Require(buffer != nullptr, "create unit tonemapping buffer");

    ShTonemapping tm{};
    tm.avgLuminance = avgLuminance;
    tm.adaptedLuminance = avgLuminance;
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->writeBuffer(buffer, &tm, sizeof(tm));
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "init unit tonemapping buffer");
    return buffer;
}

void CheckBloom13TapKaris(nvrhi::IDevice *device, const std::string &shaders)
{
    auto srcLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(1)});
    auto emptyLayout = Layout(device, {});
    auto tmLayout = Layout(device, {nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0)});
    auto dstLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_UAV(0)});
    auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
    auto pipeline = Pipeline(device, shaders + "/CmBloomDownsample.comp.spv",
        {srcLayout, emptyLayout, tmLayout, dstLayout, pushLayout});

    const uint32_t srcW = 32, srcH = 32, dstW = 16, dstH = 16;
    auto srcTex = CreateTexture2D(device, srcW, srcH, nvrhi::Format::RGBA32_FLOAT, false);
    auto dstTex = CreateTexture2D(device, dstW, dstH, nvrhi::Format::RGBA16_FLOAT, true);
    auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
    auto tmBuf = CreateUnitTonemappingBuffer(device, 0.18f);

    auto srcSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, srcTex))
        .addItem(nvrhi::BindingSetItem::Sampler(1, sampler)), srcLayout);
    auto emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
    auto tmSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tmBuf)), tmLayout);
    auto dstSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_UAV(0, dstTex)), dstLayout);
    Require(srcSet != nullptr, "create bloom source set");
    Require(emptySet != nullptr, "create bloom empty set");
    Require(tmSet != nullptr, "create bloom tonemapping set");
    Require(dstSet != nullptr, "create bloom dest set");

    auto dispatchWithTm = [&](const std::vector<float> &pixels,
                                uint32_t extract,
                                float threshold,
                                float knee,
                                const nvrhi::BindingSetHandle &tmBinding) {
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(srcTex, 0, 0, pixels.data(), size_t(srcW) * sizeof(float) * 4);
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(srcSet).addBindingSet(emptySet).addBindingSet(tmBinding).addBindingSet(dstSet);
        cmd->setComputeState(state);
        const uint32_t push[4] = {extract, std::bit_cast<uint32_t>(threshold), std::bit_cast<uint32_t>(knee), 0u};
        cmd->setPushConstants(push, sizeof(push));
        cmd->dispatch((dstW + 15) / 16, (dstH + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);
        auto values = ReadTextureRGBA(device, dstTex);
        for (float v : values)
        {
            Require(std::isfinite(v), "finite bloom downsample output");
            Require(v >= 0.0f, "non-negative bloom downsample output");
        }
        return values;
    };
    const auto dispatch = [&](const std::vector<float> &pixels, uint32_t extract, float threshold, float knee) {
        return dispatchWithTm(pixels, extract, threshold, knee, tmSet);
    };

    auto uniformDown = dispatch(Image(srcW, srcH, 4.0f), 0u, 1.0f, 0.0f);
    for (size_t i = 0; i < uniformDown.size(); i += 4)
        Require(std::abs(uniformDown[i] - 4.0f) < 0.02f, "13-tap downsample preserves uniform radiance");

    auto uniformKaris = dispatch(Image(srcW, srcH, 4.0f), 1u, 1.0f, 0.0f);
    for (size_t i = 0; i < uniformKaris.size(); i += 4)
        Require(std::abs(uniformKaris[i] - 3.0f) < 0.02f, "Karis extract preserves uniform thresholded radiance");

    auto brightTmBuf = CreateUnitTonemappingBuffer(device, 3.0f);
    auto brightTmSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, brightTmBuf)), tmLayout);
    Require(brightTmSet != nullptr, "create high-luminance bloom tonemapping set");
    auto pointBlankLamp = dispatchWithTm(Image(srcW, srcH, 8.0f), 1u, 1.15f, 0.70f, brightTmSet);
    Require(pointBlankLamp[(7 * dstW + 6) * 4] > 3.0f,
        "point-blank bright lamp preserves bloom extraction instead of collapsing with avgLuminance");

    auto spike = Image(srcW, srcH, 2.0f);
    FillRect(spike, srcW, 15u, 16u, 15u, 16u, 10000.0f);
    auto karisSpike = dispatch(spike, 1u, 1.0f, 0.0f);
    Require(karisSpike[(7 * dstW + 6) * 4] < 10.0f, "Karis weighting suppresses single-pixel firefly bleed");

    auto singleTap = Image(srcW, srcH, 0.0f);
    FillRect(singleTap, srcW, 15u, 16u, 15u, 16u, 16.0f);
    auto tap13 = dispatch(singleTap, 0u, 0.0f, 0.0f);
    Require(tap13[(7 * dstW + 6) * 4] > 0.1f, "13-tap filter covers outer overlapping quads");
}

void CheckBloomSubpixelStabilityAndBlue(nvrhi::IDevice *device, const std::string &shaders)
{
    auto srcLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(1)});
    auto emptyLayout = Layout(device, {});
    auto tmLayout = Layout(device, {nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0)});
    auto dstLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_UAV(0)});
    auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
    auto pipeline = Pipeline(device, shaders + "/CmBloomDownsample.comp.spv",
        {srcLayout, emptyLayout, tmLayout, dstLayout, pushLayout});

    constexpr uint32_t srcW = 32, srcH = 32, dstW = 16, dstH = 16;
    auto srcTex = CreateTexture2D(device, srcW, srcH, nvrhi::Format::RGBA32_FLOAT, false);
    auto dstTex = CreateTexture2D(device, dstW, dstH, nvrhi::Format::RGBA16_FLOAT, true);
    auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
    auto tmBuf = CreateUnitTonemappingBuffer(device, 0.18f);

    auto srcSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, srcTex))
        .addItem(nvrhi::BindingSetItem::Sampler(1, sampler)), srcLayout);
    auto emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
    auto tmSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tmBuf)), tmLayout);
    auto dstSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_UAV(0, dstTex)), dstLayout);
    Require(srcSet != nullptr, "create bloom regression source set");
    Require(emptySet != nullptr, "create bloom regression empty set");
    Require(tmSet != nullptr, "create bloom regression tonemapping set");
    Require(dstSet != nullptr, "create bloom regression dest set");

    const auto runExtract = [&](const std::vector<float> &pixels) {
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(srcTex, 0, 0, pixels.data(), size_t(srcW) * sizeof(float) * 4);
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(srcSet).addBindingSet(emptySet).addBindingSet(tmSet).addBindingSet(dstSet);
        cmd->setComputeState(state);
        const uint32_t push[4] = {1u, std::bit_cast<uint32_t>(1.15f), std::bit_cast<uint32_t>(0.70f), 0u};
        cmd->setPushConstants(push, sizeof(push));
        cmd->dispatch((dstW + 15) / 16, (dstH + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);
        auto values = ReadTextureRGBA(device, dstTex);
        for (float v : values)
        {
            Require(std::isfinite(v), "finite bloom regression output");
            Require(v >= 0.0f, "non-negative bloom regression output");
        }
        return values;
    };

    auto blueLamp = Image(srcW, srcH, 0.0f);
    FillColoredRect(blueLamp, srcW, 12u, 20u, 12u, 20u, {0.05f, 0.15f, 6.0f});
    const auto blueOut = runExtract(blueLamp);
    const size_t blueCenter = (7u * dstW + 7u) * 4u;
    Require(blueOut[blueCenter + 2u] > 0.5f, "saturated blue lamp extracts visible bloom");
    Require(blueOut[blueCenter + 2u] > blueOut[blueCenter + 1u], "blue channel dominates green in blue bloom");
    Require(blueOut[blueCenter + 1u] > blueOut[blueCenter], "green channel exceeds red in blue bloom");

    float minSum = std::numeric_limits<float>::max();
    float maxSum = 0.0f;
    float minPeak = std::numeric_limits<float>::max();
    float maxPeak = 0.0f;
    const std::array<std::array<uint32_t, 2>, 4> positions = {{{14u, 14u}, {15u, 14u}, {14u, 15u}, {15u, 15u}}};
    for (const auto &pos : positions)
    {
        auto subpixel = Image(srcW, srcH, 0.0f);
        FillRect(subpixel, srcW, pos[0], pos[0] + 1u, pos[1], pos[1] + 1u, 16.0f);
        const auto out = runExtract(subpixel);
        float sum = 0.0f;
        float peak = 0.0f;
        for (size_t i = 0; i < out.size(); i += 4u)
        {
            sum += out[i];
            peak = std::max(peak, out[i]);
        }
        minSum = std::min(minSum, sum);
        maxSum = std::max(maxSum, sum);
        minPeak = std::min(minPeak, peak);
        maxPeak = std::max(maxPeak, peak);
    }
    Require(minSum > 0.2f, "bloom energy stays positive across subpixel shifts");
    Require(maxSum < minSum * 3.0f, "bloom energy stays bounded across subpixel shifts");
    Require(minPeak > 0.1f, "bloom peak stays visible across subpixel shifts");
    Require(maxPeak < minPeak * 4.0f, "bloom peak variance stays bounded across subpixel shifts");
    Require(maxPeak < 8.0f, "bloom peak stays Karis-bounded across adjacent subpixel positions");
}

std::vector<float> ReadTextureR8(nvrhi::IDevice *device, nvrhi::ITexture *texture)
{
    auto desc = texture->getDesc();
    Require(desc.format == nvrhi::Format::R8_UNORM, "supported R8 readback format");
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create R8 readback texture");
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "wait for R8 texture");
    size_t pitch = 0;
    auto data = static_cast<const uint8_t *>(device->mapStagingTexture(staging,
        nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(data != nullptr, "map R8 texture");
    std::vector<float> values(size_t(desc.width) * desc.height);
    for (uint32_t y = 0; y < desc.height; y++)
        for (uint32_t x = 0; x < desc.width; x++)
            values[size_t(y) * desc.width + x] = float(data[y * pitch + x]) / 255.0f;
    device->unmapStagingTexture(staging);
    return values;
}

void CheckTaauHistoryReset(nvrhi::IDevice *device, const std::string &shaderFolder)
{
    auto imageLayout = Layout(device, {
        nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING)),
        nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY)),
        nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_FINAL)),
        nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION_DLSS)),
        nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV)),
        nvrhi::BindingLayoutItem::Texture_SRV(503),
        nvrhi::BindingLayoutItem::Sampler(SamplerBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV)),
    });
    auto uniformLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
    auto pipeline = Pipeline(device, shaderFolder + "/CmQ2TAAU.comp.spv", {imageLayout, uniformLayout});

    auto current = CreateTexture2D(device, 32, 32, nvrhi::Format::RGBA32_FLOAT, false);
    auto motion = CreateTexture2D(device, 32, 32, nvrhi::Format::RG16_FLOAT, false);
    auto previous = CreateTexture2D(device, 32, 32, nvrhi::Format::RGBA16_FLOAT, false);
    auto reactiveTex = CreateTexture2D(device, 32, 32, nvrhi::Format::R8_UNORM, false);
    auto history = CreateTexture2D(device, 32, 32, nvrhi::Format::RGBA16_FLOAT, true);
    auto output = CreateTexture2D(device, 32, 32, nvrhi::Format::RGBA16_FLOAT, true);

    nvrhi::SamplerDesc samplerDesc;
    samplerDesc.setAllFilters(false).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
    auto sampler = device->createSampler(samplerDesc);
    nvrhi::BindingSetDesc images;
    images.addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING), output));
    images.addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY), history));
    images.addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_FINAL), current));
    images.addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION_DLSS), motion));
    images.addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV), previous));
    images.addItem(nvrhi::BindingSetItem::Texture_SRV(503, reactiveTex));
    images.addItem(nvrhi::BindingSetItem::Sampler(SamplerBinding(FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV), sampler));
    auto imageSet = device->createBindingSet(images, imageLayout);

    nvrhi::BufferDesc bufferDesc;
    bufferDesc.byteSize = sizeof(ShGlobalUniform);
    bufferDesc.isConstantBuffer = true;
    bufferDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    bufferDesc.keepInitialState = true;
    auto uniform = device->createBuffer(bufferDesc);
    auto uniformSet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, uniform)), uniformLayout);
    Require(imageSet != nullptr && uniformSet != nullptr, "create TAAU reset binding sets");

    auto pixels = Image(32, 32, 0.1f);
    for (uint32_t y = 0; y < 32; y++)
        for (uint32_t x = 0; x < 32; x++)
            for (uint32_t channel = 0; channel < 3; channel++)
                pixels[(y * 32 + x) * 4 + channel] = (x + y) % 2 ? 0.9f : 0.1f;

    const auto runTaau = [&](uint32_t reset, uint8_t reactiveByte) {
        ShGlobalUniform frame = {};
        frame.renderWidth = frame.renderHeight = 32.0f;
        frame.upscaledRenderWidth = frame.upscaledRenderHeight = 32.0f;
        frame.restirParams[2] = reset;
        std::vector<uint8_t> reactiveData(32u * 32u, reactiveByte);
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(current, 0, 0, pixels.data(), 32 * sizeof(float) * 4);
        cmd->writeTexture(reactiveTex, 0, 0, reactiveData.data(), 32);
        cmd->clearTextureFloat(motion, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        cmd->clearTextureFloat(previous, nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.5f, 0.5f, 1.f));
        cmd->writeBuffer(uniform, &frame, sizeof(frame));
        nvrhi::ComputeState state;
        state.setPipeline(pipeline);
        state.addBindingSet(imageSet);
        state.addBindingSet(uniformSet);
        cmd->setComputeState(state);
        cmd->dispatch(2, 2);
        cmd->close();
        device->executeCommandList(cmd);
        return ReadTexture(device, output)[16 * 32 + 16];
    };

    Require(runTaau(0u, 0u) > 0.4f, "TAAU normally reuses valid history");
    Require(std::abs(runTaau(0u, 255u) - 0.1f) < 0.005f, "TAAU reactive mask rejects stale history");
    Require(std::abs(runTaau(1u, 0u) - 0.1f) < 0.005f, "UI-to-scene reset rejects previous TAAU history");
}

uint32_t CheckerboardIndex(uint32_t x, uint32_t y, uint32_t width)
{
    return y * width + x;
}

struct TestCameraTransforms
{
    std::array<float, 16> view{};
    std::array<float, 16> invView{};
    std::array<float, 16> projection{};
    std::array<float, 16> invProjection{};
};

TestCameraTransforms BuildTestCamera(float yawRad)
{
    TestCameraTransforms cam{};
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    Matrix::GetViewMatrix(cam.view.data(), origin, 0.0f, yawRad, 0.0f);
    Matrix::Inverse(cam.invView.data(), cam.view.data());
    Matrix::MakeProjectionMatrix(cam.projection.data(), 1.0f, 1.5707963f, 0.1f, 1000.0f);
    Matrix::Inverse(cam.invProjection.data(), cam.projection.data());
    return cam;
}

std::array<float, 4> MulMat4Vec4(const float *m, const float *v)
{
    std::array<float, 4> out{};
    for (int r = 0; r < 4; r++)
        out[r] = m[0 * 4 + r] * v[0] + m[1 * 4 + r] * v[1] + m[2 * 4 + r] * v[2] + m[3 * 4 + r] * v[3];
    return out;
}

struct GpuDistortionPrimitiveTest
{
    float posRadius[4];
    float axisHeight[4];
    float params0[4];
    float params1[4];
};

struct DistortionParamsTest
{
    float screenInfo[4];
    float control0[4];
    float waves0[4];
    uint32_t counts[4];
};

class DistortionProbe
{
public:
    static constexpr uint32_t W = 64;
    static constexpr uint32_t H = 64;
    static constexpr uint32_t FW = 32;
    static constexpr uint32_t FH = 32;

    DistortionProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        auto accumFbLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION)),
        });
        auto applyFbLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION)),
        });
        auto guLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        auto accumPassLayout = Layout(device, {
            nvrhi::BindingLayoutItem::ConstantBuffer(0),
            nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
            nvrhi::BindingLayoutItem::Texture_UAV(2),
            nvrhi::BindingLayoutItem::Texture_SRV(3),
        });
        auto applyPassLayout = Layout(device, {
            nvrhi::BindingLayoutItem::ConstantBuffer(0),
            nvrhi::BindingLayoutItem::Texture_SRV(1),
            nvrhi::BindingLayoutItem::Texture_SRV(2),
            nvrhi::BindingLayoutItem::Sampler(3),
            nvrhi::BindingLayoutItem::Texture_UAV(4),
            nvrhi::BindingLayoutItem::Texture_UAV(5),
            nvrhi::BindingLayoutItem::Texture_SRV(6),
            nvrhi::BindingLayoutItem::Texture_SRV(7),
        });
        accumPipe = Pipeline(device, shaders + "/CmDistortionAccum.comp.spv",
            {accumFbLayout, guLayout, accumPassLayout});
        applyPipe = Pipeline(device, shaders + "/CmDistortionApply.comp.spv",
            {applyFbLayout, guLayout, applyPassLayout});

        depthTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        surfTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        hdrSrcTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        occTex = CreateTexture2D(device, 1, 1, nvrhi::Format::R32_FLOAT, false);
        baseReactiveTex = CreateTexture2D(device, 1, 1, nvrhi::Format::R8_UNORM, false);
        fieldTex = CreateTexture2D(device, FW, FH, nvrhi::Format::RGBA16_FLOAT, true);
        outHdrTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, true);
        reactiveTex = CreateTexture2D(device, W, H, nvrhi::Format::R8_UNORM, true);
        auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));

        nvrhi::BufferDesc cbuf;
        cbuf.isConstantBuffer = true;
        cbuf.initialState = nvrhi::ResourceStates::ConstantBuffer;
        cbuf.keepInitialState = true;
        cbuf.byteSize = sizeof(ShGlobalUniform);
        guBuf = device->createBuffer(cbuf);
        cbuf.byteSize = sizeof(DistortionParamsTest);
        paramsBuf = device->createBuffer(cbuf);

        nvrhi::BufferDesc sbuf;
        sbuf.byteSize = sizeof(GpuDistortionPrimitiveTest) * 64u;
        sbuf.structStride = sizeof(GpuDistortionPrimitiveTest);
        sbuf.initialState = nvrhi::ResourceStates::ShaderResource;
        sbuf.keepInitialState = true;
        primBuf = device->createBuffer(sbuf);

        accumFbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD), depthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION), surfTex)), accumFbLayout);
        applyFbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD), depthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION), surfTex)), applyFbLayout);
        guSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, guBuf)), guLayout);
        accumPassSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, paramsBuf))
            .addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, primBuf))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(2, fieldTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(3, occTex)), accumPassLayout);
        applyPassSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, paramsBuf))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(1, hdrSrcTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, fieldTex))
            .addItem(nvrhi::BindingSetItem::Sampler(3, sampler))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(4, outHdrTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(5, reactiveTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(6, occTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(7, baseReactiveTex)), applyPassLayout);
        Require(accumFbSet && applyFbSet && guSet && accumPassSet && applyPassSet,
            "create distortion probe binding sets");
    }

    void Run(const ShGlobalUniform &gu, const DistortionParamsTest &params,
             const std::vector<GpuDistortionPrimitiveTest> &prims,
             const std::vector<float> &depths, const std::vector<float> &surfaces,
             const std::vector<float> &hdrPixels)
    {
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeBuffer(guBuf, &gu, sizeof(gu));
        cmd->writeBuffer(paramsBuf, &params, sizeof(params));
        cmd->writeBuffer(primBuf, prims.data(), prims.size() * sizeof(GpuDistortionPrimitiveTest));
        cmd->writeTexture(depthTex, 0, 0, depths.data(), size_t(W) * sizeof(float) * 4);
        cmd->writeTexture(surfTex, 0, 0, surfaces.data(), size_t(W) * sizeof(float) * 4);
        cmd->writeTexture(hdrSrcTex, 0, 0, hdrPixels.data(), size_t(W) * sizeof(float) * 4);
        const float zeroOcc = 0.0f;
        cmd->writeTexture(occTex, 0, 0, &zeroOcc, sizeof(zeroOcc));
        cmd->setTextureState(occTex, nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);
        const uint8_t zeroReactive = 0u;
        cmd->writeTexture(baseReactiveTex, 0, 0, &zeroReactive, sizeof(zeroReactive));
        cmd->setTextureState(baseReactiveTex, nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);

        nvrhi::ComputeState s0;
        s0.pipeline = accumPipe;
        s0.addBindingSet(accumFbSet).addBindingSet(guSet).addBindingSet(accumPassSet);
        cmd->setComputeState(s0);
        cmd->dispatch((FW + 15) / 16, (FH + 15) / 16);

        nvrhi::ComputeState s1;
        s1.pipeline = applyPipe;
        s1.addBindingSet(applyFbSet).addBindingSet(guSet).addBindingSet(applyPassSet);
        cmd->setComputeState(s1);
        cmd->dispatch((W + 15) / 16, (H + 15) / 16);
        cmd->close();
        device->executeCommandList(cmd);
        Require(device->waitForIdle(), "run distortion probe");
    }

    nvrhi::IDevice *device;
    nvrhi::ComputePipelineHandle accumPipe, applyPipe;
    nvrhi::TextureHandle depthTex, surfTex, hdrSrcTex, occTex, baseReactiveTex, fieldTex, outHdrTex, reactiveTex;
    nvrhi::BufferHandle guBuf, paramsBuf, primBuf;
    nvrhi::BindingSetHandle accumFbSet, applyFbSet, guSet, accumPassSet, applyPassSet;
};

bool InRect(uint32_t x, uint32_t y, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

void BuildDistortionSceneInputs(uint32_t width, uint32_t height,
                                std::vector<float> &depths,
                                std::vector<float> &surfaces,
                                std::vector<float> &hdr)
{
    depths = Image(width, height, 20.0f);
    surfaces = Image(width, height, 0.0f);
    for (size_t i = 3; i < surfaces.size(); i += 4) surfaces[i] = 0.0f;
    hdr = Image(width, height, 0.25f);

    for (uint32_t y = 0; y < height; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            const size_t p = (size_t(y) * width + x) * 4u;
            hdr[p] = 0.1f + 0.8f * (float(x) / float(width));
            hdr[p + 1] = 0.1f + 0.8f * (float(y) / float(height));
            hdr[p + 2] = 0.2f;
            const uint32_t cb = CheckerboardIndex(x, y, width);
            const bool isWall = InRect(x, y, 26u, 34u, 24u, 38u);
            const bool isWeapon = InRect(x, y, 4u, 16u, 48u, 60u);
            if (isWall || isWeapon) depths[cb * 4u] = 1.0f;
            if (isWeapon)
            {
                surfaces[cb * 4u + 3u] = std::bit_cast<float>(uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON));
                hdr[p] = 0.0f;
                hdr[p + 1] = 1.0f;
                hdr[p + 2] = 0.0f;
            }
        }
    }
}

void VerifyDistortionOutputs(const std::vector<float> &outHdr,
                             const std::vector<float> &reactive,
                             const std::vector<float> &hdr)
{
    float maxClearReactive = 0.0f;
    float maxClearDelta = 0.0f;
    for (uint32_t y = 0; y < DistortionProbe::H; y++)
    {
        for (uint32_t x = 0; x < DistortionProbe::W; x++)
        {
            const size_t idx = size_t(y) * DistortionProbe::W + x;
            const size_t p = idx * 4u;
            Require(std::isfinite(outHdr[p]) && outHdr[p] >= 0.0f, "finite distorted HDR");
            if (InRect(x, y, 4u, 16u, 48u, 60u))
            {
                Require(reactive[idx] == 0.0f, "first-person weapon has zero reactive mask");
                Require(std::abs(outHdr[p + 1] - 1.0f) < 0.02f && outHdr[p] < 0.02f, "first-person weapon stays undistorted");
            }
            else if (InRect(x, y, 28u, 32u, 26u, 36u))
            {
                Require(reactive[idx] == 0.0f, "foreground wall occludes distant distortion");
            }
            else
            {
                maxClearReactive = std::max(maxClearReactive, reactive[idx]);
                maxClearDelta = std::max(maxClearDelta, std::abs(outHdr[p] - hdr[p]));
            }
        }
    }
    Require(maxClearReactive > 0.1f, "active distortion writes reactive mask");
    Require(maxClearDelta > 0.02f, "active distortion refracts HDR scene");
}

void CheckHdrDistortionAndReactiveMask(nvrhi::IDevice *device, const std::string &shaders)
{
    DistortionProbe probe(device, shaders);
    const TestCameraTransforms cam = BuildTestCamera(0.0f);
    ShGlobalUniform gu{};
    std::memcpy(gu.view, cam.view.data(), sizeof(gu.view));
    std::memcpy(gu.invView, cam.invView.data(), sizeof(gu.invView));
    std::memcpy(gu.projection, cam.projection.data(), sizeof(gu.projection));
    std::memcpy(gu.invProjection, cam.invProjection.data(), sizeof(gu.invProjection));
    gu.renderWidth = static_cast<float>(DistortionProbe::W);
    gu.renderHeight = static_cast<float>(DistortionProbe::H);
    gu.rayLength = 1000.0f;
    gu.time = 0.5f;
    gu.worldUpVector[1] = 1.0f;

    std::vector<float> depths;
    std::vector<float> surfaces;
    std::vector<float> hdr;
    BuildDistortionSceneInputs(DistortionProbe::W, DistortionProbe::H, depths, surfaces, hdr);

    const std::vector<GpuDistortionPrimitiveTest> prims = {
        { {0.0f, -0.5f, -5.0f, 1.5f}, {0.0f, 1.0f, 0.0f, 2.0f}, {2.5f, 1.5f, 1.0f, 0.5f}, {0.0f, 0.2f, 1.0f, 0.3f} },
        { {-2.0f, 0.0f, -6.0f, 2.0f}, {0.0f, 0.0f, 0.0f, 0.8f}, {3.0f, 1.0f, 1.0f, 0.8f}, {1.0f, 0.6f, 1.0f, 0.0f} },
    };
    const DistortionParamsTest params{
        {64.0f, 64.0f, 32.0f, 32.0f},
        {18.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 0.0f},
        {2u, 1u, 0u, 0u},
    };

    probe.Run(gu, params, prims, depths, surfaces, hdr);
    const auto outHdr = ReadTextureRGBA(device, probe.outHdrTex);
    const auto reactive = ReadTextureR8(device, probe.reactiveTex);
    VerifyDistortionOutputs(outHdr, reactive, hdr);

    const std::vector<float> blackHdr = Image(DistortionProbe::W, DistortionProbe::H, 0.0f);
    probe.Run(gu, params, prims, depths, surfaces, blackHdr);
    const auto blackOutHdr = ReadTextureRGBA(device, probe.outHdrTex);
    for (size_t i = 0; i < blackOutHdr.size(); i += 4)
    {
        for (size_t c = 0; c < 3; c++)
        {
            Require(blackOutHdr[i + c] <= 1e-5f,
                "shockwave rim highlight modulates scene light without grey washout on black background");
        }
    }

    const std::vector<GpuDistortionPrimitiveTest> boxPrims = {
        { {0.0f, -0.35f, -5.0f, 0.0f}, {2.5f, 1.5f, 1.5f, 3.0f}, {18.0f, 0.7f, 1.0f, 0.4f}, {3.0f, 0.0f, 1.0f, 0.5f} },
    };
    const DistortionParamsTest boxParams{
        {64.0f, 64.0f, 32.0f, 32.0f},
        {18.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 0.0f},
        {1u, 1u, 0u, 0u},
    };
    probe.Run(gu, boxParams, boxPrims, depths, surfaces, hdr);
    VerifyDistortionOutputs(ReadTextureRGBA(device, probe.outHdrTex),
                            ReadTextureR8(device, probe.reactiveTex), hdr);
    probe.Run(gu, boxParams, boxPrims, depths, surfaces, blackHdr);
    const auto blackBoxHdr = ReadTextureRGBA(device, probe.outHdrTex);
    for (size_t i = 0; i < blackBoxHdr.size(); i += 4)
    {
        Require(blackBoxHdr[i] <= 1e-5f && blackBoxHdr[i + 1] <= 1e-5f && blackBoxHdr[i + 2] <= 1e-5f,
            "HeatBox preserves pure black background");
    }

    const std::vector<GpuDistortionPrimitiveTest> vmPrims = {
        { {0.11f, -0.06f, -0.22f, 0.084f}, {0.0f, 1.0f, 0.0f, 0.136f}, {5.0f, 14.0f, 0.32f, 0.06f}, {0.0f, 0.0f, 1.0f, 17.3f} },
    };
    const DistortionParamsTest vmParams{
        {64.0f, 64.0f, 32.0f, 32.0f},
        {18.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 0.0f},
        {1u, 1u, 0u, 0u},
    };
    probe.Run(gu, vmParams, vmPrims, depths, surfaces, hdr);
    const auto vmOutHdr = ReadTextureRGBA(device, probe.outHdrTex);
    const auto vmReactive = ReadTextureR8(device, probe.reactiveTex);
    float maxVmReactive = 0.0f;
    float maxVmDelta = 0.0f;
    for (uint32_t y = 0; y < DistortionProbe::H; y++)
    {
        for (uint32_t x = 0; x < DistortionProbe::W; x++)
        {
            const size_t idx = size_t(y) * DistortionProbe::W + x;
            const size_t p = idx * 4u;
            Require(std::isfinite(vmOutHdr[p]) && vmOutHdr[p] >= 0.0f, "viewmodel haze finite HDR");
            if (InRect(x, y, 4u, 16u, 48u, 60u))
            {
                Require(vmReactive[idx] == 0.0f, "viewmodel weapon has zero reactive mask for viewmodel haze");
                Require(std::abs(vmOutHdr[p + 1] - 1.0f) < 0.02f && vmOutHdr[p] < 0.02f,
                    "viewmodel weapon stays undistorted under viewmodel haze");
            }
            else if (!InRect(x, y, 26u, 34u, 24u, 38u))
            {
                maxVmReactive = std::max(maxVmReactive, vmReactive[idx]);
                maxVmDelta = std::max(maxVmDelta,
                    std::max(std::abs(vmOutHdr[p] - hdr[p]), std::abs(vmOutHdr[p + 1] - hdr[p + 1])));
            }
        }
    }
    Require(maxVmReactive > 0.05f, "viewmodel-scale heat haze produces visible reactive mask");
    Require(maxVmDelta > 0.002f, "viewmodel-scale heat haze refracts HDR scene");
}

void ProjectWorldToPixel(const TestCameraTransforms &cam, const float pos[3],
                         uint32_t &outX, uint32_t &outY)
{
    const float p4[4] = { pos[0], pos[1], pos[2], 1.0f };
    const auto v4 = MulMat4Vec4(cam.view.data(), p4);
    const auto c4 = MulMat4Vec4(cam.projection.data(), v4.data());
    Require(c4[3] > 1e-4f, "projected point in front of camera");
    const float uvX = (c4[0] / c4[3]) * 0.5f + 0.5f;
    const float uvY = (c4[1] / c4[3]) * 0.5f + 0.5f;
    outX = uint32_t(std::clamp(uvX * float(DistortionProbe::W), 0.0f, float(DistortionProbe::W - 1u)));
    outY = uint32_t(std::clamp(uvY * float(DistortionProbe::H), 0.0f, float(DistortionProbe::H - 1u)));
}

void CheckTiltedHeatCylinderDistortion(nvrhi::IDevice *device, const std::string &shaders)
{
    DistortionProbe probe(device, shaders);
    const TestCameraTransforms cam = BuildTestCamera(0.0f);
    ShGlobalUniform gu{};
    std::memcpy(gu.view, cam.view.data(), sizeof(gu.view));
    std::memcpy(gu.invView, cam.invView.data(), sizeof(gu.invView));
    std::memcpy(gu.projection, cam.projection.data(), sizeof(gu.projection));
    std::memcpy(gu.invProjection, cam.invProjection.data(), sizeof(gu.invProjection));
    gu.renderWidth = static_cast<float>(DistortionProbe::W);
    gu.renderHeight = static_cast<float>(DistortionProbe::H);
    gu.rayLength = 1000.0f;
    gu.time = 0.5f;
    gu.worldUpVector[1] = 1.0f;

    std::vector<float> depths = Image(DistortionProbe::W, DistortionProbe::H, 10.0f);
    std::vector<float> surfaces = Image(DistortionProbe::W, DistortionProbe::H, 0.0f);
    std::vector<float> hdr = Image(DistortionProbe::W, DistortionProbe::H, 0.25f);
    for (uint32_t y = 0; y < DistortionProbe::H; y++)
    {
        for (uint32_t x = 0; x < DistortionProbe::W; x++)
        {
            const size_t p = (size_t(y) * DistortionProbe::W + x) * 4u;
            hdr[p] = 0.1f + 0.8f * (float(x) / float(DistortionProbe::W));
            hdr[p + 1] = 0.1f + 0.8f * (float(y) / float(DistortionProbe::H));
            hdr[p + 2] = 0.2f;
        }
    }

    const float kInvSqrt2 = 0.70710678f;
    const float base[3] = { 0.0f, 0.0f, -5.0f };
    const float axis[3] = { kInvSqrt2, kInvSqrt2, 0.0f };
    const float radius = 0.35f;
    const float height = 2.8f;

    const std::vector<GpuDistortionPrimitiveTest> tiltedPrims = {
        { { base[0], base[1], base[2], radius }, { axis[0], axis[1], axis[2], height },
          { 3.0f, 1.5f, 1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f, 0.3f } },
    };
    const DistortionParamsTest params{
        { 64.0f, 64.0f, 32.0f, 32.0f },
        { 18.0f, 1.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, 0.0f, 0.0f },
        { 1u, 1u, 0u, 0u },
    };

    probe.Run(gu, params, tiltedPrims, depths, surfaces, hdr);
    const auto outHdr = ReadTextureRGBA(device, probe.outHdrTex);
    const auto reactive = ReadTextureR8(device, probe.reactiveTex);

    const float midPt[3] = { base[0] + axis[0] * (0.40f * height),
                             base[1] + axis[1] * (0.40f * height), base[2] };
    const float behindPt[3] = { base[0] - axis[0] * 0.45f, base[1] - axis[1] * 0.45f, base[2] };
    const float upOffAxisPt[3] = { base[0], base[1] + 1.8f, base[2] };
    const float beyondTipPt[3] = { base[0] + axis[0] * (height + 0.5f),
                                   base[1] + axis[1] * (height + 0.5f), base[2] };

    uint32_t mx = 0, my = 0, bx = 0, by = 0, ux = 0, uy = 0, tx = 0, ty = 0;
    ProjectWorldToPixel(cam, midPt, mx, my);
    ProjectWorldToPixel(cam, behindPt, bx, by);
    ProjectWorldToPixel(cam, upOffAxisPt, ux, uy);
    ProjectWorldToPixel(cam, beyondTipPt, tx, ty);

    float maxMidReactive = 0.0f;
    float maxMidDelta = 0.0f;
    for (int dy = -1; dy <= 1; dy++)
    {
        for (int dx = -1; dx <= 1; dx++)
        {
            const uint32_t px = uint32_t(std::clamp(int(mx) + dx, 0, int(DistortionProbe::W) - 1));
            const uint32_t py = uint32_t(std::clamp(int(my) + dy, 0, int(DistortionProbe::H) - 1));
            const size_t idx = size_t(py) * DistortionProbe::W + px;
            maxMidReactive = std::max(maxMidReactive, reactive[idx]);
            maxMidDelta = std::max(maxMidDelta, std::abs(outHdr[idx * 4u] - hdr[idx * 4u]));
        }
    }
    Require(maxMidReactive > 0.05f && maxMidDelta > 0.002f,
            "tilted heat cylinder distorts along its oriented axis");
    Require(reactive[size_t(by) * DistortionProbe::W + bx] == 0.0f,
            "tilted heat cylinder has no distortion behind its base cap");
    Require(reactive[size_t(uy) * DistortionProbe::W + ux] == 0.0f,
            "tilted heat cylinder does not follow worldUp off its axis");
    Require(reactive[size_t(ty) * DistortionProbe::W + tx] == 0.0f,
            "tilted heat cylinder has no distortion beyond its end cap");

    const std::vector<GpuDistortionPrimitiveTest> axialPrims = {
        { { 0.0f, 0.0f, -3.0f, 0.5f }, { 0.0f, 0.0f, -1.0f, 3.0f },
          { 3.0f, 1.5f, 1.0f, 0.5f }, { 0.0f, 0.0f, 1.0f, 0.7f } },
    };
    probe.Run(gu, params, axialPrims, depths, surfaces, hdr);
    const auto axialReactive = ReadTextureR8(device, probe.reactiveTex);
    float maxAxialReactive = 0.0f;
    for (uint32_t py = 30u; py <= 34u; py++)
    {
        for (uint32_t px = 30u; px <= 34u; px++)
        {
            maxAxialReactive = std::max(maxAxialReactive, axialReactive[size_t(py) * DistortionProbe::W + px]);
        }
    }
    Require(maxAxialReactive > 0.05f, "heat cylinder distorts along axial view rays");
}

struct MotionBlurExtraInputs
{
    const std::vector<uint16_t> *throughputHalf = nullptr;
    const std::vector<uint8_t> *isSky = nullptr;
    bool blurWeapon = false;
};

class MotionBlurProbe
{
public:
    static constexpr uint32_t W = 64;
    static constexpr uint32_t H = 64;
    static constexpr uint32_t TW = 4;
    static constexpr uint32_t TH = 4;

    MotionBlurProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        auto velFbLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION_DLSS)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_THROUGHPUT)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_IS_SKY)),
        });
        auto guLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        auto velOutLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_UAV(0),
            nvrhi::BindingLayoutItem::Texture_UAV(1),
        });
        auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});
        velPipe = Pipeline(device, shaders + "/CmMotionBlurVelocity.comp.spv",
            {velFbLayout, guLayout, velOutLayout, pushLayout});

        auto nbLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(0),
            nvrhi::BindingLayoutItem::Texture_UAV(1),
        });
        nbPipe = Pipeline(device, shaders + "/CmMotionBlurNeighborMax.comp.spv", {nbLayout, pushLayout});

        auto applyFbLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD)),
            nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION)),
        });
        auto applyInLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(0),
            nvrhi::BindingLayoutItem::Texture_SRV(1),
            nvrhi::BindingLayoutItem::Sampler(2),
        });
        applyPipe = Pipeline(device, shaders + "/CmMotionBlurApply.comp.spv",
            {applyFbLayout, guLayout, applyInLayout, pushLayout});

        motionTex = CreateTexture2D(device, W, H, nvrhi::Format::RG32_FLOAT, false);
        cbMotionTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        surfTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        depthTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        throughputTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        isSkyTex = CreateTexture2D(device, W, H, nvrhi::Format::R8_UINT, false);
        pingTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        pongTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, true);
        objVelTex = CreateTexture2D(device, W, H, nvrhi::Format::RG16_FLOAT, true);
        tileMaxTex = CreateTexture2D(device, TW, TH, nvrhi::Format::RG16_FLOAT, true);
        nbMaxTex = CreateTexture2D(device, TW, TH, nvrhi::Format::RG16_FLOAT, true);
        auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));

        nvrhi::BufferDesc cbuf;
        cbuf.byteSize = sizeof(ShGlobalUniform);
        cbuf.isConstantBuffer = true;
        cbuf.initialState = nvrhi::ResourceStates::ConstantBuffer;
        cbuf.keepInitialState = true;
        guBuf = device->createBuffer(cbuf);

        velFbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION_DLSS), motionTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_MOTION), cbMotionTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION), surfTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD), depthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_THROUGHPUT), throughputTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_IS_SKY), isSkyTex)), velFbLayout);
        guSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, guBuf)), guLayout);
        velOutSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(0, objVelTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, tileMaxTex)), velOutLayout);
        nbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, tileMaxTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, nbMaxTex)), nbLayout);
        applyFbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG), pongTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING), pingTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD), depthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION), surfTex)), applyFbLayout);
        applyInSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, objVelTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(1, nbMaxTex))
            .addItem(nvrhi::BindingSetItem::Sampler(2, sampler)), applyInLayout);
        Require(velFbSet && guSet && velOutSet && nbSet && applyFbSet && applyInSet,
            "create motion blur probe binding sets");
    }

    std::vector<float> Run(const ShGlobalUniform &gu, const std::vector<float> &motions,
                           const std::vector<float> &surfaces, const std::vector<float> &depths,
                           const std::vector<float> &pingPixels,
                           const MotionBlurExtraInputs &extra = {})
    {
        const std::vector<uint16_t> zeroThroughput(size_t(W) * H * 4u, 0u);
        const std::vector<uint8_t> zeroSky(size_t(W) * H, 0u);
        const std::vector<uint16_t> zeroCbMotion(size_t(W) * H * 4u, 0u);
        const auto &throughputData = extra.throughputHalf != nullptr ? *extra.throughputHalf : zeroThroughput;
        const auto &skyData = extra.isSky != nullptr ? *extra.isSky : zeroSky;

        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeBuffer(guBuf, &gu, sizeof(gu));
        cmd->writeTexture(motionTex, 0, 0, motions.data(), size_t(W) * sizeof(float) * 2);
        cmd->writeTexture(cbMotionTex, 0, 0, zeroCbMotion.data(), size_t(W) * sizeof(uint16_t) * 4u);
        cmd->writeTexture(surfTex, 0, 0, surfaces.data(), size_t(W) * sizeof(float) * 4);
        cmd->writeTexture(depthTex, 0, 0, depths.data(), size_t(W) * sizeof(float) * 4);
        cmd->writeTexture(throughputTex, 0, 0, throughputData.data(), size_t(W) * sizeof(uint16_t) * 4u);
        cmd->writeTexture(isSkyTex, 0, 0, skyData.data(), size_t(W));
        const auto packedPing = PackRGBA16F(pingPixels);
        cmd->writeTexture(pingTex, 0, 0, packedPing.data(), size_t(W) * 4u * sizeof(uint16_t));

        const uint32_t weaponFlag = extra.blurWeapon ? 1u : 0u;
        const uint32_t velPush[4] = {std::bit_cast<uint32_t>(1.0f), std::bit_cast<uint32_t>(0.0f),
            std::bit_cast<uint32_t>(24.0f), weaponFlag};
        nvrhi::ComputeState s0;
        s0.pipeline = velPipe;
        s0.addBindingSet(velFbSet).addBindingSet(guSet).addBindingSet(velOutSet);
        cmd->setComputeState(s0);
        cmd->setPushConstants(velPush, sizeof(velPush));
        cmd->dispatch(TW, TH);

        const float nbPush[4] = {float(W), float(H), 0.0f, 0.0f};
        nvrhi::ComputeState s1;
        s1.pipeline = nbPipe;
        s1.addBindingSet(nbSet);
        cmd->setComputeState(s1);
        cmd->setPushConstants(nbPush, sizeof(nbPush));
        cmd->dispatch(1, 1);

        const uint32_t applyPush[4] = {8u, weaponFlag, 0u, 0u};
        nvrhi::ComputeState s2;
        s2.pipeline = applyPipe;
        s2.addBindingSet(applyFbSet).addBindingSet(guSet).addBindingSet(applyInSet);
        cmd->setComputeState(s2);
        cmd->setPushConstants(applyPush, sizeof(applyPush));
        cmd->dispatch(TW, TH);
        cmd->close();
        device->executeCommandList(cmd);
        return ReadTextureRGBA(device, pongTex);
    }

    nvrhi::IDevice *device;
    nvrhi::ComputePipelineHandle velPipe, nbPipe, applyPipe;
    nvrhi::TextureHandle motionTex, cbMotionTex, surfTex, depthTex, throughputTex, isSkyTex;
    nvrhi::TextureHandle pingTex, pongTex, objVelTex, tileMaxTex, nbMaxTex;
    nvrhi::BufferHandle guBuf;
    nvrhi::BindingSetHandle velFbSet, guSet, velOutSet, nbSet, applyFbSet, applyInSet;
};

void CheckPerObjectMotionBlur(nvrhi::IDevice *device, const std::string &shaders)
{
    MotionBlurProbe probe(device, shaders);
    const TestCameraTransforms curCam = BuildTestCamera(0.15f);
    const TestCameraTransforms prevCam = BuildTestCamera(0.0f);

    ShGlobalUniform gu{};
    std::memcpy(gu.view, curCam.view.data(), sizeof(gu.view));
    std::memcpy(gu.invView, curCam.invView.data(), sizeof(gu.invView));
    std::memcpy(gu.viewPrev, prevCam.view.data(), sizeof(gu.viewPrev));
    std::memcpy(gu.projection, curCam.projection.data(), sizeof(gu.projection));
    std::memcpy(gu.invProjection, curCam.invProjection.data(), sizeof(gu.invProjection));
    std::memcpy(gu.projectionPrev, prevCam.projection.data(), sizeof(gu.projectionPrev));
    gu.renderWidth = gu.upscaledRenderWidth = static_cast<float>(MotionBlurProbe::W);
    gu.renderHeight = gu.upscaledRenderHeight = static_cast<float>(MotionBlurProbe::H);
    gu.rayLength = 1000.0f;

    std::vector<float> motions(size_t(MotionBlurProbe::W) * MotionBlurProbe::H * 2u, 0.0f);
    auto depths = Image(MotionBlurProbe::W, MotionBlurProbe::H, 10.0f);
    auto surfaces = Image(MotionBlurProbe::W, MotionBlurProbe::H, 0.0f);
    auto ping = Image(MotionBlurProbe::W, MotionBlurProbe::H, 0.0f);
    FillRect(ping, MotionBlurProbe::W, 8u, 10u, 24u, 40u, 1.0f);
    FillRect(ping, MotionBlurProbe::W, 48u, 50u, 24u, 40u, 1.0f);

    for (uint32_t y = 0; y < MotionBlurProbe::H; y++)
    {
        for (uint32_t x = 0; x < MotionBlurProbe::W; x++)
        {
            const float ndc[4] = {(float(x) + 0.5f) / float(MotionBlurProbe::W) * 2.0f - 1.0f,
                                  (float(y) + 0.5f) / float(MotionBlurProbe::H) * 2.0f - 1.0f, 1.0f, 1.0f};
            const auto target = MulMat4Vec4(curCam.invProjection.data(), ndc);
            const float invW = std::abs(target[3]) > 1e-4f ? (1.0f / target[3]) : 1.0f;
            float dirLocal[4] = {target[0] * invW, target[1] * invW, target[2] * invW, 0.0f};
            const float len = std::sqrt(dirLocal[0] * dirLocal[0] + dirLocal[1] * dirLocal[1] + dirLocal[2] * dirLocal[2]);
            for (int c = 0; c < 3; c++) dirLocal[c] /= len;
            const auto rayDir = MulMat4Vec4(curCam.invView.data(), dirLocal);
            const float worldPt[4] = {rayDir[0] * 10.0f, rayDir[1] * 10.0f, rayDir[2] * 10.0f, 1.0f};

            const uint32_t cb = CheckerboardIndex(x, y, MotionBlurProbe::W);
            surfaces[cb * 4u + 0u] = worldPt[0];
            surfaces[cb * 4u + 1u] = worldPt[1];
            surfaces[cb * 4u + 2u] = worldPt[2];
            surfaces[cb * 4u + 3u] = 0.0f;

            const auto vCur = MulMat4Vec4(curCam.view.data(), worldPt);
            const auto cCur = MulMat4Vec4(curCam.projection.data(), vCur.data());
            const auto vPrev = MulMat4Vec4(prevCam.view.data(), worldPt);
            const auto cPrev = MulMat4Vec4(prevCam.projection.data(), vPrev.data());
            const float camMx = (cPrev[0] / cPrev[3] - cCur[0] / cCur[3]) * 0.5f;
            const float camMy = (cPrev[1] / cPrev[3] - cCur[1] / cCur[3]) * 0.5f;

            const bool movingObj = InRect(x, y, 40u, 58u, 20u, 44u);
            const size_t mIdx = (size_t(y) * MotionBlurProbe::W + x) * 2u;
            motions[mIdx] = camMx + (movingObj ? 0.25f : 0.0f);
            motions[mIdx + 1u] = camMy;
        }
    }

    const auto pong = probe.Run(gu, motions, surfaces, depths, ping);
    for (float v : pong) Require(std::isfinite(v) && v >= 0.0f, "finite motion blur output");

    const size_t staticWhite = (32u * MotionBlurProbe::W + 8u) * 4u;
    const size_t staticDark = (32u * MotionBlurProbe::W + 6u) * 4u;
    Require(std::abs(pong[staticWhite] - 1.0f) < 1e-3f && pong[staticDark] < 1e-3f,
        "camera rotation does not blur static world pixels");

    const size_t movingStreak = (32u * MotionBlurProbe::W + 45u) * 4u;
    Require(pong[movingStreak] > 0.05f, "moving object blurs smoothly along object velocity");
}

void CheckMotionBlurMirrorAndWeaponGuard(nvrhi::IDevice *device, const std::string &shaders)
{
    MotionBlurProbe probe(device, shaders);
    const TestCameraTransforms curCam = BuildTestCamera(0.15f);
    const TestCameraTransforms prevCam = BuildTestCamera(0.0f);

    ShGlobalUniform gu{};
    std::memcpy(gu.view, curCam.view.data(), sizeof(gu.view));
    std::memcpy(gu.invView, curCam.invView.data(), sizeof(gu.invView));
    std::memcpy(gu.viewPrev, prevCam.view.data(), sizeof(gu.viewPrev));
    std::memcpy(gu.projection, curCam.projection.data(), sizeof(gu.projection));
    std::memcpy(gu.invProjection, curCam.invProjection.data(), sizeof(gu.invProjection));
    std::memcpy(gu.projectionPrev, prevCam.projection.data(), sizeof(gu.projectionPrev));
    gu.renderWidth = gu.upscaledRenderWidth = static_cast<float>(MotionBlurProbe::W);
    gu.renderHeight = gu.upscaledRenderHeight = static_cast<float>(MotionBlurProbe::H);
    gu.rayLength = 1000.0f;

    std::vector<float> motions(size_t(MotionBlurProbe::W) * MotionBlurProbe::H * 2u, 0.0f);
    std::vector<uint16_t> throughputHalf(size_t(MotionBlurProbe::W) * MotionBlurProbe::H * 4u, 0u);
    auto depths = Image(MotionBlurProbe::W, MotionBlurProbe::H, 10.0f);
    auto surfaces = Image(MotionBlurProbe::W, MotionBlurProbe::H, 0.0f);
    auto ping = Image(MotionBlurProbe::W, MotionBlurProbe::H, 0.0f);
    FillRect(ping, MotionBlurProbe::W, 8u, 12u, 20u, 30u, 1.0f);
    FillRect(ping, MotionBlurProbe::W, 32u, 37u, 22u, 42u, 1.0f);
    FillRect(ping, MotionBlurProbe::W, 42u, 56u, 22u, 42u, 1.0f);

    for (uint32_t y = 0; y < MotionBlurProbe::H; y++)
    {
        for (uint32_t x = 0; x < MotionBlurProbe::W; x++)
        {
            const float ndc[4] = {(float(x) + 0.5f) / float(MotionBlurProbe::W) * 2.0f - 1.0f,
                                  (float(y) + 0.5f) / float(MotionBlurProbe::H) * 2.0f - 1.0f, 1.0f, 1.0f};
            const auto target = MulMat4Vec4(curCam.invProjection.data(), ndc);
            const float invW = std::abs(target[3]) > 1e-4f ? (1.0f / target[3]) : 1.0f;
            float dirLocal[4] = {target[0] * invW, target[1] * invW, target[2] * invW, 0.0f};
            const float len = std::sqrt(dirLocal[0] * dirLocal[0] + dirLocal[1] * dirLocal[1] + dirLocal[2] * dirLocal[2]);
            for (int c = 0; c < 3; c++) dirLocal[c] /= len;
            const auto rayDir = MulMat4Vec4(curCam.invView.data(), dirLocal);
            const float worldPt[4] = {rayDir[0] * 10.0f, rayDir[1] * 10.0f, rayDir[2] * 10.0f, 1.0f};

            const uint32_t cb = CheckerboardIndex(x, y, MotionBlurProbe::W);
            const bool isMirror = InRect(x, y, 0u, 16u, 16u, 32u);
            const bool isWeapon = InRect(x, y, 32u, 42u, 22u, 42u);
            const bool isMovingWorld = InRect(x, y, 42u, 56u, 22u, 42u);
            surfaces[cb * 4u + 0u] = worldPt[0];
            surfaces[cb * 4u + 1u] = worldPt[1];
            surfaces[cb * 4u + 2u] = worldPt[2];
            surfaces[cb * 4u + 3u] = isWeapon
                ? std::bit_cast<float>(uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON))
                : 0.0f;
            if (isWeapon) depths[cb * 4u] = 1.0f;
            if (isMirror) throughputHalf[size_t(cb) * 4u + 3u] = 0x3C00u;

            const auto vCur = MulMat4Vec4(curCam.view.data(), worldPt);
            const auto cCur = MulMat4Vec4(curCam.projection.data(), vCur.data());
            const auto vPrev = MulMat4Vec4(prevCam.view.data(), worldPt);
            const auto cPrev = MulMat4Vec4(prevCam.projection.data(), vPrev.data());
            const float camMx = (cPrev[0] / cPrev[3] - cCur[0] / cCur[3]) * 0.5f;
            const float camMy = (cPrev[1] / cPrev[3] - cCur[1] / cCur[3]) * 0.5f;

            const size_t mIdx = (size_t(y) * MotionBlurProbe::W + x) * 2u;
            const float offset = (isMirror || isWeapon || isMovingWorld) ? 0.25f : 0.0f;
            motions[mIdx] = camMx + offset;
            motions[mIdx + 1u] = camMy;
        }
    }

    const MotionBlurExtraInputs extra{&throughputHalf, nullptr, false};
    const auto pong = probe.Run(gu, motions, surfaces, depths, ping, extra);
    for (float v : pong)
    {
        Require(std::isfinite(v), "finite mirror/weapon motion blur output");
        Require(v >= 0.0f, "non-negative mirror/weapon motion blur output");
    }

    const size_t mirrorWhite = (24u * MotionBlurProbe::W + 8u) * 4u;
    const size_t mirrorDark = (24u * MotionBlurProbe::W + 7u) * 4u;
    Require(std::abs(pong[mirrorWhite] - 1.0f) < 1e-3f,
        "mirror white pixel keeps exact value with throughput.a=1 under camera rotation");
    Require(pong[mirrorDark] < 1e-3f,
        "mirror dark neighbor gets zero blur with throughput.a=1 under camera rotation");

    const size_t weaponWhite = (32u * MotionBlurProbe::W + 36u) * 4u;
    const size_t weaponDarkNearWeapon = (32u * MotionBlurProbe::W + 37u) * 4u;
    const size_t weaponEdgeAdjacentToMoving = (32u * MotionBlurProbe::W + 41u) * 4u;
    Require(std::abs(pong[weaponWhite] - 1.0f) < 1e-3f,
        "FIRST_PERSON weapon pixel keeps exact value when blurFirstPersonWeapon is off");
    Require(pong[weaponDarkNearWeapon] < 1e-3f,
        "FIRST_PERSON weapon interior edge gets zero self-blur");
    Require(pong[weaponEdgeAdjacentToMoving] < 1e-3f,
        "FIRST_PERSON weapon boundary gets zero bleed from moving world neighbor");

    const size_t movingWorldStreak = (32u * MotionBlurProbe::W + 57u) * 4u;
    Require(pong[movingWorldStreak] > 0.05f, "moving world neighbor still blurs outside weapon guard");
}

nvrhi::Format MapFbVkFormat(VkFormat fmt)
{
    switch (fmt)
    {
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return nvrhi::Format::R11G11B10_FLOAT;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return nvrhi::Format::RGBA16_FLOAT;
    case VK_FORMAT_R16G16_SFLOAT: return nvrhi::Format::RG16_FLOAT;
    case VK_FORMAT_R16_SFLOAT: return nvrhi::Format::R16_FLOAT;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return nvrhi::Format::RGBA32_FLOAT;
    case VK_FORMAT_R32G32B32A32_UINT: return nvrhi::Format::RGBA32_UINT;
    case VK_FORMAT_R32G32_SFLOAT: return nvrhi::Format::RG32_FLOAT;
    case VK_FORMAT_R32G32_UINT: return nvrhi::Format::RG32_UINT;
    case VK_FORMAT_R32_SFLOAT: return nvrhi::Format::R32_FLOAT;
    case VK_FORMAT_R32_UINT: return nvrhi::Format::R32_UINT;
    case VK_FORMAT_R16_UINT: return nvrhi::Format::R16_UINT;
    case VK_FORMAT_R8G8B8A8_UNORM: return nvrhi::Format::RGBA8_UNORM;
    default: Require(false, "unsupported framebuffer VkFormat"); return nvrhi::Format::UNKNOWN;
    }
}

struct PrepareFinalPush
{
    float opticalControl[4];
    float gameplayFeedback[4];
    float suitControl[4];
    float opticalCaControl[4];
};

class PrepareFinalProbe
{
public:
    static constexpr uint32_t W = 16;
    static constexpr uint32_t H = 8;

    PrepareFinalProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        InitBuffersAndSamplers();
        InitFramebuffers();
        InitPipeline(shaders);
    }

    nvrhi::ITexture *GetFinalTexture() const
    {
        return finalTex.Get();
    }

    struct UniformRunSpec
    {
        uint32_t tonemapType;
        const std::vector<float> &bloomInputRgba;
        const std::vector<float> &bloomResultRgba;
        const PrepareFinalPush &push;
        const ShTonemapping &tmOverride;
        const ShGlobalUniform &guOverride;
        const std::vector<float> &depths;
        const std::vector<float> &surfPos;
        const std::vector<float> &q2ViewDepths;
    };

    std::vector<float> Run(uint32_t tonemapType,
                           const std::vector<float> &bloomInputRgba,
                           const std::vector<float> &bloomResultRgba,
                           const PrepareFinalPush &push,
                           const ShTonemapping &tmOverride)
    {
        std::vector<float> depths(size_t(W) * H, 10.0f);
        std::vector<float> surfPos(size_t(W) * H * 4u, 1.0f);
        std::vector<float> q2ViewDepths(size_t(W) * H, 10.0f);

        ShGlobalUniform gu{};
        gu.renderWidth = W;
        gu.renderHeight = H;
        gu.upscaledRenderWidth = W;
        gu.upscaledRenderHeight = H;
        gu.rayLength = 100.0f;
        gu.volumeEnableType = 0;

        return RunWithUniform({
            tonemapType, bloomInputRgba, bloomResultRgba, push, tmOverride, gu, depths, surfPos, q2ViewDepths});
    }

    std::vector<float> RunWithUniform(const UniformRunSpec &spec)
    {
        const auto packedIn = PackRGBA16F(spec.bloomInputRgba);

        ShTonemapping tm = spec.tmOverride;
        tm.tonemapType = spec.tonemapType;

        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(bloomInputTex, 0, 0, packedIn.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(bloomTex, 0, 0, spec.bloomResultRgba.data(), size_t(W) * sizeof(float) * 4u);
        cmd->writeTexture(depthWorldTex, 0, 0, spec.depths.data(), size_t(W) * sizeof(float));
        cmd->writeTexture(surfPosTex, 0, 0, spec.surfPos.data(), size_t(W) * sizeof(float) * 4u);
        cmd->writeTexture(q2ViewDepthTex, 0, 0, spec.q2ViewDepths.data(), size_t(W) * sizeof(float));
        cmd->writeBuffer(guBuf, &spec.guOverride, sizeof(spec.guOverride));
        cmd->writeBuffer(tmBuf, &tm, sizeof(tm));

        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(fbSet).addBindingSet(guSet).addBindingSet(tmSet)
            .addBindingSet(emptySet).addBindingSet(volSet);
        cmd->setComputeState(state);
        cmd->setPushConstants(&spec.push, sizeof(spec.push));
        cmd->dispatch(1, 1);
        cmd->close();
        device->executeCommandList(cmd);
        Require(device->waitForIdle(), "wait CmPrepareFinal");
        return ReadTextureRGBA(device, finalTex);
    }

private:
    void InitBuffersAndSamplers()
    {
        nvrhi::BufferDesc gd;
        gd.byteSize = sizeof(ShGlobalUniform);
        gd.isConstantBuffer = true;
        gd.initialState = nvrhi::ResourceStates::ConstantBuffer;
        gd.keepInitialState = true;
        guBuf = device->createBuffer(gd);

        nvrhi::BufferDesc td;
        td.byteSize = sizeof(ShTonemapping);
        td.structStride = sizeof(ShTonemapping);
        td.initialState = nvrhi::ResourceStates::ShaderResource;
        td.keepInitialState = true;
        tmBuf = device->createBuffer(td);

        nvrhi::TextureDesc d3;
        d3.width = 1;
        d3.height = 1;
        d3.depth = 1;
        d3.dimension = nvrhi::TextureDimension::Texture3D;
        d3.format = nvrhi::Format::RGBA16_FLOAT;
        d3.initialState = nvrhi::ResourceStates::ShaderResource;
        d3.keepInitialState = true;
        volDummyTex = device->createTexture(d3);

        nvrhi::TextureDesc bDesc;
        bDesc.width = W;
        bDesc.height = H;
        bDesc.format = nvrhi::Format::RGBA32_FLOAT;
        bDesc.initialState = nvrhi::ResourceStates::ShaderResource;
        bDesc.keepInitialState = true;
        bloomTex = device->createTexture(bDesc);

        clampSampler = device->createSampler(nvrhi::SamplerDesc()
            .setAllFilters(true).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
    }

    nvrhi::TextureHandle MakeFbTex(FramebufferImageIndex idx, uint32_t w, uint32_t h)
    {
        nvrhi::TextureDesc td;
        td.width = w;
        td.height = h;
        td.format = MapFbVkFormat(ShFramebuffers_Formats[idx]);
        td.isUAV = true;
        td.initialState = nvrhi::ResourceStates::UnorderedAccess;
        td.keepInitialState = true;
        auto tex = device->createTexture(td);
        Require(tex != nullptr, "create PrepareFinal fb texture");
        return tex;
    }

    void InitFramebuffers()
    {
        struct Entry { FramebufferImageIndex idx; bool uav; };
        static constexpr Entry kEntries[] = {
            { FB_IMAGE_INDEX_ALBEDO, false },
            { FB_IMAGE_INDEX_NORMAL, false },
            { FB_IMAGE_INDEX_DEPTH_WORLD, false },
            { FB_IMAGE_INDEX_SURFACE_POSITION, false },
            { FB_IMAGE_INDEX_MOTION, false },
            { FB_IMAGE_INDEX_UNFILTERED_DIRECT, false },
            { FB_IMAGE_INDEX_UNFILTERED_SPECULAR, false },
            { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, false },
            { FB_IMAGE_INDEX_THROUGHPUT, false },
            { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR, false },
            { FB_IMAGE_INDEX_ACID_FOG, false },
            { FB_IMAGE_INDEX_SCREEN_EMISSION, false },
            { FB_IMAGE_INDEX_GOD_RAYS_FILTERED, false },
            { FB_IMAGE_INDEX_Q2_VIEW_DEPTH, false },
            { FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST, false },
            { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R, true },
            { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G, true },
            { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B, true },
            { FB_IMAGE_INDEX_FINAL, true },
            { FB_IMAGE_INDEX_BLOOM_INPUT, false },
            { FB_IMAGE_INDEX_Q2_FILTERED_SPEC, false },
            { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG, false },
            { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS, false },
        };

        nvrhi::BindingLayoutDesc ldesc;
        ldesc.visibility = nvrhi::ShaderType::Compute;
        ldesc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
            .setShaderResourceOffset(0).setUnorderedAccessViewOffset(0)
            .setConstantBufferOffset(0).setSamplerOffset(0));
        nvrhi::BindingSetDesc sdesc;

        for (const Entry &e : kEntries)
        {
            auto tex = MakeFbTex(e.idx, W, H);
            fbTextures.push_back(tex);
            if (e.idx == FB_IMAGE_INDEX_FINAL) finalTex = tex;
            if (e.idx == FB_IMAGE_INDEX_BLOOM_INPUT) bloomInputTex = tex;
            if (e.idx == FB_IMAGE_INDEX_DEPTH_WORLD) depthWorldTex = tex;
            if (e.idx == FB_IMAGE_INDEX_SURFACE_POSITION) surfPosTex = tex;
            if (e.idx == FB_IMAGE_INDEX_Q2_VIEW_DEPTH) q2ViewDepthTex = tex;
            const uint32_t slot = e.uav ? UavBinding(e.idx) : SrvBinding(e.idx);
            ldesc.addItem(e.uav ? nvrhi::BindingLayoutItem::Texture_UAV(slot) : nvrhi::BindingLayoutItem::Texture_SRV(slot));
            sdesc.addItem(e.uav ? nvrhi::BindingSetItem::Texture_UAV(slot, tex) : nvrhi::BindingSetItem::Texture_SRV(slot, tex));
        }

        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(500));
        ldesc.addItem(nvrhi::BindingLayoutItem::Sampler(502));
        sdesc.addItem(nvrhi::BindingSetItem::Texture_SRV(500, bloomTex));
        sdesc.addItem(nvrhi::BindingSetItem::Sampler(502, clampSampler));
        fbLayout = device->createBindingLayout(ldesc);
        fbSet = device->createBindingSet(sdesc, fbLayout);
        Require(fbLayout != nullptr && fbSet != nullptr, "create PrepareFinal fb set");
    }

    void InitPipeline(const std::string &shaders)
    {
        guLayout = Layout(device, { nvrhi::BindingLayoutItem::ConstantBuffer(0) });
        guSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, guBuf)), guLayout);

        tmLayout = Layout(device, { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0) });
        tmSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tmBuf)), tmLayout);

        emptyLayout = Layout(device, {});
        emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);

        volLayout = Layout(device, {
            nvrhi::BindingLayoutItem::Texture_SRV(BINDING_VOLUMETRIC_SAMPLED),
            nvrhi::BindingLayoutItem::Sampler(BINDING_VOLUMETRIC_SAMPLER),
        });
        volSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_VOLUMETRIC_SAMPLED, volDummyTex))
            .addItem(nvrhi::BindingSetItem::Sampler(BINDING_VOLUMETRIC_SAMPLER, clampSampler)), volLayout);

        pushLayout = Layout(device, { nvrhi::BindingLayoutItem::PushConstants(0, sizeof(PrepareFinalPush)) });
        auto shader = rhi::loadShader(device, shaders + "/CmPrepareFinal.comp.spv",
            nvrhi::ShaderType::Compute, "CmPrepareFinal.comp.spv");
        Require(shader != nullptr, "load CmPrepareFinal for smoke");
        nvrhi::ComputePipelineDesc pd;
        pd.CS = shader;
        pd.addBindingLayout(fbLayout).addBindingLayout(guLayout).addBindingLayout(tmLayout)
          .addBindingLayout(emptyLayout).addBindingLayout(volLayout).addBindingLayout(pushLayout);
        pipeline = device->createComputePipeline(pd);
        Require(pipeline != nullptr, "create CmPrepareFinal pipeline");
    }

    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle fbLayout, guLayout, tmLayout, emptyLayout, volLayout, pushLayout;
    nvrhi::BindingSetHandle fbSet, guSet, tmSet, emptySet, volSet;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::BufferHandle guBuf, tmBuf;
    nvrhi::TextureHandle volDummyTex, bloomTex;
    nvrhi::TextureHandle finalTex, bloomInputTex, depthWorldTex, surfPosTex, q2ViewDepthTex;
    std::vector<nvrhi::TextureHandle> fbTextures;
    nvrhi::SamplerHandle clampSampler;
};

ShTonemapping MakeLinearNeutralTonemapping()
{
    ShTonemapping tm{};
    tm.adaptedLuminance = 0.25f;
    tm.avgLuminance = 0.25f;
    tm.tonemapPower = 1.0f;
    tm.tmWhitePoint = 20.0f;
    tm.highlightDesaturation = 0.35f;
    tm.chromaPreservation = 0.35f;
    tm.tmKneeStart = 0.6f;
    const float kneeW = (tm.tmKneeStart * (tm.tmKneeStart - 2.0f) + tm.tmWhitePoint) /
                        std::max(tm.tmWhitePoint - 1.0f, 1e-4f);
    tm.kneeW = kneeW;
    tm.kneeA = -tm.tmKneeStart * tm.tmKneeStart;
    tm.kneeB = kneeW - 2.0f * tm.tmKneeStart;
    for (float &v : tm.curve) v = -2.0f;
    return tm;
}

void CheckExplosionHistogramStability(ExposureProbe &probe)
{
    auto darkWithExplosion = Image(128, 64, 0.0f);
    FillColoredRect(darkWithExplosion, 128, 0, 12, 0, 64, {8.0f, 2.4f, 0.4f});
    const auto darkTm = probe.Run(128, 64, darkWithExplosion, true, 1.0f / 60, 25.0f, 85.0f);
    Require(darkTm.avgLuminance < 0.05f,
        "small explosion in dark room must not collapse exposure");

    auto sunlit = Image(64, 32, 4.0f);
    const auto brightTm = probe.Run(64, 32, sunlit, true, 1.0f / 60, 25.0f, 85.0f);
    Require(brightTm.avgLuminance > 3.8f,
        "sunlit scene must not clip adaptation at 1.0");
}

void CheckTonemapPathToWhiteAndLinearBloom(nvrhi::IDevice *device, const std::string &shaders)
{
    PrepareFinalProbe probe(device, shaders);
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;

    auto input = Image(W, H, 0.0f);
    FillColoredRect(input, W, 0, 4, 0, H, {0.5f, 0.15f, 0.025f});
    FillColoredRect(input, W, 4, 8, 0, H, {2.0f, 0.6f, 0.1f});
    FillColoredRect(input, W, 8, 12, 0, H, {12.0f, 3.6f, 0.6f});

    auto bloom = Image(W, H, 0.0f);
    FillColoredRect(bloom, W, 12, 16, 0, H, {1.6f, 0.6f, 0.15f});

    PrepareFinalPush push{};
    push.opticalControl[0] = 0.5f;
    push.opticalControl[2] = 1.0f;
    push.opticalControl[3] = 1.0f;
    push.opticalCaControl[1] = 1.0f;

    const auto atCol = [&](const std::vector<float> &out, uint32_t x) {
        const size_t i = size_t(x) * 4u;
        return std::array<float, 3>{out[i], out[i + 1], out[i + 2]};
    };

    const ShTonemapping tmBase = MakeLinearNeutralTonemapping();
    for (uint32_t type = 0u; type <= 5u; ++type)
    {
        const auto out = probe.Run(type, input, bloom, push, tmBase);
        const auto mid = atCol(out, 1);
        const auto core = atCol(out, 9);
        const auto glow = atCol(out, 13);

        const float midGR = mid[1] / std::max(mid[0], 1e-4f);
        const float coreGR = core[1] / std::max(core[0], 1e-4f);
        const float coreLuma = 0.2126f * core[0] + 0.7152f * core[1] + 0.0722f * core[2];
        const float midLuma = 0.2126f * mid[0] + 0.7152f * mid[1] + 0.0722f * mid[2];

        Require(coreLuma > midLuma && coreGR > midGR + 0.1f,
            "bright orange highlight must warm/whiten toward core in every tonemapper");
        Require(glow[0] > 0.15f && glow[0] < 0.95f && glow[1] > 0.05f,
            "pre-tonemap linear bloom must create visible glowing halo on black");
    }

    const auto linOut = probe.Run(0u, input, bloom, push, tmBase);
    const auto linCore = atCol(linOut, 9);
    Require(linCore[0] > 0.99f && linCore[1] > 0.99f && linCore[2] > 0.99f,
        "linear mode must compress super-bright core to white without flat muddy orange clamp");

    PrepareFinalPush retiredFlarePush = push;
    retiredFlarePush.opticalControl[1] = 1.0f;
    const auto retiredFlareOut = probe.Run(0u, input, bloom, retiredFlarePush, tmBase);
    Require(linOut.size() == retiredFlareOut.size(), "CmPrepareFinal retired flare slot size mismatch");
    for (size_t i = 0; i < linOut.size(); ++i)
    {
        Require(std::abs(linOut[i] - retiredFlareOut[i]) <= 1e-6f,
            "CmPrepareFinal must ignore retired opticalControl[1] slot and inject zero flare");
    }
}

struct TonemapPowerTestContext
{
    PrepareFinalProbe *probe = nullptr;
    const std::vector<float> *input = nullptr;
    const std::vector<float> *zeroBloom = nullptr;
    const ShTonemapping *tmBase = nullptr;
};

std::array<float, 3> SampleFinalColumn(const std::vector<float> &out, uint32_t x)
{
    const size_t i = size_t(x) * 4u;
    return {out[i], out[i + 1], out[i + 2]};
}

double ColumnL1Distance(const std::vector<float> &a, const std::vector<float> &b)
{
    double dist = 0.0;
    for (uint32_t x : {4u, 8u, 11u, 14u})
    {
        const auto ca = SampleFinalColumn(a, x);
        const auto cb = SampleFinalColumn(b, x);
        for (size_t c = 0; c < 3; ++c)
        {
            dist += std::abs(double(ca[c]) - double(cb[c]));
        }
    }
    return dist;
}

void VerifyFinalOutputBoundedAndBlackPreserved(const std::vector<float> &out, float displayPeak)
{
    for (size_t i = 0; i < out.size(); i += 4)
    {
        for (size_t c = 0; c < 3; ++c)
        {
            const float v = out[i + c];
            Require(std::isfinite(v) && v >= 0.0f && v <= displayPeak + 0.01f,
                "tonemap power output stays finite and bounded by display peak");
        }
    }
    const auto black = SampleFinalColumn(out, 1u);
    for (size_t c = 0; c < 3; ++c)
    {
        Require(black[c] <= 1e-4f, "tonemap power preserves pure black");
    }
}

void VerifySingleTonemapPowerMode(const TonemapPowerTestContext &ctx,
                                  const PrepareFinalPush &push,
                                  const std::vector<float> &offOut,
                                  uint32_t type,
                                  float displayPeak)
{
    const std::array<uint32_t, 5> sampleCols = {1u, 4u, 8u, 11u, 14u};
    const std::array<float, 5> powers = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    std::array<std::vector<float>, 5> outputs;
    for (size_t p = 0; p < powers.size(); ++p)
    {
        ShTonemapping tm = *ctx.tmBase;
        tm.tonemapPower = powers[p];
        outputs[p] = ctx.probe->Run(type, *ctx.input, *ctx.zeroBloom, push, tm);
        VerifyFinalOutputBoundedAndBlackPreserved(outputs[p], displayPeak);
    }

    float maxDiffFromOff = 0.0f;
    for (uint32_t x : sampleCols)
    {
        const auto offCol = SampleFinalColumn(offOut, x);
        const auto p0Col = SampleFinalColumn(outputs[0], x);
        const auto p50Col = SampleFinalColumn(outputs[2], x);
        const auto p100Col = SampleFinalColumn(outputs[4], x);
        for (size_t c = 0; c < 3; ++c)
        {
            Require(std::abs(p0Col[c] - offCol[c]) < 0.01f * std::max(1.0f, offCol[c]),
                "tonemap power 0% matches Off tonemap mode");
            const float expectedMid = 0.5f * (p0Col[c] + p100Col[c]);
            Require(std::abs(p50Col[c] - expectedMid) < 0.02f * std::max(1.0f, expectedMid),
                "tonemap power 50% blends linearly between 0% and 100%");
            if (x >= 4u)
            {
                maxDiffFromOff = std::max(maxDiffFromOff, std::abs(p100Col[c] - offCol[c]));
            }
        }
    }
    Require(maxDiffFromOff > 0.05f, "tonemap power 100% differs visibly from Off");

    double prevDist = ColumnL1Distance(outputs[0], outputs[4]);
    for (size_t p = 1; p < powers.size(); ++p)
    {
        const double dist = ColumnL1Distance(outputs[p], outputs[4]);
        Require(dist + 1e-3 < prevDist,
            "increasing tonemap power moves output monotonically toward full tonemapping");
        prevDist = dist;
    }

    if (displayPeak > 1.5f)
    {
        const auto p50Hi = SampleFinalColumn(outputs[2], 14u);
        const auto p0Hi = SampleFinalColumn(outputs[0], 14u);
        const auto p100Hi = SampleFinalColumn(outputs[4], 14u);
        Require(p100Hi[0] > 1.5f, "HDR tonemap power 100% preserves HDR display headroom");
        Require(p50Hi[0] >= std::min(p0Hi[0], p100Hi[0]) - 0.02f &&
            p50Hi[0] <= std::max(p0Hi[0], p100Hi[0]) + 0.02f,
            "HDR tonemap power 50% stays between 0% and 100%");
    }
}

void VerifyQ2RtxZeroPowerBypass(const TonemapPowerTestContext &ctx, const PrepareFinalPush &sdrPush)
{
    ShTonemapping tmQ2Off = *ctx.tmBase;
    tmQ2Off.chromaPreservation = 0.8f;
    for (float &v : tmQ2Off.curve) v = -1.5f;
    const auto q2ExpectedOff = ctx.probe->Run(0u, *ctx.input, *ctx.zeroBloom, sdrPush, tmQ2Off);
    tmQ2Off.tonemapPower = 0.0f;
    const auto q2Power0 = ctx.probe->Run(1u, *ctx.input, *ctx.zeroBloom, sdrPush, tmQ2Off);
    for (uint32_t x : {1u, 4u, 8u, 11u, 14u})
    {
        const auto ref = SampleFinalColumn(q2ExpectedOff, x);
        const auto actual = SampleFinalColumn(q2Power0, x);
        for (size_t c = 0; c < 3; ++c)
        {
            Require(std::abs(actual[c] - ref[c]) < 1e-3f,
                "Q2RTX 0% power must bypass curve and chroma preservation identically to Off");
        }
    }
}

std::vector<float> BuildIndoorSkyHistogramImage()
{
    auto roomHist = Image(128, 64, 0.0f);
    FillColoredRect(roomHist, 128, 0, 128, 0, 64, {0.00060f, 0.00035f, 0.00015f});
    FillColoredRect(roomHist, 128, 0, 26, 0, 64, {0.15f, 0.15f, 0.14f});
    FillColoredRect(roomHist, 128, 26, 58, 0, 64, {0.00005f, 0.00003f, 0.00001f});
    return roomHist;
}

ShTonemapping VerifyCalibratedIndoorMetering(const TonemapPowerTestContext &ctx,
                                           ExposureProbe &exposureProbe,
                                           const std::vector<float> &roomHist,
                                           const PrepareFinalPush &sdrPush)
{
    ExposureProbe::ExposureRunConfig cfg{};
    cfg.low = 25.0f;
    cfg.high = 85.0f;
    cfg.minLuminance = 0.0035f;
    cfg.maxLuminance = 16.0f;
    ShTonemapping metered = exposureProbe.RunWithConfig(128, 64, roomHist, cfg);
    metered.tmWhitePoint = 20.0f;
    metered.chromaPreservation = 0.8f;
    metered.highlightDesaturation = 0.0f;
    metered.tmKneeStart = 0.6f;
    metered.kneeW = (metered.tmKneeStart * (metered.tmKneeStart - 2.0f) + metered.tmWhitePoint) /
                    std::max(metered.tmWhitePoint - 1.0f, 1e-4f);
    metered.kneeA = -metered.tmKneeStart * metered.tmKneeStart;
    metered.kneeB = metered.kneeW - 2.0f * metered.tmKneeStart;

    auto roomSample = Image(PrepareFinalProbe::W, PrepareFinalProbe::H, 0.0f);
    FillColoredRect(roomSample, PrepareFinalProbe::W, 0, 4, 0, PrepareFinalProbe::H, {0.00005f, 0.00003f, 0.00001f});
    FillColoredRect(roomSample, PrepareFinalProbe::W, 4, 12, 0, PrepareFinalProbe::H, {0.00060f, 0.00035f, 0.00015f});
    FillColoredRect(roomSample, PrepareFinalProbe::W, 12, 16, 0, PrepareFinalProbe::H, {0.15f, 0.15f, 0.14f});

    const auto meteredOff = ctx.probe->Run(0u, roomSample, *ctx.zeroBloom, sdrPush, metered);
    Require(SampleFinalColumn(meteredOff, 6u)[0] >= 0.011f,
        "calibrated min adapted luminance keeps indoor walls visible without black crush in Off mode");
    for (uint32_t type : {1u, 2u, 3u, 4u})
    {
        for (float power : {0.0f, 1.0f})
        {
            ShTonemapping tmMode = metered;
            tmMode.tonemapPower = power;
            const auto out = ctx.probe->Run(type, roomSample, *ctx.zeroBloom, sdrPush, tmMode);
            Require(SampleFinalColumn(out, 6u)[0] >= 0.011f,
                "calibrated exposure keeps indoor walls visible across every tonemapper");
            if (power == 0.0f)
            {
                for (uint32_t col : {6u, 14u})
                {
                    const auto ref = SampleFinalColumn(meteredOff, col);
                    const auto actual = SampleFinalColumn(out, col);
                    for (size_t c = 0; c < 3; ++c)
                    {
                        Require(std::abs(actual[c] - ref[c]) < 1e-3f,
                            "0% tonemap power matches Off under calibrated indoor+sky exposure");
                    }
                }
            }
        }
    }
    return metered;
}

void VerifyNativeSdrFixedExposure(ExposureProbe &exposureProbe,
                                  const std::vector<float> &roomHist,
                                  const ShTonemapping &hdrDarkMetered)
{
    auto brightRoomHist = Image(128, 64, 0.0f);
    FillColoredRect(brightRoomHist, 128, 0, 128, 0, 64, {0.04f, 0.035f, 0.025f});
    FillColoredRect(brightRoomHist, 128, 0, 48, 0, 64, {0.02f, 0.018f, 0.014f});
    FillColoredRect(brightRoomHist, 128, 48, 108, 0, 64, {0.08f, 0.07f, 0.05f});
    FillColoredRect(brightRoomHist, 128, 108, 128, 0, 64, {0.8f, 0.75f, 0.7f});

    ExposureProbe::ExposureRunConfig cfg{};
    cfg.low = 25.0f;
    cfg.high = 85.0f;
    cfg.minLuminance = 0.0035f;
    cfg.maxLuminance = 16.0f;
    const ShTonemapping brightMetered = exposureProbe.RunWithConfig(128, 64, brightRoomHist, cfg);
    Require(brightMetered.adaptedLuminance > hdrDarkMetered.adaptedLuminance * 2.0f,
        "HDR auto-exposure still adapts dynamically across dark and bright scenes");

    cfg.tonemapType = 5u;
    const ShTonemapping sdrDarkExp = exposureProbe.RunWithConfig(128, 64, roomHist, cfg);
    const ShTonemapping sdrBrightExp = exposureProbe.RunWithConfig(128, 64, brightRoomHist, cfg);
    Require(std::abs(sdrDarkExp.adaptedLuminance - 0.25f) < 1e-4f &&
            std::abs(sdrDarkExp.avgLuminance - 0.25f) < 1e-4f &&
            std::abs(sdrBrightExp.adaptedLuminance - 0.25f) < 1e-4f &&
            std::abs(sdrBrightExp.avgLuminance - 0.25f) < 1e-4f,
        "Native SDR locks adapted and average luminance to fixed 0.25 without auto-exposure pumping");
}

void VerifyNativeSdrLinearRampAndBias(const TonemapPowerTestContext &ctx, const PrepareFinalPush &sdrPush)
{
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;
    const std::array<float, 16> sdrLinearRamp = {
        0.005f, 0.01f, 0.02f, 0.04f, 0.08f, 0.12f, 0.18f, 0.25f,
        0.35f,  0.45f, 0.55f, 0.65f, 0.75f, 0.85f, 0.92f, 1.0f
    };
    auto sdrRampImg = Image(W, H, 0.0f);
    for (uint32_t x = 0; x < W; ++x)
    {
        const float v = sdrLinearRamp[x];
        FillColoredRect(sdrRampImg, W, x, x + 1u, 0, H, {v, v, v});
    }
    for (float power : {1.0f, 0.0f})
    {
        ShTonemapping tmSdr = *ctx.tmBase;
        tmSdr.adaptedLuminance = 0.25f;
        tmSdr.tmExposureBias = 0.0f;
        tmSdr.tonemapPower = power;
        const auto sdrRampOut = ctx.probe->Run(5u, sdrRampImg, *ctx.zeroBloom, sdrPush, tmSdr);
        float prevLuma = -1.0f;
        for (uint32_t x = 0; x < W; ++x)
        {
            const auto c = SampleFinalColumn(sdrRampOut, x);
            for (size_t ch = 0; ch < 3; ++ch)
            {
                Require(std::abs(c[ch] - sdrLinearRamp[x]) < 2e-3f,
                    "Native SDR outputs exact 1:1 linear values across [0, 1] without a tonemap curve");
            }
            const float l = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
            Require(l > prevLuma, "Native SDR output must be strictly monotonic");
            prevLuma = l;
        }
    }

    auto biasImg = Image(W, H, 0.0f);
    FillColoredRect(biasImg, W, 0, W, 0, H, {0.2f, 0.2f, 0.2f});
    ShTonemapping tmBias = *ctx.tmBase;
    tmBias.adaptedLuminance = 0.25f;
    tmBias.tmExposureBias = 1.0f;
    const auto plus1 = SampleFinalColumn(ctx.probe->Run(5u, biasImg, *ctx.zeroBloom, sdrPush, tmBias), 0u);
    tmBias.tmExposureBias = -1.0f;
    const auto minus1 = SampleFinalColumn(ctx.probe->Run(5u, biasImg, *ctx.zeroBloom, sdrPush, tmBias), 0u);
    for (size_t ch = 0; ch < 3; ++ch)
    {
        Require(std::abs(plus1[ch] - 0.4f) < 2e-3f, "Native SDR +1 EV scales linear midtone by 2x");
        Require(std::abs(minus1[ch] - 0.1f) < 2e-3f, "Native SDR -1 EV scales linear midtone by 0.5x");
    }
}

void VerifyNativeSdrSpikeHeadroom(const TonemapPowerTestContext &ctx, const PrepareFinalPush &sdrPush)
{
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;
    auto spikeImg = Image(W, H, 0.0f);
    FillColoredRect(spikeImg, W, 0, 5, 0, H, {2.0f, 2.0f, 2.0f});
    FillColoredRect(spikeImg, W, 5, 10, 0, H, {4.0f, 4.0f, 4.0f});
    FillColoredRect(spikeImg, W, 10, 16, 0, H, {2.5f, 0.3f, 0.1f});

    ShTonemapping tmSpike = *ctx.tmBase;
    tmSpike.adaptedLuminance = 0.25f;
    tmSpike.tmExposureBias = 0.0f;

    PrepareFinalPush hdrPush{};
    hdrPush.opticalCaControl[1] = 5.0f;
    for (const auto &pushCfg : {sdrPush, hdrPush})
    {
        const auto spikeOut = ctx.probe->Run(5u, spikeImg, *ctx.zeroBloom, pushCfg, tmSpike);
        for (uint32_t col : {2u, 7u, 13u})
        {
            const auto c = SampleFinalColumn(spikeOut, col);
            for (size_t ch = 0; ch < 3; ++ch)
            {
                Require(std::isfinite(c[ch]) && c[ch] >= 0.0f && c[ch] <= 1.005f,
                    "Native SDR caps super-1.0 spikes within [0, 1] even on an HDR display");
            }
        }
        const auto redSpike = SampleFinalColumn(spikeOut, 13u);
        Require(redSpike[0] > redSpike[1] && redSpike[1] >= redSpike[2],
            "Native SDR preserves dominant channel ordering on saturated super-1.0 spikes");
    }
}

void CheckTonemapPowerAllModes(nvrhi::IDevice *device, const std::string &shaders, ExposureProbe &exposureProbe)
{
    PrepareFinalProbe probe(device, shaders);
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;

    auto input = Image(W, H, 0.0f);
    FillColoredRect(input, W, 3, 6, 0, H, {0.05f, 0.03f, 0.02f});
    FillColoredRect(input, W, 6, 10, 0, H, {0.6f, 0.25f, 0.10f});
    FillColoredRect(input, W, 10, 13, 0, H, {4.0f, 1.5f, 0.4f});
    FillColoredRect(input, W, 13, 16, 0, H, {12.0f, 3.6f, 0.6f});

    const auto zeroBloom = Image(W, H, 0.0f);
    const ShTonemapping tmBase = MakeLinearNeutralTonemapping();
    const TonemapPowerTestContext ctx{&probe, &input, &zeroBloom, &tmBase};

    for (float displayPeak : {1.0f, 5.0f})
    {
        PrepareFinalPush push{};
        push.opticalCaControl[1] = displayPeak;
        const auto offOut = probe.Run(0u, input, zeroBloom, push, tmBase);
        for (uint32_t type : {1u, 2u, 3u, 4u})
        {
            VerifySingleTonemapPowerMode(ctx, push, offOut, type, displayPeak);
        }
    }

    PrepareFinalPush sdrPush{};
    sdrPush.opticalCaControl[1] = 1.0f;
    VerifyQ2RtxZeroPowerBypass(ctx, sdrPush);

    const std::vector<float> roomHist = BuildIndoorSkyHistogramImage();
    const ShTonemapping metered = VerifyCalibratedIndoorMetering(ctx, exposureProbe, roomHist, sdrPush);
    VerifyNativeSdrFixedExposure(exposureProbe, roomHist, metered);
    VerifyNativeSdrLinearRampAndBias(ctx, sdrPush);
    VerifyNativeSdrSpikeHeadroom(ctx, sdrPush);
}

class BloomChainProbe
{
public:
    static constexpr uint32_t SRC_W = 32;
    static constexpr uint32_t SRC_H = 16;
    static constexpr uint32_t DST_W = 16;
    static constexpr uint32_t DST_H = 8;

    BloomChainProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        auto srcLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_SRV(0),
            nvrhi::BindingLayoutItem::Sampler(1)});
        auto emptyLayout = Layout(device, {});
        auto tmLayout = Layout(device, {nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0)});
        auto dstLayout = Layout(device, {nvrhi::BindingLayoutItem::Texture_UAV(0)});
        auto pushLayout = Layout(device, {nvrhi::BindingLayoutItem::PushConstants(0, 16)});

        downPipe = Pipeline(device, shaders + "/CmBloomDownsample.comp.spv",
            {srcLayout, emptyLayout, tmLayout, dstLayout, pushLayout});
        upPipe = Pipeline(device, shaders + "/CmBloomUpsample.comp.spv",
            {srcLayout, srcLayout, tmLayout, dstLayout, pushLayout});

        srcTex = CreateTexture2D(device, SRC_W, SRC_H, nvrhi::Format::RGBA32_FLOAT, false);
        downTex = CreateTexture2D(device, DST_W, DST_H, nvrhi::Format::RGBA16_FLOAT, true);
        upTex = CreateTexture2D(device, DST_W, DST_H, nvrhi::Format::RGBA16_FLOAT, true);
        sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
        tmBuf = CreateUnitTonemappingBuffer(device, 0.18f);

        srcSet = MakeSrvSet(srcLayout, srcTex);
        downSrvSet = MakeSrvSet(srcLayout, downTex);
        emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
        tmSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tmBuf)), tmLayout);
        downUavSet = MakeUavSet(dstLayout, downTex);
        upUavSet = MakeUavSet(dstLayout, upTex);
        Require(srcSet != nullptr && downSrvSet != nullptr && emptySet != nullptr &&
            tmSet != nullptr && downUavSet != nullptr && upUavSet != nullptr,
            "create bloom chain probe sets");
    }

    std::vector<float> Run(const std::vector<float> &srcPixels,
                           float avgLum,
                           float exposureBias,
                           bool returnExtracted = false)
    {
        ShTonemapping tm{};
        tm.avgLuminance = avgLum;
        tm.adaptedLuminance = avgLum;
        tm.tmExposureBias = exposureBias;

        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(srcTex, 0, 0, srcPixels.data(), size_t(SRC_W) * sizeof(float) * 4u);
        cmd->writeBuffer(tmBuf, &tm, sizeof(tm));

        nvrhi::ComputeState downState;
        downState.pipeline = downPipe;
        downState.addBindingSet(srcSet).addBindingSet(emptySet).addBindingSet(tmSet).addBindingSet(downUavSet);
        cmd->setComputeState(downState);
        const uint32_t downPush[4] = {1u, std::bit_cast<uint32_t>(1.15f), std::bit_cast<uint32_t>(0.70f), 0u};
        cmd->setPushConstants(downPush, sizeof(downPush));
        cmd->dispatch((DST_W + 15u) / 16u, (DST_H + 15u) / 16u);

        nvrhi::ComputeState upState;
        upState.pipeline = upPipe;
        upState.addBindingSet(downSrvSet).addBindingSet(downSrvSet).addBindingSet(tmSet).addBindingSet(upUavSet);
        cmd->setComputeState(upState);
        const uint32_t upPush[4] = {
            std::bit_cast<uint32_t>(0.84f), 0u, std::bit_cast<uint32_t>(1.0f), std::bit_cast<uint32_t>(1.5f),
        };
        cmd->setPushConstants(upPush, sizeof(upPush));
        cmd->dispatch((DST_W + 15u) / 16u, (DST_H + 15u) / 16u);
        cmd->close();
        device->executeCommandList(cmd);

        auto values = ReadTextureRGBA(device, returnExtracted ? downTex.Get() : upTex.Get());
        for (float v : values)
        {
            Require(std::isfinite(v) && v >= 0.0f, "valid bloom chain output");
        }
        return values;
    }

private:
    nvrhi::BindingSetHandle MakeSrvSet(const nvrhi::BindingLayoutHandle &layout, nvrhi::ITexture *tex)
    {
        return device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, tex))
            .addItem(nvrhi::BindingSetItem::Sampler(1, sampler)), layout);
    }

    nvrhi::BindingSetHandle MakeUavSet(const nvrhi::BindingLayoutHandle &layout, nvrhi::ITexture *tex)
    {
        return device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(0, tex)), layout);
    }

    nvrhi::IDevice *device;
    nvrhi::SamplerHandle sampler;
    nvrhi::ComputePipelineHandle downPipe, upPipe;
    nvrhi::TextureHandle srcTex, downTex, upTex;
    nvrhi::BufferHandle tmBuf;
    nvrhi::BindingSetHandle srcSet, downSrvSet, emptySet, tmSet, downUavSet, upUavSet;
};

float BloomLumaAt(const std::vector<float> &img, uint32_t w, uint32_t x, uint32_t y)
{
    const size_t i = (size_t(y) * w + x) * 4u;
    if (i >= img.size() || (img.size() - i) < 3u)
    {
        Require(false, "bloom luma sample in bounds");
        return 0.0f;
    }
    return 0.2126f * img[i] + 0.7152f * img[i + 1] + 0.0722f * img[i + 2];
}

void BuildLampRoomImages(float wallScale, float lampScale, std::vector<float> &src32, std::vector<float> &in16)
{
    src32 = Image(BloomChainProbe::SRC_W, BloomChainProbe::SRC_H, wallScale);
    FillColoredRect(src32, BloomChainProbe::SRC_W, 8u, 24u, 2u, 14u, {0.0f, 0.0f, 0.0f});
    FillColoredRect(src32, BloomChainProbe::SRC_W, 8u, 14u, 2u, 14u,
        {lampScale, lampScale * 0.96f, lampScale * 0.76f});

    in16 = Image(PrepareFinalProbe::W, PrepareFinalProbe::H, wallScale);
    FillColoredRect(in16, PrepareFinalProbe::W, 4u, 12u, 1u, 7u, {0.0f, 0.0f, 0.0f});
    FillColoredRect(in16, PrepareFinalProbe::W, 4u, 7u, 1u, 7u,
        {lampScale, lampScale * 0.96f, lampScale * 0.76f});
}

class PrepareHdrProbe
{
public:
    static constexpr uint32_t W = 32;
    static constexpr uint32_t H = 16;

    PrepareHdrProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        InitResources();
        InitPipeline(shaders);
    }

    std::vector<float> Run(const std::vector<float> &finalRgba,
                           const std::vector<float> &screenEmisRgba,
                           float maxScreenColor,
                           bool enableGlassBlur = false,
                           float glassAlpha = 0.0f)
    {
        const auto packedFinal = PackRGBA16F(finalRgba);
        const auto packedEmis = PackRGBA16F(screenEmisRgba);
        const std::vector<uint32_t> zeroUint(size_t(W) * H * 4u, 0u);
        const std::vector<uint16_t> zeroHalf(size_t(W) * H * 4u, 0u);
        std::vector<uint16_t> glassHalf(size_t(W) * H * 4u, 0u);
        if (glassAlpha != 0.0f)
        {
            const uint16_t alphaHalf = FloatToHalf(glassAlpha);
            for (size_t i = 3u; i < glassHalf.size(); i += 4u)
            {
                glassHalf[i] = alphaHalf;
            }
        }
        const uint32_t zeroIndirectArgs[4] = { 0u, H / 16u, 1u, 0u };

        ShGlobalUniform gu{};
        gu.renderWidth = W;
        gu.renderHeight = H;
        gu.upscaledRenderWidth = W;
        gu.upscaledRenderHeight = H;
        gu.emissionBlendMode = 1u;
        gu.emissionBlendStrength = 1.0f;
        gu.emissionMaxScreenColor = maxScreenColor;
        gu.coreQ2RTX = enableGlassBlur ? 1u : 0u;
        gu.glassBlur = enableGlassBlur ? 1u : 0u;

        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(finalTex, 0, 0, packedFinal.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(emisTex, 0, 0, packedEmis.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(reflRefrTex, 0, 0, zeroUint.data(), size_t(W) * 2u * sizeof(uint32_t));
        cmd->writeTexture(throughputTex, 0, 0, zeroHalf.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(godRaysTex, 0, 0, zeroHalf.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(glassTex, 0, 0, glassHalf.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(q2ColorTex, 0, 0, zeroUint.data(), size_t(W) * sizeof(uint32_t));
        cmd->writeTexture(screenEmisRtTex, 0, 0, zeroUint.data(), size_t(W) * sizeof(uint32_t));
        const uint32_t zeroArgs[4] = {};
        cmd->writeBuffer(indirectBuf, zeroArgs, sizeof(zeroArgs));
        cmd->writeBuffer(guBuf, &gu, sizeof(gu));
        cmd->writeBuffer(indirectBuf, zeroIndirectArgs, sizeof(zeroIndirectArgs));

        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(fbSet).addBindingSet(guSet).addBindingSet(indirectSet);
        cmd->setComputeState(state);
        const uint32_t zeroPush = 0u;
        cmd->setPushConstants(&zeroPush, sizeof(zeroPush));
        cmd->dispatch(W / 16u, H / 16u);
        cmd->copyBuffer(indirectReadbackBuf, 0, indirectBuf, 0, sizeof(lastIndirectArgs));
        cmd->close();
        device->executeCommandList(cmd);
        Require(device->waitForIdle(), "wait CmPrepareHdr");
        auto *indirectData = device->mapBuffer(indirectReadbackBuf, nvrhi::CpuAccessMode::Read);
        Require(indirectData != nullptr, "map PrepareHdr indirect args");
        std::memcpy(lastIndirectArgs.data(), indirectData, sizeof(lastIndirectArgs));
        device->unmapBuffer(indirectReadbackBuf);
        return ReadTextureRGBA(device, bloomInputTex);
    }

    uint32_t LastIndirectGroupX() const { return lastIndirectArgs[0]; }

private:
    nvrhi::TextureHandle MakeTex(FramebufferImageIndex idx)
    {
        nvrhi::TextureDesc td;
        td.width = W;
        td.height = H;
        td.format = MapFbVkFormat(ShFramebuffers_Formats[idx]);
        td.isUAV = true;
        td.initialState = nvrhi::ResourceStates::UnorderedAccess;
        td.keepInitialState = true;
        auto tex = device->createTexture(td);
        Require(tex != nullptr, "create PrepareHdr fb texture");
        return tex;
    }

    void InitResources()
    {
        nvrhi::BufferDesc gd;
        gd.byteSize = sizeof(ShGlobalUniform);
        gd.isConstantBuffer = true;
        gd.initialState = nvrhi::ResourceStates::ConstantBuffer;
        gd.keepInitialState = true;
        guBuf = device->createBuffer(gd);
        Require(guBuf != nullptr, "create PrepareHdr uniform buffer");

        nvrhi::BufferDesc id;
        id.byteSize = sizeof(uint32_t) * 4u;
        id.structStride = sizeof(uint32_t);
        id.canHaveUAVs = true;
        id.initialState = nvrhi::ResourceStates::UnorderedAccess;
        id.keepInitialState = true;
        indirectBuf = device->createBuffer(id);
        Require(indirectBuf != nullptr, "create PrepareHdr indirect args buffer");

        nvrhi::BufferDesc rbd;
        rbd.byteSize = sizeof(uint32_t) * 4u;
        rbd.cpuAccess = nvrhi::CpuAccessMode::Read;
        rbd.initialState = nvrhi::ResourceStates::CopyDest;
        rbd.keepInitialState = true;
        indirectReadbackBuf = device->createBuffer(rbd);
        Require(indirectReadbackBuf != nullptr, "create PrepareHdr indirect readback buffer");

        finalTex = MakeTex(FB_IMAGE_INDEX_FINAL);
        bloomInputTex = MakeTex(FB_IMAGE_INDEX_BLOOM_INPUT);
        reflRefrTex = MakeTex(FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR);
        throughputTex = MakeTex(FB_IMAGE_INDEX_THROUGHPUT);
        emisTex = MakeTex(FB_IMAGE_INDEX_SCREEN_EMISSION);
        godRaysTex = MakeTex(FB_IMAGE_INDEX_GOD_RAYS_FILTERED);
        glassTex = MakeTex(FB_IMAGE_INDEX_Q2_GLASS_FILTER);
        q2ColorTex = MakeTex(FB_IMAGE_INDEX_Q2_COLOR);
        screenEmisRtTex = MakeTex(FB_IMAGE_INDEX_SCREEN_EMIS_R_T);

        nvrhi::TextureDesc srDesc;
        srDesc.width = 1u;
        srDesc.height = 1u;
        srDesc.format = nvrhi::Format::RGBA16_FLOAT;
        srDesc.isUAV = true;
        srDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        srDesc.keepInitialState = true;
        screenRadianceTex = device->createTexture(srDesc);
        Require(screenRadianceTex != nullptr, "create PrepareHdr screen radiance texture");

        nvrhi::BindingLayoutDesc ldesc;
        ldesc.visibility = nvrhi::ShaderType::Compute;
        ldesc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
            .setShaderResourceOffset(0).setUnorderedAccessViewOffset(0)
            .setConstantBufferOffset(0).setSamplerOffset(0));
        nvrhi::BindingSetDesc sdesc;

        const auto addUav = [&](FramebufferImageIndex idx, nvrhi::ITexture *tex) {
            ldesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(idx)));
            sdesc.addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(idx), tex));
        };
        const auto addSrv = [&](FramebufferImageIndex idx, nvrhi::ITexture *tex) {
            ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(idx)));
            sdesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(idx), tex));
        };

        addUav(FB_IMAGE_INDEX_FINAL, finalTex);
        addUav(FB_IMAGE_INDEX_BLOOM_INPUT, bloomInputTex);
        addSrv(FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, reflRefrTex);
        addSrv(FB_IMAGE_INDEX_THROUGHPUT, throughputTex);
        addSrv(FB_IMAGE_INDEX_SCREEN_EMISSION, emisTex);
        addSrv(FB_IMAGE_INDEX_GOD_RAYS_FILTERED, godRaysTex);
        addSrv(FB_IMAGE_INDEX_Q2_GLASS_FILTER, glassTex);
        addSrv(FB_IMAGE_INDEX_Q2_COLOR, q2ColorTex);
        addSrv(FB_IMAGE_INDEX_SCREEN_EMIS_R_T, screenEmisRtTex);

        fbLayout = device->createBindingLayout(ldesc);
        fbSet = device->createBindingSet(sdesc, fbLayout);
        Require(fbLayout != nullptr && fbSet != nullptr, "create PrepareHdr fb set");
    }

    void InitPipeline(const std::string &shaders)
    {
        guLayout = Layout(device, { nvrhi::BindingLayoutItem::ConstantBuffer(0) });
        guSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, guBuf)), guLayout);
        indirectLayout = Layout(device, {
            nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
            nvrhi::BindingLayoutItem::Texture_UAV(1),
        });
        indirectSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, indirectBuf))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, screenRadianceTex)), indirectLayout);
        Require(guSet != nullptr && indirectLayout != nullptr && indirectSet != nullptr, "create PrepareHdr uniform/indirect sets");
        pushLayout = Layout(device, { nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)) });
        Require(pushLayout != nullptr, "create PrepareHdr push layout");
        pipeline = Pipeline(device, shaders + "/CmPrepareHdr.comp.spv",
                            { fbLayout, guLayout, indirectLayout, pushLayout });
    }

    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle fbLayout, guLayout, indirectLayout, pushLayout;
    nvrhi::BindingSetHandle fbSet, guSet, indirectSet;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::BufferHandle guBuf, indirectBuf, indirectReadbackBuf;
    nvrhi::TextureHandle finalTex, bloomInputTex, reflRefrTex, throughputTex, emisTex, godRaysTex, glassTex;
    nvrhi::TextureHandle q2ColorTex, screenEmisRtTex, screenRadianceTex;
    std::array<uint32_t, 4> lastIndirectArgs{};
};

void CheckMultiLampBrightRoomEmissionAndBloom(nvrhi::IDevice *device, const std::string &shaders)
{
    PrepareHdrProbe hdrProbe(device, shaders);
    BloomChainProbe bloomProbe(device, shaders);
    const std::vector<float> roomFinal = Image(PrepareHdrProbe::W, PrepareHdrProbe::H, 0.75f);

    const auto runLamp = [&](float rawEmisScale, float maxScreenColor, float &outBloom) {
        std::vector<float> emis = Image(PrepareHdrProbe::W, PrepareHdrProbe::H, 0.0f);
        const float screenEmis = rawEmisScale / (rawEmisScale + 1.0f);
        FillColoredRect(emis, PrepareHdrProbe::W, 10u, 22u, 4u, 12u,
            {screenEmis, screenEmis * 0.96f, screenEmis * 0.80f});
        const std::vector<float> bloomInput = hdrProbe.Run(roomFinal, emis, maxScreenColor);
        const std::vector<float> extracted = bloomProbe.Run(bloomInput, 0.25f, 0.0f, true);
        outBloom = BloomLumaAt(extracted, BloomChainProbe::DST_W, 7u, 4u);
        return BloomLumaAt(bloomInput, PrepareHdrProbe::W, 14u, 8u);
    };

    float b0 = 0.0f, b05 = 0.0f, b10 = 0.0f, b50 = 0.0f, bSubUnit = 0.0f;
    const float luma0 = runLamp(1e-6f, 4.0f, b0);
    const float luma05 = runLamp(0.6221f, 4.0f, b05);
    const float luma10 = runLamp(0.85f, 4.0f, b10);
    const float luma50 = runLamp(2.21f, 4.0f, b50);
    const float lumaSubUnit = runLamp(0.45f, 1.5f, bSubUnit);

    Require(luma0 >= 0.74f && lumaSubUnit > luma0 + 0.05f,
        "sub-unit emission in bright room never darkens below wall hdr");
    Require(luma05 > luma0 + 0.08f && luma10 > luma05 + 0.03f && luma50 > luma10 + 0.30f,
        "dimmer and brighter lamps preserve visible monotonic surface emission in bright rooms");
    Require(b05 > 0.03f && b10 > b05 && b50 > b10,
        "dimmer 0.5/1.0 lamps keep visible monotonic bloom alongside 5.0 lamp");

    Require(hdrProbe.LastIndirectGroupX() == 0u,
        "PrepareHdr leaves glassBlurDispatchArgs[0] zero when glass blur is inactive");
    hdrProbe.Run(roomFinal, Image(PrepareHdrProbe::W, PrepareHdrProbe::H, 0.0f), 4.0f, true, 1.0f);
    Require(hdrProbe.LastIndirectGroupX() == PrepareHdrProbe::W / 16u,
        "PrepareHdr writes workgroup X count into Set 2 glassBlurDispatchArgs[0] when glass blur is active");
}

void CheckBloomScalesWithLampBrightness(nvrhi::IDevice *device, const std::string &shaders)
{
    BloomChainProbe bloomProbe(device, shaders);
    const auto extractLampCenter = [&](float lampScale, float avgLum, float bias) {
        auto src = Image(BloomChainProbe::SRC_W, BloomChainProbe::SRC_H, 0.0f);
        FillColoredRect(src, BloomChainProbe::SRC_W, 10u, 22u, 4u, 12u,
            {lampScale, lampScale * 0.96f, lampScale * 0.76f});
        const auto extracted = bloomProbe.Run(src, avgLum, bias, true);
        return BloomLumaAt(extracted, BloomChainProbe::DST_W, 7u, 4u);
    };

    const float bOff = extractLampCenter(0.0f, 0.18f, 0.0f);
    const float bDim = extractLampCenter(0.85f, 0.18f, 0.0f);
    const float bUnit = extractLampCenter(1.40f, 0.18f, 0.0f);
    const float bMedium = extractLampCenter(14.0f, 0.18f, 0.0f);
    const float bBright = extractLampCenter(70.0f, 0.18f, 0.0f);
    Require(bOff == 0.0f, "unlit lamp must produce zero bloom");
    Require(bDim < 0.25f && bUnit > bDim, "dim 0.61 lamp stays subtle while 1.0 lamp grows");
    Require(bMedium > bUnit * 5.0f && bBright > bMedium * 3.0f && bBright > bDim * 40.0f,
        "bloom intensity must scale monotonically across lamp brightnesses");

    const float biasNeg = extractLampCenter(1.40f, 0.18f, -1.0f);
    const float biasPos = extractLampCenter(1.40f, 0.18f, 1.0f);
    Require(biasNeg < bUnit && biasPos > bUnit,
        "exposure bias must scale bloom extraction consistently with display brightness");

    std::vector<float> dimSrc32, dimIn16, brightSrc32, brightIn16;
    BuildLampRoomImages(0.02f, 0.85f, dimSrc32, dimIn16);
    BuildLampRoomImages(1.60f, 70.0f, brightSrc32, brightIn16);
    const auto dimUpsampled = bloomProbe.Run(dimSrc32, 0.055f, 0.0f);
    const auto brightUpsampled = bloomProbe.Run(brightSrc32, 0.80f, 0.0f);

    const float dimExposedBloom = BloomLumaAt(dimUpsampled, BloomChainProbe::DST_W, 5u, 4u) * (0.25f / 0.055f);
    const float brightExposedBloom = BloomLumaAt(brightUpsampled, BloomChainProbe::DST_W, 5u, 4u) * (0.25f / 0.80f);
    Require(brightExposedBloom > dimExposedBloom * 3.0f,
        "bright 50.0 lamp must deliver stronger exposed bloom than dim 0.61 lamp under eye adaptation");

    PrepareFinalProbe finalProbe(device, shaders);
    PrepareFinalPush push{};
    push.opticalControl[0] = 0.5f;
    push.opticalControl[2] = 1.0f;
    push.opticalControl[3] = 1.0f;
    push.opticalCaControl[1] = 1.0f;

    ShTonemapping dimTm = MakeLinearNeutralTonemapping();
    dimTm.adaptedLuminance = 0.055f;
    dimTm.avgLuminance = 0.055f;
    ShTonemapping brightTm = MakeLinearNeutralTonemapping();
    brightTm.adaptedLuminance = 0.80f;
    brightTm.avgLuminance = 0.80f;

    const auto dimFinal = finalProbe.Run(4u, dimIn16, dimUpsampled, push, dimTm);
    const auto brightFinal = finalProbe.Run(4u, brightIn16, brightUpsampled, push, brightTm);
    const float dimHalo = BloomLumaAt(dimFinal, PrepareFinalProbe::W, 8u, 4u);
    const float brightHalo = BloomLumaAt(brightFinal, PrepareFinalProbe::W, 8u, 4u);
    Require(brightHalo > dimHalo + 0.05f,
        "bright 50.0 lamp must cast visibly stronger AgX bloom halo than dim 0.61 lamp");
}

float DecodePqNits(float pq)
{
    constexpr float kM1 = 2610.0f / 16384.0f;
    constexpr float kM2 = 2523.0f / 32.0f;
    constexpr float kC1 = 3424.0f / 4096.0f;
    constexpr float kC2 = 2413.0f / 128.0f;
    constexpr float kC3 = 2392.0f / 128.0f;
    const float p = std::pow(std::clamp(pq, 0.0f, 1.0f), 1.0f / kM2);
    return 10000.0f * std::pow(std::max(p - kC1, 0.0f) / std::max(kC2 - kC3 * p, 1e-6f), 1.0f / kM1);
}

std::vector<uint32_t> ReadTextureU32(nvrhi::IDevice *device, nvrhi::ITexture *texture)
{
    auto desc = texture->getDesc();
    desc.isRenderTarget = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create U32 readback texture");
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "wait U32 readback");
    size_t pitch = 0;
    const auto *data = static_cast<const uint8_t *>(device->mapStagingTexture(
        staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    std::vector<uint32_t> out(size_t(desc.width) * desc.height);
    for (uint32_t y = 0; y < desc.height; ++y)
        std::memcpy(&out[size_t(y) * desc.width], data + size_t(y) * pitch, size_t(desc.width) * 4u);
    device->unmapStagingTexture(staging);
    return out;
}

nvrhi::TextureHandle RenderPresentToFormat(nvrhi::IDevice *device, const std::string &shaders,
                                           nvrhi::ITexture *source, nvrhi::Format format, float modeFlag)
{
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;
    auto target = CreateTexture2D(device, W, H, format, false);
    nvrhi::TextureDesc td = target->getDesc();
    td.isRenderTarget = true;
    td.isShaderResource = false;
    td.initialState = nvrhi::ResourceStates::RenderTarget;
    td.keepInitialState = true;
    target = device->createTexture(td);
    auto fb = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(target));

    auto dummy = CreateTexture2D(device, 1, 1, nvrhi::Format::R32_UINT, true);
    auto sampler = device->createSampler(nvrhi::SamplerDesc().setAllFilters(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
    nvrhi::BufferDesc cbd;
    cbd.byteSize = sizeof(float) * 4u;
    cbd.isConstantBuffer = true;
    cbd.initialState = nvrhi::ResourceStates::ConstantBuffer;
    cbd.keepInitialState = true;
    auto cb = device->createBuffer(cbd);

    nvrhi::BindingLayoutDesc bld;
    bld.visibility = nvrhi::ShaderType::Pixel;
    bld.setBindingOffsets(nvrhi::VulkanBindingOffsets()
        .setShaderResourceOffset(0).setUnorderedAccessViewOffset(384)
        .setConstantBufferOffset(256).setSamplerOffset(128));
    bld.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0))
       .addItem(nvrhi::BindingLayoutItem::Texture_SRV(0))
       .addItem(nvrhi::BindingLayoutItem::Sampler(0))
       .addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
    auto bl = device->createBindingLayout(bld);
    auto bs = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::ConstantBuffer(0, cb))
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, source))
        .addItem(nvrhi::BindingSetItem::Sampler(0, sampler))
        .addItem(nvrhi::BindingSetItem::Texture_UAV(0, dummy)), bl);

    auto vs = rhi::loadShader(device, shaders + "/RhiSkeleton.vert.spv", nvrhi::ShaderType::Vertex, "vs");
    auto ps = rhi::loadShader(device, shaders + "/RhiPresent.frag.spv", nvrhi::ShaderType::Pixel, "ps");
    nvrhi::GraphicsPipelineDesc gpd;
    gpd.VS = vs;
    gpd.PS = ps;
    gpd.primType = nvrhi::PrimitiveType::TriangleList;
    gpd.addBindingLayout(bl);
    gpd.renderState.rasterState.cullMode = nvrhi::RasterCullMode::None;
    gpd.renderState.depthStencilState.disableDepthTest().disableDepthWrite();
    nvrhi::FramebufferInfo fbi;
    fbi.addColorFormat(format);
    auto pipe = device->createGraphicsPipeline(gpd, fbi);
    Require(pipe != nullptr, "create RhiPresent HDR pipeline");

    const float exposure[4] = { 200.0f, 0.0f, 0.0f, modeFlag };
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->clearTextureUInt(dummy, nvrhi::AllSubresources, 0u);
    cmd->writeBuffer(cb, exposure, sizeof(exposure));
    nvrhi::GraphicsState gs;
    gs.pipeline = pipe;
    gs.framebuffer = fb;
    gs.viewport.addViewportAndScissorRect(nvrhi::Viewport(float(W), float(H)));
    gs.addBindingSet(bs);
    cmd->setGraphicsState(gs);
    cmd->draw(nvrhi::DrawArguments().setVertexCount(3));
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "wait RhiPresent HDR pass");
    return target;
}

void CheckHdrPresentOutput(nvrhi::IDevice *device, const std::string &shaders)
{
    PrepareFinalProbe probe(device, shaders);
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;

    auto input = Image(W, H, 0.0f);
    FillColoredRect(input, W, 0, 8, 0, H, {1.0f, 1.0f, 1.0f});
    FillColoredRect(input, W, 8, 16, 0, H, {10.0f, 10.0f, 10.0f});
    const auto zeroBloom = Image(W, H, 0.0f);

    PrepareFinalPush push{};
    push.opticalCaControl[1] = 5.0f;
    const auto linHdr = probe.Run(0u, input, zeroBloom, push, MakeLinearNeutralTonemapping());
    Require(linHdr[10u * 4u] > 4.9f, "HDR compose preserves peak headroom above 1.0");

    auto pqLinTex = RenderPresentToFormat(device, shaders, probe.GetFinalTexture(),
                                          nvrhi::Format::R10G10B10A2_UNORM, 2.0f);
    const auto pqLinWords = ReadTextureU32(device, pqLinTex);
    const float pqLinWhite = DecodePqNits(float(pqLinWords[2] & 0x3FFu) / 1023.0f);
    const float pqLinPeak = DecodePqNits(float(pqLinWords[12] & 0x3FFu) / 1023.0f);
    Require(std::abs(pqLinWhite - 200.0f) < 5.0f && std::abs(pqLinPeak - 1000.0f) < 25.0f,
        "Linear HDR10 PQ encodes 200 nit paper white and 1000 nit peak (got white=" +
        std::to_string(pqLinWhite) + ", peak=" + std::to_string(pqLinPeak) + ")");

    auto agxPush = push;
    const auto agxHdr = probe.Run(4u, input, zeroBloom, agxPush, MakeLinearNeutralTonemapping());
    Require(agxHdr[10u * 4u] > 2.5f && agxHdr[10u * 4u] <= 5.01f,
        "AgX HDR headroom extension lifts highlights into (1..peak]");

    auto pqTex = RenderPresentToFormat(device, shaders, probe.GetFinalTexture(),
                                       nvrhi::Format::R10G10B10A2_UNORM, 2.0f);
    const auto pqWords = ReadTextureU32(device, pqTex);
    const float expectedWhiteNits = agxHdr[2u * 4u] * 200.0f;
    const float pqWhiteNits = DecodePqNits(float(pqWords[2] & 0x3FFu) / 1023.0f);
    const float pqPeakNits = DecodePqNits(float(pqWords[12] & 0x3FFu) / 1023.0f);
    Require(std::abs(pqWhiteNits - expectedWhiteNits) < 8.0f && pqPeakNits > 500.0f && pqPeakNits <= 1050.0f,
        "AgX HDR10 PQ encodes expected white and HDR headroom (white=" +
        std::to_string(pqWhiteNits) + " vs " + std::to_string(expectedWhiteNits) +
        ", peak=" + std::to_string(pqPeakNits) + ")");

    auto scrgbTex = RenderPresentToFormat(device, shaders, probe.GetFinalTexture(),
                                          nvrhi::Format::RGBA16_FLOAT, 3.0f);
    const auto scrgb = ReadTextureRGBA(device, scrgbTex);
    Require(scrgb[2u * 4u] > 1.0f && scrgb[12u * 4u] > 6.0f && scrgb[12u * 4u] <= 12.6f,
        "scRGB FP16 scales paper white by 200/80 and preserves HDR headroom");
}

ShGlobalUniform BuildUnderwaterTestGlobalUniform(uint32_t w, uint32_t h, uint32_t mediaType)
{
    ShGlobalUniform gu{};
    gu.renderWidth = float(w);
    gu.renderHeight = float(h);
    gu.upscaledRenderWidth = float(w);
    gu.upscaledRenderHeight = float(h);
    gu.invView[0] = 1.0f;
    gu.invView[5] = 1.0f;
    gu.invView[10] = 1.0f;
    gu.invView[15] = 1.0f;
    gu.invProjection[0] = 1.0f;
    gu.invProjection[5] = 1.0f;
    gu.invProjection[10] = -1.0f;
    gu.invProjection[15] = 1.0f;
    gu.cameraPosition[2] = 2.0f;
    gu.cameraPosition[3] = 1.0f;
    gu.worldUpVector[2] = 1.0f;
    gu.waterColorAndDensity[0] = 0.25f;
    gu.waterColorAndDensity[1] = 0.72f;
    gu.waterColorAndDensity[2] = 0.80f;
    gu.waterColorAndDensity[3] = 1.0f;
    gu.acidColorAndDensity[0] = 0.35f;
    gu.acidColorAndDensity[1] = 0.78f;
    gu.acidColorAndDensity[2] = 0.16f;
    gu.acidColorAndDensity[3] = 1.0f;
    gu.rayLength = 100.0f;
    gu.cameraMediaType = mediaType;
    gu.time = 0.5f;
    return gu;
}

float MaxRgbDiff(const std::vector<float> &a, const std::vector<float> &b)
{
    float maxDiff = 0.0f;
    for (size_t i = 0; i < a.size(); i += 4u)
    {
        for (size_t c = 0; c < 3u; ++c)
        {
            maxDiff = std::max(maxDiff, std::abs(a[i + c] - b[i + c]));
        }
    }
    return maxDiff;
}

void CheckUnderwaterPrepareFinalMurk(nvrhi::IDevice *device, const std::string &shaders)
{
    PrepareFinalProbe probe(device, shaders);
    constexpr uint32_t W = PrepareFinalProbe::W;
    constexpr uint32_t H = PrepareFinalProbe::H;
    const size_t pxCount = size_t(W) * H;

    const auto input = Image(W, H, 0.2f);
    const auto darkInput = Image(W, H, 0.0f);
    const auto zeroBloom = Image(W, H, 0.0f);
    const std::vector<float> depths(pxCount, 12.0f);
    const std::vector<float> q2ViewDepths(pxCount, 12.0f);
    const std::vector<float> surfPosWorld(pxCount * 4u, 1.0f);

    const ShTonemapping tm = MakeLinearNeutralTonemapping();
    PrepareFinalPush pushOff{};
    pushOff.opticalCaControl[1] = 1.0f;
    PrepareFinalPush pushOn = pushOff;
    pushOn.opticalCaControl[2] = 1.0f;
    pushOn.opticalCaControl[3] = 1.0f;

    const auto waterGu = BuildUnderwaterTestGlobalUniform(W, H, MEDIA_TYPE_WATER);
    const auto acidGu = BuildUnderwaterTestGlobalUniform(W, H, MEDIA_TYPE_ACID);
    const auto vacuumGu = BuildUnderwaterTestGlobalUniform(W, H, MEDIA_TYPE_VACUUM);

    const auto offOut = probe.RunWithUniform({
        0u, input, zeroBloom, pushOff, tm, waterGu, depths, surfPosWorld, q2ViewDepths});
    const auto waterOut = probe.RunWithUniform({
        0u, input, zeroBloom, pushOn, tm, waterGu, depths, surfPosWorld, q2ViewDepths});
    const auto acidOut = probe.RunWithUniform({
        0u, input, zeroBloom, pushOn, tm, acidGu, depths, surfPosWorld, q2ViewDepths});
    const auto vacuumOut = probe.RunWithUniform({
        0u, input, zeroBloom, pushOn, tm, vacuumGu, depths, surfPosWorld, q2ViewDepths});

    Require(MaxRgbDiff(waterOut, offOut) < 1e-4f,
        "CmPrepareFinal does not inject screen-space murk glow in water");
    Require(MaxRgbDiff(acidOut, offOut) < 1e-4f,
        "CmPrepareFinal does not inject screen-space murk glow in acid");
    Require(MaxRgbDiff(vacuumOut, offOut) < 1e-4f,
        "CmPrepareFinal stays unchanged in dry air");

    ShTonemapping brightScreenTm = tm;
    brightScreenTm.adaptedLuminance = 0.25f;
    brightScreenTm.avgLuminance = 0.25f;
    const auto darkWaterOut = probe.RunWithUniform({
        0u, darkInput, zeroBloom, pushOn, brightScreenTm, waterGu, depths, surfPosWorld, q2ViewDepths});
    const auto darkAcidOut = probe.RunWithUniform({
        0u, darkInput, zeroBloom, pushOn, brightScreenTm, acidGu, depths, surfPosWorld, q2ViewDepths});
    for (size_t i = 0; i < pxCount * 4u; i += 4u)
    {
        Require(darkWaterOut[i] < 1e-4f && darkWaterOut[i + 1] < 1e-4f && darkWaterOut[i + 2] < 1e-4f,
            "dark underwater water stays strictly zero even under bright screen-wide adaptation");
        Require(darkAcidOut[i] < 1e-4f && darkAcidOut[i + 1] < 1e-4f && darkAcidOut[i + 2] < 1e-4f,
            "dark underwater acid stays strictly zero even under bright screen-wide adaptation");
    }
}

struct EffectUnderwaterUniform
{
    float control[4];
    float tint[4];
};

size_t UnderwaterCbIndex(uint32_t x, uint32_t y, uint32_t w)
{
    return size_t(y) * w + x;
}

struct UnderwaterFbInputs
{
    std::vector<float> srcRgba;
    std::vector<float> depthWorld;
    std::vector<float> q2ViewDepth;
    std::vector<float> surfPosRgba;
    std::vector<float> throughputRgba;
    std::vector<float> segDataRgba;
    std::vector<float> godRaysRgba;
};

class UnderwaterEffectProbe
{
public:
    static constexpr uint32_t W = 960u;
    static constexpr uint32_t H = 540u;

    UnderwaterEffectProbe(nvrhi::IDevice *dev, const std::string &shaders) : device(dev)
    {
        nvrhi::BindingLayoutDesc ldesc;
        ldesc.visibility = nvrhi::ShaderType::Compute;
        ldesc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
            .setShaderResourceOffset(0)
            .setUnorderedAccessViewOffset(0)
            .setConstantBufferOffset(0)
            .setSamplerOffset(ShFramebuffers_Count * 2u));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PONG)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Sampler(BilinearEffectProbe::kLinearSamplerSlot));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_THROUGHPUT)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_VIEW_DEPTH)));
        ldesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_GOD_RAYS_FILTERED)));
        fbLayout = device->createBindingLayout(ldesc);
        uniformLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        uboLayout = Layout(device, {nvrhi::BindingLayoutItem::ConstantBuffer(0)});
        pipeline = Pipeline(device, shaders + "/EfUnderwater.comp.spv", {fbLayout, uniformLayout, uboLayout});

        linearSampler = device->createSampler(nvrhi::SamplerDesc()
            .setMinFilter(true).setMagFilter(true).setMipFilter(false)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));
        dummyUav = CreateTexture2D(device, 1u, 1u, nvrhi::Format::RGBA16_FLOAT, true);
        dummySrv = CreateTexture2D(device, 1u, 1u, nvrhi::Format::RGBA16_FLOAT, false);
        pingTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, true);
        pongTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        depthWorldTex = CreateTexture2D(device, W, H, nvrhi::Format::R32_FLOAT, false);
        surfPosTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA32_FLOAT, false);
        throughputTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        segDataTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);
        q2ViewDepthTex = CreateTexture2D(device, W, H, nvrhi::Format::R32_FLOAT, false);
        godRaysTex = CreateTexture2D(device, W, H, nvrhi::Format::RGBA16_FLOAT, false);

        fbSet = device->createBindingSet(nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PING), pingTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(UavBinding(FB_IMAGE_INDEX_UPSCALED_PONG), dummyUav))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PING), dummySrv))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_UPSCALED_PONG), pongTex))
            .addItem(nvrhi::BindingSetItem::Sampler(BilinearEffectProbe::kLinearSamplerSlot, linearSampler))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_DEPTH_WORLD), depthWorldTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_SURFACE_POSITION), surfPosTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_THROUGHPUT), throughputTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST), segDataTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_Q2_VIEW_DEPTH), q2ViewDepthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(SrvBinding(FB_IMAGE_INDEX_GOD_RAYS_FILTERED), godRaysTex)),
            fbLayout);

        nvrhi::BufferDesc gd;
        gd.byteSize = sizeof(ShGlobalUniform);
        gd.isConstantBuffer = true;
        gd.initialState = nvrhi::ResourceStates::ConstantBuffer;
        gd.keepInitialState = true;
        uniformBuf = device->createBuffer(gd);
        uniformSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, uniformBuf)), uniformLayout);

        nvrhi::BufferDesc ud;
        ud.byteSize = sizeof(EffectUnderwaterUniform);
        ud.isConstantBuffer = true;
        ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
        ud.keepInitialState = true;
        uboBuf = device->createBuffer(ud);
        uboSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
            nvrhi::BindingSetItem::ConstantBuffer(0, uboBuf)), uboLayout);

        const uint64_t zeroPixel = 0u;
        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(dummyUav, 0, 0, &zeroPixel, sizeof(zeroPixel));
        cmd->writeTexture(dummySrv, 0, 0, &zeroPixel, sizeof(zeroPixel));
        cmd->close();
        device->executeCommandList(cmd);
        Require(fbSet != nullptr && uniformSet != nullptr && uboSet != nullptr, "create underwater probe");
    }

    std::vector<float> Run(const ShGlobalUniform &gu,
                           const EffectUnderwaterUniform &ubo,
                           const UnderwaterFbInputs &in)
    {
        const auto packedSrc = PackRGBA16F(in.srcRgba);
        const auto packedThroughput = PackRGBA16F(in.throughputRgba);
        const auto packedSegData = PackRGBA16F(in.segDataRgba);
        const auto packedGodRays = PackRGBA16F(in.godRaysRgba);

        auto cmd = device->createCommandList();
        cmd->open();
        cmd->writeTexture(pongTex, 0, 0, packedSrc.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(depthWorldTex, 0, 0, in.depthWorld.data(), size_t(W) * sizeof(float));
        cmd->writeTexture(surfPosTex, 0, 0, in.surfPosRgba.data(), size_t(W) * 4u * sizeof(float));
        cmd->writeTexture(throughputTex, 0, 0, packedThroughput.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(segDataTex, 0, 0, packedSegData.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeTexture(q2ViewDepthTex, 0, 0, in.q2ViewDepth.data(), size_t(W) * sizeof(float));
        cmd->writeTexture(godRaysTex, 0, 0, packedGodRays.data(), size_t(W) * 4u * sizeof(uint16_t));
        cmd->writeBuffer(uniformBuf, &gu, sizeof(gu));
        cmd->writeBuffer(uboBuf, &ubo, sizeof(ubo));

        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.addBindingSet(fbSet).addBindingSet(uniformSet).addBindingSet(uboSet);
        cmd->setComputeState(state);
        cmd->dispatch((W + 15u) / 16u, (H + 15u) / 16u);
        cmd->close();
        device->executeCommandList(cmd);

        auto out = ReadTextureRGBA(device, pingTex);
        for (float v : out)
        {
            Require(std::isfinite(v) && v >= 0.0f, "finite non-negative EfUnderwater output");
        }
        return out;
    }

private:
    nvrhi::IDevice *device;
    nvrhi::BindingLayoutHandle fbLayout, uniformLayout, uboLayout;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::SamplerHandle linearSampler;
    nvrhi::TextureHandle dummyUav, dummySrv, pingTex, pongTex;
    nvrhi::TextureHandle depthWorldTex, surfPosTex, throughputTex, segDataTex, q2ViewDepthTex, godRaysTex;
    nvrhi::BufferHandle uniformBuf, uboBuf;
    nvrhi::BindingSetHandle fbSet, uniformSet, uboSet;
};

void CheckUnderwaterPostEffect(nvrhi::IDevice *device, const std::string &shaders)
{
    UnderwaterEffectProbe probe(device, shaders);
    constexpr uint32_t W = UnderwaterEffectProbe::W;
    constexpr uint32_t H = UnderwaterEffectProbe::H;
    const size_t pxCount = size_t(W) * H;

    auto edgeImg = Image(W, H, 0.05f);
    FillRect(edgeImg, W, W / 2u, W, 0u, H, 0.85f);
    const auto uniformGray = Image(W, H, 0.25f);

    UnderwaterFbInputs baseIn{};
    baseIn.srcRgba = edgeImg;
    baseIn.depthWorld.assign(pxCount, 8.0f);
    baseIn.q2ViewDepth.assign(pxCount, 8.0f);
    baseIn.surfPosRgba.assign(pxCount * 4u, 1.0f);
    baseIn.throughputRgba = Image(W, H, 1.0f);
    baseIn.segDataRgba = Image(W, H, 0.0f);
    baseIn.godRaysRgba = Image(W, H, 0.15f);

    const auto waterGu = BuildUnderwaterTestGlobalUniform(W, H, MEDIA_TYPE_WATER);
    const auto acidGu = BuildUnderwaterTestGlobalUniform(W, H, MEDIA_TYPE_ACID);

    EffectUnderwaterUniform uboOff{{0.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};
    EffectUnderwaterUniform uboWaterBlur{{1.0f, 0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};
    EffectUnderwaterUniform uboAcidBlur{{1.0f, 0.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};

    const auto blurOffOut = probe.Run(waterGu, uboOff, baseIn);
    const auto waterBlurOut = probe.Run(waterGu, uboWaterBlur, baseIn);
    const auto acidBlurOut = probe.Run(acidGu, uboAcidBlur, baseIn);

    const size_t edgeLeftIdx = (size_t(H / 2u) * W + (W / 2u - 1u)) * 4u;
    Require(std::abs(blurOffOut[edgeLeftIdx] - 0.05f) < 1e-3f, "zero blur keeps crisp edge");
    Require(waterBlurOut[edgeLeftIdx] > blurOffOut[edgeLeftIdx] + 0.01f,
        "submerged water blurs distant high-contrast edges");
    Require(acidBlurOut[edgeLeftIdx] > waterBlurOut[edgeLeftIdx] + 0.005f,
        "acid/slime blur is stronger than clear water blur");

    // 2. First-person weapon guard blocks both blur and particles on weapon pixels.
    UnderwaterFbInputs fpIn = baseIn;
    const float fpFlagBits = std::bit_cast<float>(uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON));
    for (uint32_t y = 0; y < H; ++y)
    {
        for (uint32_t x = W / 2u - 20u; x < W / 2u + 20u; ++x)
        {
            fpIn.surfPosRgba[UnderwaterCbIndex(x, y, W) * 4u + 3u] = fpFlagBits;
        }
    }
    EffectUnderwaterUniform uboFull{{1.0f, 1.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};
    const auto fpOut = probe.Run(waterGu, uboFull, fpIn);
    Require(std::abs(fpOut[edgeLeftIdx] - 0.05f) < 1e-3f,
        "first-person weapon edge stays unblurred and particle-free");

    // 3. Suspended particles in water and acid.
    UnderwaterFbInputs partIn = baseIn;
    partIn.srcRgba = uniformGray;
    EffectUnderwaterUniform uboWaterParts{{0.0f, 1.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};
    EffectUnderwaterUniform uboAcidParts{{0.0f, 1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 0.5f}};
    const auto waterPartsOut = probe.Run(waterGu, uboWaterParts, partIn);
    const auto acidPartsOut = probe.Run(acidGu, uboAcidParts, partIn);
    uint32_t waterLitCount = 0u;
    uint32_t acidLitCount = 0u;
    for (size_t i = 0; i < pxCount * 4u; i += 4u)
    {
        if (waterPartsOut[i + 1u] > 0.26f || waterPartsOut[i + 2u] > 0.26f)
        {
            ++waterLitCount;
        }
        if (acidPartsOut[i + 1u] > 0.26f)
        {
            ++acidLitCount;
        }
    }
    Require(waterLitCount > 50u && acidLitCount > 50u,
        "3D underwater marine snow / flecks appear in water and acid");

    // 4. Snell's window looking up into air with only 0.1m submerged segment suppresses blur & particles.
    UnderwaterFbInputs snellIn = baseIn;
    snellIn.depthWorld.assign(pxCount, 10.0f);
    snellIn.q2ViewDepth.assign(pxCount, -10.0f);
    for (size_t i = 0; i < pxCount; ++i)
    {
        snellIn.throughputRgba[i * 4u + 3u] = -1.0f; // segmentMedia = MEDIA_TYPE_VACUUM != cameraMediaType
        snellIn.segDataRgba[i * 4u + 3u] = 9.9f;     // air segment length 9.9m -> waterDist = 0.1m
    }
    const auto snellOut = probe.Run(waterGu, uboFull, snellIn);
    Require(MaxRgbDiff(snellOut, edgeImg) < 2e-3f,
        "Snell's window with short submerged segment keeps air crisp and particle-free");

    // 5. Non-finite UBO inputs sanitize cleanly.
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    EffectUnderwaterUniform nanUbo{{nanVal, infVal, nanVal, infVal}, {nanVal, infVal, nanVal, infVal}};
    probe.Run(waterGu, nanUbo, partIn);
}

}

int main(int argc, char **argv)
{
    try
    {
        Require(argc == 3, "usage: qray_posteffects_smoke shader-folder probe-folder");
        VulkanTestContext gpu;
        auto device = gpu.context.GetDevice();
        {
            ExposureProbe probe(device, argv[1]);
            for (auto size : {std::array<uint32_t, 2>{17, 9}, {1, 1}, {127, 7}})
            {
                auto pixels = Image(size[0], size[1], 0.25f);
                auto tm = probe.Run(size[0], size[1], pixels, true, 1.0f / 60);
                Require(std::abs(tm.avgLuminance - 0.25f) < 0.015f, "constant histogram exposure");
                tm = probe.Run(size[0], size[1], pixels, true, 1.0f / 60, 70.0f, 90.0f);
                Require(std::abs(tm.avgLuminance - 0.25f) < 0.015f, "default percentiles on tiny views");
            }
            float at30 = 0.0f;
            float at60 = 0.0f;
            for (int fps : {30, 60})
            {
                auto pixels = Image(17, 9, 0.25f);
                probe.Run(17, 9, pixels, true, 1.0f / fps);
                pixels = Image(17, 9, 1.0f);
                ShTonemapping tm{};
                for (int i = 0; i < fps; i++) tm = probe.Run(17, 9, pixels, false, 1.0f / fps);
                Require(std::abs(tm.avgLuminance - std::exp2(-2.0f * std::exp(-3.0f))) < 0.02f,
                    "exposure adapts in EV over consecutive slots");
                if (fps == 30) at30 = tm.avgLuminance; else at60 = tm.avgLuminance;
            }
            Require(std::abs(at30 - at60) < 0.002f, "frame-rate independent exposure");
            auto darkPixels = Image(17, 9, 1.0f);
            probe.Run(17, 9, darkPixels, true, 1.0f / 60);
            darkPixels = Image(17, 9, 0.0625f);
            ShTonemapping dark{};
            for (int i = 0; i < 60; i++) dark = probe.Run(17, 9, darkPixels, false, 1.0f / 60);
            Require(std::abs(dark.avgLuminance - std::exp2(-4.0f * (1.0f - std::exp(-1.0f)))) < 0.015f,
                "slower adaptation into dark scene");
            auto reset = probe.Run(17, 9, darkPixels, true, 1.0f / 60);
            Require(std::abs(reset.avgLuminance - 0.0625f) < 0.005f, "camera-cut exposure reset");
            darkPixels = Image(17, 9, 1.0f);
            auto paused = probe.Run(17, 9, darkPixels, false, 0.0f);
            Require(std::abs(paused.avgLuminance - reset.avgLuminance) < 0.0001f, "zero-delta exposure freezes");
            auto pixels = Image(17, 9, 0.0f);
            probe.Run(17, 9, pixels, true, 1.0f / 60);
            pixels[0] = std::numeric_limits<float>::quiet_NaN();
            pixels[4] = std::numeric_limits<float>::infinity();
            probe.Run(17, 9, pixels, true, 1.0f / 60);
            pixels = Image(127, 7, 0.25f);
            for (size_t i = 0; i < 30; i++)
                for (size_t channel = 0; channel < 3; channel++) pixels[i * 4 + channel] = 100.0f;
            auto tm = probe.Run(127, 7, pixels, true, 1.0f / 60, 10.0f, 80.0f);
            Require(std::abs(tm.avgLuminance - 0.25f) < 0.015f, "percentiles reject bright outliers");
            CheckExplosionHistogramStability(probe);
            CheckVignette(device, argv[1]);
            CheckFilmGrain(device, argv[1]);
            CheckCasAndColorGrading(device, argv[1]);
            CheckColorCompositing(device, argv[2]);
            CheckTonemapPathToWhiteAndLinearBloom(device, argv[1]);
            CheckTonemapPowerAllModes(device, argv[1], probe);
            CheckHdrPresentOutput(device, argv[1]);
            CheckGameplayColor(device, argv[1]);
            CheckBilinearEffects(device, argv[1]);
            CheckWaterDrops(device, argv[1]);
            CheckUnderwaterPrepareFinalMurk(device, argv[1]);
            CheckUnderwaterPostEffect(device, argv[1]);
            CheckNearDof(device, argv[2]);
            CheckLocalExposure(device, argv[2]);
            CheckBloom13TapKaris(device, argv[1]);
            CheckBloomSubpixelStabilityAndBlue(device, argv[1]);
            CheckBloomScalesWithLampBrightness(device, argv[1]);
            CheckMultiLampBrightRoomEmissionAndBloom(device, argv[1]);
            CheckTaauHistoryReset(device, argv[1]);
            CheckHdrDistortionAndReactiveMask(device, argv[1]);
            CheckTiltedHeatCylinderDistortion(device, argv[1]);
            CheckPerObjectMotionBlur(device, argv[1]);
            CheckMotionBlurMirrorAndWeaponGuard(device, argv[1]);
        }
        Require(device->waitForIdle(), "finish GPU tests");
        Require(gpu.errors.load() == 0, "Vulkan validation errors");
        std::cout << "PASS: histogram, adaptation, local exposure, post-finish (vignette, grain, CAS, grading, feedback), bilinear effects, bloom, near DOF, TAAU reactive mask, HDR distortion and motion blur\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
