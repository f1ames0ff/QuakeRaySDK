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
#include "RHI/RhiCloudsPass.h"
#include "RHI/RhiProceduralSkyPass.h"
#include "RHI/RhiCloudShadowBinding.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiPipeline.h"
#include "ProceduralSkyMath.h"
#include "Generated/ShaderCommonC.h"
#include "Matrix.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

static_assert(qray::RhiProceduralSkyPass::CUBEMAP_SIZE == 1024 &&
                  qray::RhiProceduralSkyPass::ATMO_CUBEMAP_SIZE == 256,
              "Phase 1 cubemap and cached atmosphere LUT resolutions must stay 1024 and 256");

float Half(uint16_t bits)
{
    const unsigned exponent = (bits >> 10) & 31;
    float value = exponent == 0 ? std::ldexp(float(bits & 1023), -24)
        : exponent == 31 ? std::bit_cast<float>(uint32_t(0x7f800000 | ((bits & 1023) << 13)))
        : std::ldexp(1.0f + float(bits & 1023) / 1024.0f, int(exponent) - 15);
    return bits & 0x8000 ? -value : value;
}

void FillBasis(qray::RhiProceduralSkyPass::Params &p)
{
    constexpr float pi = 3.14159265358979323846f;
    const float angles[6][2] = {{0,pi/2},{0,-pi/2},{-pi/2,0},{pi/2,0},{0,0},{0,pi}};
    const float origin[3] = {};
    for (int f = 0; f < 6; ++f)
    {
        float view[16];
        qray::Matrix::GetViewMatrix(view, origin, angles[f][0], angles[f][1], 0);
        for (int b = 0; b < 3; ++b)
            for (int axis = 0; axis < 3; ++axis) p.faceBasis[f * 3 + b][axis] = view[b + axis * 4];
    }
}

std::vector<float> ReadCube(nvrhi::IDevice *device, nvrhi::ITexture *texture, uint32_t mip = 0, uint32_t crop = 0)
{
    auto desc = texture->getDesc();
    const uint32_t fullWidth = std::max(desc.width >> mip, 1u);
    const uint32_t fullHeight = std::max(desc.height >> mip, 1u);
    const uint32_t width = crop ? std::min(crop, fullWidth) : fullWidth;
    const uint32_t height = crop ? std::min(crop, fullHeight) : fullHeight;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isUAV = false;
    desc.isRenderTarget = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create cube readback");
    auto cmd = device->createCommandList();
    cmd->open();
    for (uint32_t f = 0; f < 6; ++f)
    {
        auto to = nvrhi::TextureSlice().setArraySlice(f);
        auto from = nvrhi::TextureSlice().setArraySlice(f).setMipLevel(mip)
            .setOrigin((fullWidth - width) / 2, (fullHeight - height) / 2).setSize(width, height, 1);
        cmd->copyTexture(staging, to, texture, from);
    }
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();
    std::vector<float> values(size_t(width) * height * 6 * 4);
    for (uint32_t f = 0; f < 6; ++f)
    {
        size_t pitch = 0;
        const auto data = static_cast<const uint8_t *>(device->mapStagingTexture(staging,
            nvrhi::TextureSlice().setArraySlice(f), nvrhi::CpuAccessMode::Read, &pitch));
        Require(data != nullptr, "map cube readback");
        for (uint32_t y = 0; y < height; ++y)
        {
            const auto row = reinterpret_cast<const uint16_t *>(data + y * pitch);
            for (uint32_t x = 0; x < width * 4; ++x)
                values[(size_t(f) * height + y) * width * 4 + x] = Half(row[x]);
        }
        device->unmapStagingTexture(staging);
    }
    return values;
}

void CheckClear(const std::vector<float> &values, const float color[4])
{
    for (size_t i = 0; i < values.size(); ++i)
        Require(std::isfinite(values[i]) && std::abs(values[i] - (i % 4 == 3 ? 1.0f : color[i % 4])) < 0.001f,
                "clear sky has an incomplete face or mip");
}

void CheckLayer(const std::vector<float> &values)
{
    for (float v : values) Require(std::isfinite(v), "non-finite cloud layer");
    for (size_t i = values.size() * 5 / 6 + 3; i < values.size(); i += 4)
        Require(values[i] == 1.0f, "lower cloud face was not written transparent");
}

std::array<float, 3> PickShadowColumn(nvrhi::IDevice *device, nvrhi::ITexture *texture, const float *placement)
{
    auto desc = texture->getDesc();
    const uint32_t side = desc.width;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.depth = 1;
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = device->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create shadow readback");
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), texture, nvrhi::TextureSlice().setSize(side, side, 1));
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();
    size_t pitch = 0;
    const auto data = static_cast<const uint8_t *>(device->mapStagingTexture(staging,
        nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(data != nullptr, "map shadow readback");
    for (uint32_t y = side / 10; y < side * 9 / 10; ++y)
    {
        const auto row = reinterpret_cast<const uint16_t *>(data + y * pitch);
        for (uint32_t x = side / 10; x < side * 9 / 10; ++x)
        {
            const float tau = Half(row[x]);
            if (tau > 0.5f && tau < 2.0f)
            {
                std::array<float, 3> result = {placement[1] + (float(x) + 0.5f) / side * placement[3],
                    placement[2] + (float(y) + 0.5f) / side * placement[3], tau};
                device->unmapStagingTexture(staging);
                return result;
            }
        }
    }
    device->unmapStagingTexture(staging);
    throw std::runtime_error("shadow volume has no cloud optical depth");
}

std::array<float, 44> Probe(nvrhi::IDevice *device, qray::rhi::RhiFrameContext &frames,
    qray::RhiCloudsPass &clouds, qray::RhiProceduralSkyPass &sky,
    const qray::ShGlobalUniform &uniform, const std::string &shaderPath, bool withPush)
{
    qray::rhi::RhiCloudShadowBinding shadow;
    Require(shadow.Create(device, &frames, nvrhi::ShaderType::Compute, withPush ? 4 : 0), "create shadow sampling layout");
    Require(shadow.SetTexture(clouds.GetShadowTexture(), clouds.GetShadowSampler()), "bind shadow volume");
    auto shader = qray::rhi::loadShader(device, shaderPath, nvrhi::ShaderType::Compute, "Clouds probe");
    Require(shader != nullptr, "load clouds probe");
    nvrhi::BufferDesc desc;
    desc.byteSize = sizeof(uniform);
    desc.isConstantBuffer = true;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    auto params = device->createBuffer(desc);
    desc = {};
    desc.byteSize = 176;
    desc.structStride = 16;
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    auto output = device->createBuffer(desc);
    desc.structStride = 0;
    desc.canHaveUAVs = false;
    desc.cpuAccess = nvrhi::CpuAccessMode::Read;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    auto readback = device->createBuffer(desc);
    Require(params != nullptr && output != nullptr && readback != nullptr, "create probe buffers");

    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::Compute;
    auto emptyLayout = device->createBindingLayout(layoutDesc);
    auto empty = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
    layoutDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));
    auto outputLayout = device->createBindingLayout(layoutDesc);
    auto outputSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
        nvrhi::BindingSetItem::StructuredBuffer_UAV(0, output)), outputLayout);
    layoutDesc.bindings.clear();
    layoutDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
    auto paramsLayout = device->createBindingLayout(layoutDesc);
    auto paramsSet = device->createBindingSet(nvrhi::BindingSetDesc().addItem(
        nvrhi::BindingSetItem::ConstantBuffer(0, params)), paramsLayout);
    layoutDesc.bindings.clear();
    layoutDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0).setSamplerOffset(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::Sampler(2));
    auto skyLayout = device->createBindingLayout(layoutDesc);
    auto skySet = device->createBindingSet(nvrhi::BindingSetDesc()
        .addItem(nvrhi::BindingSetItem::Texture_SRV(0, sky.GetCubemapTexture()))
        .addItem(nvrhi::BindingSetItem::Texture_SRV(1, sky.GetEnvironmentTexture()))
        .addItem(nvrhi::BindingSetItem::Sampler(2, sky.GetCubemapSampler())), skyLayout);

    nvrhi::ComputePipelineDesc pipelineDesc;
    pipelineDesc.CS = shader;
    nvrhi::ComputeState state;
    const uint32_t count = withPush ? 9 : 13;
    const uint32_t shadowSlot = withPush ? 5 : 12;
    for (uint32_t i = 0; i < count; ++i)
    {
        pipelineDesc.bindingLayouts.push_back(i == 0 ? outputLayout.Get() : i == 2 ? paramsLayout.Get()
            : i == 8 ? skyLayout.Get() : i == shadowSlot ? shadow.GetLayout() : emptyLayout.Get());
        state.bindings.push_back(i == 0 ? outputSet.Get() : i == 2 ? paramsSet.Get()
            : i == 8 ? skySet.Get() : i == shadowSlot ? shadow.GetSet() : empty.Get());
    }
    auto pipeline = device->createComputePipeline(pipelineDesc);
    Require(pipeline != nullptr, "create cloud probe pipeline");
    state.pipeline = pipeline;
    auto cmd = device->createCommandList();
    cmd->open();
    cmd->writeBuffer(params, &uniform, sizeof(uniform));
    cmd->setComputeState(state);
    const uint32_t index = 2;
    if (withPush) cmd->setPushConstants(&index, sizeof(index));
    cmd->dispatch(1, 1, 1);
    cmd->copyBuffer(readback, 0, output, 0, 176);
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();
    auto data = device->mapBuffer(readback, nvrhi::CpuAccessMode::Read);
    Require(data != nullptr, "map probe result");
    std::array<float, 44> result;
    std::memcpy(result.data(), data, 176);
    device->unmapBuffer(readback);
    for (float v : result) Require(std::isfinite(v), "non-finite motion or shadow lookup");
    return result;
}

qray::RhiProceduralSkyPass::Params MakeAaaBaseParams()
{
    qray::RhiProceduralSkyPass::Params aaa{};
    FillBasis(aaa);
    aaa.skyTint[0] = 0.0f;
    aaa.skyTint[1] = 0.663f;
    aaa.skyTint[2] = 1.0f;
    aaa.skyTint[3] = 1.0f;
    aaa.skyParams[0] = 1.0f;
    aaa.skyParams[1] = 1.0f;
    aaa.skyParams[2] = 6.0f;
    aaa.skyParams[3] = 0.025f;
    aaa.sunDiscColor[0] = aaa.sunTint[0] = 1.0f;
    aaa.sunDiscColor[1] = aaa.sunTint[1] = 0.933f;
    aaa.sunDiscColor[2] = aaa.sunTint[2] = 0.749f;
    aaa.sunTint[3] = 1.0f;
    aaa.atmosphereParams[0] = 1.0f;
    aaa.atmosphereParams[1] = 1.0f;
    aaa.atmosphereParams[2] = 1.0f;
    aaa.cloudLayer[0] = 3500.0f;
    aaa.cloudLayer[1] = 2250.0f;
    aaa.cloudLayer[2] = aaa.cloudLayer[3] = 1.0f;
    aaa.cloudAnchor[3] = 0.35f;
    return aaa;
}

double CheckAaaZenithAndStars(nvrhi::IDevice *device,
                              qray::rhi::RhiFrameContext &frames,
                              qray::RhiProceduralSkyPass &sky)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[0] = 0.6f;
    aaa.sunDirection[2] = 0.8f;
    aaa.sunDirection[3] = 1.0f;
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    const auto dayEnv = ReadCube(device, sky.GetEnvironmentTexture(), 0, 32);
    const size_t zenithIdx = (size_t(4) * 32 * 32 + 16 * 32 + 16) * 4;
    Require(dayEnv[zenithIdx + 2] > dayEnv[zenithIdx] * 1.5f,
            "AAA daytime zenith lost blue Rayleigh dominance");

    aaa.sunDirection[0] = 0.0f;
    aaa.sunDirection[2] = -0.8f;
    aaa.sunDirection[3] = 0.0f;
    aaa.moonDirection[0] = 0.9f;
    aaa.moonDirection[2] = 0.43589f;
    aaa.moonDirection[3] = 0.022f;
    aaa.moonParams[0] = 0.5f;
    aaa.moonParams[1] = 0.65f;
    aaa.moonParams[2] = 1.0f;
    aaa.moonParams[3] = 0.85f;
    aaa.starParams[0] = 1.0f;
    aaa.starParams[1] = 2.0f;
    aaa.starParams[2] = 1.5f;
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, aaa);
    frames.EndSlot(1);
    const auto nightCube = ReadCube(device, sky.GetCubemapTexture(), 0, 512);
    const size_t base = size_t(4) * 512 * 512 * 4;
    double starsOnPeak = 0.0;
    for (size_t i = 0; i < 512 * 512; ++i)
    {
        const double luma = nightCube[base + i * 4] + nightCube[base + i * 4 + 1] + nightCube[base + i * 4 + 2];
        starsOnPeak = std::max(starsOnPeak, luma);
    }

    aaa.starParams[0] = 0.0f;
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    const auto nightOffCube = ReadCube(device, sky.GetCubemapTexture(), 0, 512);
    double starsOffPeak = 0.0;
    for (size_t i = 0; i < 512 * 512; ++i)
    {
        const double luma = nightOffCube[base + i * 4] + nightOffCube[base + i * 4 + 1] + nightOffCube[base + i * 4 + 2];
        starsOffPeak = std::max(starsOffPeak, luma);
    }
    Require(starsOnPeak > starsOffPeak * 4.0 + 0.1,
            "AAA night starfield toggle failed to produce/hide distinct stars");
    return starsOnPeak;
}

void CheckAaaCloudEclipse(nvrhi::IDevice *device,
                          qray::rhi::RhiFrameContext &frames,
                          qray::RhiCloudsPass &clouds,
                          qray::RhiProceduralSkyPass &sky,
                          double starsOnPeak)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[2] = 1.0f;
    aaa.sunDirection[3] = 1.0f;
    aaa.cloudParams[3] = 0.0f;
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, aaa);
    frames.EndSlot(1);
    const auto clearCube = ReadCube(device, sky.GetCubemapTexture(), 0, 16);
    const float clearSunCentre = clearCube[(size_t(4) * 16 * 16 + 8 * 16 + 8) * 4];

    aaa.cloudColor[0] = aaa.cloudColor[1] = aaa.cloudColor[2] = 1.0f;
    aaa.cloudAnchor[0] = 1600.0f;
    aaa.cloudAnchor[1] = 3200.0f;
    aaa.cloudParams[0] = 1.0f;
    aaa.cloudParams[1] = 8.0f;
    aaa.cloudParams[2] = 0.0f;
    aaa.cloudParams[3] = 1.0f;
    qray::RhiCloudsPass::LayerParams eclipseLayer{};
    std::memcpy(&eclipseLayer, &aaa, sizeof(aaa));
    eclipseLayer.cloudMarch[0] = 48.0f;
    eclipseLayer.cloudMarch[2] = 0.35f;
    eclipseLayer.cloudMarch[3] = 0.75f;
    qray::RhiCloudsPass::ShadowParams eclipseShadow{};
    std::memcpy(eclipseShadow.sunDirection, aaa.sunDirection, sizeof(eclipseShadow.sunDirection));
    eclipseShadow.sunDirection[3] = aaa.cloudLayer[0];
    eclipseShadow.cloudLayer[0] = aaa.cloudLayer[1];
    eclipseShadow.cloudLayer[1] = aaa.cloudParams[0];
    eclipseShadow.cloudLayer[2] = aaa.cloudParams[1];
    eclipseShadow.cloudLayer[3] = eclipseLayer.cloudMarch[2];
    frames.BeginSlot(0);
    const bool eclipseChanged = clouds.Render(frames.GetCommandList(0), 0, eclipseLayer, eclipseShadow, 2);
    Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "rebind cloud layer for eclipse");
    sky.Render(frames.GetCommandList(0), 0, aaa, eclipseChanged);
    frames.EndSlot(0);
    const auto eclipseCloudLayer = ReadCube(device, clouds.GetLayerTexture(), 0, 16);
    const float eclipseCloudAlpha = eclipseCloudLayer[(size_t(4) * 16 * 16 + 8 * 16 + 8) * 4 + 3];
    Require(eclipseCloudAlpha < 0.1f, "Overcast anchor did not cover the zenith cloud sample");
    const auto eclipsedCube = ReadCube(device, sky.GetCubemapTexture(), 0, 16);
    const float eclipsedCentre = eclipsedCube[(size_t(4) * 16 * 16 + 8 * 16 + 8) * 4];
    Require(eclipsedCentre < clearSunCentre * 0.25f,
            "Dense overcast clouds did not occlude the solar disc");
    std::cout << "AAA sky & cloud eclipse passed: clearSun=" << clearSunCentre
              << ", eclipsed=" << eclipsedCentre << ", starsPeak=" << starsOnPeak << '\n';
}

double LumaAtFaceCenter(const std::vector<float> &cube, size_t crop, size_t face)
{
    const size_t idx = (face * crop * crop + (crop / 2) * crop + (crop / 2)) * 4;
    return 0.2126 * cube[idx] + 0.7152 * cube[idx + 1] + 0.0722 * cube[idx + 2];
}

void CheckAaaSunsetAsymmetryAndNightMoon(nvrhi::IDevice *device,
                                          qray::rhi::RhiFrameContext &frames,
                                          qray::RhiProceduralSkyPass &sky)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[0] = 0.6f;
    aaa.sunDirection[2] = 0.8f;
    aaa.sunDirection[3] = 1.0f;
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    const double dayZenithLuma = LumaAtFaceCenter(ReadCube(device, sky.GetEnvironmentTexture(), 0, 16), 16, 4);

    // Align sunset sun along face 0 horizontal direction tilted to z = +0.03.
    const float fx = aaa.faceBasis[2][0];
    const float fy = aaa.faceBasis[2][1];
    const float fLen = std::max(std::sqrt(fx * fx + fy * fy), 1e-4f);
    const float hx = fx / fLen;
    const float hy = fy / fLen;
    const float sunNorm = std::sqrt(1.0f + 0.03f * 0.03f);
    aaa.sunDirection[0] = hx / sunNorm;
    aaa.sunDirection[1] = hy / sunNorm;
    aaa.sunDirection[2] = 0.03f / sunNorm;
    aaa.sunDirection[3] = 1.0f;
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, aaa);
    frames.EndSlot(1);
    const auto sunsetEnv = ReadCube(device, sky.GetEnvironmentTexture(), 0, 16);
    const double sunSideLuma = LumaAtFaceCenter(sunsetEnv, 16, 0);
    const double oppSideLuma = LumaAtFaceCenter(sunsetEnv, 16, 1);
    const size_t sunCenterIdx = (8 * 16 + 8) * 4;
    Require(sunSideLuma > oppSideLuma * 3.0,
            "AAA sunset sky lacked directional brightness asymmetry");
    Require(sunsetEnv[sunCenterIdx + 1] > sunsetEnv[sunCenterIdx] * 0.30f,
            "AAA dawn/sunset horizon stayed blood-red instead of warm golden-peach");

    // Midnight sky must stay dark (<5% of daytime zenith) while keeping moonward asymmetry.
    aaa.sunDirection[0] = 0.0f;
    aaa.sunDirection[1] = 0.0f;
    aaa.sunDirection[2] = -0.8f;
    aaa.sunDirection[3] = 0.0f;
    aaa.moonDirection[0] = hx * 0.866025f;
    aaa.moonDirection[1] = hy * 0.866025f;
    aaa.moonDirection[2] = 0.5f;
    aaa.moonDirection[3] = 0.022f;
    aaa.moonParams[0] = 0.65f;
    aaa.moonParams[1] = 0.73f;
    aaa.moonParams[2] = 0.90f;
    aaa.moonParams[3] = 0.85f;
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    const auto nightEnv = ReadCube(device, sky.GetEnvironmentTexture(), 0, 16);
    const double nightZenithLuma = LumaAtFaceCenter(nightEnv, 16, 4);
    const double moonSideLuma = LumaAtFaceCenter(nightEnv, 16, 0);
    const double moonOppLuma = LumaAtFaceCenter(nightEnv, 16, 1);
    Require(nightZenithLuma < dayZenithLuma * 0.05,
            "AAA midnight sky stayed too bright under moonlight");
    Require(moonSideLuma > moonOppLuma * 1.8,
            "AAA night sky lacked moonward directional asymmetry");
    std::cout << "AAA sunset asymmetry=" << (sunSideLuma / std::max(oppSideLuma, 1e-6))
              << "x, horizon G/R=" << (sunsetEnv[sunCenterIdx + 1] / std::max(sunsetEnv[sunCenterIdx], 1e-6f))
              << ", night/day=" << (nightZenithLuma / std::max(dayZenithLuma, 1e-6))
              << ", moon asymmetry=" << (moonSideLuma / std::max(moonOppLuma, 1e-6)) << "x\n";
}

void CheckZeroSunDirectionFinite(nvrhi::IDevice *device,
                                 qray::rhi::RhiFrameContext &frames,
                                 qray::RhiCloudsPass &clouds)
{
    struct ZeroSunCase
    {
        float aaaFlag;
        float sunWeight;
    };
    const ZeroSunCase cases[] = {{1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}};
    for (uint32_t i = 0; i < 3u; ++i)
    {
        const uint32_t slot = i % 2u;
        qray::RhiProceduralSkyPass::Params base = MakeAaaBaseParams();
        base.skyTint[3] = cases[i].aaaFlag;
        base.sunDirection[0] = 0.0f;
        base.sunDirection[1] = 0.0f;
        base.sunDirection[2] = 0.0f;
        base.sunDirection[3] = cases[i].sunWeight;
        base.cloudColor[0] = base.cloudColor[1] = base.cloudColor[2] = 1.0f;
        base.cloudParams[0] = 0.25f + 0.05f * float(i);
        base.cloudParams[1] = 2.0f;
        base.cloudParams[3] = 1.0f;

        qray::RhiCloudsPass::LayerParams layer{};
        std::memcpy(&layer, &base, sizeof(base));
        layer.cloudMarch[0] = 48.0f;
        layer.cloudMarch[2] = 0.35f;
        layer.cloudMarch[3] = 0.75f;

        qray::RhiCloudsPass::ShadowParams shadow{};
        std::memcpy(shadow.sunDirection, base.sunDirection, sizeof(shadow.sunDirection));
        shadow.sunDirection[3] = base.cloudLayer[0];
        shadow.cloudLayer[0] = base.cloudLayer[1];
        shadow.cloudLayer[1] = base.cloudParams[0];
        shadow.cloudLayer[2] = base.cloudParams[1];
        shadow.cloudLayer[3] = layer.cloudMarch[2];

        frames.BeginSlot(slot);
        Require(clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, 2),
                "zero-sun cloud layer must render");
        frames.EndSlot(slot);

        const auto cube = ReadCube(device, clouds.GetLayerTexture());
        for (float v : cube)
        {
            Require(std::isfinite(v), "zero sunDirection produced non-finite cloud texel");
        }
    }
}

qray::RhiProceduralSkyPass::Params MakeAaaBaseParams();

float MaxCubeDiff(const std::vector<float> &a, const std::vector<float> &b, size_t count)
{
    float maxDiff = 0.0f;
    for (size_t i = 0; i < count; ++i)
    {
        maxDiff = std::max(maxDiff, std::abs(a[i] - b[i]));
    }
    return maxDiff;
}

float MaxCubeInteriorDiff(const std::vector<float> &a, const std::vector<float> &b, uint32_t side, uint32_t margin)
{
    float maxDiff = 0.0f;
    for (uint32_t f = 0; f < 6u; ++f)
    {
        for (uint32_t y = margin; y + margin < side; ++y)
        {
            for (uint32_t x = margin; x + margin < side; ++x)
            {
                const size_t base = ((size_t(f) * side + y) * side + x) * 4u;
                for (size_t c = 0; c < 4u; ++c)
                {
                    maxDiff = std::max(maxDiff, std::abs(a[base + c] - b[base + c]));
                }
            }
        }
    }
    return maxDiff;
}

struct StaggeredConvergedSnapshot
{
    std::vector<float> initialCloud;
    std::vector<float> convergedCloud;
    std::vector<float> convergedSkyVis;
    std::array<std::vector<float>, 3> convergedEnvMips;
};

void VerifyStaggeredConvergedReference(nvrhi::IDevice *device,
                                       qray::RhiCloudsPass &clouds,
                                       qray::RhiProceduralSkyPass &sky,
                                       const StaggeredConvergedSnapshot &snap)
{
    const uint32_t side = clouds.GetLayerTexture()->getDesc().width;
    const size_t faceStride = size_t(side) * side * 4u;
    float maxFace3Delta = 0.0f;
    for (size_t i = 3u * faceStride; i < 4u * faceStride; i += 4u)
    {
        maxFace3Delta = std::max(maxFace3Delta, std::abs(snap.convergedCloud[i + 3] - snap.initialCloud[i + 3]));
    }
    Require(maxFace3Delta > 0.05f, "face 3 (-Y) must advance with staggered cloud motion instead of staying frozen");

    double seamSqError = 0.0;
    for (uint32_t x = 0; x < side; ++x)
    {
        const size_t idxFace3 = 3u * faceStride + size_t(x) * 4u;
        const size_t idxFace4 = 4u * faceStride + (size_t(side - 1u) * side + x) * 4u;
        const double d = double(snap.convergedCloud[idxFace3 + 3]) - double(snap.convergedCloud[idxFace4 + 3]);
        seamSqError += d * d;
    }
    const double seamRms = std::sqrt(seamSqError / double(side));
    Require(seamRms < 0.03, "face 3 (-Y) / face 4 (+Z) cubemap seam diverged");

    const auto referenceCube = ReadCube(device, clouds.GetLayerTexture());
    const float maxRefDiff = MaxCubeDiff(snap.convergedCloud, referenceCube, 5u * faceStride);
    Require(maxRefDiff < 1e-3f, "converged staggered clouds diverge from full-rebuild reference");

    const auto refVis = ReadCube(device, sky.GetCubemapTexture(), 0);
    const float maxVisDiff = MaxCubeDiff(snap.convergedSkyVis, refVis, snap.convergedSkyVis.size());
    const float maxVisInteriorDiff = MaxCubeInteriorDiff(snap.convergedSkyVis, refVis, 1024u, 2u);
    Require(maxVisInteriorDiff < 1e-3f && maxVisDiff < 0.03f,
            "staggered visible sky cubemap diverges from full-rebuild reference (interior=" +
                std::to_string(maxVisInteriorDiff) + ", borderMax=" + std::to_string(maxVisDiff) + ")");

    static constexpr std::array<uint32_t, 3> kMipList = { 0u, 2u, 5u };
    for (size_t m = 0; m < kMipList.size(); ++m)
    {
        const uint32_t mipSide = std::max(1u, 1024u >> kMipList[m]);
        const uint32_t margin = kMipList[m] == 0u ? 2u : 1u;
        const auto refMip = ReadCube(device, sky.GetEnvironmentTexture(), kMipList[m]);
        const float mipAllDiff = MaxCubeDiff(snap.convergedEnvMips[m], refMip, refMip.size());
        const float mipIntDiff = MaxCubeInteriorDiff(snap.convergedEnvMips[m], refMip, mipSide, margin);
        Require(mipIntDiff < 1e-3f && mipAllDiff < 0.03f,
                "staggered sky env mip " + std::to_string(kMipList[m]) + " diverges from reference");
    }

    std::cout << "Staggered sky+cloud face consistency passed: face3Delta=" << maxFace3Delta
              << ", seamRms=" << seamRms << ", maxCloudDiff=" << maxRefDiff
              << ", maxSkyInteriorDiff=" << maxVisInteriorDiff
              << ", maxSkyBorderDiff=" << maxVisDiff << '\n';
}

void CheckStaggeredFaceConsistency(nvrhi::IDevice *device,
                                   qray::rhi::RhiFrameContext &frames,
                                   qray::RhiCloudsPass &clouds,
                                   qray::RhiProceduralSkyPass &sky,
                                   qray::RhiCloudsPass::LayerParams layer,
                                   qray::RhiCloudsPass::ShadowParams shadow)
{
    qray::RhiProceduralSkyPass::Params skyParams = MakeAaaBaseParams();
    std::memcpy(skyParams.cloudColor, layer.cloudColor, sizeof(skyParams.cloudColor));
    std::memcpy(skyParams.cloudParams, layer.cloudParams, sizeof(skyParams.cloudParams));
    std::memcpy(skyParams.cloudLayer, layer.cloudLayer, sizeof(skyParams.cloudLayer));
    std::memcpy(skyParams.cloudAnchor, layer.cloudAnchor, sizeof(skyParams.cloudAnchor));
    skyParams.sunDirection[0] = 0.6f;
    skyParams.sunDirection[2] = 0.8f;
    skyParams.sunDirection[3] = 1.0f;
    std::memcpy(&layer, &skyParams, sizeof(skyParams));
    std::memcpy(shadow.sunDirection, skyParams.sunDirection, sizeof(shadow.sunDirection));
    shadow.sunDirection[3] = skyParams.cloudLayer[0];

    const float wind = qray::RhiCloudsPass::GetWindSpeed(1.0f, layer.cloudLayer[0]);
    skyParams.cloudParams[2] = layer.cloudParams[2] = shadow.cloudMarch[1] = wind;
    const float initialTime = 1.0f;
    skyParams.cloudColor[3] = layer.cloudColor[3] = shadow.cloudMarch[0] = initialTime;

    auto dispatch = [&](uint32_t slot) {
        frames.BeginSlot(slot);
        const bool updated = clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, 2);
        sky.Render(frames.GetCommandList(slot), slot, skyParams, updated,
                   clouds.GetLastUpdatedFaceOffset(), clouds.GetLastUpdatedFaceCount());
        frames.EndSlot(slot);
        return updated;
    };

    Require(dispatch(0), "initial staggered-face baseline must render");
    const uint64_t atmoAfterBaseline = sky.GetAtmoDispatchCount();
    StaggeredConvergedSnapshot snap{};
    snap.initialCloud = ReadCube(device, clouds.GetLayerTexture());

    for (uint32_t step = 1; step <= 12; ++step)
    {
        skyParams.cloudColor[3] = layer.cloudColor[3] = shadow.cloudMarch[0] = initialTime + 0.02f * float(step);
        Require(dispatch(step % 2u), "staggered wind frame must render");
        Require(sky.GetAtmoDispatchCount() == atmoAfterBaseline, "cloud drift must not re-dispatch AtmoLut");
        Require(sky.GetLastSkyFaceCount() >= 1u && sky.GetLastSkyFaceCount() <= 2u, "sky pass expected 1..2 faces");
        Require(sky.GetLastSkyFaceCount() == clouds.GetLastUpdatedFaceCount(), "sky face count mismatch");
        Require(sky.GetLastSkyFaceOffset() == clouds.GetLastUpdatedFaceOffset(), "sky face offset mismatch");
    }

    for (uint32_t phase = 0; phase < 2u; ++phase)
    {
        Require(dispatch(phase ^ 1u), "stationary catch-up phase must flush remaining cloud faces");
        Require(sky.GetAtmoDispatchCount() == atmoAfterBaseline, "catch-up must not re-dispatch AtmoLut");
        Require(sky.GetLastSkyFaceCount() == clouds.GetLastUpdatedFaceCount(), "catch-up face count mismatch");
    }
    Require(!dispatch(1), "converged stationary clouds must reuse cached cubemap");
    Require(sky.GetLastSkyFaceCount() == 0u, "converged stationary sky must skip dispatch");
    Require(sky.GetAtmoDispatchCount() == atmoAfterBaseline, "stationary sky must keep AtmoLut cached");

    snap.convergedCloud = ReadCube(device, clouds.GetLayerTexture());
    snap.convergedSkyVis = ReadCube(device, sky.GetCubemapTexture(), 0);
    static constexpr std::array<uint32_t, 3> kMipList = { 0u, 2u, 5u };
    for (size_t m = 0; m < kMipList.size(); ++m)
    {
        snap.convergedEnvMips[m] = ReadCube(device, sky.GetEnvironmentTexture(), kMipList[m]);
    }

    layer.cloudLayer[2] = 1.01f;
    Require(dispatch(0), "reset cloud pass before reference rebuild");
    layer.cloudLayer[2] = 1.0f;
    sky.Invalidate();
    Require(dispatch(1), "reference full rebuild at final timestamp must render");
    Require(sky.GetLastSkyFaceCount() == 6u, "full reference sky rebuild must update all 6 faces");
    VerifyStaggeredConvergedReference(device, clouds, sky, snap);

    const uint64_t atmoBeforeSunShift = sky.GetAtmoDispatchCount();
    skyParams.cloudColor[3] = layer.cloudColor[3] = shadow.cloudMarch[0] = initialTime + 0.26f;
    skyParams.sunDirection[0] = 0.5f;
    skyParams.sunDirection[2] = std::sqrt(0.75f);
    Require(dispatch(0), "sun shift frame must render");
    Require(sky.GetLastSkyFaceCount() == 6u, "sunDirection shift must refresh all 6 sky faces");
    Require(sky.GetAtmoDispatchCount() == atmoBeforeSunShift + 1u, "sunDirection shift must refresh AtmoLut");
}

void CheckTwilightHorizonStarFade(nvrhi::IDevice *device,
                                  qray::rhi::RhiFrameContext &frames,
                                  qray::RhiCloudsPass &clouds,
                                  qray::RhiProceduralSkyPass &sky,
                                  const std::string &probePath)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    const float sunNorm = std::sqrt(1.0f + 0.015f * 0.015f);
    aaa.sunDirection[0] = 1.0f / sunNorm;
    aaa.sunDirection[1] = 0.0f;
    aaa.sunDirection[2] = -0.015f / sunNorm;
    aaa.sunDirection[3] = 1.0f;
    aaa.starParams[0] = 1.0f;
    aaa.starParams[1] = 3.0f;
    aaa.starParams[2] = 2.0f;
    aaa.starParams[3] = 0.0f;

    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);

    qray::ShGlobalUniform uniform{};
    uniform.skyType = SKY_TYPE_PROCEDURAL;
    uniform.skyColorMultiplier = 1.0f;
    uniform.worldUpVector[2] = 1.0f;
    uniform.cloudLayerMotion[1] = aaa.cloudLayer[0];
    uniform.cloudLayerMotion[2] = aaa.cloudLayer[1];
    uniform.view[0] = uniform.view[5] = uniform.view[10] = uniform.view[15] = 1.0f;
    std::memcpy(uniform.viewPrev, uniform.view, sizeof(uniform.view));
    uniform.projection[0] = uniform.projection[5] = uniform.projection[10] = uniform.projection[11] = 1.0f;
    std::memcpy(uniform.projectionPrev, uniform.projection, sizeof(uniform.projection));
    qray::PopulateProceduralSkyCelestialUniform(aaa, SKY_TYPE_PROCEDURAL, false, &uniform);

    const auto result = Probe(device, frames, clouds, sky, uniform, probePath, false);
    std::cout << "Twilight star fade probe: zenithPeak=" << result[20]
              << ", horizonPeak=" << result[21]
              << ", horizonCloudPeak=" << result[22]
              << ", horizonEnvSum=" << result[23] << '\n';
    Require(result[20] > 0.05f, "zenith stars vanished during twilight");
    Require(result[21] == 0.0f, "stars leaked into bright sunset horizon");
    Require(result[22] == 0.0f, "stars leaked onto dark cloud silhouette at bright sunset horizon");
}

void WarmUpSkyPerf(nvrhi::IDevice *device,
                   qray::rhi::RhiFrameContext &frames,
                   qray::RhiProceduralSkyPass &sky,
                   qray::RhiProceduralSkyPass::Params aaa)
{
    const auto start = std::chrono::steady_clock::now();
    do
    {
        frames.BeginSlot(0);
        auto cmd = frames.GetCommandList(0);
        for (uint32_t i = 0; i < 24u; ++i)
        {
            aaa.cloudColor[3] += 0.05f;
            sky.Render(cmd, 0, aaa, true, 0u, qray::RhiProceduralSkyPass::CUBEMAP_FACE_COUNT);
        }
        frames.EndSlot(0);
        device->waitForIdle();
    } while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < 0.25);
}

std::pair<float, float> MeasureSkySeriesMedians(nvrhi::IDevice *device,
                                                qray::rhi::RhiFrameContext &frames,
                                                qray::RhiProceduralSkyPass &sky,
                                                qray::RhiProceduralSkyPass::Params &aaa)
{
    static constexpr uint32_t offsets[3] = { 0u, 2u, 4u };
    static constexpr uint32_t counts[3] = { 2u, 2u, 1u };
    std::array<nvrhi::TimerQueryHandle, 12> fullTimers{};
    std::array<nvrhi::TimerQueryHandle, 12> partialTimers{};
    for (uint32_t i = 0; i < 12u; ++i)
    {
        fullTimers[i] = device->createTimerQuery();
        partialTimers[i] = device->createTimerQuery();
    }

    frames.BeginSlot(0);
    auto cmd = frames.GetCommandList(0);
    for (uint32_t sample = 0; sample < 12u; ++sample)
    {
        aaa.cloudColor[3] += 0.05f;
        cmd->beginTimerQuery(fullTimers[sample]);
        sky.Render(cmd, 0, aaa, true, 0u, qray::RhiProceduralSkyPass::CUBEMAP_FACE_COUNT);
        cmd->endTimerQuery(fullTimers[sample]);

        aaa.cloudColor[3] += 0.05f;
        const uint32_t phase = sample % 3u;
        cmd->beginTimerQuery(partialTimers[sample]);
        sky.Render(cmd, 0, aaa, true, offsets[phase], counts[phase]);
        cmd->endTimerQuery(partialTimers[sample]);
    }
    frames.EndSlot(0);
    device->waitForIdle();

    std::array<float, 12> fullMs{};
    std::array<float, 12> partialMs{};
    for (uint32_t i = 0; i < 12u; ++i)
    {
        fullMs[i] = device->getTimerQueryTime(fullTimers[i]) * 1000.0f;
        partialMs[i] = device->getTimerQueryTime(partialTimers[i]) * 1000.0f;
    }
    std::sort(fullMs.begin(), fullMs.end());
    std::sort(partialMs.begin(), partialMs.end());
    return {fullMs[6], partialMs[6]};
}

void CheckProceduralSkyPerformance(nvrhi::IDevice *device,
                                 qray::rhi::RhiFrameContext &frames,
                                 qray::RhiProceduralSkyPass &sky)
{
    const auto visDesc = sky.GetCubemapTexture()->getDesc();
    const auto envDesc = sky.GetEnvironmentTexture()->getDesc();
    Require(visDesc.width == 1024 && visDesc.height == 1024 && visDesc.mipLevels == 11,
            "procedural sky visible cubemap shape must be 1024x1024x11");
    Require(envDesc.width == 1024 && envDesc.height == 1024 && envDesc.mipLevels == 11,
            "procedural sky environment cubemap shape must be 1024x1024x11");

    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[0] = 0.6f;
    aaa.sunDirection[2] = 0.8f;
    aaa.sunDirection[3] = 1.0f;
    aaa.cloudColor[0] = aaa.cloudColor[1] = aaa.cloudColor[2] = 1.0f;
    aaa.cloudParams[0] = 0.4f;
    aaa.cloudParams[1] = 0.8f;
    aaa.cloudParams[2] = 1.0f;
    aaa.cloudParams[3] = 1.0f;

    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa, true, 0u, qray::RhiProceduralSkyPass::CUBEMAP_FACE_COUNT);
    frames.EndSlot(0);
    device->waitForIdle();
    const uint64_t atmoBase = sky.GetAtmoDispatchCount();

    WarmUpSkyPerf(device, frames, sky, aaa);
    aaa.cloudColor[3] = 10.0f;

    float bestFullMedian = 1e9f;
    float bestPartialMedian = 1e9f;
    for (uint32_t series = 0; series < 3u; ++series)
    {
        const auto [fullMs, partialMs] = MeasureSkySeriesMedians(device, frames, sky, aaa);
        if (series > 0u)
        {
            Require(partialMs < fullMs * 0.55f,
                    "staggered partial-face AAA procedural sky lost 1-2 face speedup");
            bestFullMedian = std::min(bestFullMedian, fullMs);
            bestPartialMedian = std::min(bestPartialMedian, partialMs);
        }
    }
    Require(sky.GetAtmoDispatchCount() == atmoBase, "cloud timing loop must not re-dispatch AtmoLut");

    std::cout << "Procedural sky GPU median (animated AAA): full6=" << bestFullMedian
              << " ms, partial=" << bestPartialMedian << " ms\n";
    Require(bestFullMedian < 0.80f,
            "full 6-face AAA procedural sky exceeded 0.80 ms GPU budget: " + std::to_string(bestFullMedian));
    Require(bestPartialMedian < 0.35f,
            "staggered partial-face AAA procedural sky exceeded 0.35 ms GPU budget: " + std::to_string(bestPartialMedian));
}

void CheckCloudWeather2DLutStats(nvrhi::IDevice *device, qray::RhiCloudsPass &clouds)
{
    auto *weatherTex = clouds.GetWeatherTexture();
    Require(weatherTex != nullptr, "cloud 2D weather map texture missing");
    const auto wDesc = weatherTex->getDesc();
    Require(wDesc.width == 512 && wDesc.height == 512, "weather map must be 512x512");

    nvrhi::TextureDesc stDesc;
    stDesc.dimension = nvrhi::TextureDimension::Texture2D;
    stDesc.format = nvrhi::Format::RGBA8_UNORM;
    stDesc.width = 512;
    stDesc.height = 512;
    stDesc.mipLevels = 1;
    stDesc.isUAV = false;
    stDesc.isRenderTarget = false;
    stDesc.keepInitialState = false;
    auto st = device->createStagingTexture(stDesc, nvrhi::CpuAccessMode::Read);
    Require(st != nullptr, "create weather readback");

    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(st, nvrhi::TextureSlice(), weatherTex, nvrhi::TextureSlice().setSize(512u, 512u, 1u));
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();

    size_t pitch = 0;
    const auto *p = static_cast<const uint8_t *>(
        device->mapStagingTexture(st, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(p != nullptr, "map weather readback");

    double sumR = 0.0, sumSqR = 0.0, seamX = 0.0, seamY = 0.0;
    double minR = 1.0, maxR = 0.0;
    for (uint32_t y = 0; y < 512; ++y)
    {
        for (uint32_t x = 0; x < 512; ++x)
        {
            const double r = double(p[y * pitch + x * 4 + 0]) / 255.0;
            sumR += r;
            sumSqR += r * r;
            minR = std::min(minR, r);
            maxR = std::max(maxR, r);
        }
        const double rLeft = double(p[y * pitch + 0]) / 255.0;
        const double rRight = double(p[y * pitch + 511 * 4]) / 255.0;
        seamX += std::abs(rLeft - rRight);
    }
    for (uint32_t x = 0; x < 512; ++x)
    {
        const double rTop = double(p[0 * pitch + x * 4]) / 255.0;
        const double rBot = double(p[511 * pitch + x * 4]) / 255.0;
        seamY += std::abs(rTop - rBot);
    }
    device->unmapStagingTexture(st);

    const double n = 512.0 * 512.0;
    const double meanR = sumR / n;
    const double stdR = std::sqrt(std::max(sumSqR / n - meanR * meanR, 0.0));
    seamX /= 512.0;
    seamY /= 512.0;
    std::cout << "2D cloud weather LUT stats: mean=" << meanR << ", std=" << stdR
              << ", range=[" << minR << ", " << maxR << "], seam=(" << seamX << ", " << seamY << ")\n";
    Require(stdR > 0.10 && minR < 0.15 && maxR > 0.85, "weather map lacks macro island contrast");
    Require(seamX < 0.05 && seamY < 0.05, "weather map has non-periodic wrap seam");
}

void CheckCloudNoise3DLutStats(nvrhi::IDevice *device, qray::RhiCloudsPass &clouds)
{
    Require(clouds.GetNoiseBakeCount() == 1u, "3D cloud noise must bake exactly once at init");
    auto *shapeTex = clouds.GetShapeNoiseTexture();
    auto *detailTex = clouds.GetDetailNoiseTexture();
    Require(shapeTex != nullptr && detailTex != nullptr && clouds.GetNoiseSampler() != nullptr,
            "cloud 3D noise textures missing");
    const auto shapeDesc = shapeTex->getDesc();
    const auto detailDesc = detailTex->getDesc();
    Require(shapeDesc.width == 128 && shapeDesc.height == 128 && shapeDesc.depth == 128,
            "shape noise must be 128^3");
    Require(detailDesc.width == 64 && detailDesc.height == 64 && detailDesc.depth == 64,
            "detail noise must be 64^3");
    CheckCloudWeather2DLutStats(device, clouds);

    nvrhi::TextureDesc stDesc;
    stDesc.dimension = nvrhi::TextureDimension::Texture2D;
    stDesc.format = nvrhi::Format::RGBA8_UNORM;
    stDesc.width = 128;
    stDesc.height = 128;
    stDesc.mipLevels = 1;
    stDesc.isUAV = false;
    stDesc.isRenderTarget = false;
    stDesc.keepInitialState = false;
    auto st0 = device->createStagingTexture(stDesc, nvrhi::CpuAccessMode::Read);
    auto stLast = device->createStagingTexture(stDesc, nvrhi::CpuAccessMode::Read);
    Require(st0 != nullptr && stLast != nullptr, "create 3D slice readback");

    auto cmd = device->createCommandList();
    cmd->open();
    cmd->copyTexture(st0, nvrhi::TextureSlice(), shapeTex,
                     nvrhi::TextureSlice().setOrigin(0u, 0u, 0u).setSize(128u, 128u, 1u));
    cmd->copyTexture(stLast, nvrhi::TextureSlice(), shapeTex,
                     nvrhi::TextureSlice().setOrigin(0u, 0u, 127u).setSize(128u, 128u, 1u));
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();

    size_t pitch0 = 0;
    size_t pitch127 = 0;
    const auto *p0 = static_cast<const uint8_t *>(device->mapStagingTexture(
        st0, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch0));
    const auto *p127 = static_cast<const uint8_t *>(device->mapStagingTexture(
        stLast, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch127));
    Require(p0 != nullptr && p127 != nullptr, "map 3D slice readback");

    double sumR = 0.0;
    double sumSqR = 0.0;
    double seamDiffSum = 0.0;
    for (uint32_t y = 0; y < 128; ++y)
    {
        for (uint32_t x = 0; x < 128; ++x)
        {
            const double r0 = double(p0[y * pitch0 + x * 4 + 0]) / 255.0;
            const double rLast = double(p127[y * pitch127 + x * 4 + 0]) / 255.0;
            sumR += r0;
            sumSqR += r0 * r0;
            seamDiffSum += std::abs(r0 - rLast);
        }
    }
    device->unmapStagingTexture(st0);
    device->unmapStagingTexture(stLast);
    const double n = 128.0 * 128.0;
    const double meanR = sumR / n;
    const double stdR = std::sqrt(std::max(sumSqR / n - meanR * meanR, 0.0));
    const double meanSeam = seamDiffSum / n;
    std::cout << "3D cloud shape LUT stats: mean=" << meanR << ", std=" << stdR
              << ", periodicZSeam=" << meanSeam << '\n';
    Require(meanR > 0.30 && meanR < 0.70, "shape noise mean drifted out of [0.30, 0.70]");
    Require(stdR > 0.05, "shape noise contrast too flat");
    Require(meanSeam < 0.12, "shape noise z-seam is discontinuous across period wrap");
}

struct Quality2PerfInputs
{
    qray::RhiCloudsPass::LayerParams layer{};
    qray::RhiCloudsPass::ShadowParams shadow{};
};

Quality2PerfInputs MakeQuality2PerfInputs()
{
    Quality2PerfInputs out{};
    out.layer.sunDirection[0] = 0.3f;
    out.layer.sunDirection[1] = 0.4f;
    out.layer.sunDirection[2] = std::sqrt(0.75f);
    out.layer.sunDirection[3] = 1.0f;
    out.layer.skyColor[0] = 0.5f;
    out.layer.skyColor[1] = 0.65f;
    out.layer.skyColor[2] = 0.85f;
    out.layer.skyColor[3] = 1.0f;
    out.layer.skyParams[0] = out.layer.skyParams[1] = 1.0f;
    out.layer.cloudColor[0] = out.layer.cloudColor[1] = out.layer.cloudColor[2] = 1.0f;
    out.layer.cloudParams[0] = 0.4f;
    out.layer.cloudParams[1] = 0.8f;
    out.layer.cloudParams[2] = 1.0f;
    out.layer.cloudParams[3] = 1.0f;
    out.layer.sunTint[0] = out.layer.sunTint[1] = out.layer.sunTint[2] = 1.0f;
    out.layer.sunTint[3] = 1.0f;
    out.layer.atmosphereParams[0] = out.layer.atmosphereParams[1] = out.layer.atmosphereParams[2] = 1.0f;
    out.layer.cloudLayer[0] = 3500.0f;
    out.layer.cloudLayer[1] = 2250.0f;
    out.layer.cloudLayer[2] = out.layer.cloudLayer[3] = 1.0f;
    out.layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(2));
    out.layer.cloudMarch[2] = 0.35f;
    out.layer.cloudMarch[3] = 0.75f;
    qray::RhiProceduralSkyPass::Params tmpP{};
    FillBasis(tmpP);
    std::memcpy(out.layer.faceBasis, tmpP.faceBasis, sizeof(tmpP.faceBasis));

    std::memcpy(out.shadow.sunDirection, out.layer.sunDirection, sizeof(out.shadow.sunDirection));
    out.shadow.sunDirection[3] = out.layer.cloudLayer[0];
    out.shadow.cloudLayer[0] = out.layer.cloudLayer[1];
    out.shadow.cloudLayer[1] = out.layer.cloudParams[0];
    out.shadow.cloudLayer[2] = out.layer.cloudParams[1];
    out.shadow.cloudLayer[3] = out.layer.cloudMarch[2];
    out.shadow.cloudMarch[1] = out.layer.cloudParams[2];
    return out;
}

void WarmUpCloudQuality2(nvrhi::IDevice *device,
                         qray::rhi::RhiFrameContext &frames,
                         qray::RhiCloudsPass &clouds,
                         Quality2PerfInputs inputs)
{
    inputs.layer.cloudColor[3] = inputs.shadow.cloudMarch[0] = 5.0f;
    const auto start = std::chrono::steady_clock::now();
    do
    {
        frames.BeginSlot(0);
        auto cl = frames.GetCommandList(0);
        for (uint32_t sample = 0; sample < 12u; ++sample)
        {
            inputs.layer.cloudColor[3] += 0.02f;
            inputs.shadow.cloudMarch[0] = inputs.layer.cloudColor[3];
            Require(clouds.Render(cl, 0, inputs.layer, inputs.shadow, 2),
                    "quality-2 LUT warmup frame must render");
        }
        frames.EndSlot(0);
        device->waitForIdle();
    } while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < 0.25);
}

struct CloudPerfSeries
{
    float fullSixMs = 0.0f;
    float medianMs = 0.0f;
    float minMs = 0.0f;
};

CloudPerfSeries MeasureCloudQuality2Series(nvrhi::IDevice *device,
                                             qray::rhi::RhiFrameContext &frames,
                                             qray::RhiCloudsPass &clouds,
                                             Quality2PerfInputs inputs,
                                             uint32_t seriesIdx)
{
    inputs.layer.cloudParams[0] = 0.37f + 0.02f * float(seriesIdx);
    inputs.shadow.cloudLayer[1] = inputs.layer.cloudParams[0];
    inputs.layer.cloudColor[3] = inputs.shadow.cloudMarch[0] = 20.0f * float(seriesIdx + 1u);

    auto fullTimer = device->createTimerQuery();
    std::array<nvrhi::TimerQueryHandle, 12> queries{};
    for (auto &q : queries)
    {
        q = device->createTimerQuery();
    }
    frames.BeginSlot(0);
    auto cl = frames.GetCommandList(0);
    cl->beginTimerQuery(fullTimer);
    Require(clouds.Render(cl, 0, inputs.layer, inputs.shadow, 2),
            "quality-2 LUT full rebuild must render");
    cl->endTimerQuery(fullTimer);
    for (uint32_t sample = 0; sample < 12u; ++sample)
    {
        inputs.layer.cloudColor[3] = inputs.shadow.cloudMarch[0] =
            20.0f * float(seriesIdx + 1u) + float(sample + 1u) * 0.02f;
        cl->beginTimerQuery(queries[sample]);
        Require(clouds.Render(cl, 0, inputs.layer, inputs.shadow, 2),
                "quality-2 LUT timing frame must render");
        cl->endTimerQuery(queries[sample]);
    }
    frames.EndSlot(0);
    device->waitForIdle();

    std::array<float, 12> timings{};
    for (size_t i = 0; i < timings.size(); ++i)
    {
        timings[i] = device->getTimerQueryTime(queries[i]) * 1000.0f;
    }
    std::sort(timings.begin(), timings.end());
    return {device->getTimerQueryTime(fullTimer) * 1000.0f, timings[6], timings.front()};
}

void CheckCloudQuality2SustainedPerf(nvrhi::IDevice *device,
                                     qray::rhi::RhiFrameContext &frames,
                                     qray::RhiCloudsPass &clouds)
{
    const Quality2PerfInputs base = MakeQuality2PerfInputs();
    const uint64_t noiseBakes = clouds.GetNoiseBakeCount();
    WarmUpCloudQuality2(device, frames, clouds, base);

    float bestMedianMs = 1e9f;
    float bestMinMs = 1e9f;
    float bestFullMs = 1e9f;
    for (uint32_t series = 0; series < 3u; ++series)
    {
        const CloudPerfSeries s = MeasureCloudQuality2Series(device, frames, clouds, base, series);
        if (series > 0u)
        {
            Require(s.medianMs < s.fullSixMs * 0.55f,
                    "quality-2 staggered clouds lost 1-2 face speedup over 6-face rebuild");
            bestMedianMs = std::min(bestMedianMs, s.medianMs);
            bestMinMs = std::min(bestMinMs, s.minMs);
            bestFullMs = std::min(bestFullMs, s.fullSixMs);
        }
    }
    Require(clouds.GetNoiseBakeCount() == noiseBakes, "quality-2 cloud loop must not re-bake 3D LUTs");
    std::cout << "Cloud GPU median, quality 2 (1024^2 3D LUT, sustained): " << bestMedianMs
              << " ms (min=" << bestMinMs << ", full6=" << bestFullMs << ")\n";
    Require(bestMedianMs < 2.40f && bestMinMs < 1.50f,
            "quality-2 volumetric clouds regressed above GPU budget: " + std::to_string(bestMedianMs));
}

void CheckCloudNoise3DLutAndPerf(nvrhi::IDevice *device,
                                 qray::rhi::RhiFrameContext &frames,
                                 qray::RhiCloudsPass &clouds,
                                 bool skipPerf)
{
    CheckCloudNoise3DLutStats(device, clouds);
    if (!skipPerf)
    {
        CheckCloudQuality2SustainedPerf(device, frames, clouds);
    }
}

void CheckCirrusLayer(nvrhi::IDevice *device,
                      qray::rhi::RhiFrameContext &frames,
                      qray::RhiProceduralSkyPass &sky)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[0] = 0.55f;
    aaa.sunDirection[2] = 0.835f;
    aaa.sunDirection[3] = 1.0f;
    sky.SetCosmicParams({});
    sky.Invalidate();

    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    const auto clearVis = ReadCube(device, sky.GetCubemapTexture(), 0, 32);

    qray::RhiProceduralSkyPass::CosmicParams cp{};
    cp.cirrusParams[0] = 1.0f;
    cp.cirrusParams[1] = 0.20f;
    cp.cirrusParams[2] = 0.85f;
    cp.cirrusParams[3] = 9000.0f;
    cp.cirrusMotion[0] = 1.0f;
    cp.cirrusMotion[1] = 2.0f;
    sky.SetCosmicParams(cp);

    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, aaa);
    frames.EndSlot(1);
    const auto cirrusVis = ReadCube(device, sky.GetCubemapTexture(), 0, 32);
    const size_t faceStride = size_t(32) * 32 * 4u;
    double clearSum = 0.0;
    double cirrusSum = 0.0;
    double nadirDiff = 0.0;
    for (size_t p = 0; p < 32u * 32u; ++p)
    {
        const size_t topIdx = 4u * faceStride + p * 4u;
        const size_t botIdx = 5u * faceStride + p * 4u;
        clearSum += clearVis[topIdx] + clearVis[topIdx + 1] + clearVis[topIdx + 2];
        cirrusSum += cirrusVis[topIdx] + cirrusVis[topIdx + 1] + cirrusVis[topIdx + 2];
        nadirDiff = std::max(nadirDiff, double(std::abs(cirrusVis[botIdx] - clearVis[botIdx])));
    }
    std::cout << "Cirrus zenith energy: before=" << clearSum / (32.0 * 32.0)
              << ", after=" << cirrusSum / (32.0 * 32.0) << ", nadirDiff=" << nadirDiff << '\n';
    Require(cirrusSum > clearSum + 1.0, "cirrus layer did not add visible upper-hemisphere clouds");
    Require(nadirDiff < 1e-4, "cirrus leaked below horizon");

    cp.cirrusMotion[1] = 2.5f;
    sky.SetCosmicParams(cp);
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    Require(sky.GetLastSkyFaceCount() >= 1u && sky.GetLastSkyFaceCount() <= 2u,
            "animated cirrus without volumetric clouds must use partial face updates");
    sky.SetCosmicParams({});
}

void CheckCosmicBackdropCacheAndGi(nvrhi::IDevice *device,
                                    qray::rhi::RhiFrameContext &frames,
                                    qray::RhiProceduralSkyPass &sky)
{
    qray::RhiProceduralSkyPass::Params aaa = MakeAaaBaseParams();
    aaa.sunDirection[2] = -0.35f;
    aaa.sunDirection[0] = std::sqrt(1.0f - 0.35f * 0.35f);
    aaa.sunDirection[3] = 0.0f;

    qray::RhiProceduralSkyPass::CosmicParams cp{};
    cp.cosmicConfig[0] = float(QR_COSMIC_SKY_STYLE_NEBULA_RIFT);
    cp.cosmicConfig[1] = 1.4f;
    cp.cosmicConfig[2] = 3.0f;
    cp.cosmicConfig[3] = 1.0f;
    cp.cosmicPrimary[0] = 0.18f;
    cp.cosmicPrimary[1] = 0.78f;
    cp.cosmicPrimary[2] = 0.95f;
    cp.cosmicPrimary[3] = 1.0f;
    cp.cosmicSecondary[0] = 0.92f;
    cp.cosmicSecondary[1] = 0.24f;
    cp.cosmicSecondary[2] = 0.58f;
    cp.cosmicSecondary[3] = 1.0f;

    sky.Invalidate();
    const uint64_t baseCosmicDispatches = sky.GetCosmicDispatchCount();
    sky.SetCosmicParams(cp);
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, aaa);
    frames.EndSlot(0);
    Require(sky.GetCosmicDispatchCount() == baseCosmicDispatches + 1u,
            "first cosmic frame must bake backdrop once");

    // Moving sun/planet/time must NOT trigger a cosmic backdrop re-bake.
    aaa.sunDirection[0] = 0.6f;
    aaa.sunDirection[2] = 0.8f;
    aaa.sunDirection[3] = 1.0f;
    cp.cirrusMotion[3] = 1.0f;
    cp.planetDirRadius[0][0] = 0.0f;
    cp.planetDirRadius[0][1] = 0.0f;
    cp.planetDirRadius[0][2] = 1.0f;
    cp.planetDirRadius[0][3] = 0.20f;
    cp.planetAlbedoSeed[0][0] = 0.9f;
    cp.planetAlbedoSeed[0][1] = 0.75f;
    cp.planetAlbedoSeed[0][2] = 0.55f;
    cp.planetMeta[0][0] = 1.0f;
    sky.SetCosmicParams(cp);
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, aaa);
    frames.EndSlot(1);
    Require(sky.GetCosmicDispatchCount() == baseCosmicDispatches + 1u,
            "sun/planet changes must NOT re-bake cosmic cubemap");

    const auto envMip6 = ReadCube(device, sky.GetEnvironmentTexture(), 6);
    float maxLuma = 0.0f;
    float maxChroma = 0.0f;
    for (size_t i = 0; i < envMip6.size(); i += 4)
    {
        const float r = envMip6[i];
        const float g = envMip6[i + 1];
        const float b = envMip6[i + 2];
        Require(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "non-finite cosmic GI mip");
        maxLuma = std::max(maxLuma, 0.2126f * r + 0.7152f * g + 0.0722f * b);
        maxChroma = std::max(maxChroma, std::max(std::abs(r - g), std::abs(r - b)));
    }
    std::cout << "Cosmic env mip 6 GI check: maxLuma=" << maxLuma << ", maxChroma=" << maxChroma << '\n';
    Require(maxLuma > 0.05f && maxChroma > 0.02f, "cosmic backdrop must provide colored diffuse GI bounce");
    sky.SetCosmicParams({});
}

void CheckAnalyticPlanetsAndRingsProbe(nvrhi::IDevice *device,
                                       qray::rhi::RhiFrameContext &frames,
                                       qray::RhiCloudsPass &clouds,
                                       qray::RhiProceduralSkyPass &sky,
                                       const std::string &probePath)
{
    qray::ShGlobalUniform uniform{};
    uniform.skyType = SKY_TYPE_PROCEDURAL;
    uniform.skyColorMultiplier = 1.0f;
    uniform.worldUpVector[2] = 1.0f;
    uniform.view[0] = uniform.view[5] = uniform.view[10] = uniform.view[15] = 1.0f;
    std::memcpy(uniform.viewPrev, uniform.view, sizeof(uniform.view));
    uniform.projection[0] = uniform.projection[5] = uniform.projection[10] = uniform.projection[11] = 1.0f;
    std::memcpy(uniform.projectionPrev, uniform.projection, sizeof(uniform.projection));
    const auto result = Probe(device, frames, clouds, sky, uniform, probePath, false);
    std::cout << "Planet/ring probe: litLuma=" << result[24] << ", alpha=" << result[25]
              << ", volcanicNightRed=" << result[26] << ", starNebulaVis=" << result[27]
              << ", ringLit=" << result[28] << ", ringShadowed=" << result[29]
              << ", ringBand=" << result[30] << ", cassiniGap=" << result[31] << '\n';
    Require(result[24] > 0.25f && result[25] > 0.99f, "lit analytic planet disc failed");
    Require(result[26] > 0.15f, "volcanic night-side fissures failed to emit HDR lava glow");
    Require(result[27] > 0.95f, "atmoStarSuppress=0 failed to keep 4K stars visible in bright nebula");
    Require(result[28] > 0.20f && result[29] < 0.05f, "planet shadow on tilted rings failed");
    Require(result[30] > 0.30f && result[31] < 0.15f && result[30] > result[31] * 3.0f,
            "Cassini ring division contrast failed");
}

struct CloudCoverageMetrics
{
    double coveredFraction = 0.0;
    double coherence = 0.0;
    size_t coveredCount = 0;
};

float CubemapTexelDirZ(uint32_t f, uint32_t x, uint32_t y, uint32_t side, const float faceBasis[18][4])
{
    const float ndcX = (float(x) + 0.5f) / float(side) * 2.0f - 1.0f;
    const float ndcY = (float(y) + 0.5f) / float(side) * 2.0f - 1.0f;
    const float *right = faceBasis[f * 3u + 0u];
    const float *up = faceBasis[f * 3u + 1u];
    const float *fwd = faceBasis[f * 3u + 2u];
    const float dx = ndcX * right[0] + (-ndcY) * up[0] + fwd[0];
    const float dy = ndcX * right[1] + (-ndcY) * up[1] + fwd[1];
    const float dz = ndcX * right[2] + (-ndcY) * up[2] + fwd[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    return len > 1e-6f ? (dz / len) : 0.0f;
}

bool IsUpperInteriorTexel(const std::vector<uint8_t> &upperMask, uint32_t x, uint32_t y, uint32_t side)
{
    if (x == 0u || x + 1u >= side || y == 0u || y + 1u >= side)
    {
        return false;
    }
    return upperMask[size_t(y) * side + (x - 1u)] != 0u &&
           upperMask[size_t(y) * side + (x + 1u)] != 0u &&
           upperMask[size_t(y - 1u) * side + x] != 0u &&
           upperMask[size_t(y + 1u) * side + x] != 0u;
}

size_t CountCoveredNeighbors(const std::vector<float> &cube, size_t row, uint32_t x, uint32_t side)
{
    const size_t offsets[4] = {
        row + size_t(x - 1u) * 4u + 3u,
        row + size_t(x + 1u) * 4u + 3u,
        row - size_t(side) * 4u + size_t(x) * 4u + 3u,
        row + size_t(side) * 4u + size_t(x) * 4u + 3u,
    };
    size_t matches = 0u;
    for (size_t off : offsets)
    {
        if (cube[off] < 0.95f)
        {
            ++matches;
        }
    }
    return matches;
}

CloudCoverageMetrics MeasureUpperCloudMetrics(const std::vector<float> &cube, uint32_t side,
                                              const float faceBasis[18][4])
{
    const size_t faceStride = size_t(side) * side * 4u;
    size_t totalTexels = 0;
    size_t covered = 0;
    size_t interiorCovered = 0;
    size_t neighborMatches = 0;
    std::vector<uint8_t> upperMask(size_t(side) * side, 0u);

    for (uint32_t f = 0; f < 6u; ++f)
    {
        for (uint32_t y = 0; y < side; ++y)
        {
            for (uint32_t x = 0; x < side; ++x)
            {
                upperMask[size_t(y) * side + x] =
                    CubemapTexelDirZ(f, x, y, side, faceBasis) > 0.05f ? 1u : 0u;
            }
        }

        for (uint32_t y = 0; y < side; ++y)
        {
            for (uint32_t x = 0; x < side; ++x)
            {
                if (upperMask[size_t(y) * side + x] == 0u)
                {
                    continue;
                }
                ++totalTexels;
                const size_t idx = f * faceStride + (size_t(y) * side + x) * 4u + 3u;
                if (cube[idx] < 0.90f)
                {
                    ++covered;
                    if (IsUpperInteriorTexel(upperMask, x, y, side))
                    {
                        ++interiorCovered;
                        const size_t row = f * faceStride + size_t(y) * side * 4u;
                        neighborMatches += CountCoveredNeighbors(cube, row, x, side);
                    }
                }
            }
        }
    }

    CloudCoverageMetrics out;
    out.coveredCount = covered;
    out.coveredFraction = double(covered) / double(std::max<size_t>(totalTexels, 1u));
    out.coherence = interiorCovered > 0u
        ? double(neighborMatches) / (4.0 * double(interiorCovered))
        : 1.0;
    return out;
}

double MeasureCloudSilhouetteGradient(const std::vector<float> &cube, uint32_t side,
                                      const float faceBasis[18][4])
{
    const size_t faceStride = size_t(side) * side * 4u;
    double gradSum = 0.0;
    size_t edgeSamples = 0;
    for (uint32_t f = 0; f < 6u; ++f)
    {
        for (uint32_t y = 1u; y + 1u < side; ++y)
        {
            for (uint32_t x = 1u; x + 1u < side; ++x)
            {
                const float dirZ = CubemapTexelDirZ(f, x, y, side, faceBasis);
                if (dirZ <= 0.08f || dirZ >= 0.75f)
                {
                    continue;
                }
                const size_t idx = f * faceStride + (size_t(y) * side + x) * 4u + 3u;
                const float a = cube[idx];
                if (a > 0.05f && a < 0.95f)
                {
                    const float dx = std::abs(cube[idx + 4u] - a);
                    const float dy = std::abs(cube[idx + size_t(side) * 4u] - a);
                    gradSum += 0.5 * double(dx + dy);
                    ++edgeSamples;
                }
            }
        }
    }
    return edgeSamples > 0u ? (gradSum / double(edgeSamples)) : 0.0;
}

void DumpScenarioCapture(nvrhi::IDevice *device,
                         qray::RhiProceduralSkyPass &sky,
                         const std::string &captureDir,
                         const std::string &fileName)
{
    if (captureDir.empty())
    {
        return;
    }
    std::filesystem::create_directories(captureDir);
    const auto image = ReadCube(device, sky.GetCubemapTexture());
    std::ofstream out(captureDir + "/" + fileName, std::ios::binary);
    out.write(reinterpret_cast<const char *>(image.data()), image.size() * sizeof(float));
    Require(bool(out), "write scenario sky capture " + fileName);
}

struct DeepGalaxiesQualityMetrics
{
    double meanEdgeDiff = 0.0;
    double meanInteriorDiff = 0.0;
    double maxInteriorDiff = 0.0;
    double maxEdgeDiff = 0.0;
    double maxExcessEdgeJump = 0.0;
    double maxFaintHaloStep = 0.0;
    double minFaceMean = 0.0;
    double maxFaceMean = 0.0;
    double minFacePeak = 0.0;
    double medianLuma = 0.0;
    double p90Luma = 0.0;
    double maxLuma = 0.0;
};

void SampleCubeFaceDirection(uint32_t f, float xPlusHalf, float yPlusHalf,
                             uint32_t side, const float faceBasis[18][4],
                             float outDir[3])
{
    const float ndcX = xPlusHalf / float(side) * 2.0f - 1.0f;
    const float ndcY = yPlusHalf / float(side) * 2.0f - 1.0f;
    const float *r = faceBasis[f * 3u + 0u];
    const float *u = faceBasis[f * 3u + 1u];
    const float *fwd = faceBasis[f * 3u + 2u];
    const float dx = ndcX * r[0] + (-ndcY) * u[0] + fwd[0];
    const float dy = ndcX * r[1] + (-ndcY) * u[1] + fwd[1];
    const float dz = ndcX * r[2] + (-ndcY) * u[2] + fwd[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float inv = len > 1e-6f ? (1.0f / len) : 1.0f;
    outDir[0] = dx * inv;
    outDir[1] = dy * inv;
    outDir[2] = dz * inv;
}

std::array<uint32_t, 3> ProjectDirToCubeTexel(const float dir[3], uint32_t side,
                                              const float faceBasis[18][4])
{
    uint32_t bestFace = 0u;
    float bestDot = -2.0f;
    for (uint32_t f = 0u; f < 6u; ++f)
    {
        const float *fwd = faceBasis[f * 3u + 2u];
        const float d = dir[0] * fwd[0] + dir[1] * fwd[1] + dir[2] * fwd[2];
        if (d > bestDot)
        {
            bestDot = d;
            bestFace = f;
        }
    }
    const float *r = faceBasis[bestFace * 3u + 0u];
    const float *u = faceBasis[bestFace * 3u + 1u];
    const float invFwd = 1.0f / std::max(bestDot, 1e-5f);
    const float ndcX = (dir[0] * r[0] + dir[1] * r[1] + dir[2] * r[2]) * invFwd;
    const float ndcY = -(dir[0] * u[0] + dir[1] * u[1] + dir[2] * u[2]) * invFwd;
    const int ix = std::clamp(int(std::floor((ndcX * 0.5f + 0.5f) * float(side))), 0, int(side) - 1);
    const int iy = std::clamp(int(std::floor((ndcY * 0.5f + 0.5f) * float(side))), 0, int(side) - 1);
    return { bestFace, uint32_t(ix), uint32_t(iy) };
}

double CubeTexelLuma(const std::vector<float> &cube, size_t idx)
{
    return 0.2126 * double(cube[idx]) + 0.7152 * double(cube[idx + 1u]) +
           0.0722 * double(cube[idx + 2u]);
}

double CubeRgbDiff(const std::vector<float> &cube, size_t idxA, size_t idxB)
{
    const double dr = std::abs(double(cube[idxA]) - double(cube[idxB]));
    const double dg = std::abs(double(cube[idxA + 1u]) - double(cube[idxB + 1u]));
    const double db = std::abs(double(cube[idxA + 2u]) - double(cube[idxB + 2u]));
    return std::max(dr, std::max(dg, db));
}

double MaxNeighborhoodLuma5x5(const std::vector<float> &cube, size_t faceOffset,
                              uint32_t x, uint32_t y, uint32_t side)
{
    double peak = 0.0;
    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            const size_t nIdx = faceOffset +
                (size_t(int(y) + dy) * side + size_t(int(x) + dx)) * 4u;
            peak = std::max(peak, CubeTexelLuma(cube, nIdx));
        }
    }
    return peak;
}

uint32_t InwardCubeCoord(uint32_t coord, uint32_t side)
{
    if (coord == 0u)
    {
        return 1u;
    }
    if (coord + 1u >= side)
    {
        return side - 2u;
    }
    return coord;
}

struct CubeBorderStep
{
    uint32_t x = 0u;
    uint32_t y = 0u;
    uint32_t inX = 0u;
    uint32_t inY = 0u;
    float ox = 0.0f;
    float oy = 0.0f;
};

CubeBorderStep MakeCubeBorderStep(uint32_t border, uint32_t t, uint32_t side)
{
    const float ft = float(t) + 0.5f;
    const float fside = float(side) + 0.5f;
    switch (border)
    {
    case 0u: return { 0u, t, 1u, t, -0.5f, ft };
    case 1u: return { side - 1u, t, side - 2u, t, fside, ft };
    case 2u: return { t, 0u, t, 1u, ft, -0.5f };
    default: return { t, side - 1u, t, side - 2u, ft, fside };
    }
}

void AccumulateDeepGalaxiesEdgeStats(const std::vector<float> &cube, uint32_t side,
                                     const float faceBasis[18][4],
                                     DeepGalaxiesQualityMetrics &out)
{
    const size_t faceStride = size_t(side) * side * 4u;
    double edgeSum = 0.0;
    size_t edgeCount = 0u;

    for (uint32_t f = 0u; f < 6u; ++f)
    {
        for (uint32_t b = 0u; b < 4u; ++b)
        {
            for (uint32_t t = 0u; t < side; ++t)
            {
                const CubeBorderStep step = MakeCubeBorderStep(b, t, side);
                float outDir[3];
                SampleCubeFaceDirection(f, step.ox, step.oy, side, faceBasis, outDir);
                const auto adj = ProjectDirToCubeTexel(outDir, side, faceBasis);
                const size_t idx = size_t(f) * faceStride + (size_t(step.y) * side + step.x) * 4u;
                const size_t idxIn = size_t(f) * faceStride + (size_t(step.inY) * side + step.inX) * 4u;
                const size_t idxAdj = size_t(adj[0]) * faceStride +
                    (size_t(adj[2]) * side + adj[1]) * 4u;
                const size_t idxAdjIn = size_t(adj[0]) * faceStride +
                    (size_t(InwardCubeCoord(adj[2], side)) * side + InwardCubeCoord(adj[1], side)) * 4u;

                const double diff = CubeRgbDiff(cube, idx, idxAdj);
                const double localGrad = std::max(CubeRgbDiff(cube, idx, idxIn),
                                                  CubeRgbDiff(cube, idxAdj, idxAdjIn));
                edgeSum += diff;
                ++edgeCount;
                out.maxEdgeDiff = std::max(out.maxEdgeDiff, diff);
                out.maxExcessEdgeJump = std::max(
                    out.maxExcessEdgeJump, std::max(0.0, diff - localGrad * 2.2 - 0.04));
            }
        }
    }
    out.meanEdgeDiff = edgeSum / double(std::max<size_t>(edgeCount, 1u));
}

struct DeepGalaxiesScanAccum
{
    double intSum = 0.0;
    size_t intCount = 0u;
    std::vector<float> lumaSamples;
};

void AccumulateDeepGalaxiesFaceStats(const std::vector<float> &cube, uint32_t f, uint32_t side,
                                     DeepGalaxiesQualityMetrics &out, DeepGalaxiesScanAccum &acc)
{
    const size_t faceOffset = size_t(f) * size_t(side) * side * 4u;
    double faceSum = 0.0;
    double facePeak = 0.0;

    for (uint32_t y = 0u; y < side; ++y)
    {
        for (uint32_t x = 0u; x < side; ++x)
        {
            const size_t idx = faceOffset + (size_t(y) * side + x) * 4u;
            const bool finite = std::isfinite(cube[idx]) && std::isfinite(cube[idx + 1u]) &&
                                std::isfinite(cube[idx + 2u]);
            Require(finite, "non-finite deep galaxies texel");

            const double luma = CubeTexelLuma(cube, idx);
            faceSum += luma;
            facePeak = std::max(facePeak, luma);
            out.maxLuma = std::max(out.maxLuma, luma);
            if (((x | y) & 1u) == 0u)
            {
                acc.lumaSamples.push_back(float(luma));
            }
            if (x + 1u < side)
            {
                const double d = CubeRgbDiff(cube, idx, idx + 4u);
                acc.intSum += d;
                out.maxInteriorDiff = std::max(out.maxInteriorDiff, d);
                ++acc.intCount;
            }
            if (y + 1u < side)
            {
                const double d = CubeRgbDiff(cube, idx, idx + size_t(side) * 4u);
                acc.intSum += d;
                out.maxInteriorDiff = std::max(out.maxInteriorDiff, d);
                ++acc.intCount;
            }
            const bool interior = x >= 2u && x + 2u < side && y >= 2u && y + 2u < side;
            if (interior && MaxNeighborhoodLuma5x5(cube, faceOffset, x, y, side) < 0.025)
            {
                const double sx = std::abs(luma - CubeTexelLuma(cube, idx + 4u));
                const double sy = std::abs(luma - CubeTexelLuma(cube, idx + size_t(side) * 4u));
                out.maxFaintHaloStep = std::max(out.maxFaintHaloStep, std::max(sx, sy));
            }
        }
    }

    const double faceMean = faceSum / double(size_t(side) * side);
    out.minFaceMean = std::min(out.minFaceMean, faceMean);
    out.maxFaceMean = std::max(out.maxFaceMean, faceMean);
    out.minFacePeak = std::min(out.minFacePeak, facePeak);
}

DeepGalaxiesQualityMetrics MeasureDeepGalaxiesQuality(const std::vector<float> &cube,
                                                      uint32_t side,
                                                      const float faceBasis[18][4])
{
    DeepGalaxiesQualityMetrics out;
    out.minFaceMean = 1e9;
    out.minFacePeak = 1e9;
    DeepGalaxiesScanAccum acc;
    acc.lumaSamples.reserve(size_t(side / 2u) * (side / 2u) * 6u);

    for (uint32_t f = 0u; f < 6u; ++f)
    {
        AccumulateDeepGalaxiesFaceStats(cube, f, side, out, acc);
    }

    out.meanInteriorDiff = acc.intSum / double(std::max<size_t>(acc.intCount, 1u));
    AccumulateDeepGalaxiesEdgeStats(cube, side, faceBasis, out);

    const size_t medIdx = acc.lumaSamples.size() / 2u;
    std::nth_element(acc.lumaSamples.begin(), acc.lumaSamples.begin() + medIdx, acc.lumaSamples.end());
    out.medianLuma = double(acc.lumaSamples[medIdx]);
    const size_t p90Idx = (acc.lumaSamples.size() * 9u) / 10u;
    std::nth_element(acc.lumaSamples.begin(), acc.lumaSamples.begin() + p90Idx, acc.lumaSamples.end());
    out.p90Luma = double(acc.lumaSamples[p90Idx]);
    return out;
}

std::vector<float> RenderDeepGalaxiesScenario(nvrhi::IDevice *device,
                                              qray::rhi::RhiFrameContext &frames,
                                              qray::RhiProceduralSkyPass &sky,
                                              float scale,
                                              float celestialRot,
                                              qray::RhiProceduralSkyPass::Params &outSkyParams)
{
    outSkyParams = MakeAaaBaseParams();
    outSkyParams.sunDirection[2] = -0.35f;
    outSkyParams.sunDirection[0] = std::sqrt(1.0f - 0.35f * 0.35f);
    outSkyParams.sunDirection[3] = 0.0f;
    outSkyParams.atmosphereParams[3] = celestialRot;

    qray::RhiProceduralSkyPass::CosmicParams cp{};
    cp.cosmicConfig[0] = float(QR_COSMIC_SKY_STYLE_DEEP_GALAXIES);
    cp.cosmicConfig[1] = 1.35f;
    cp.cosmicConfig[2] = 8.4f;
    cp.cosmicConfig[3] = scale;
    cp.cosmicPrimary[0] = 0.95f;
    cp.cosmicPrimary[1] = 0.76f;
    cp.cosmicPrimary[2] = 0.52f;
    cp.cosmicPrimary[3] = 1.0f;
    cp.cosmicSecondary[0] = 0.42f;
    cp.cosmicSecondary[1] = 0.62f;
    cp.cosmicSecondary[2] = 0.98f;
    cp.cosmicSecondary[3] = 1.0f;
    cp.cirrusMotion[2] = celestialRot;

    sky.Invalidate();
    sky.SetCosmicParams(cp);
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, outSkyParams);
    frames.EndSlot(0);
    return ReadCube(device, sky.GetCubemapTexture());
}

void CheckCosmicDeepGalaxiesSeamlessAndSmooth(nvrhi::IDevice *device,
                                              qray::rhi::RhiFrameContext &frames,
                                              qray::RhiProceduralSkyPass &sky,
                                              const std::string &captureDir)
{
    qray::RhiProceduralSkyPass::Params skyParams{};
    const auto cube = RenderDeepGalaxiesScenario(device, frames, sky, 1.0f, 0.73f, skyParams);
    DumpScenarioCapture(device, sky, captureDir, "deep_galaxies_rot.bin");
    const auto m = MeasureDeepGalaxiesQuality(cube, 1024u, skyParams.faceBasis);

    std::cout << "Deep galaxies quality: meanEdge=" << m.meanEdgeDiff
              << ", meanInt=" << m.meanInteriorDiff
              << ", maxEdge=" << m.maxEdgeDiff
              << ", maxInt=" << m.maxInteriorDiff
              << ", maxExcessJump=" << m.maxExcessEdgeJump
              << ", faintStep=" << m.maxFaintHaloStep
              << ", faceMean=[" << m.minFaceMean << ", " << m.maxFaceMean << "]"
              << ", minFacePeak=" << m.minFacePeak
              << ", luma[med/p90/max]=" << m.medianLuma << "/" << m.p90Luma
              << "/" << m.maxLuma << '\n';

    Require(m.meanEdgeDiff <= m.meanInteriorDiff * 1.45 + 0.002,
            "deep galaxies cubemap has edge discontinuity");
    Require(m.maxEdgeDiff <= std::max(0.25, m.maxInteriorDiff * 1.15) &&
                m.maxExcessEdgeJump < 0.05,
            "deep galaxies cubemap has truncated galaxy seam on cube edge");
    Require(m.minFacePeak > 0.35 && (m.maxFaceMean / std::max(m.minFaceMean, 1e-5)) < 2.8,
            "deep galaxies distribution is imbalanced across cube faces");
    Require(m.medianLuma < 0.05 && m.p90Luma < 0.14 && m.maxLuma > 0.60,
            "deep galaxies contrast or background darkness out of bounds");
    Require(m.maxFaintHaloStep < 0.020,
            "deep galaxies outer halo has hard circular cutoff rim");

    const auto envMip6 = ReadCube(device, sky.GetEnvironmentTexture(), 6);
    float maxEnvLuma = 0.0f;
    float maxEnvChroma = 0.0f;
    for (size_t i = 0; i < envMip6.size(); i += 4u)
    {
        const float r = envMip6[i];
        const float g = envMip6[i + 1u];
        const float b = envMip6[i + 2u];
        Require(std::isfinite(r) && std::isfinite(g) && std::isfinite(b),
                "non-finite deep galaxies GI mip");
        maxEnvLuma = std::max(maxEnvLuma, 0.2126f * r + 0.7152f * g + 0.0722f * b);
        maxEnvChroma = std::max(maxEnvChroma, std::max(std::abs(r - g), std::abs(r - b)));
    }
    Require(maxEnvLuma > 0.015f && maxEnvChroma > 0.005f,
            "deep galaxies backdrop must provide colored diffuse GI bounce");

    RenderDeepGalaxiesScenario(device, frames, sky, 1.0f, 1.46f, skyParams);
    DumpScenarioCapture(device, sky, captureDir, "deep_galaxies_rot2.bin");

    for (float testScale : { 0.15f, 3.0f })
    {
        const auto scaledCube = RenderDeepGalaxiesScenario(device, frames, sky, testScale, 0.73f, skyParams);
        const auto sm = MeasureDeepGalaxiesQuality(scaledCube, 1024u, skyParams.faceBasis);
        std::cout << "Deep galaxies scale=" << testScale
                  << ": meanEdge=" << sm.meanEdgeDiff
                  << ", meanInt=" << sm.meanInteriorDiff
                  << ", maxEdge=" << sm.maxEdgeDiff
                  << ", maxExcessJump=" << sm.maxExcessEdgeJump << '\n';
        Require(sm.meanEdgeDiff <= sm.meanInteriorDiff * 1.50 + 0.002 &&
                    sm.maxExcessEdgeJump < 0.08,
                "deep galaxies edge continuity failed at extreme scale");
    }

    sky.SetCosmicParams({});
}

void CheckCoverageCoherenceScaleAndThickness(nvrhi::IDevice *device,
                                             qray::rhi::RhiFrameContext &frames,
                                             qray::RhiCloudsPass &clouds,
                                             qray::RhiProceduralSkyPass &sky,
                                             const std::string &captureDir)
{
    qray::RhiProceduralSkyPass::Params base = MakeAaaBaseParams();
    base.sunDirection[0] = 0.55f;
    base.sunDirection[1] = 0.25f;
    base.sunDirection[2] = 0.79687f;
    base.sunDirection[3] = 1.0f;
    base.cloudColor[0] = base.cloudColor[1] = base.cloudColor[2] = 1.0f;
    base.cloudParams[1] = 0.95f;
    base.cloudParams[2] = 0.0f;
    base.cloudParams[3] = 1.0f;
    base.cloudAnchor[0] = 420.0f;
    base.cloudAnchor[1] = -810.0f;
    base.cloudAnchor[2] = 2.0f;
    base.cloudAnchor[3] = 0.45f;
    base.cloudShape[0] = 1.15f;
    base.cloudShape[1] = 0.55f;
    base.cloudShape[2] = 1.00f;
    base.cloudShape[3] = 0.35f;

    auto renderCase = [&](uint32_t slot, float cov, float thickness, float scale, float timeSec = 0.0f) {
        base.cloudParams[0] = cov;
        base.cloudLayer[1] = thickness;
        base.cloudShape[0] = scale;
        base.cloudColor[3] = timeSec;
        qray::RhiCloudsPass::LayerParams layer{};
        std::memcpy(&layer, &base, sizeof(base));
        layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(2));
        layer.cloudMarch[2] = base.cloudAnchor[3];
        layer.cloudMarch[3] = 0.72f;
        qray::RhiCloudsPass::ShadowParams shadow{};
        std::memcpy(shadow.sunDirection, base.sunDirection, sizeof(shadow.sunDirection));
        shadow.sunDirection[3] = base.cloudLayer[0];
        shadow.cloudLayer[0] = base.cloudLayer[1];
        shadow.cloudLayer[1] = base.cloudParams[0];
        shadow.cloudLayer[2] = base.cloudParams[1];
        shadow.cloudLayer[3] = layer.cloudMarch[2];
        shadow.cloudMarch[0] = base.cloudColor[3];
        shadow.cloudMarch[1] = base.cloudParams[2];
        std::memcpy(shadow.cloudShape, base.cloudShape, sizeof(shadow.cloudShape));

        frames.BeginSlot(slot);
        const bool updated = clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, 2);
        Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "rebind cloud layer");
        sky.Render(frames.GetCommandList(slot), slot, base, updated,
                   clouds.GetLastUpdatedFaceOffset(), clouds.GetLastUpdatedFaceCount());
        frames.EndSlot(slot);
        return ReadCube(device, clouds.GetLayerTexture());
    };

    const auto c0 = renderCase(0, 0.0f, 2250.0f, 1.15f);
    const auto m0 = MeasureUpperCloudMetrics(c0, 1024u, base.faceBasis);
    Require(m0.coveredCount == 0u, "coverage = 0.0 must render completely clear sky");

    const auto c32 = renderCase(1, 0.32f, 2250.0f, 1.25f);
    const auto m32 = MeasureUpperCloudMetrics(c32, 1024u, base.faceBasis);
    DumpScenarioCapture(device, sky, captureDir, "isolated_day.bin");

    const auto c60 = renderCase(0, 0.60f, 2250.0f, 1.25f);
    const auto m60 = MeasureUpperCloudMetrics(c60, 1024u, base.faceBasis);

    const auto c100 = renderCase(1, 1.00f, 2250.0f, 1.25f);
    const auto m100 = MeasureUpperCloudMetrics(c100, 1024u, base.faceBasis);

    std::cout << "Cloud upper-hemisphere coverage/coherence: "
              << "m0=" << m0.coveredFraction << " (cnt=" << m0.coveredCount << "), "
              << "m32=" << m32.coveredFraction << " (coh=" << m32.coherence << "), "
              << "m60=" << m60.coveredFraction << " (coh=" << m60.coherence << "), "
              << "m100=" << m100.coveredFraction << " (coh=" << m100.coherence << ")"
              << std::endl;

    Require(m32.coveredFraction > 0.05 && m32.coveredFraction < 0.65,
            "coverage = 0.32 produced unexpected covered fraction: " + std::to_string(m32.coveredFraction));
    Require(m32.coherence > 0.88,
            "coverage = 0.32 fragmented into tiny pieces (coherence=" + std::to_string(m32.coherence) + ")");
    Require(m60.coveredCount > m32.coveredCount, "higher coverage must cover strictly more sky");
    Require(m100.coveredFraction > 0.95,
            "coverage = 1.0 must produce overcast sky (fraction=" + std::to_string(m100.coveredFraction) + ")");

    const auto t1500 = renderCase(0, 0.45f, 1500.0f, 1.00f);
    DumpScenarioCapture(device, sky, captureDir, "thick_1500.bin");
    const auto t4500 = renderCase(1, 0.45f, 4500.0f, 1.00f);
    DumpScenarioCapture(device, sky, captureDir, "thick_4500.bin");
    const double grad1500 = MeasureCloudSilhouetteGradient(t1500, 1024u, base.faceBasis);
    const double grad4500 = MeasureCloudSilhouetteGradient(t4500, 1024u, base.faceBasis);
    std::cout << "Cloud thickness silhouette gradient: grad1500=" << grad1500
              << ", grad4500=" << grad4500 << std::endl;
    Require(grad1500 > 1e-4 && grad4500 > grad1500 * 0.60,
            "increasing thickness stretched cloud noise instead of preserving detail");

    const auto sSmall = renderCase(0, 0.45f, 2250.0f, 0.60f);
    const auto sLarge = renderCase(1, 0.45f, 2250.0f, 2.00f);
    double scaleDiffSq = 0.0;
    for (size_t i = 3; i < sSmall.size() * 5u / 6u; i += 4)
    {
        const double d = double(sSmall[i]) - double(sLarge[i]);
        scaleDiffSq += d * d;
    }
    const double scaleRms = std::sqrt(scaleDiffSq / double(5u * 1024u * 1024u));
    Require(scaleRms > 0.05, "scale parameter had negligible effect on cloud structure");

    // Optional visual inspection captures: golden sunset + animated drift pair.
    if (!captureDir.empty())
    {
        base.sunDirection[0] = 0.94f;
        base.sunDirection[1] = 0.30f;
        base.sunDirection[2] = 0.16f;
        base.cloudParams[2] = qray::RhiCloudsPass::GetWindSpeed(1.0f, 3500.0f);
        renderCase(0, 0.50f, 2400.0f, 1.20f, 1.0f);
        DumpScenarioCapture(device, sky, captureDir, "scattered_sunset.bin");
        renderCase(1, 0.50f, 2400.0f, 1.20f, 1.0f);
        DumpScenarioCapture(device, sky, captureDir, "drift_t0.bin");
        renderCase(0, 0.50f, 2400.0f, 1.20f, 3.0f);
        DumpScenarioCapture(device, sky, captureDir, "drift_t1.bin");
    }

    std::cout << "Cloud shaping passed: cov0=" << m0.coveredCount
              << ", cov0.32=" << m32.coveredFraction << " (coherence=" << m32.coherence << ")"
              << ", cov0.60=" << m60.coveredFraction
              << ", cov1.00=" << m100.coveredFraction
              << ", thickGradRatio=" << (grad4500 / std::max(grad1500, 1e-6))
              << ", scaleRms=" << scaleRms << '\n';
}

void CheckMoonAuraSmoothness(nvrhi::IDevice *device,
                             qray::rhi::RhiFrameContext &frames,
                             qray::RhiProceduralSkyPass &sky)
{
    qray::RhiProceduralSkyPass::Params clearNight = MakeAaaBaseParams();
    clearNight.sunDirection[0] = 0.0f;
    clearNight.sunDirection[1] = 0.0f;
    clearNight.sunDirection[2] = -0.8f;
    clearNight.sunDirection[3] = 0.0f;
    clearNight.moonDirection[0] = 0.0f;
    clearNight.moonDirection[1] = 0.0f;
    clearNight.moonDirection[2] = 1.0f;
    clearNight.moonParams[0] = 0.80f;
    clearNight.moonParams[1] = 0.85f;
    clearNight.moonParams[2] = 1.00f;
    clearNight.moonParams[3] = 0.90f;
    clearNight.cloudParams[3] = 0.0f;
    clearNight.starParams[0] = 0.0f;

    qray::ShGlobalUniform uniform{};
    for (float moonSize : { 3.5f, 10.0f })
    {
        clearNight.moonDirection[3] = 0.022f * moonSize;
        qray::PopulateProceduralSkyCelestialUniform(clearNight, SKY_TYPE_PROCEDURAL, false, &uniform);
        const float boundAng = std::acos(std::clamp(uniform.proceduralSkyAtmoExtinction[3], -1.0f, 1.0f));
        Require(boundAng >= clearNight.moonDirection[3] * 3.5f,
                "moon aura bound did not scale proportionally with large moon size");
    }

    clearNight.moonDirection[3] = 0.022f * 4.0f;
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, clearNight);
    frames.EndSlot(1);

    const auto cube = ReadCube(device, sky.GetCubemapTexture(), 0);
    const uint32_t side = 1024u;
    const size_t rowBase = (size_t(4) * side + 512u) * side * 4u;
    auto lumaAt = [&](uint32_t x) -> double {
        const size_t idx = rowBase + size_t(x) * 4u;
        return 0.2126 * double(cube[idx]) + 0.7152 * double(cube[idx + 1u]) + 0.0722 * double(cube[idx + 2u]);
    };

    const uint32_t startX = 512u + 56u;
    const uint32_t endX = 512u + 220u;
    double prev = lumaAt(startX);
    const double innerGlow = prev;
    double maxAbsStep = 0.0;
    double maxRise = 0.0;
    for (uint32_t x = startX + 1u; x <= endX; ++x)
    {
        const double cur = lumaAt(x);
        const double diff = cur - prev;
        maxAbsStep = std::max(maxAbsStep, std::abs(diff));
        maxRise = std::max(maxRise, diff);
        prev = cur;
    }
    const double outerFloor = prev;
    std::cout << "Moon aura radial check: innerGlow=" << innerGlow
              << ", outerFloor=" << outerFloor
              << ", maxAbsStep=" << maxAbsStep
              << ", maxRise=" << maxRise << '\n';
    Require(std::isfinite(innerGlow) && std::isfinite(outerFloor), "moon aura sky produced non-finite luma");
    Require(maxAbsStep < 5.0e-4, "sharp circular halo discontinuity detected around enlarged moon");
    Require(maxRise < 2.0e-4, "moon aura increased radially outside the lunar disc");
    Require(innerGlow > outerFloor + 0.001, "moon lost its soft natural limb glow");
}

void CheckMoonlightAndSilverLining(nvrhi::IDevice *device,
                                   qray::rhi::RhiFrameContext &frames,
                                   qray::RhiCloudsPass &clouds,
                                   qray::RhiProceduralSkyPass &sky,
                                   const std::string &captureDir)
{
    qray::RhiProceduralSkyPass::Params night = MakeAaaBaseParams();
    night.sunDirection[0] = 0.0f;
    night.sunDirection[1] = 0.0f;
    night.sunDirection[2] = -0.8f;
    night.sunDirection[3] = 0.0f;
    night.moonDirection[0] = 0.82f;
    night.moonDirection[1] = 0.0f;
    night.moonDirection[2] = std::sqrt(1.0f - 0.82f * 0.82f);
    night.moonDirection[3] = 0.022f * 3.5f;
    night.moonParams[0] = 0.80f;
    night.moonParams[1] = 0.85f;
    night.moonParams[2] = 1.00f;
    night.moonParams[3] = 0.90f;
    night.starParams[0] = 1.0f;
    night.starParams[1] = 1.8f;
    night.starParams[2] = 1.4f;
    night.cloudColor[0] = night.cloudColor[1] = night.cloudColor[2] = 1.0f;
    night.cloudParams[0] = 0.45f;
    night.cloudParams[1] = 1.05f;
    night.cloudParams[2] = 0.0f;
    night.cloudParams[3] = 1.0f;
    night.cloudAnchor[0] = 150.0f;
    night.cloudAnchor[1] = 60.0f;
    night.cloudAnchor[2] = 2.0f;
    night.cloudAnchor[3] = 0.45f;
    night.cloudShape[0] = 1.25f;
    night.cloudShape[1] = 0.60f;
    night.cloudShape[2] = 1.35f;
    night.cloudShape[3] = 0.32f;

    qray::RhiCloudsPass::LayerParams layer{};
    std::memcpy(&layer, &night, sizeof(night));
    layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(2));
    layer.cloudMarch[2] = night.cloudAnchor[3];
    layer.cloudMarch[3] = 0.72f;
    qray::RhiCloudsPass::ShadowParams shadow{};
    std::memcpy(shadow.sunDirection, night.sunDirection, sizeof(shadow.sunDirection));
    shadow.sunDirection[3] = night.cloudLayer[0];
    shadow.cloudLayer[0] = night.cloudLayer[1];
    shadow.cloudLayer[1] = night.cloudParams[0];
    shadow.cloudLayer[2] = night.cloudParams[1];
    shadow.cloudLayer[3] = layer.cloudMarch[2];
    std::memcpy(shadow.cloudShape, night.cloudShape, sizeof(shadow.cloudShape));

    frames.BeginSlot(0);
    const bool updated = clouds.Render(frames.GetCommandList(0), 0, layer, shadow, 2);
    Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "rebind moon layer");
    sky.Render(frames.GetCommandList(0), 0, night, updated,
               clouds.GetLastUpdatedFaceOffset(), clouds.GetLastUpdatedFaceCount());
    frames.EndSlot(0);
    DumpScenarioCapture(device, sky, captureDir, "night_moon.bin");

    const auto cloudCube = ReadCube(device, clouds.GetLayerTexture());
    const uint32_t side = 1024u;
    const size_t faceStride = size_t(side) * side * 4u;
    double peakNearMoon = 0.0;
    double awaySum = 0.0;
    size_t awayCount = 0;

    for (uint32_t f = 0; f < 5u; ++f)
    {
        const float rx = night.faceBasis[f * 3 + 0][0], ry = night.faceBasis[f * 3 + 0][1], rz = night.faceBasis[f * 3 + 0][2];
        const float ux = night.faceBasis[f * 3 + 1][0], uy = night.faceBasis[f * 3 + 1][1], uz = night.faceBasis[f * 3 + 1][2];
        const float fx = night.faceBasis[f * 3 + 2][0], fy = night.faceBasis[f * 3 + 2][1], fz = night.faceBasis[f * 3 + 2][2];

        for (uint32_t y = 0; y < side; y += 2u)
        {
            const float ndcY = (float(y) + 0.5f) / float(side) * 2.0f - 1.0f;
            for (uint32_t x = 0; x < side; x += 2u)
            {
                const size_t idx = f * faceStride + (size_t(y) * side + x) * 4u;
                if (cloudCube[idx + 3] >= 0.92f)
                {
                    continue;
                }
                const float ndcX = (float(x) + 0.5f) / float(side) * 2.0f - 1.0f;
                const float dx = ndcX * rx + (-ndcY) * ux + fx;
                const float dy = ndcX * ry + (-ndcY) * uy + fy;
                const float dz = ndcX * rz + (-ndcY) * uz + fz;
                const float invLen = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz);
                const float mu = (dx * night.moonDirection[0] + dy * night.moonDirection[1] + dz * night.moonDirection[2]) * invLen;
                const double luma = 0.2126 * cloudCube[idx] + 0.7152 * cloudCube[idx + 1] + 0.0722 * cloudCube[idx + 2];
                if (mu > 0.85f)
                {
                    peakNearMoon = std::max(peakNearMoon, luma);
                }
                else if (mu < 0.0f)
                {
                    awaySum += luma;
                    ++awayCount;
                }
            }
        }
    }

    const double meanAway = awayCount > 0u ? (awaySum / double(awayCount)) : 0.0;
    std::cout << "Moonlight silver-lining check: peakNearMoon=" << peakNearMoon
              << ", meanAway=" << meanAway << '\n';
    Require(peakNearMoon > 0.02, "moonlit clouds lacked bright forward-scatter rim near moon");
    Require(peakNearMoon > meanAway * 2.5, "moonlit clouds lacked silver-lining contrast relative to shaded backs");
    CheckMoonAuraSmoothness(device, frames, sky);
}

double MeasureSkyHighFreqRipple(const std::vector<float> &cube, uint32_t side,
                                const float faceBasis[18][4], const float sunDir[3])
{
    const size_t faceStride = size_t(side) * side * 4u;
    double rippleSum = 0.0;
    size_t sampleCount = 0u;
    auto lumaAt = [&](size_t idx) -> double {
        return 0.2126 * double(cube[idx]) + 0.7152 * double(cube[idx + 1u]) + 0.0722 * double(cube[idx + 2u]);
    };

    for (uint32_t f = 0; f < 5u; ++f)
    {
        const float *r = faceBasis[f * 3u + 0u];
        const float *u = faceBasis[f * 3u + 1u];
        const float *fwd = faceBasis[f * 3u + 2u];
        for (uint32_t y = 2u; y + 2u < side; y += 2u)
        {
            const float ndcY = (float(y) + 0.5f) / float(side) * 2.0f - 1.0f;
            for (uint32_t x = 2u; x + 2u < side; x += 2u)
            {
                const float ndcX = (float(x) + 0.5f) / float(side) * 2.0f - 1.0f;
                const float dx = ndcX * r[0] + (-ndcY) * u[0] + fwd[0];
                const float dy = ndcX * r[1] + (-ndcY) * u[1] + fwd[1];
                const float dz = ndcX * r[2] + (-ndcY) * u[2] + fwd[2];
                const float invLen = 1.0f / std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1e-6f);
                const float dirZ = dz * invLen;
                const float dotSun = (dx * sunDir[0] + dy * sunDir[1] + dz * sunDir[2]) * invLen;
                if (dirZ <= 0.08f || dirZ >= 0.65f || dotSun > 0.992f)
                {
                    continue;
                }
                const size_t idx = f * faceStride + (size_t(y) * side + x) * 4u;
                const double c = lumaAt(idx);
                const double avg = 0.25 * (lumaAt(idx - 4u) + lumaAt(idx + 4u) +
                                           lumaAt(idx - size_t(side) * 4u) + lumaAt(idx + size_t(side) * 4u));
                rippleSum += std::abs(c - avg) / std::max(c, 0.25);
                ++sampleCount;
            }
        }
    }
    return sampleCount > 0u ? (rippleSum / double(sampleCount)) : 0.0;
}

void CheckLowQualitySoftnessAndLowAltThick(nvrhi::IDevice *device,
                                           qray::rhi::RhiFrameContext &frames,
                                           qray::RhiCloudsPass &clouds,
                                           qray::RhiProceduralSkyPass &sky,
                                           const std::string &captureDir)
{
    qray::RhiProceduralSkyPass::Params base = MakeAaaBaseParams();
    base.sunDirection[0] = 0.391f;
    base.sunDirection[1] = -0.547f;
    base.sunDirection[2] = 0.740f;
    base.sunDirection[3] = 1.0f;
    base.cloudColor[0] = base.cloudColor[1] = base.cloudColor[2] = 1.0f;
    base.cloudParams[0] = 0.55f;
    base.cloudParams[1] = 1.11f;
    base.cloudParams[2] = 0.0f;
    base.cloudParams[3] = 1.0f;
    base.cloudAnchor[0] = 420.0f;
    base.cloudAnchor[1] = -810.0f;
    base.cloudAnchor[2] = 2.0f;
    base.cloudAnchor[3] = 0.45f;
    base.cloudShape[0] = 1.00f;
    base.cloudShape[1] = 0.55f;
    base.cloudShape[2] = 1.00f;
    base.cloudShape[3] = 0.45f;

    auto renderAtQuality = [&](uint32_t slot, uint32_t quality, float altMeters, float thickMeters,
                               float cov, float speedSetting, float timeSec) {
        base.cloudLayer[0] = altMeters;
        base.cloudLayer[1] = thickMeters;
        base.cloudParams[0] = cov;
        base.cloudParams[2] = qray::RhiCloudsPass::GetWindSpeed(speedSetting, altMeters);
        base.cloudColor[3] = timeSec;

        qray::RhiCloudsPass::LayerParams layer{};
        std::memcpy(&layer, &base, sizeof(base));
        layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(quality));
        layer.cloudMarch[2] = base.cloudAnchor[3];
        layer.cloudMarch[3] = 0.72f;

        qray::RhiCloudsPass::ShadowParams shadow{};
        std::memcpy(shadow.sunDirection, base.sunDirection, sizeof(shadow.sunDirection));
        shadow.sunDirection[3] = altMeters;
        shadow.cloudLayer[0] = thickMeters;
        shadow.cloudLayer[1] = cov;
        shadow.cloudLayer[2] = base.cloudParams[1];
        shadow.cloudLayer[3] = layer.cloudMarch[2];
        shadow.cloudMarch[0] = timeSec;
        shadow.cloudMarch[1] = base.cloudParams[2];
        std::memcpy(shadow.cloudShape, base.cloudShape, sizeof(shadow.cloudShape));

        frames.BeginSlot(slot);
        const bool updated = clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, quality);
        Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "bind quality cloud layer");
        sky.Render(frames.GetCommandList(slot), slot, base, updated,
                   clouds.GetLastUpdatedFaceOffset(), clouds.GetLastUpdatedFaceCount());
        frames.EndSlot(slot);
        return updated;
    };

    renderAtQuality(0, 0u, 3500.0f, 2250.0f, 0.55f, 0.0f, 0.0f);
    DumpScenarioCapture(device, sky, captureDir, "low_quality.bin");
    const auto skyLow = ReadCube(device, sky.GetCubemapTexture(), 0);
    const double lowRipple = MeasureSkyHighFreqRipple(skyLow, 1024u, base.faceBasis, base.sunDirection);

    renderAtQuality(1, 1u, 3500.0f, 2250.0f, 0.55f, 0.0f, 0.0f);
    DumpScenarioCapture(device, sky, captureDir, "medium_quality.bin");
    const auto skyMed = ReadCube(device, sky.GetCubemapTexture(), 0);
    const double medRipple = MeasureSkyHighFreqRipple(skyMed, 1024u, base.faceBasis, base.sunDirection);

    renderAtQuality(0, 1u, 105.525f, 2250.0f, 0.52f, 3.0f, 1.0f);
    DumpScenarioCapture(device, sky, captureDir, "low_alt_thick.bin");
    const auto cloudLowAlt = ReadCube(device, clouds.GetLayerTexture());
    const uint32_t medSide = clouds.GetLayerTexture()->getDesc().width;
    const auto lowAltMetrics = MeasureUpperCloudMetrics(cloudLowAlt, medSide, base.faceBasis);

    renderAtQuality(1, 3u, 3500.0f, 2250.0f, 0.55f, 3.0f, 0.0f);
    uint32_t maxDriftFaces = 0u;
    for (uint32_t f = 1u; f <= 5u; ++f)
    {
        const bool updated = renderAtQuality(f % 2u, 3u, 3500.0f, 2250.0f, 0.55f, 3.0f, 0.016f * float(f));
        Require(updated, "animated ultra clouds must update");
        maxDriftFaces = std::max(maxDriftFaces, clouds.GetLastUpdatedFaceCount());
    }

    renderAtQuality(1, 3u, 3500.0f, 2250.0f, 0.55f, 5.0f, 0.0f);
    uint32_t maxLowFpsDriftFaces = 0u;
    for (uint32_t f = 1u; f <= 5u; ++f)
    {
        const bool updated = renderAtQuality(f % 2u, 3u, 3500.0f, 2250.0f, 0.55f, 5.0f, 0.04f * float(f));
        Require(updated, "animated 25 FPS ultra clouds must update");
        maxLowFpsDriftFaces = std::max(maxLowFpsDriftFaces, clouds.GetLastUpdatedFaceCount());
    }
    const bool jumpUpdated = renderAtQuality(0, 3u, 3500.0f, 2250.0f, 0.55f, 5.0f, 0.04f * 5.0f + 2.0f);
    Require(jumpUpdated, "large cloud time jump must update");
    const uint32_t jumpFaces = clouds.GetLastUpdatedFaceCount();

    std::cout << "Low/medium/low-alt/ultra check: lowRipple=" << lowRipple
              << ", medRipple=" << medRipple
              << ", lowAltCov=" << lowAltMetrics.coveredFraction
              << " (coh=" << lowAltMetrics.coherence << ")"
              << ", ultraMaxDriftFaces=" << maxDriftFaces
              << ", ultraLowFpsMaxDriftFaces=" << maxLowFpsDriftFaces
              << ", jumpFaces=" << jumpFaces << '\n';

    Require(lowRipple < 0.020, "low quality cloud sky shows slicing/dithering ripple: " + std::to_string(lowRipple));
    Require(medRipple < 0.015, "medium quality cloud sky shows slicing/dithering ripple: " + std::to_string(medRipple));
    Require(lowAltMetrics.coveredFraction > 0.08 && lowAltMetrics.coveredFraction < 0.85,
            "low-altitude thick cloud layer collapsed or flooded sky: " + std::to_string(lowAltMetrics.coveredFraction));
    Require(lowAltMetrics.coherence > 0.88,
            "low-altitude thick cloud layer stretched into fragmented streaks: " + std::to_string(lowAltMetrics.coherence));
    Require(maxDriftFaces >= 1u && maxDriftFaces <= 2u,
            "ultra quality rebuilt all faces every animated frame instead of staggering: " + std::to_string(maxDriftFaces));
    Require(maxLowFpsDriftFaces >= 1u && maxLowFpsDriftFaces <= 2u,
            "25 FPS ultra quality rebuilt all faces instead of staggering: " + std::to_string(maxLowFpsDriftFaces));
    Require(jumpFaces == 5u,
            "large cloud time jump must rebuild all 5 sky faces: " + std::to_string(jumpFaces));
}

struct TodCloudStats
{
    double meanLuma = 0.0;
    double sunwardRB = 1.0;
    double peakNearMoon = 0.0;
    double meanAwayMoon = 0.0;
    size_t count = 0u;
};

void ComputeTodDirections(float hour, float latDeg, float outSun[3], float outMoon[3], float &outCelestialRot)
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kDegToRad = kPi / 180.0f;
    const float hourAngle = (hour - 12.0f) * (kPi / 12.0f);
    const float lat = latDeg * kDegToRad;
    auto arcDir = [](float hAngle, float latRad, float outVec[3]) {
        outVec[0] = -std::sin(hAngle);
        outVec[1] = -std::cos(hAngle) * std::sin(latRad);
        outVec[2] = std::cos(hAngle) * std::cos(latRad);
    };
    arcDir(hourAngle, lat, outSun);
    const float moonLat = (latDeg + (latDeg >= 0.0f ? 15.0f : -15.0f)) * kDegToRad;
    arcDir(hourAngle + kPi + 0.30f, moonLat, outMoon);
    outCelestialRot = hourAngle;
}

TodCloudStats MeasureCloudPresetLighting(const std::vector<float> &cloudCube, uint32_t side,
                                         const float faceBasis[18][4], const float sunDir[3],
                                         const float moonDir[3])
{
    const size_t faceStride = size_t(side) * side * 4u;
    double lumaSum = 0.0;
    double sunRSum = 0.0;
    double sunBSum = 0.0;
    size_t sunCount = 0u;
    double awaySum = 0.0;
    size_t awayCount = 0u;
    TodCloudStats out;

    for (uint32_t f = 0; f < 5u; ++f)
    {
        const float *r = faceBasis[f * 3u + 0u];
        const float *u = faceBasis[f * 3u + 1u];
        const float *fwd = faceBasis[f * 3u + 2u];
        for (uint32_t y = 0; y < side; y += 2u)
        {
            const float ndcY = (float(y) + 0.5f) / float(side) * 2.0f - 1.0f;
            for (uint32_t x = 0; x < side; x += 2u)
            {
                const size_t idx = f * faceStride + (size_t(y) * side + x) * 4u;
                if (cloudCube[idx + 3u] >= 0.85f)
                {
                    continue;
                }
                const float ndcX = (float(x) + 0.5f) / float(side) * 2.0f - 1.0f;
                const float dx = ndcX * r[0] + (-ndcY) * u[0] + fwd[0];
                const float dy = ndcX * r[1] + (-ndcY) * u[1] + fwd[1];
                const float dz = ndcX * r[2] + (-ndcY) * u[2] + fwd[2];
                const float invLen = 1.0f / std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1e-6f);
                const float muSun = (dx * sunDir[0] + dy * sunDir[1] + dz * sunDir[2]) * invLen;
                const float muMoon = (dx * moonDir[0] + dy * moonDir[1] + dz * moonDir[2]) * invLen;
                const double luma = 0.2126 * double(cloudCube[idx]) +
                                    0.7152 * double(cloudCube[idx + 1u]) +
                                    0.0722 * double(cloudCube[idx + 2u]);
                lumaSum += luma;
                ++out.count;
                if (muSun > 0.70f)
                {
                    sunRSum += double(cloudCube[idx]);
                    sunBSum += double(cloudCube[idx + 2u]);
                    ++sunCount;
                }
                if (muMoon > 0.85f)
                {
                    out.peakNearMoon = std::max(out.peakNearMoon, luma);
                }
                else if (muMoon < 0.0f)
                {
                    awaySum += luma;
                    ++awayCount;
                }
            }
        }
    }

    out.meanLuma = out.count > 0u ? (lumaSum / double(out.count)) : 0.0;
    out.sunwardRB = (sunCount > 0u && sunBSum > 1e-9) ? (sunRSum / sunBSum) : 1.0;
    out.meanAwayMoon = awayCount > 0u ? (awaySum / double(awayCount)) : 0.0;
    return out;
}

void CheckTimeOfDayPresets(nvrhi::IDevice *device,
                           qray::rhi::RhiFrameContext &frames,
                           qray::RhiCloudsPass &clouds,
                           qray::RhiProceduralSkyPass &sky,
                           const std::string &captureDir)
{
    auto runTod = [&](uint32_t slot, float hour, bool moonEnabled, const char *capName) {
        qray::RhiProceduralSkyPass::Params p = MakeAaaBaseParams();
        float sunDir[3] = {};
        float moonDir[3] = {};
        float celRot = 0.0f;
        ComputeTodDirections(hour, 35.0f, sunDir, moonDir, celRot);
        std::memcpy(p.sunDirection, sunDir, 12);
        p.sunDirection[3] = 1.0f;
        std::memcpy(p.moonDirection, moonDir, 12);
        p.moonDirection[3] = 0.022f;
        p.moonParams[0] = moonEnabled ? (190.0f / 255.0f) : 0.0f;
        p.moonParams[1] = moonEnabled ? (210.0f / 255.0f) : 0.0f;
        p.moonParams[2] = moonEnabled ? 1.0f : 0.0f;
        p.moonParams[3] = 0.85f;
        p.atmosphereParams[3] = celRot;
        p.starParams[0] = 1.0f;
        p.starParams[1] = 1.0f;
        p.starParams[2] = 1.0f;
        p.cloudColor[0] = p.cloudColor[1] = p.cloudColor[2] = 1.0f;
        p.cloudParams[0] = 0.48f;
        p.cloudParams[1] = 0.95f;
        p.cloudParams[2] = 0.0f;
        p.cloudParams[3] = 1.0f;
        p.cloudAnchor[0] = 420.0f;
        p.cloudAnchor[1] = -810.0f;
        p.cloudAnchor[2] = 2.0f;
        p.cloudAnchor[3] = 0.45f;
        p.cloudShape[0] = 1.15f;
        p.cloudShape[1] = 0.55f;
        p.cloudShape[2] = 1.00f;
        p.cloudShape[3] = 0.45f;

        qray::RhiCloudsPass::LayerParams layer{};
        std::memcpy(&layer, &p, sizeof(p));
        layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(2));
        layer.cloudMarch[2] = p.cloudAnchor[3];
        layer.cloudMarch[3] = 0.72f;
        qray::RhiCloudsPass::ShadowParams shadow{};
        std::memcpy(shadow.sunDirection, p.sunDirection, sizeof(shadow.sunDirection));
        shadow.sunDirection[3] = p.cloudLayer[0];
        shadow.cloudLayer[0] = p.cloudLayer[1];
        shadow.cloudLayer[1] = p.cloudParams[0];
        shadow.cloudLayer[2] = p.cloudParams[1];
        shadow.cloudLayer[3] = layer.cloudMarch[2];
        std::memcpy(shadow.cloudShape, p.cloudShape, sizeof(shadow.cloudShape));

        frames.BeginSlot(slot);
        const bool updated = clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, 2u);
        Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "bind TOD cloud layer");
        sky.Render(frames.GetCommandList(slot), slot, p, updated,
                   clouds.GetLastUpdatedFaceOffset(), clouds.GetLastUpdatedFaceCount());
        frames.EndSlot(slot);
        if (capName != nullptr)
        {
            DumpScenarioCapture(device, sky, captureDir, capName);
        }
        const auto cloudCube = ReadCube(device, clouds.GetLayerTexture());
        return MeasureCloudPresetLighting(cloudCube, 1024u, p.faceBasis, sunDir, moonDir);
    };

    const auto dawn = runTod(0, 6.15f, true, "tod_dawn.bin");
    const auto noon = runTod(1, 12.0f, true, "tod_noon.bin");
    const auto sunset = runTod(0, 17.85f, true, "tod_sunset.bin");
    const auto twilight = runTod(1, 18.25f, true, "tod_twilight.bin");
    const auto night = runTod(0, 0.0f, true, "tod_night.bin");
    const auto moonless = runTod(1, 0.0f, false, nullptr);

    std::cout << "Time-of-day cloud luma: dawn=" << dawn.meanLuma << " (R/B=" << dawn.sunwardRB << ")"
              << ", noon=" << noon.meanLuma
              << ", sunset=" << sunset.meanLuma << " (R/B=" << sunset.sunwardRB << ")"
              << ", twilight=" << twilight.meanLuma
              << ", night=" << night.meanLuma << " (moonNear=" << night.peakNearMoon
              << ", away=" << night.meanAwayMoon << ")"
              << ", moonlessNight=" << moonless.meanLuma << '\n';

    Require(dawn.count > 1000u && noon.count > 1000u && night.count > 1000u, "TOD cloud coverage missing");
    Require(noon.meanLuma > dawn.meanLuma && noon.meanLuma > sunset.meanLuma,
            "noon clouds must be brighter than dawn/sunset");
    Require(dawn.meanLuma > twilight.meanLuma && sunset.meanLuma > twilight.meanLuma,
            "dawn/sunset clouds must be brighter than twilight");
    Require(twilight.meanLuma > night.meanLuma,
            "twilight clouds must be brighter than night");
    Require(night.meanLuma < noon.meanLuma * 0.05,
            "night clouds must be much darker than daytime noon clouds");
    Require(night.meanLuma > moonless.meanLuma * 1.8,
            "moonlight must visibly illuminate night clouds compared to moonless night");
    Require(night.peakNearMoon > night.meanAwayMoon * 3.5 && night.peakNearMoon < 0.45,
            "night moonlit silver lining outside expected contrast/brightness range");
    Require(dawn.sunwardRB > 1.15 && sunset.sunwardRB > 1.15,
            "dawn and sunset sunward clouds lacked warm scattering tint");
}

struct CloudOcclusionScenario
{
    qray::RhiProceduralSkyPass::Params sky{};
    qray::RhiProceduralSkyPass::CosmicParams cosmic{};
    uint32_t slot = 0u;
    uint32_t quality = 2u;
};

struct ZenithOcclusionMetrics
{
    size_t opaqueCoreCount = 0u;
    size_t opaqueStarSpikes = 0u;
    double maxOpaqueSpike = 0.0;
    size_t clearCount = 0u;
    double clearMeanLuma = 0.0;
    double clearStarPeak = 0.0;
};

qray::RhiProceduralSkyPass::CosmicParams MakeTestCosmicParams(QrCosmicSkyStyle style, float intensity,
                                                              float seed, float scale)
{
    qray::RhiProceduralSkyPass::CosmicParams cp{};
    cp.cosmicConfig[0] = float(style);
    cp.cosmicConfig[1] = intensity;
    cp.cosmicConfig[2] = seed;
    cp.cosmicConfig[3] = scale;
    cp.cosmicPrimary[0] = 0.22f;
    cp.cosmicPrimary[1] = 0.78f;
    cp.cosmicPrimary[2] = 0.96f;
    cp.cosmicPrimary[3] = 1.0f;
    cp.cosmicSecondary[0] = 0.96f;
    cp.cosmicSecondary[1] = 0.26f;
    cp.cosmicSecondary[2] = 0.68f;
    cp.cosmicSecondary[3] = 1.0f;
    return cp;
}

void AddZenithTestPlanet(qray::RhiProceduralSkyPass::CosmicParams &cp, float radius)
{
    cp.cirrusMotion[3] = 1.0f;
    cp.planetDirRadius[0][0] = 0.0f;
    cp.planetDirRadius[0][1] = 0.0f;
    cp.planetDirRadius[0][2] = 1.0f;
    cp.planetDirRadius[0][3] = radius;
    cp.planetAlbedoSeed[0][0] = 0.92f;
    cp.planetAlbedoSeed[0][1] = 0.80f;
    cp.planetAlbedoSeed[0][2] = 0.58f;
    cp.planetAlbedoSeed[0][3] = 3.5f;
    cp.planetMeta[0][0] = 1.0f;
}

void RenderOcclusionScenario(qray::rhi::RhiFrameContext &frames,
                             qray::RhiCloudsPass &clouds,
                             qray::RhiProceduralSkyPass &sky,
                             const CloudOcclusionScenario &sc)
{
    const bool cloudsOn = sc.sky.cloudParams[3] > 0.5f && sc.sky.skyParams[1] > 0.0f;
    qray::RhiCloudsPass::LayerParams layer{};
    std::memcpy(&layer, &sc.sky, sizeof(sc.sky));
    layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(sc.quality));
    layer.cloudMarch[2] = sc.sky.cloudAnchor[3];
    layer.cloudMarch[3] = 0.72f;

    qray::RhiCloudsPass::ShadowParams shadow{};
    std::memcpy(shadow.sunDirection, sc.sky.sunDirection, sizeof(shadow.sunDirection));
    shadow.sunDirection[3] = sc.sky.cloudLayer[0];
    shadow.cloudLayer[0] = sc.sky.cloudLayer[1];
    shadow.cloudLayer[1] = sc.sky.cloudParams[0];
    shadow.cloudLayer[2] = sc.sky.cloudParams[1];
    shadow.cloudLayer[3] = layer.cloudMarch[2];
    shadow.cloudMarch[0] = sc.sky.cloudColor[3];
    shadow.cloudMarch[1] = sc.sky.cloudParams[2];
    std::memcpy(shadow.cloudShape, sc.sky.cloudShape, sizeof(shadow.cloudShape));

    sky.Invalidate();
    sky.SetCosmicParams(sc.cosmic);
    frames.BeginSlot(sc.slot);
    bool updated = false;
    uint32_t offset = 0u;
    uint32_t count = qray::RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    if (cloudsOn)
    {
        updated = clouds.Render(frames.GetCommandList(sc.slot), sc.slot, layer, shadow, sc.quality);
        offset = clouds.GetLastUpdatedFaceOffset();
        count = clouds.GetLastUpdatedFaceCount();
        Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()),
                "bind cloud layer for occlusion check");
    }
    sky.Render(frames.GetCommandList(sc.slot), sc.slot, sc.sky, updated, offset, count);
    frames.EndSlot(sc.slot);
}

bool NeighborsAlphaInRange(const std::vector<float> &cube, size_t faceBase,
                           uint32_t x, uint32_t y, uint32_t side,
                           float minAlpha, float maxAlpha)
{
    static constexpr int kOffsets[4][2] = { {-3, 0}, {3, 0}, {0, -3}, {0, 3} };
    for (const auto &off : kOffsets)
    {
        const uint32_t nx = uint32_t(int(x) + off[0]);
        const uint32_t ny = uint32_t(int(y) + off[1]);
        const float a = cube[faceBase + (size_t(ny) * side + nx) * 4u + 3u];
        if (a < minAlpha || a > maxAlpha)
        {
            return false;
        }
    }
    return true;
}

double NeighborMedianLumaAt2(const std::vector<float> &cube, size_t faceBase,
                             uint32_t x, uint32_t y, uint32_t side)
{
    static constexpr int kOffsets[4][2] = { {-2, 0}, {2, 0}, {0, -2}, {0, 2} };
    std::array<double, 4> vals{};
    for (size_t i = 0; i < 4u; ++i)
    {
        const uint32_t nx = uint32_t(int(x) + kOffsets[i][0]);
        const uint32_t ny = uint32_t(int(y) + kOffsets[i][1]);
        vals[i] = CubeTexelLuma(cube, faceBase + (size_t(ny) * side + nx) * 4u);
    }
    std::sort(vals.begin(), vals.end());
    return 0.5 * (vals[1] + vals[2]);
}

ZenithOcclusionMetrics MeasureZenithStarOcclusion(const std::vector<float> &envCube,
                                                  const std::vector<float> &visCube,
                                                  uint32_t side)
{
    const size_t faceBase = 4u * size_t(side) * side * 4u;
    ZenithOcclusionMetrics out;
    double clearSum = 0.0;

    for (uint32_t y = 4u; y + 4u < side; ++y)
    {
        for (uint32_t x = 4u; x + 4u < side; ++x)
        {
            const size_t idx = faceBase + (size_t(y) * side + x) * 4u;
            const float a = envCube[idx + 3u];
            const double luma = CubeTexelLuma(visCube, idx);
            if (a < 0.02f && NeighborsAlphaInRange(envCube, faceBase, x, y, side, 0.0f, 0.03f))
            {
                ++out.opaqueCoreCount;
                const double bg = NeighborMedianLumaAt2(visCube, faceBase, x, y, side);
                if (luma > bg * 1.8 + 0.025)
                {
                    ++out.opaqueStarSpikes;
                    out.maxOpaqueSpike = std::max(out.maxOpaqueSpike, luma - bg);
                }
            }
            else if (a > 0.99f && NeighborsAlphaInRange(envCube, faceBase, x, y, side, 0.99f, 2.0f))
            {
                ++out.clearCount;
                clearSum += luma;
                const double bg = NeighborMedianLumaAt2(visCube, faceBase, x, y, side);
                out.clearStarPeak = std::max(out.clearStarPeak, luma - bg);
            }
        }
    }

    out.clearMeanLuma = out.clearCount > 0u ? (clearSum / double(out.clearCount)) : 0.0;
    return out;
}

CloudOcclusionScenario MakeCosmicNightCloudScenario(float coverage, float density, float speed)
{
    CloudOcclusionScenario sc;
    sc.sky = MakeAaaBaseParams();
    sc.sky.sunDirection[0] = 0.0f;
    sc.sky.sunDirection[1] = 0.0f;
    sc.sky.sunDirection[2] = -0.8f;
    sc.sky.sunDirection[3] = 0.0f;
    sc.sky.moonDirection[0] = 0.65f;
    sc.sky.moonDirection[1] = 0.25f;
    sc.sky.moonDirection[2] = 0.7159f;
    sc.sky.moonDirection[3] = 0.022f;
    sc.sky.moonParams[0] = 0.85f;
    sc.sky.moonParams[1] = 0.78f;
    sc.sky.moonParams[2] = 1.0f;
    sc.sky.moonParams[3] = 0.85f;
    sc.sky.starParams[0] = 1.0f;
    sc.sky.starParams[1] = 2.5f;
    sc.sky.starParams[2] = 2.0f;
    sc.sky.cloudColor[0] = sc.sky.cloudColor[1] = sc.sky.cloudColor[2] = 1.0f;
    sc.sky.cloudParams[0] = coverage;
    sc.sky.cloudParams[1] = density;
    sc.sky.cloudParams[2] = speed;
    sc.sky.cloudParams[3] = 1.0f;
    sc.sky.cloudAnchor[0] = 420.0f;
    sc.sky.cloudAnchor[1] = -810.0f;
    sc.sky.cloudAnchor[2] = 2.0f;
    sc.sky.cloudAnchor[3] = 0.45f;
    sc.sky.cloudShape[0] = 1.15f;
    sc.sky.cloudShape[1] = 0.55f;
    sc.sky.cloudShape[2] = 1.00f;
    sc.sky.cloudShape[3] = 0.40f;
    sc.cosmic = MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_NEBULA_RIFT, 2.0f, 2.5f, 1.1f);
    return sc;
}

double PairRgbDiffAt(const std::vector<float> &a, const std::vector<float> &b, size_t idx)
{
    const double dr = std::abs(double(a[idx]) - double(b[idx]));
    const double dg = std::abs(double(a[idx + 1u]) - double(b[idx + 1u]));
    const double db = std::abs(double(a[idx + 2u]) - double(b[idx + 2u]));
    return std::max(dr, std::max(dg, db));
}

void CheckOvercastAndUnlitCloudOcclusion(nvrhi::IDevice *device,
                                         qray::rhi::RhiFrameContext &frames,
                                         qray::RhiCloudsPass &clouds,
                                         qray::RhiProceduralSkyPass &sky,
                                         const std::string &captureDir)
{
    CloudOcclusionScenario sc = MakeCosmicNightCloudScenario(1.0f, 1.0f, 0.0f);
    AddZenithTestPlanet(sc.cosmic, 0.25f);
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "clouds_overcast_cosmic.bin");

    const auto cloudZenith = ReadCube(device, clouds.GetLayerTexture(), 0, 32);
    const auto envZenith = ReadCube(device, sky.GetEnvironmentTexture(), 0, 32);
    const auto visWithCosmic = ReadCube(device, sky.GetCubemapTexture(), 0, 32);
    const size_t zStart = 4u * 32u * 32u * 4u;
    const size_t zEnd = 5u * 32u * 32u * 4u;
    for (size_t i = zStart; i < zEnd; i += 4u)
    {
        Require(cloudZenith[i + 3u] == 0.0f && envZenith[i + 3u] == 0.0f,
                "overcast clouds at density=1.0, opacity=1.0 leaked nonzero transmittance");
    }

    sc.slot = 1u;
    sc.cosmic = {};
    sc.sky.starParams[0] = 0.0f;
    RenderOcclusionScenario(frames, clouds, sky, sc);
    const auto visCloudOnly = ReadCube(device, sky.GetCubemapTexture(), 0, 32);
    double maxDiff = 0.0;
    for (size_t i = zStart; i < zEnd; i += 4u)
    {
        maxDiff = std::max(maxDiff, PairRgbDiffAt(visWithCosmic, visCloudOnly, i));
    }
    Require(maxDiff < 1e-4, "cosmic nebula/planet/stars leaked through overcast cloud zenith");

    sc = MakeCosmicNightCloudScenario(1.0f, 1.0f, 0.0f);
    sc.slot = 0u;
    sc.sky.skyParams[1] = 0.5f;
    RenderOcclusionScenario(frames, clouds, sky, sc);
    const auto halfCloud = ReadCube(device, clouds.GetLayerTexture(), 0, 16);
    const float halfAlpha = halfCloud[(4u * 16u * 16u + 8u * 16u + 8u) * 4u + 3u];
    Require(halfAlpha > 0.49f && halfAlpha < 0.51f,
            "cloud opacity=0.5 slider broke smooth transmittance blending");

    CloudOcclusionScenario unlit = MakeCosmicNightCloudScenario(1.0f, 1.0f, 0.0f);
    unlit.slot = 1u;
    unlit.sky.skyTint[0] = unlit.sky.skyTint[1] = unlit.sky.skyTint[2] = 0.0f;
    unlit.sky.atmosphereParams[0] = 0.0f;
    unlit.sky.moonDirection[3] = 0.0f;
    unlit.sky.moonParams[0] = unlit.sky.moonParams[1] = unlit.sky.moonParams[2] = 0.0f;
    RenderOcclusionScenario(frames, clouds, sky, unlit);
    const auto unlitCloud = ReadCube(device, clouds.GetLayerTexture(), 0, 16);
    const auto unlitSky = ReadCube(device, sky.GetCubemapTexture(), 0, 16);
    const size_t cIdx = (4u * 16u * 16u + 8u * 16u + 8u) * 4u;
    Require(unlitCloud[cIdx + 3u] == 0.0f && CubeTexelLuma(unlitSky, cIdx) < 1e-4,
            "unlit volumetric clouds skipped raymarching instead of occluding cosmic sky");
}

double ComputeZenithAlphaRmsDiff(const std::vector<float> &a, const std::vector<float> &b, uint32_t side)
{
    const size_t faceBase = 4u * size_t(side) * side * 4u;
    const size_t count = size_t(side) * side;
    double sumSq = 0.0;
    for (size_t p = 0u; p < count; ++p)
    {
        const double d = double(a[faceBase + p * 4u + 3u]) - double(b[faceBase + p * 4u + 3u]);
        sumSq += d * d;
    }
    return std::sqrt(sumSq / double(std::max<size_t>(count, 1u)));
}

void CheckScatteredCloudsAndCosmicOcclusion(nvrhi::IDevice *device,
                                            qray::rhi::RhiFrameContext &frames,
                                            qray::RhiCloudsPass &clouds,
                                            qray::RhiProceduralSkyPass &sky,
                                            const std::string &captureDir)
{
    const float windSpeed = qray::RhiCloudsPass::GetWindSpeed(1.5f, 3500.0f);
    CloudOcclusionScenario sc = MakeCosmicNightCloudScenario(0.55f, 1.0f, windSpeed);
    sc.sky.cloudColor[3] = 0.0f;
    AddZenithTestPlanet(sc.cosmic, 0.20f);
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "clouds_scattered_nebula_t0.bin");

    auto envCube0 = ReadCube(device, sky.GetEnvironmentTexture(), 0);
    auto visCube = ReadCube(device, sky.GetCubemapTexture(), 0);
    const auto mNebula0 = MeasureZenithStarOcclusion(envCube0, visCube, 1024u);
    std::cout << "Scattered clouds over Nebula t0: opaqueCore=" << mNebula0.opaqueCoreCount
              << ", spikes=" << mNebula0.opaqueStarSpikes
              << ", maxSpike=" << mNebula0.maxOpaqueSpike
              << ", clearCnt=" << mNebula0.clearCount
              << ", clearLuma=" << mNebula0.clearMeanLuma
              << ", clearStarPeak=" << mNebula0.clearStarPeak << '\n';
    Require(mNebula0.opaqueCoreCount > 10000u && mNebula0.opaqueStarSpikes == 0u,
            "stars or bright dots leaked through scattered dense clouds (nebula t0)");
    Require(mNebula0.clearCount > 10000u && mNebula0.clearMeanLuma > 0.04 &&
                mNebula0.clearStarPeak > 0.25,
            "clear sky gaps lost cosmic nebula or 4K star visibility");

    sc.slot = 1u;
    sc.sky.cloudColor[3] = 2.5f;
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "clouds_scattered_nebula_t1.bin");
    auto envCube1 = ReadCube(device, sky.GetEnvironmentTexture(), 0);
    visCube = ReadCube(device, sky.GetCubemapTexture(), 0);
    const auto mNebula1 = MeasureZenithStarOcclusion(envCube1, visCube, 1024u);
    const double driftRms = ComputeZenithAlphaRmsDiff(envCube0, envCube1, 1024u);
    Require(driftRms > 0.05, "scattered clouds did not drift across animated frames");
    Require(mNebula1.opaqueCoreCount > 10000u && mNebula1.opaqueStarSpikes == 0u,
            "stars leaked through wind-drifted scattered dense clouds (nebula t1)");

    sc = MakeCosmicNightCloudScenario(0.55f, 1.0f, 0.0f);
    sc.slot = 0u;
    sc.cosmic = MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_DEEP_GALAXIES, 1.6f, 8.4f, 1.0f);
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "clouds_scattered_galaxies.bin");
    envCube1 = ReadCube(device, sky.GetEnvironmentTexture(), 0);
    visCube = ReadCube(device, sky.GetCubemapTexture(), 0);
    const auto mGal = MeasureZenithStarOcclusion(envCube1, visCube, 1024u);
    Require(mGal.opaqueCoreCount > 10000u && mGal.opaqueStarSpikes == 0u &&
                mGal.clearStarPeak > 0.25,
            "scattered clouds leaked stars/galaxies or lost clear stars in Deep Galaxies");

    sc = MakeCosmicNightCloudScenario(0.55f, 1.0f, 0.0f);
    sc.slot = 1u;
    sc.sky.sunDirection[0] = 0.45f;
    sc.sky.sunDirection[1] = 0.25f;
    sc.sky.sunDirection[2] = 0.857f;
    sc.sky.sunDirection[3] = 1.0f;
    sc.sky.skyTint[0] = 0.25f;
    sc.sky.skyTint[1] = 0.35f;
    sc.sky.skyTint[2] = 0.55f;
    sc.sky.atmosphereParams[0] = 0.15f;
    sc.cosmic = MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_DEEP_GALAXIES, 1.6f, 8.4f, 1.0f);
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "clouds_sunlit_cosmic.bin");
    envCube1 = ReadCube(device, sky.GetEnvironmentTexture(), 0);
    visCube = ReadCube(device, sky.GetCubemapTexture(), 0);
    const auto mSunlit = MeasureZenithStarOcclusion(envCube1, visCube, 1024u);
    std::cout << "Sunlit clouds over Deep Galaxies: opaqueCore=" << mSunlit.opaqueCoreCount
              << ", spikes=" << mSunlit.opaqueStarSpikes
              << ", clearStarPeak=" << mSunlit.clearStarPeak << '\n';
    Require(mSunlit.opaqueCoreCount > 10000u && mSunlit.opaqueStarSpikes == 0u &&
                mSunlit.clearStarPeak > 0.25,
            "sunlit clouds over Deep Galaxies leaked stars or lost clear sky stars");
}

struct CirrusOpaqueBleedMetrics
{
    double maxGrad = 0.0;
    double maxOpaqueLuma = 0.0;
    size_t opaquePairs = 0u;
};

CirrusOpaqueBleedMetrics MeasureCirrusOpaqueBleed(const std::vector<float> &envCube,
                                                   const std::vector<float> &visWithCosmic,
                                                   const std::vector<float> &visNoCosmic,
                                                   uint32_t side)
{
    const size_t faceBase = 4u * size_t(side) * side * 4u;
    CirrusOpaqueBleedMetrics out;
    for (uint32_t y = 2u; y + 3u < side; ++y)
    {
        for (uint32_t x = 2u; x + 3u < side; ++x)
        {
            const size_t idx = faceBase + (size_t(y) * side + x) * 4u;
            const size_t rightIdx = idx + 4u;
            if (envCube[idx + 3u] < 1e-4f && envCube[rightIdx + 3u] < 1e-4f)
            {
                const double l0 = CubeTexelLuma(visWithCosmic, idx);
                const double d0 = l0 - CubeTexelLuma(visNoCosmic, idx);
                const double d1 = CubeTexelLuma(visWithCosmic, rightIdx) - CubeTexelLuma(visNoCosmic, rightIdx);
                out.maxGrad = std::max(out.maxGrad, std::abs(d1 - d0));
                out.maxOpaqueLuma = std::max(out.maxOpaqueLuma, l0);
                ++out.opaquePairs;
            }
        }
    }
    return out;
}

void CheckCirrusOccludesCosmicAndStars(nvrhi::IDevice *device,
                                       qray::rhi::RhiFrameContext &frames,
                                       qray::RhiCloudsPass &clouds,
                                       qray::RhiProceduralSkyPass &sky,
                                       const std::string &captureDir)
{
    CloudOcclusionScenario sc = MakeCosmicNightCloudScenario(0.45f, 1.0f, 0.0f);
    sc.sky.cloudParams[3] = 0.0f;
    sc.sky.atmosphereParams[0] = 0.0f;
    sc.sky.moonDirection[3] = 0.0f;
    sc.sky.moonParams[0] = sc.sky.moonParams[1] = sc.sky.moonParams[2] = 0.0f;
    sc.cosmic = MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_DEEP_GALAXIES, 1.8f, 8.4f, 1.0f);
    sc.cosmic.cirrusParams[0] = 1.0f;
    sc.cosmic.cirrusParams[1] = 0.08f;
    sc.cosmic.cirrusParams[2] = 1.2f;
    sc.cosmic.cirrusParams[3] = 7000.0f;
    sc.cosmic.cirrusMotion[0] = 1.0f;
    sc.cosmic.cirrusMotion[1] = 2.0f;
    RenderOcclusionScenario(frames, clouds, sky, sc);
    DumpScenarioCapture(device, sky, captureDir, "cirrus_dense_cosmic.bin");

    const auto envCube = ReadCube(device, sky.GetEnvironmentTexture(), 0);
    const auto visWithCosmic = ReadCube(device, sky.GetCubemapTexture(), 0);
    const auto mCirrus = MeasureZenithStarOcclusion(envCube, visWithCosmic, 1024u);

    sc.slot = 1u;
    sc.cosmic.cosmicConfig[0] = 0.0f;
    sc.sky.starParams[0] = 0.0f;
    RenderOcclusionScenario(frames, clouds, sky, sc);
    const auto visNoCosmic = ReadCube(device, sky.GetCubemapTexture(), 0);

    const CirrusOpaqueBleedMetrics bleed =
        MeasureCirrusOpaqueBleed(envCube, visWithCosmic, visNoCosmic, 1024u);
    std::cout << "Dense cirrus over Deep Galaxies: opaqueCore=" << mCirrus.opaqueCoreCount
              << ", spikes=" << mCirrus.opaqueStarSpikes
              << ", clearStarPeak=" << mCirrus.clearStarPeak
              << ", cosmicBleedGrad=" << bleed.maxGrad
              << ", maxOpaqueLuma=" << bleed.maxOpaqueLuma
              << " (" << bleed.opaquePairs << " pairs)\n";

    Require(mCirrus.opaqueCoreCount > 1000u,
            "dense cirrus stayed capped below opaque occlusion (<0.02 transmittance)");
    Require(mCirrus.opaqueStarSpikes == 0u,
            "stars leaked through dense opaque cirrus wisps");
    Require(mCirrus.clearStarPeak > 0.25,
            "clear sky around cirrus wisps lost 4K stars");
    Require(bleed.opaquePairs > 1000u && bleed.maxGrad < 0.002 && bleed.maxOpaqueLuma < 0.03,
            "cirrus copied localized cosmic background onto opaque cloud body");
    sky.SetCosmicParams({});
}

void CheckRaygenCosmicStarProbe(nvrhi::IDevice *device,
                                qray::rhi::RhiFrameContext &frames,
                                qray::RhiCloudsPass &clouds,
                                qray::RhiProceduralSkyPass &sky,
                                const std::string &probePath)
{
    const CloudOcclusionScenario sc = MakeCosmicNightCloudScenario(0.45f, 1.0f, 0.0f);
    qray::ShGlobalUniform uniform{};
    uniform.skyType = SKY_TYPE_PROCEDURAL;
    uniform.skyColorMultiplier = 1.0f;
    uniform.worldUpVector[2] = 1.0f;
    uniform.view[0] = uniform.view[5] = uniform.view[10] = uniform.view[15] = 1.0f;
    std::memcpy(uniform.viewPrev, uniform.view, sizeof(uniform.view));
    uniform.projection[0] = uniform.projection[5] = uniform.projection[10] = uniform.projection[11] = 1.0f;
    std::memcpy(uniform.projectionPrev, uniform.projection, sizeof(uniform.projection));
    qray::PopulateProceduralSkyCosmicUniform(sc.sky, sc.cosmic, SKY_TYPE_PROCEDURAL, false, &uniform);

    const auto res = Probe(device, frames, clouds, sky, uniform, probePath, false);
    std::cout << "4K raygen cosmic star occlusion probe: clear=" << res[32]
              << ", cloud0.10=" << res[33]
              << ", cloud0.015=" << res[34]
              << ", rim0.50=" << res[35] << '\n';
    Require(res[32] > 0.25f, "clear cosmic sky lost 4K stars in raygen probe");
    Require(res[33] == 0.0f, "dense cloud (T=0.10) leaked 4K stars under Cosmic Sky mode");
    Require(res[34] == 0.0f, "near-opaque cloud (T=0.015) leaked 4K stars under Cosmic Sky mode");
    Require(res[35] < res[32] * 0.15f, "semi-transparent cloud rim did not attenuate 4K stars strongly");
}

void CheckCloudsOccludeCosmicAndStars(nvrhi::IDevice *device,
                                      qray::rhi::RhiFrameContext &frames,
                                      qray::RhiCloudsPass &clouds,
                                      qray::RhiProceduralSkyPass &sky,
                                      const std::string &probePath,
                                      const std::string &captureDir)
{
    CheckOvercastAndUnlitCloudOcclusion(device, frames, clouds, sky, captureDir);
    CheckScatteredCloudsAndCosmicOcclusion(device, frames, clouds, sky, captureDir);
    CheckCirrusOccludesCosmicAndStars(device, frames, clouds, sky, captureDir);
    CheckRaygenCosmicStarProbe(device, frames, clouds, sky, probePath);
}

struct ShadowProbeCaseConfig
{
    qray::RhiCloudsPass::LayerParams layer{};
    qray::RhiCloudsPass::ShadowParams shadow{};
    float customDir[3] = {};
    float camPos[3] = {};
    uint32_t quality = 2u;
    uint32_t slot = 0u;
};

ShadowProbeCaseConfig MakeShadowProbeCase(const float skySunDir[3],
                                          const float casterDir[3],
                                          float coverage,
                                          float density,
                                          uint32_t quality,
                                          uint32_t slot)
{
    ShadowProbeCaseConfig cfg{};
    const qray::RhiProceduralSkyPass::Params baseSky = MakeAaaBaseParams();
    std::memcpy(&cfg.layer, &baseSky, sizeof(baseSky));
    std::memcpy(cfg.layer.sunDirection, skySunDir, sizeof(float) * 3);
    cfg.layer.sunDirection[3] = 1.0f;
    std::memcpy(cfg.layer.moonDirection, casterDir, sizeof(float) * 3);
    cfg.layer.moonDirection[3] = 0.022f;
    cfg.layer.moonParams[0] = 0.5f;
    cfg.layer.moonParams[1] = 0.65f;
    cfg.layer.moonParams[2] = 1.0f;
    cfg.layer.moonParams[3] = 0.85f;
    cfg.layer.cloudParams[0] = coverage;
    cfg.layer.cloudParams[1] = density;
    cfg.layer.cloudParams[2] = 0.0f;
    cfg.layer.cloudParams[3] = 1.0f;
    cfg.layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(quality));
    cfg.layer.cloudMarch[2] = 0.35f;
    cfg.layer.cloudMarch[3] = 0.72f;

    std::memcpy(cfg.shadow.sunDirection, casterDir, sizeof(float) * 3);
    cfg.shadow.sunDirection[3] = cfg.layer.cloudLayer[0];
    cfg.shadow.cloudLayer[0] = cfg.layer.cloudLayer[1];
    cfg.shadow.cloudLayer[1] = coverage;
    cfg.shadow.cloudLayer[2] = density;
    cfg.shadow.cloudLayer[3] = cfg.layer.cloudMarch[2];
    cfg.shadow.cloudMarch[2] = 1.0f;
    std::memcpy(cfg.customDir, casterDir, sizeof(float) * 3);
    cfg.quality = quality;
    cfg.slot = slot;
    return cfg;
}

qray::ShGlobalUniform BuildCloudShadowProbeUniform(const qray::RhiCloudsPass::LayerParams &layer,
                                                  const std::array<float, 4> &placement,
                                                  const float customDir[3],
                                                  const float camPos[3])
{
    qray::ShGlobalUniform uniform{};
    uniform.skyType = SKY_TYPE_PROCEDURAL;
    uniform.worldUpVector[2] = 1.0f;
    std::memcpy(uniform.skyColorDefault, customDir, sizeof(float) * 3);
    std::memcpy(uniform.cameraPosition, camPos, sizeof(float) * 3);
    std::memcpy(uniform.cameraPositionPrev, camPos, sizeof(float) * 3);
    std::memcpy(uniform.cloudShadowPlacement, placement.data(), sizeof(float) * 4);
    uniform.cloudLayerMotion[1] = layer.cloudLayer[0];
    uniform.cloudLayerMotion[2] = layer.cloudLayer[1];
    uniform.cloudLayerMotion[3] = layer.skyParams[1];
    uniform.view[0] = uniform.view[5] = uniform.view[10] = uniform.view[15] = 1.0f;
    std::memcpy(uniform.viewPrev, uniform.view, sizeof(uniform.view));
    uniform.projection[0] = uniform.projection[5] = uniform.projection[10] = uniform.projection[11] = 1.0f;
    std::memcpy(uniform.projectionPrev, uniform.projection, sizeof(uniform.projection));
    return uniform;
}

std::array<float, 4> RenderAndProbeCloudShadowCase(nvrhi::IDevice *device,
                                                   qray::rhi::RhiFrameContext &frames,
                                                   qray::RhiCloudsPass &clouds,
                                                   qray::RhiProceduralSkyPass &sky,
                                                   const std::string &probePath,
                                                   const ShadowProbeCaseConfig &cfg)
{
    frames.BeginSlot(cfg.slot);
    const bool updated = clouds.Render(
        frames.GetCommandList(cfg.slot), cfg.slot, cfg.layer, cfg.shadow, cfg.quality);
    Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()),
            "bind cloud layer for god-rays shadow check");
    qray::RhiProceduralSkyPass::Params skyParams{};
    std::memcpy(&skyParams, &cfg.layer, sizeof(skyParams));
    sky.Render(frames.GetCommandList(cfg.slot), cfg.slot, skyParams, updated);
    frames.EndSlot(cfg.slot);

    const std::array<float, 4> placement = qray::RhiCloudsPass::MakeShadowPlacement(cfg.layer, cfg.shadow);
    Require(placement[0] > 0.5f, "active celestial caster must enable cloud shadow placement");
    Require(clouds.ResolveShadowPlacement(cfg.layer, cfg.shadow, cfg.quality)[0] > 0.5f,
            "ResolveShadowPlacement must enable active celestial caster");
    qray::RhiCloudsPass::ShadowParams disabledShadow = cfg.shadow;
    disabledShadow.cloudMarch[2] = -1.0f;
    Require(qray::RhiCloudsPass::MakeShadowPlacement(cfg.layer, disabledShadow)[0] < 0.5f,
            "disabled celestial caster must turn off cloud shadow placement");
    const auto uniform = BuildCloudShadowProbeUniform(cfg.layer, placement, cfg.customDir, cfg.camPos);
    const auto probe = Probe(device, frames, clouds, sky, uniform, probePath, false);
    return { probe[36], probe[37], probe[38], probe[39] };
}

void CheckGodRaysCloudOcclusionRegressions(nvrhi::IDevice *device,
                                           qray::rhi::RhiFrameContext &frames,
                                           qray::RhiCloudsPass &clouds,
                                           qray::RhiProceduralSkyPass &sky,
                                           const std::string &probePath)
{
    const float nightSun[3] = { 0.0f, 0.5736f, -0.8192f };
    const float moonLen = std::sqrt(0.2955f * 0.2955f + 0.7318f * 0.7318f + 0.6141f * 0.6141f);
    const float moonDir[3] = { -0.2955f / moonLen, -0.7318f / moonLen, 0.6141f / moonLen };

    const auto nightClear = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath,
        MakeShadowProbeCase(nightSun, moonDir, 0.0f, 1.3f, 0u, 0u));
    Require(nightClear[0] > 0.99f && nightClear[1] > 0.99f,
            "clear night sky must keep full moon direct & god-ray transmittance");

    const auto nightOvercast = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath,
        MakeShadowProbeCase(nightSun, moonDir, 1.0f, 2.0f, 0u, 1u));
    Require(nightOvercast[1] < 0.005f, "overcast night clouds failed to block moon god rays");
    Require(nightOvercast[0] < 0.25f, "overcast night clouds failed to attenuate direct moonlight");
    Require(nightOvercast[2] > 0.99f, "sample above cloud layer was falsely shadowed at night");
    CheckLayer(ReadCube(device, clouds.GetLayerTexture()));

    const float horizLen = std::sqrt(0.9998f * 0.9998f + 0.015f * 0.015f);
    const float horizonSun[3] = { 0.9998f / horizLen, 0.0f, -0.015f / horizLen };
    const auto sunsetOvercast = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath,
        MakeShadowProbeCase(horizonSun, horizonSun, 1.0f, 2.0f, 2u, 0u));
    Require(sunsetOvercast[1] < 0.01f, "horizon sunset overcast clouds failed to block god rays");

    const float daySun[3] = { 0.3f, 0.4f, std::sqrt(0.75f) };
    ShadowProbeCaseConfig scatteredCfg = MakeShadowProbeCase(daySun, daySun, 0.55f, 1.0f, 2u, 1u);
    RenderAndProbeCloudShadowCase(device, frames, clouds, sky, probePath, scatteredCfg);
    const auto col = PickShadowColumn(device, clouds.GetShadowTexture(), clouds.GetShadowPlacement());
    scatteredCfg.camPos[0] = col[0];
    scatteredCfg.camPos[1] = col[1];
    scatteredCfg.slot = 0u;
    const auto colRes = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath, scatteredCfg);
    Require(std::abs(colRes[0] - std::exp(-col[2])) < 0.003f,
            "direct sun surface shadow deviated from cloud optical depth");
    Require(colRes[1] < colRes[0] * 0.45f,
            "daytime god-ray extinction must follow visual 3x cloud optical depth");

    const auto dayOvercastCfg = MakeShadowProbeCase(daySun, daySun, 1.0f, 2.0f, 2u, 1u);
    const auto dayOvercast = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath, dayOvercastCfg);
    Require(dayOvercast[1] < 0.005f, "daytime overcast clouds failed to block god rays");

    const std::array<float, 4> disabledPlacement = { 0.0f, 0.0f, 0.0f, 0.0f };
    const auto disabledProbe = Probe(
        device, frames, clouds, sky,
        BuildCloudShadowProbeUniform(dayOvercastCfg.layer, disabledPlacement, daySun, dayOvercastCfg.camPos),
        probePath, false);
    Require(disabledProbe[37] > 0.99f, "disabling cloud shadow must restore god-ray transmittance");

    const auto dayClear = RenderAndProbeCloudShadowCase(
        device, frames, clouds, sky, probePath,
        MakeShadowProbeCase(daySun, daySun, 0.0f, 2.0f, 2u, 0u));
    Require(dayClear[1] > 0.99f, "clearing cloud coverage must restore god-ray transmittance");

    std::cout << "God-rays cloud occlusion checks: nightClear=" << nightClear[1]
              << ", nightOvercast=" << nightOvercast[1]
              << ", sunsetOvercast=" << sunsetOvercast[1]
              << ", dayColDirect=" << colRes[0] << ", dayColShaft=" << colRes[1]
              << ", dayOvercast=" << dayOvercast[1] << '\n';
}

qray::RhiProceduralSkyPass::Params MakeHighHdrSunParams(const float sunDir[3], float atmoDensity)
{
    qray::RhiProceduralSkyPass::Params p = MakeAaaBaseParams();
    std::memcpy(p.sunDirection, sunDir, sizeof(float) * 3);
    p.sunDirection[3] = 1.0f;
    p.skyParams[2] = 30.0f;
    p.sunDiscColor[0] = p.sunDiscColor[1] = p.sunDiscColor[2] = 4.0f;
    p.atmosphereParams[0] = atmoDensity;
    p.atmosphereParams[1] = 1.0f;
    p.atmosphereParams[2] = 1.0f;
    p.cloudParams[3] = 0.0f;
    return p;
}

void CheckPlanetAndMoonEclipseSun(nvrhi::IDevice *device,
                                  qray::rhi::RhiFrameContext &frames,
                                  qray::RhiProceduralSkyPass &sky)
{
    const float zenithSun[3] = { 0.0f, 0.0f, 1.0f };
    const qray::RhiProceduralSkyPass::Params sunParams = MakeHighHdrSunParams(zenithSun, 1.0f);

    sky.SetCosmicParams({});
    sky.Invalidate();
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, sunParams);
    frames.EndSlot(0);
    const double clearLuma = LumaAtFaceCenter(ReadCube(device, sky.GetCubemapTexture(), 0, 16), 16, 4);
    Require(clearLuma > 60.0, "120-HDR zenith sun baseline is unexpectedly dim");

    qray::RhiProceduralSkyPass::CosmicParams planetCp = MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_NEBULA_RIFT, 0.9f, 2.0f, 1.0f);
    planetCp.cosmicPrimary[3] = 0.0f;
    AddZenithTestPlanet(planetCp, 0.10f);
    planetCp.planetMeta[0][1] = 1.0f;
    planetCp.planetRingNormalInner[0][0] = 0.0f;
    planetCp.planetRingNormalInner[0][1] = 0.0f;
    planetCp.planetRingNormalInner[0][2] = 1.0f;
    planetCp.planetRingNormalInner[0][3] = 1.35f;
    planetCp.planetRingColorOuter[0][0] = 0.9f;
    planetCp.planetRingColorOuter[0][1] = 0.85f;
    planetCp.planetRingColorOuter[0][2] = 0.75f;
    planetCp.planetRingColorOuter[0][3] = 2.35f;
    sky.SetCosmicParams(planetCp);
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, sunParams);
    frames.EndSlot(1);
    const double planetEclipsedLuma = LumaAtFaceCenter(ReadCube(device, sky.GetCubemapTexture(), 0, 16), 16, 4);
    Require(planetEclipsedLuma < 2.0, "planet sphere failed to eclipse the 120-HDR sun disc");

    // Offset ringed planet so dense B-ring crosses zenith while planet sphere clears it.
    const float invLen = 1.0f / std::sqrt(1.0f + 0.145f * 0.145f);
    planetCp.planetDirRadius[0][0] = 0.145f * invLen;
    planetCp.planetDirRadius[0][1] = 0.0f;
    planetCp.planetDirRadius[0][2] = 1.0f * invLen;
    planetCp.planetDirRadius[0][3] = 0.08f;
    sky.SetCosmicParams(planetCp);
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, sunParams);
    frames.EndSlot(0);
    const double ringAttenLuma = LumaAtFaceCenter(ReadCube(device, sky.GetCubemapTexture(), 0, 16), 16, 4);
    Require(ringAttenLuma < clearLuma * 0.35 && ringAttenLuma > planetEclipsedLuma + 0.3,
            "translucent planet rings failed to partially attenuate the 120-HDR sun disc");

    qray::RhiProceduralSkyPass::Params moonParams = sunParams;
    moonParams.moonDirection[0] = 0.0f;
    moonParams.moonDirection[1] = 0.0f;
    moonParams.moonDirection[2] = 1.0f;
    moonParams.moonDirection[3] = 0.06f;
    moonParams.moonParams[0] = 0.70f;
    moonParams.moonParams[1] = 0.75f;
    moonParams.moonParams[2] = 0.85f;
    moonParams.moonParams[3] = 1.0f;
    sky.SetCosmicParams({});
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, moonParams);
    frames.EndSlot(1);
    const double moonEclipsedLuma = LumaAtFaceCenter(ReadCube(device, sky.GetCubemapTexture(), 0, 16), 16, 4);
    Require(moonEclipsedLuma < 2.0, "moon failed to eclipse the 120-HDR sun disc");
    std::cout << "Celestial eclipse checks: clearSun=" << clearLuma
              << ", behindPlanet=" << planetEclipsedLuma
              << ", behindRing=" << ringAttenLuma
              << ", behindMoon=" << moonEclipsedLuma << '\n';
}

void CheckAtmoDensityAttenuatesSun(nvrhi::IDevice *device,
                                   qray::rhi::RhiFrameContext &frames,
                                   qray::RhiProceduralSkyPass &sky)
{
    const qray::RhiProceduralSkyPass::Params basis = MakeAaaBaseParams();
    const float fx = basis.faceBasis[2][0];
    const float fy = basis.faceBasis[2][1];
    const float fLen = std::max(std::sqrt(fx * fx + fy * fy), 1.0e-4f);
    const float sunDir[3] = { (fx / fLen) * 0.8660254f, (fy / fLen) * 0.8660254f, 0.5f };

    const uint32_t side = qray::RhiProceduralSkyPass::CUBEMAP_SIZE;
    const float rx = basis.faceBasis[0][0], ry = basis.faceBasis[0][1], rz = basis.faceBasis[0][2];
    const float ux = basis.faceBasis[1][0], uy = basis.faceBasis[1][1], uz = basis.faceBasis[1][2];
    const float vx = basis.faceBasis[2][0], vy = basis.faceBasis[2][1], vz = basis.faceBasis[2][2];
    const float rightProj = sunDir[0] * rx + sunDir[1] * ry + sunDir[2] * rz;
    const float upProj = sunDir[0] * ux + sunDir[1] * uy + sunDir[2] * uz;
    const float fwdProj = sunDir[0] * vx + sunDir[1] * vy + sunDir[2] * vz;
    const uint32_t sx = uint32_t(std::clamp(int((0.5f + 0.5f * (rightProj / fwdProj)) * float(side)), 0, int(side - 1u)));
    const uint32_t sy = uint32_t(std::clamp(int((0.5f - 0.5f * (upProj / fwdProj)) * float(side)), 0, int(side - 1u)));
    const size_t sunIdx = (size_t(sy) * side + sx) * 4u;

    const float densities[5] = { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f };
    double cpuR[5] = {};
    double gpuSunR[5] = {};
    double gpuSunG[5] = {};
    double gpuSunB[5] = {};
    float cpuR4 = 0.0f;
    float cpuG4 = 0.0f;
    float cpuB4 = 0.0f;

    sky.SetCosmicParams({});
    for (int i = 0; i < 5; ++i)
    {
        qray::RhiProceduralSkyPass::Params p = MakeHighHdrSunParams(sunDir, densities[i]);
        qray::ShGlobalUniform uniform{};
        qray::PopulateProceduralSkyCosmicUniform(p, {}, SKY_TYPE_PROCEDURAL, false, &uniform);
        cpuR[i] = uniform.proceduralSkySunColorMode[0];
        if (i == 4)
        {
            cpuR4 = uniform.proceduralSkySunColorMode[0];
            cpuG4 = uniform.proceduralSkySunColorMode[1];
            cpuB4 = uniform.proceduralSkySunColorMode[2];
        }

        sky.Invalidate();
        frames.BeginSlot(0);
        sky.Render(frames.GetCommandList(0), 0, p);
        frames.EndSlot(0);
        const auto withSun = ReadCube(device, sky.GetCubemapTexture(), 0, 0);

        qray::RhiProceduralSkyPass::Params noSun = p;
        noSun.skyParams[2] = 0.0f;
        frames.BeginSlot(1);
        sky.Render(frames.GetCommandList(1), 1, noSun);
        frames.EndSlot(1);
        const auto skyOnly = ReadCube(device, sky.GetCubemapTexture(), 0, 0);

        gpuSunR[i] = withSun[sunIdx] - skyOnly[sunIdx];
        gpuSunG[i] = withSun[sunIdx + 1] - skyOnly[sunIdx + 1];
        gpuSunB[i] = withSun[sunIdx + 2] - skyOnly[sunIdx + 2];
        Require(std::abs(gpuSunR[i] - cpuR[i]) < std::max(0.08 * cpuR[i], 0.05),
                "GPU and CPU atmosphere transmittance of the 30-deg sun disc diverged");
        if (i > 0)
        {
            Require(cpuR[i] < cpuR[i - 1] && gpuSunR[i] < gpuSunR[i - 1],
                    "increasing rt_sky_atmosphere_density failed to monotonically attenuate sun");
        }
    }

    Require(cpuR[1] > 40.0, "standard Earth atmosphere (density=1) over-darkened daytime sun");
    Require(gpuSunR[2] > gpuSunG[2] && gpuSunG[2] > gpuSunB[2],
            "elevated atmosphere density (2.0) failed to redden the 120-HDR sun");
    Require(gpuSunR[4] < 0.25 && cpuR4 < 1.0f && cpuR4 > cpuG4 && cpuG4 > cpuB4,
            "maximum atmosphere density (4.0) failed to veil and redden the 120-HDR sun");
    std::cout << "Atmosphere density sun R (d=0/1/2/3/4): " << gpuSunR[0] << '/' << gpuSunR[1]
              << '/' << gpuSunR[2] << '/' << gpuSunR[3] << '/' << gpuSunR[4] << '\n';
}

void CheckCloudsAndCirrusCoverHighHdrSun(nvrhi::IDevice *device,
                                         qray::rhi::RhiFrameContext &frames,
                                         qray::RhiCloudsPass &clouds,
                                         qray::RhiProceduralSkyPass &sky,
                                         const std::string &probePath)
{
    qray::ShGlobalUniform probeUniform{};
    probeUniform.skyType = SKY_TYPE_PROCEDURAL;
    probeUniform.worldUpVector[2] = 1.0f;
    probeUniform.view[0] = probeUniform.view[5] = probeUniform.view[10] = probeUniform.view[15] = 1.0f;
    std::memcpy(probeUniform.viewPrev, probeUniform.view, sizeof(probeUniform.view));
    probeUniform.projection[0] = probeUniform.projection[5] = probeUniform.projection[10] = probeUniform.projection[11] = 1.0f;
    std::memcpy(probeUniform.projectionPrev, probeUniform.projection, sizeof(probeUniform.projection));
    const auto probe = Probe(device, frames, clouds, sky, probeUniform, probePath, false);
    Require(probe[40] > 0.999f && probe[41] < 0.06f && probe[42] < 0.008f && probe[43] < 1e-5f,
            "evalProceduralSunCloudTransmittance curve failed");

    const float zenithSun[3] = { 0.0f, 0.0f, 1.0f };
    qray::RhiProceduralSkyPass::Params cirrusNoSun = MakeHighHdrSunParams(zenithSun, 1.0f);
    cirrusNoSun.skyParams[2] = 0.0f;
    qray::RhiProceduralSkyPass::CosmicParams cirrusCp{};
    cirrusCp.cirrusParams[0] = 1.0f;
    cirrusCp.cirrusParams[1] = 0.02f;
    cirrusCp.cirrusParams[2] = 4.0f;
    cirrusCp.cirrusParams[3] = 9000.0f;
    cirrusCp.cirrusMotion[0] = 0.0f;
    cirrusCp.cirrusMotion[1] = 2.0f;
    sky.SetCosmicParams(cirrusCp);
    sky.Invalidate();
    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, cirrusNoSun);
    frames.EndSlot(0);
    const auto cirrusEnv = ReadCube(device, sky.GetEnvironmentTexture(), 0, 0);

    const uint32_t side = qray::RhiProceduralSkyPass::CUBEMAP_SIZE;
    struct PixelCoord
    {
        uint32_t x;
        uint32_t y;
    };
    PixelCoord best{ side / 2u, side / 2u };
    float minEnvAlpha = 1.0f;
    const size_t faceBase = size_t(4) * side * side;
    for (uint32_t y = 128u; y < side - 128u; ++y)
    {
        for (uint32_t x = 128u; x < side - 128u; ++x)
        {
            const float a = cirrusEnv[(faceBase + size_t(y) * side + x) * 4u + 3u];
            if (a < minEnvAlpha)
            {
                minEnvAlpha = a;
                best = { x, y };
            }
        }
    }
    Require(minEnvAlpha < 0.35f, "dense cirrus setup produced no opaque zenith wisp");

    const float ndcX = ((float(best.x) + 0.5f) / float(side)) * 2.0f - 1.0f;
    const float ndcY = ((float(best.y) + 0.5f) / float(side)) * 2.0f - 1.0f;
    float aimDir[3] = {
        ndcX * cirrusNoSun.faceBasis[12][0] - ndcY * cirrusNoSun.faceBasis[13][0] + cirrusNoSun.faceBasis[14][0],
        ndcX * cirrusNoSun.faceBasis[12][1] - ndcY * cirrusNoSun.faceBasis[13][1] + cirrusNoSun.faceBasis[14][1],
        ndcX * cirrusNoSun.faceBasis[12][2] - ndcY * cirrusNoSun.faceBasis[13][2] + cirrusNoSun.faceBasis[14][2],
    };
    const float aimLen = std::sqrt(aimDir[0] * aimDir[0] + aimDir[1] * aimDir[1] + aimDir[2] * aimDir[2]);
    aimDir[0] /= aimLen;
    aimDir[1] /= aimLen;
    aimDir[2] /= aimLen;

    const qray::RhiProceduralSkyPass::Params cirrusSun = MakeHighHdrSunParams(aimDir, 1.0f);
    qray::RhiProceduralSkyPass::Params cirrusAimBg = cirrusSun;
    cirrusAimBg.skyParams[2] = 0.0f;
    frames.BeginSlot(1);
    sky.Render(frames.GetCommandList(1), 1, cirrusAimBg);
    frames.EndSlot(1);
    const auto cirrusAimBgCube = ReadCube(device, sky.GetCubemapTexture(), 0, 0);

    frames.BeginSlot(0);
    sky.Render(frames.GetCommandList(0), 0, cirrusSun);
    frames.EndSlot(0);
    const auto cirrusCube = ReadCube(device, sky.GetCubemapTexture(), 0, 0);
    const size_t bestIdx = (faceBase + size_t(best.y) * side + best.x) * 4u;
    const float cirrusSunAdded = cirrusCube[bestIdx] - cirrusAimBgCube[bestIdx];
    Require(cirrusSunAdded < 2.0f, "cirrus layer failed to cover the 120-HDR sun disc");

    // Verify metadata flag when cosmic backdrop is disabled (prevents foreground cloud cutout).
    qray::PopulateProceduralSkyCosmicUniform(cirrusSun, cirrusCp, SKY_TYPE_PROCEDURAL, false, &probeUniform);
    Require(probeUniform.proceduralSkyCosmicMeta[0] == 0.0f && probeUniform.proceduralSkyCosmicMeta[2] > 0.005f,
            "AAA daylight cosmic meta failed to preserve foreground clouds and atmosphere");
    const qray::RhiProceduralSkyPass::CosmicParams cosmicCp =
        MakeTestCosmicParams(QR_COSMIC_SKY_STYLE_NEBULA_RIFT, 0.9f, 2.0f, 1.0f);
    qray::PopulateProceduralSkyCosmicUniform(cirrusSun, cosmicCp, SKY_TYPE_PROCEDURAL, false, &probeUniform);
    Require(probeUniform.proceduralSkyCosmicMeta[0] > 0.5f && probeUniform.proceduralSkyCosmicMeta[2] == 0.0f,
            "pure space cosmic meta failed to report zero atmosphere floor");

    sky.SetCosmicParams({});
    std::cout << "Sun cloud transmittance checks: T(1/0.5/0.3/0.08)=" << probe[40] << '/' << probe[41]
              << '/' << probe[42] << '/' << probe[43]
              << ", cirrusMinAlpha=" << minEnvAlpha << ", cirrusSunAdded=" << cirrusSunAdded << '\n';
}

void CheckCumulusCoversHighHdrSun(nvrhi::IDevice *device,
                                  qray::rhi::RhiFrameContext &frames,
                                  qray::RhiCloudsPass &clouds,
                                  qray::RhiProceduralSkyPass &sky)
{
    const float zenithSun[3] = { 0.0f, 0.0f, 1.0f };
    sky.SetCosmicParams({});
    qray::RhiProceduralSkyPass::Params cumulusSun = MakeHighHdrSunParams(zenithSun, 1.0f);
    cumulusSun.cloudColor[0] = cumulusSun.cloudColor[1] = cumulusSun.cloudColor[2] = 1.0f;
    cumulusSun.cloudAnchor[0] = 1600.0f;
    cumulusSun.cloudAnchor[1] = 3200.0f;
    cumulusSun.cloudParams[0] = 1.0f;
    cumulusSun.cloudParams[1] = 8.0f;
    cumulusSun.cloudParams[3] = 1.0f;
    qray::RhiCloudsPass::LayerParams cLayer{};
    std::memcpy(&cLayer, &cumulusSun, sizeof(cumulusSun));
    cLayer.cloudMarch[0] = 48.0f;
    cLayer.cloudMarch[2] = 0.35f;
    cLayer.cloudMarch[3] = 0.75f;
    qray::RhiCloudsPass::ShadowParams cShadow{};
    std::memcpy(cShadow.sunDirection, cumulusSun.sunDirection, sizeof(cShadow.sunDirection));
    cShadow.sunDirection[3] = cumulusSun.cloudLayer[0];
    cShadow.cloudLayer[0] = cumulusSun.cloudLayer[1];
    cShadow.cloudLayer[1] = 1.0f;
    cShadow.cloudLayer[2] = 8.0f;
    cShadow.cloudLayer[3] = 0.35f;
    frames.BeginSlot(0);
    const bool cChanged = clouds.Render(frames.GetCommandList(0), 0, cLayer, cShadow, 2);
    Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "rebind cumulus layer");
    sky.Render(frames.GetCommandList(0), 0, cumulusSun, cChanged);
    frames.EndSlot(0);
    const auto cumulusCube = ReadCube(device, sky.GetCubemapTexture(), 0, 16);
    const size_t zenithCenterIdx = (size_t(4) * 16u * 16u + 8u * 16u + 8u) * 4u;
    Require(cumulusCube[zenithCenterIdx] < 2.0f, "overcast cumulus failed to cover the 120-HDR sun disc");
    std::cout << "Cumulus high-HDR sun occlusion: centerR=" << cumulusCube[zenithCenterIdx] << '\n';
}

void CheckCelestialLayeringAndSunOcclusion(nvrhi::IDevice *device,
                                           qray::rhi::RhiFrameContext &frames,
                                           qray::RhiCloudsPass &clouds,
                                           qray::RhiProceduralSkyPass &sky,
                                           const std::string &probePath)
{
    CheckPlanetAndMoonEclipseSun(device, frames, sky);
    CheckAtmoDensityAttenuatesSun(device, frames, sky);
    CheckCloudsAndCirrusCoverHighHdrSun(device, frames, clouds, sky, probePath);
    CheckCumulusCoversHighHdrSun(device, frames, clouds, sky);
}

struct CloudsSmokeCliOptions
{
    bool skipPerf = false;
    std::string captureDir;
};

CloudsSmokeCliOptions ParseCloudsSmokeCliOptions(int argc, char **argv)
{
    CloudsSmokeCliOptions opts;
    for (int i = 3; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--skip-perf")
        {
            opts.skipPerf = true;
        }
        else if (opts.captureDir.empty())
        {
            opts.captureDir = argv[i];
        }
    }
    return opts;
}

void RunAaaAndCosmicSkyProbes(nvrhi::IDevice *device,
                              qray::rhi::RhiFrameContext &frames,
                              qray::RhiCloudsPass &clouds,
                              qray::RhiProceduralSkyPass &sky,
                              const std::string &probePath,
                              const CloudsSmokeCliOptions &opts)
{
    const std::string &captureDir = opts.captureDir;
    const double starsOnPeak = CheckAaaZenithAndStars(device, frames, sky);
    CheckAaaCloudEclipse(device, frames, clouds, sky, starsOnPeak);
    CheckAaaSunsetAsymmetryAndNightMoon(device, frames, sky);
    CheckZeroSunDirectionFinite(device, frames, clouds);
    CheckTwilightHorizonStarFade(device, frames, clouds, sky, probePath);
    CheckGodRaysCloudOcclusionRegressions(device, frames, clouds, sky, probePath);
    CheckCelestialLayeringAndSunOcclusion(device, frames, clouds, sky, probePath);
    if (!opts.skipPerf)
    {
        CheckProceduralSkyPerformance(device, frames, sky);
    }
    CheckCloudNoise3DLutAndPerf(device, frames, clouds, opts.skipPerf);
    CheckCoverageCoherenceScaleAndThickness(device, frames, clouds, sky, captureDir);
    CheckMoonlightAndSilverLining(device, frames, clouds, sky, captureDir);
    CheckCirrusLayer(device, frames, sky);
    CheckLowQualitySoftnessAndLowAltThick(device, frames, clouds, sky, captureDir);
    CheckTimeOfDayPresets(device, frames, clouds, sky, captureDir);
    CheckCosmicBackdropCacheAndGi(device, frames, sky);
    CheckCosmicDeepGalaxiesSeamlessAndSmooth(device, frames, sky, captureDir);
    CheckAnalyticPlanetsAndRingsProbe(device, frames, clouds, sky, probePath);
    CheckCloudsOccludeCosmicAndStars(device, frames, clouds, sky, probePath, captureDir);
}

static void CreateAndVerifyLazyCloudAndSkyPasses(nvrhi::IDevice *device,
                                                 qray::rhi::RhiFrameContext &frames,
                                                 const std::string &shaders,
                                                 qray::RhiCloudsPass &clouds,
                                                 qray::RhiProceduralSkyPass &sky)
{
    auto print = [](const char *s) { std::cerr << s << '\n'; };
    Require(clouds.Create(device, &frames, shaders.c_str(), print), "create cloud passes");
    Require(!clouds.AreResourcesAllocated() && clouds.GetLayerTexture() == nullptr &&
                clouds.GetShadowTexture() == nullptr && clouds.GetNoiseBakeCount() == 0u,
            "clouds pass must allocate lazily");
    Require(clouds.EnsureResourcesAllocated(2u), "allocate cloud resources");
    Require(sky.Create(device, &frames, shaders.c_str(), clouds.GetLayerTexture(), clouds.GetLayerSampler(), print),
            "create sky pass");
    Require(!sky.AreGpuResourcesAllocated() && sky.GetCubemapTexture() == nullptr &&
                sky.GetEnvironmentTexture() == nullptr,
            "procedural sky pass must allocate cubemaps lazily");
    Require(sky.SetCloudNoise(clouds.GetShapeNoiseTexture(), clouds.GetDetailNoiseTexture(),
                              clouds.GetNoiseSampler(), clouds.GetWeatherTexture()),
            "bind 3D cloud noise and weather map");
}

static void CheckSunDiscContrastAndEnergy(nvrhi::IDevice *device,
                                          qray::rhi::RhiFrameContext &frames,
                                          qray::RhiProceduralSkyPass &sky,
                                          const qray::RhiProceduralSkyPass::Params &baseParams)
{
    auto discParams = baseParams;
    discParams.skyTint[0] = discParams.skyTint[1] = discParams.skyTint[2] = 0;
    discParams.cloudParams[3] = 0;
    discParams.sunDirection[0] = discParams.sunDirection[1] = 0;
    discParams.sunDirection[2] = discParams.sunDirection[3] = 1;
    discParams.skyParams[0] = discParams.skyParams[2] = 1;
    std::array<double, 4> discEnergies{};
    const float discSizes[] = {0, 0.5f, 1, 2};
    for (uint32_t sizeIndex = 0; sizeIndex < std::size(discSizes); ++sizeIndex)
    {
        discParams.skyParams[3] = 0.025f * discSizes[sizeIndex];
        const uint32_t slot = sizeIndex % 2;
        frames.BeginSlot(slot);
        sky.Render(frames.GetCommandList(slot), slot, discParams);
        frames.EndSlot(slot);
        const auto discPixels = ReadCube(device, sky.GetCubemapTexture(), 0, 128);
        if (sizeIndex == 2)
        {
            auto discAt = [&](uint32_t x, uint32_t y)
            {
                return discPixels[(size_t(4) * 128 * 128 + size_t(y) * 128 + x) * 4];
            };
            Require(discAt(74, 64) > 0.95f, "sun disc fades across its body instead of at the rim");
            Require(discAt(76, 64) > 0.05f && discAt(76, 64) < 0.95f,
                    "sun-disc rim lost its antialiasing transition");
            Require(discAt(80, 64) == 0.0f, "sun disc leaks beyond its angular outline");
            std::cout << "Sun-disc contrast: interior=" << discAt(74, 64)
                      << ", rim=" << discAt(76, 64) << ", outside=" << discAt(80, 64) << '\n';
        }
        for (size_t i = 0; i < discPixels.size(); i += 4)
        {
            Require(std::isfinite(discPixels[i]), "sun-disc size produced non-finite light");
            discEnergies[sizeIndex] += discPixels[i];
            if (sizeIndex == 0)
                Require(discPixels[i] == 0 && discPixels[i + 3] == 1,
                        "zero sun-disc size retains the disc or its stationary motion region");
        }
    }
    Require(discEnergies[2] > 10 && std::abs(discEnergies[1] / discEnergies[2] - 0.25) < 0.02 &&
            std::abs(discEnergies[3] / discEnergies[2] - 4.0) < 0.08,
            "sun-disc area does not scale with its configured diameter");
    std::cout << "Sun-disc energy at size 0/0.5/1/2: " << discEnergies[0] << '/' << discEnergies[1]
              << '/' << discEnergies[2] << '/' << discEnergies[3] << '\n';
}

int main(int argc, char **argv)
{
    try
    {
        Require(argc >= 3, "usage: qray_clouds_smoke shader-folder probe-folder [capture-folder] [--skip-perf]");
        const CloudsSmokeCliOptions cliOpts = ParseCloudsSmokeCliOptions(argc, argv);
        VulkanTestContext gpu;
        {
            auto device = gpu.context.GetDevice();
            qray::rhi::RhiFrameContext frames;
            Require(frames.Create(device, 2), "create frame context");
            const std::string shaders = std::filesystem::absolute(argv[1]).string() + "/";
            const std::string probes = std::filesystem::absolute(argv[2]).string() + "/";
            qray::RhiCloudsPass clouds;
            qray::RhiProceduralSkyPass sky;
            CreateAndVerifyLazyCloudAndSkyPasses(device, frames, shaders, clouds, sky);
            auto captureSky = [&](const std::string &name)
            {
                if (cliOpts.captureDir.empty()) return;
                std::filesystem::create_directories(cliOpts.captureDir);
                const auto image = ReadCube(device, sky.GetCubemapTexture());
                std::ofstream out(cliOpts.captureDir + "/" + name, std::ios::binary);
                out.write(reinterpret_cast<const char *>(image.data()), image.size() * sizeof(float));
                Require(bool(out), "write sky capture");
            };
            qray::RhiProceduralSkyPass::Params p{};
            FillBasis(p);
            p.skyTint[0] = 0.125f;
            p.skyTint[1] = 0.25f;
            p.skyTint[2] = 0.5f;
            p.skyParams[0] = 1;
            p.sunDirection[2] = 1;
            frames.BeginSlot(0);
            sky.Render(frames.GetCommandList(0), 0, p);
            frames.EndSlot(0);
            CheckClear(ReadCube(device, sky.GetCubemapTexture()), p.skyTint);
            for (uint32_t mip = 0; mip < qray::RhiProceduralSkyPass::CUBEMAP_MIP_LEVELS; ++mip)
                CheckClear(ReadCube(device, sky.GetEnvironmentTexture(), mip), p.skyTint);
            std::cout << "Clear sky: all 6 faces and " << qray::RhiProceduralSkyPass::CUBEMAP_MIP_LEVELS
                      << " mips passed\n";

            p.skyParams[1] = 1;
            p.skyParams[2] = 6;
            p.skyParams[3] = 0.025f;
            p.cloudColor[0] = p.cloudColor[1] = p.cloudColor[2] = 1;
            p.cloudParams[0] = 0.4f;
            p.cloudParams[1] = 0.8f;
            p.cloudParams[2] = 1;
            p.cloudParams[3] = 1;
            p.sunDiscColor[0] = p.sunDiscColor[1] = p.sunDiscColor[2] = 1;
            p.sunDirection[0] = 0.3f;
            p.sunDirection[1] = 0.4f;
            p.sunDirection[2] = std::sqrt(0.75f);
            p.sunDirection[3] = 1;
            qray::RhiCloudsPass::LayerParams layer{};
            std::memcpy(&layer, &p, sizeof(p));
            layer.cloudLayer[0] = 3500;
            layer.cloudLayer[1] = 2250;
            layer.cloudLayer[2] = layer.cloudLayer[3] = 1;
            layer.cloudMarch[0] = 48;
            layer.cloudMarch[2] = 0.35f;
            layer.cloudMarch[3] = 0.75f;
            layer.cloudAnchor[0] = 3.075f;
            layer.cloudAnchor[1] = 11.4f;
            layer.cloudAnchor[2] = 1.95f;
            qray::RhiCloudsPass::ShadowParams shadow{};
            std::memcpy(shadow.sunDirection, p.sunDirection, sizeof(shadow.sunDirection));
            shadow.sunDirection[3] = layer.cloudLayer[0];
            shadow.cloudLayer[0] = layer.cloudLayer[1];
            shadow.cloudLayer[1] = p.cloudParams[0];
            shadow.cloudLayer[2] = p.cloudParams[1];
            shadow.cloudLayer[3] = layer.cloudMarch[2];
            shadow.cloudMarch[1] = layer.cloudParams[2];
            auto render = [&](uint32_t quality, uint32_t slot)
            {
                layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(quality));
                frames.BeginSlot(slot);
                bool changed = clouds.Render(frames.GetCommandList(slot), slot, layer, shadow, quality);
                Require(sky.SetCloudLayer(clouds.GetLayerTexture(), clouds.GetLayerSampler()), "rebind resized layer");
                sky.Render(frames.GetCommandList(slot), slot, p, changed);
                frames.EndSlot(slot);
                return changed;
            };
            Require(render(2, 1), "first cloud frame must render");
            auto values = ReadCube(device, clouds.GetLayerTexture());
            CheckLayer(values);
            size_t covered = 0;
            for (size_t i = 3; i < values.size(); i += 4) if (values[i] < 0.95f) ++covered;
            Require(covered > 1000 && covered < 3 * 1024 * 1024, "clouds are empty or extend below the horizon");
            std::cout << "Clouds: " << covered << " covered texels; lower face transparent\n";
            captureSky("sky.bin");
            Require(!render(2, 0), "identical cloud parameters must reuse the result");
            layer.cloudParams[2] = shadow.cloudMarch[1] = p.cloudParams[2] = 0;
            Require(render(2, 1), "stopping the wind must update the layer");
            layer.cloudColor[3] = p.cloudColor[3] = shadow.cloudMarch[0] = 30;
            Require(!render(2, 0), "a stopped wind must ignore the clock");
            layer.cloudAnchor[0] += 25;
            Require(render(2, 1), "camera translation must update a stationary layer");
            std::cout << "Stationary cache, clock freeze and camera translation passed\n";

            CheckStaggeredFaceConsistency(device, frames, clouds, sky, layer, shadow);

            const uint32_t qualities[] = {0, 1, 3, 4, 99, 0, 2};
            const uint32_t sizes[] = {384, 512, 2048, 2048, 2048, 384, 1024};
            const uint32_t shadowSizes[] = {512, 1024, 2048, 2048, 2048, 512, 1024};
            for (uint32_t i = 0; i < std::size(qualities); ++i)
            {
                const bool changed = render(qualities[i], i % 2);
                Require(changed || qualities[i] > QR_SKY_CLOUDS_MAX_QUALITY, "quality change must render");
                Require(clouds.GetLayerTexture()->getDesc().width == sizes[i], "quality did not change layer resolution");
                Require(clouds.GetShadowTexture()->getDesc().width == shadowSizes[i], "quality did not change shadow resolution");
                CheckLayer(ReadCube(device, clouds.GetLayerTexture(), 0, 16));
                std::cout << "Quality " << std::min(qualities[i], uint32_t(QR_SKY_CLOUDS_MAX_QUALITY))
                          << " (requested " << qualities[i] << "): " << sizes[i] << " pixels, fresh sky binding passed\n";
            }

            qray::ShGlobalUniform uniform{};
            uniform.skyType = SKY_TYPE_PROCEDURAL;
            uniform.worldUpVector[2] = 1;
            const auto placement = qray::RhiCloudsPass::MakeShadowPlacement(layer);
            std::memcpy(uniform.cloudShadowPlacement, placement.data(), 16);
            qray::RhiCloudsPass::LayerParams tinyLayer = layer;
            tinyLayer.cloudLayer[0] = 0.0f;
            tinyLayer.cloudLayer[1] = 0.0f;
            tinyLayer.sunDirection[2] = tinyLayer.sunDirection[3] = 1.0f;
            const auto tinyPlacement = qray::RhiCloudsPass::MakeShadowPlacement(tinyLayer);
            Require(std::abs(tinyPlacement[3] - 0.025f) < 1e-6f,
                    "cloud shadow extent was not floored in meters");
            std::memcpy(uniform.cameraPosition, layer.cloudAnchor, 12);
            const auto column = PickShadowColumn(device, clouds.GetShadowTexture(), placement.data());
            const float baseHeight = uniform.cameraPosition[2] + layer.cloudLayer[0];
            uniform.cameraPosition[0] = column[0] + p.sunDirection[0] * baseHeight / p.sunDirection[2];
            uniform.cameraPosition[1] = column[1] + p.sunDirection[1] * baseHeight / p.sunDirection[2];
            std::memcpy(uniform.cameraPositionPrev, uniform.cameraPosition, 12);
            uniform.cloudLayerMotion[0] = 25;
            uniform.cloudLayerMotion[1] = layer.cloudLayer[0];
            uniform.cloudLayerMotion[2] = layer.cloudLayer[1];
            uniform.cloudLayerMotion[3] = 1;
            uniform.timeDelta = 0.02f;
            uniform.view[0] = uniform.view[5] = uniform.view[10] = uniform.view[15] = 1;
            std::memcpy(uniform.viewPrev, uniform.view, 64);
            uniform.projection[0] = uniform.projection[5] = uniform.projection[10] = uniform.projection[11] = 1;
            std::memcpy(uniform.projectionPrev, uniform.projection, 64);
            auto probe = [&](bool push = false)
            {
                return Probe(device, frames, clouds, sky, uniform, probes + (push ? "CloudsPush.comp.spv" : "CloudsProbe.comp.spv"), push);
            };
            auto result = probe();
            Require(result[16] > 0.2f && result[17] > 0.2f && result[18] == 1024.0f,
                    "the march seed must differ from its neighbours, not be a field they share");
            const float centre = layer.cloudLayer[0] + 0.3f * layer.cloudLayer[1];
            Require(std::abs(result[0]) < 1e-6 && std::abs(result[1]) < 1e-6, "stationary camera has infinite-sky motion");
            Require(std::abs(result[2] - 0.5f * uniform.timeDelta * 25 * 0.75f / centre) < 1e-6 &&
                    std::abs(result[3] - 0.5f * uniform.timeDelta * 25 * 0.30f / centre) < 1e-6,
                    "cloud wind motion disagrees with projected displacement");
            Require(result[4] >= 0 && result[4] <= result[5] + 1e-4f && result[5] <= 1 &&
                    std::abs(result[6] - 1) < 1e-4 && std::abs(result[7] - 1) < 1e-4, "shadow height interpolation or map fade is wrong");
            Require(result[4] < 0.98f && std::abs(result[4] - std::exp(-column[2])) < 0.003f,
                    "world sun does not read the baked cloud optical depth");
            std::cout << "Sun shadow below/inside/above layer: " << result[4] << '/' << result[5] << '/' << result[6] << '\n';
            auto pushResult = probe(true);
            Require(pushResult[15] == 2 && std::abs(pushResult[4] - result[4]) < 1e-4f,
                    "god-rays shadow layout lost its volume or push constants");

            const float litVisibility = result[4];
            layer.sunDirection[3] = p.sunDirection[3] = 0;
            layer.cloudParams[1] *= 2;
            p.cloudParams[1] = layer.cloudParams[1];
            shadow.cloudLayer[2] = layer.cloudParams[1];
            Require(render(2, 0), "turning off the sun must update the layer");
            uniform.cloudShadowPlacement[0] = 0;
            Require(probe()[4] == 1, "sunless clouds retain a world shadow");
            layer.sunDirection[3] = p.sunDirection[3] = 1;
            Require(render(2, 1), "turning on the sun must update the layer");
            uniform.cloudShadowPlacement[0] = 1;
            Require(probe()[4] < litVisibility * 0.9f, "sun activation reused a shadow from before the density edit");
            std::cout << "Sun toggle and density edit rebuilt the shadow volume\n";
            uniform.cloudLayerMotion[0] = 0;
            uniform.cameraPositionPrev[0] -= 2.5f;
            uniform.cameraPositionPrev[1] += 1.25f;
            result = probe();
            Require(std::abs(result[2] - 1.25f / centre) < 1e-6 && std::abs(result[3] + 0.625f / centre) < 1e-6,
                    "stationary clouds lost camera parallax");
            uniform.cloudLayerMotion[1] = uniform.cloudLayerMotion[2] = 0;
            uniform.cloudShadowPlacement[0] = 0;
            uniform.cloudLayerMotion[0] = 0.3f;
            result = probe();
            Require(std::abs(result[2]) < 1e-6 && std::abs(result[3]) < 1e-6,
                    "a missing cloud layer must not apply wind motion");
            uniform.cloudLayerMotion[3] = 0;
            result = probe();
            Require(std::abs(result[2]) < 1e-6 && std::abs(result[3]) < 1e-6 && result[4] == 1 && result[5] == 1,
                    "disabled clouds retain motion or shadow");
            std::cout << "Wind, parallax, disabled layer and god-rays push constants passed\n";

            std::memcpy(uniform.cameraPositionPrev, uniform.cameraPosition, 12);
            uniform.cloudLayerMotion[3] = 1;
            Require(std::abs(qray::RhiCloudsPass::GetWindSpeed(1.0f, 35.0f) - 1.0f) < 1e-6f &&
                    std::abs(qray::RhiCloudsPass::GetWindSpeed(2.0f, 35.0f) - 2.0f) < 1e-6f,
                    "cloud wind reference altitude is not metric");
            const float windCases[][3] = {{0.3f, 3500, 2250}, {4, 250, 125}, {-0.7f, 35, 22.5f}};
            const float directions[][3] = {{0, 0, 1}, {0.6f, 0.2f, 1}, {1, 0.5f, 0.2f}};
            for (const auto &setting : windCases)
            {
                const float wind = qray::RhiCloudsPass::GetWindSpeed(setting[0], setting[1]);
                for (const auto &direction : directions)
                {
                    std::memcpy(uniform.worldUpVector, direction, 12);
                    uniform.cloudLayerMotion[0] = wind;
                    uniform.cloudLayerMotion[1] = setting[1];
                    uniform.cloudLayerMotion[2] = setting[2];
                    const auto volumeMotion = probe();
                    const float centreHeight = setting[1] + 0.3f * setting[2];
                    Require(std::abs(volumeMotion[2] - 0.5f * uniform.timeDelta * wind * 0.75f / centreHeight) < 1e-6 &&
                            std::abs(volumeMotion[3] - 0.5f * uniform.timeDelta * wind * 0.30f / centreHeight) < 1e-6,
                            "volumetric wind motion disagrees with the projected layer displacement");
                }
            }
            std::cout << "Volume wind passed at zenith and grazing angles for three layer scales\n";

            layer.cloudLayer[0] = shadow.sunDirection[3] = 250;
            layer.cloudLayer[1] = shadow.cloudLayer[0] = 125;
            p.cloudParams[0] = layer.cloudParams[0] = shadow.cloudLayer[1] = 1;
            p.cloudParams[1] = layer.cloudParams[1] = shadow.cloudLayer[2] = 8;
            uniform.cloudLayerMotion[1] = 250;
            uniform.cloudLayerMotion[2] = 125;
            std::memcpy(uniform.cameraPositionPrev, uniform.cameraPosition, 12);
            for (uint32_t quality : {0u, 2u})
            {
                for (float speed : {2.0f, 4.0f})
                {
                    const float wind = qray::RhiCloudsPass::GetWindSpeed(speed, 250);
                    p.cloudParams[2] = layer.cloudParams[2] = shadow.cloudMarch[1] = wind;
                    uniform.cloudLayerMotion[0] = wind;
                    for (uint32_t frame = 0; frame < 3; ++frame)
                    {
                        p.cloudColor[3] = layer.cloudColor[3] = shadow.cloudMarch[0] = 0.1f * frame;
                        Require(render(quality, frame % 2), "fast-wind sun test must render");
                        std::memcpy(uniform.worldUpVector, p.sunDirection, 12);
                        const auto discProbe = probe();
                        Require(discProbe[11] < 1e-6f && std::abs(discProbe[2]) > 1e-5f,
                                "the sun's reprojection inherits cloud wind when occluded");
                        uniform.worldUpVector[0] += 0.1f;
                        Require(probe()[11] > 0.999f, "clouds outside the sun lost their wind reprojection");
                    }
                }
            }
            std::cout << "Sun motion remains anchored under cloud occlusion at wind speeds 2 and 4\n";

            CheckSunDiscContrastAndEnergy(device, frames, sky, p);

            p.cloudParams[0] = layer.cloudParams[0] = shadow.cloudLayer[1] = 0.4f;
            p.cloudParams[2] = layer.cloudParams[2] = shadow.cloudMarch[1] = 0;
            p.cloudParams[1] = layer.cloudParams[1] = shadow.cloudLayer[2] = 0.8f;
            const float scales[][2] = {{3500, 2250}, {250, 125}, {35, 22.5f}};
            for (const auto &scale : scales)
            {
                layer.cloudLayer[0] = shadow.sunDirection[3] = scale[0];
                layer.cloudLayer[1] = shadow.cloudLayer[0] = scale[1];
                Require(render(1, 0), "medium comparison frame must render");
                captureSky("medium-" + std::to_string(int(scale[0])) + ".bin");
                const auto medium = ReadCube(device, sky.GetEnvironmentTexture(), 2);
                Require(render(0, 1), "low must render a volumetric layer");
                const auto low = ReadCube(device, sky.GetEnvironmentTexture(), 2);
                CheckLayer(ReadCube(device, clouds.GetLayerTexture()));
                double error = 0;
                double energy = 0;
                for (size_t i = 0; i < low.size(); ++i)
                {
                    if (i % 4 == 3) continue;
                    const double delta = low[i] - medium[i];
                    error += delta * delta;
                    energy += double(medium[i]) * medium[i];
                }
                const double relativeError = std::sqrt(error / std::max(energy, 1e-12));
                std::cout << "Low/medium RMS at " << scale[0] << '/' << scale[1] << ": " << relativeError << '\n';
                Require(relativeError < 0.08, "low clouds lost the shape or lighting of medium");
                const auto lowPlacement = qray::RhiCloudsPass::MakeShadowPlacement(layer);
                const auto lowColumn = PickShadowColumn(device, clouds.GetShadowTexture(), lowPlacement.data());
                Require(lowColumn[2] > 0.01f, "low clouds lost their sunlight shadow");
                Require(!render(0, 0), "stationary low clouds must reuse their result");
                captureSky("low-" + std::to_string(int(scale[0])) + ".bin");
            }

            for (uint32_t quality : {0u, 1u})
            {
                std::array<float, 12> timings;
                for (uint32_t sample = 0; sample < timings.size() + 4; ++sample)
                {
                    layer.cloudColor[3] = shadow.cloudMarch[0] = float(sample + 1);
                    layer.cloudParams[2] = shadow.cloudMarch[1] = 1;
                    layer.cloudMarch[0] = float(qray::RhiCloudsPass::GetViewSteps(quality));
                    auto timer = device->createTimerQuery();
                    const uint32_t slot = sample % 2;
                    frames.BeginSlot(slot);
                    auto cmd = frames.GetCommandList(slot);
                    cmd->beginTimerQuery(timer);
                    Require(clouds.Render(cmd, slot, layer, shadow, quality), "animated timing frame must render");
                    cmd->endTimerQuery(timer);
                    frames.EndSlot(slot);
                    device->waitForIdle();
                    const float milliseconds = device->getTimerQueryTime(timer) * 1000;
                    if (sample >= 4) timings[sample - 4] = milliseconds;
                }
                std::sort(timings.begin(), timings.end());
                std::cout << "Cloud GPU median, quality " << quality << ": " << timings[timings.size() / 2]
                          << " ms (" << timings.front() << '-' << timings.back() << ")\n";
            }

            p.skyParams[1] = layer.skyParams[1] = 0;
            Require(!render(2, 1), "zero opacity recorded a volume march");
            CheckClear(ReadCube(device, sky.GetEnvironmentTexture(), 0, 16), p.skyTint);
            p.skyParams[1] = layer.skyParams[1] = 1;
            p.cloudParams[3] = layer.cloudParams[3] = 0;
            Require(!render(2, 0), "disabled clouds recorded a volume march");
            CheckClear(ReadCube(device, sky.GetEnvironmentTexture(), 0, 16), p.skyTint);

            RunAaaAndCosmicSkyProbes(device, frames, clouds, sky, probes + "CloudsProbe.comp.spv", cliOpts);

            frames.WaitForIdle();
        }
        Require(gpu.errors == 0, "Vulkan/NVRHI validation errors=" + std::to_string(gpu.errors.load()));
        std::cout << "Cloud GPU regression passed\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
