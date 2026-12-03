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
#include <cmath>
#include <filesystem>
#include <fstream>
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

std::array<float, 24> Probe(nvrhi::IDevice *device, qray::rhi::RhiFrameContext &frames,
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
    desc.byteSize = 96;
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
    cmd->copyBuffer(readback, 0, output, 0, 96);
    cmd->close();
    device->executeCommandList(cmd);
    device->waitForIdle();
    auto data = device->mapBuffer(readback, nvrhi::CpuAccessMode::Read);
    Require(data != nullptr, "map probe result");
    std::array<float, 24> result;
    std::memcpy(result.data(), data, 96);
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
    aaa.cloudParams[0] = 0.0f;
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

float MeasureSkyPassMedianMs(nvrhi::IDevice *device,
                             qray::rhi::RhiFrameContext &frames,
                             qray::RhiProceduralSkyPass &sky,
                             qray::RhiProceduralSkyPass::Params aaa,
                             bool staggeredPartial)
{
    static constexpr uint32_t offsets[3] = { 0u, 2u, 4u };
    static constexpr uint32_t counts[3] = { 2u, 2u, 1u };
    std::array<float, 12> timings{};
    for (uint32_t sample = 0; sample < timings.size() + 4u; ++sample)
    {
        aaa.cloudColor[3] = 10.0f + 0.05f * float(sample);
        const uint32_t phase = sample % 3u;
        const uint32_t offset = staggeredPartial ? offsets[phase] : 0u;
        const uint32_t count = staggeredPartial ? counts[phase] : qray::RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
        auto timer = device->createTimerQuery();
        const uint32_t slot = sample % 2u;
        frames.BeginSlot(slot);
        auto cmd = frames.GetCommandList(slot);
        cmd->beginTimerQuery(timer);
        sky.Render(cmd, slot, aaa, true, offset, count);
        cmd->endTimerQuery(timer);
        frames.EndSlot(slot);
        device->waitForIdle();
        const float milliseconds = device->getTimerQueryTime(timer) * 1000.0f;
        if (sample >= 4u)
        {
            timings[sample - 4u] = milliseconds;
        }
    }
    std::sort(timings.begin(), timings.end());
    return timings[timings.size() / 2u];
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

    const float fullMedianMs = MeasureSkyPassMedianMs(device, frames, sky, aaa, false);
    Require(sky.GetAtmoDispatchCount() == atmoBase, "cloud timing loop must not re-dispatch AtmoLut");
    const float partialMedianMs = MeasureSkyPassMedianMs(device, frames, sky, aaa, true);
    Require(sky.GetAtmoDispatchCount() == atmoBase, "partial cloud timing loop must not re-dispatch AtmoLut");

    std::cout << "Procedural sky GPU median (animated AAA): full6=" << fullMedianMs
              << " ms, partial=" << partialMedianMs << " ms\n";
    Require(fullMedianMs < 0.50f,
            "full 6-face AAA procedural sky exceeded 0.50 ms GPU budget: " + std::to_string(fullMedianMs));
    Require(partialMedianMs < 0.25f,
            "staggered partial-face AAA procedural sky exceeded 0.25 ms GPU budget: " + std::to_string(partialMedianMs));
}

int main(int argc, char **argv)
{
    try
    {
        Require(argc >= 3, "usage: qray_clouds_smoke shader-folder probe-folder [capture-folder]");
        VulkanTestContext gpu;
        {
            auto device = gpu.context.GetDevice();
            qray::rhi::RhiFrameContext frames;
            Require(frames.Create(device, 2), "create frame context");
            auto print = [](const char *s) { std::cerr << s << '\n'; };
            const std::string shaders = std::filesystem::absolute(argv[1]).string() + "/";
            const std::string probes = std::filesystem::absolute(argv[2]).string() + "/";
            qray::RhiCloudsPass clouds;
            Require(clouds.Create(device, &frames, shaders.c_str(), print), "create cloud passes");
            qray::RhiProceduralSkyPass sky;
            Require(sky.Create(device, &frames, shaders.c_str(), clouds.GetLayerTexture(), clouds.GetLayerSampler(), print), "create sky pass");
            auto captureSky = [&](const std::string &name)
            {
                if (argc <= 3) return;
                std::filesystem::create_directories(argv[3]);
                const auto image = ReadCube(device, sky.GetCubemapTexture());
                std::ofstream out(std::string(argv[3]) + "/" + name, std::ios::binary);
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
            p.cloudParams[0] = layer.cloudParams[0] = shadow.cloudLayer[1] = 0;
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

            auto discParams = p;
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

            const double starsOnPeak = CheckAaaZenithAndStars(device, frames, sky);
            CheckAaaCloudEclipse(device, frames, clouds, sky, starsOnPeak);
            CheckAaaSunsetAsymmetryAndNightMoon(device, frames, sky);
            CheckZeroSunDirectionFinite(device, frames, clouds);
            CheckTwilightHorizonStarFade(device, frames, clouds, sky, probes + "CloudsProbe.comp.spv");
            CheckProceduralSkyPerformance(device, frames, sky);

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
