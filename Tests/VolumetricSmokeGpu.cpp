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

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "LightManager.h"
#include "Matrix.h"
#include "RHI/NvrhiContext.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiLightShaftVolumePass.h"
#include "RHI/RhiPipeline.h"
#include "RHI/RhiRtGodRaysPass.h"
#include "RHI/RhiShadowMapPass.h"
#include "RHI/RhiTextureTable.h"
#include "RHI/RhiVolumetricSmokePass.h"
#include "UnderwaterLiquidClouds.h"
#include "VolumetricSmoke.h"
#include "Generated/ShaderCommonC.h"
#include "Generated/ShaderCommonCFramebuf.h"

namespace
{

void CheckVk(VkResult result)
{
    if (result != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan call failed with VkResult " + std::to_string(result));
    }
}

void Require(bool cond, const std::string &msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

float DecodeHalf(uint16_t bits)
{
    const unsigned exponent = (bits >> 10u) & 31u;
    float value = exponent == 0u ? std::ldexp(float(bits & 1023u), -24)
        : exponent == 31u ? std::bit_cast<float>(uint32_t(0x7f800000u | ((bits & 1023u) << 13u)))
        : std::ldexp(1.0f + float(bits & 1023u) / 1024.0f, int(exponent) - 15);
    return (bits & 0x8000u) ? -value : value;
}

struct RtVulkanTestContext
{
    std::atomic_uint errors{ 0 };
    bool validationActive = false;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkDevice vkDevice = VK_NULL_HANDLE;
    qray::NvrhiContext context;

    static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT *data,
        void *userData)
    {
        auto *self = static_cast<RtVulkanTestContext *>(userData);
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
        {
            self->errors++;
        }
        std::cerr << data->pMessage << '\n';
        return VK_FALSE;
    }

    RtVulkanTestContext()
    {
        InitInstance();
        InitDevice();
    }

    ~RtVulkanTestContext()
    {
        context.Shutdown();
        if (vkDevice != VK_NULL_HANDLE)
        {
            vkDestroyDevice(vkDevice, nullptr);
        }
        if (messenger != VK_NULL_HANDLE)
        {
            auto destroyFn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroyFn != nullptr)
            {
                destroyFn(instance, messenger, nullptr);
            }
        }
        if (instance != VK_NULL_HANDLE)
        {
            vkDestroyInstance(instance, nullptr);
        }
    }

    void InitInstance()
    {
        uint32_t layerCount = 0;
        CheckVk(vkEnumerateInstanceLayerProperties(&layerCount, nullptr));
        std::vector<VkLayerProperties> layers(layerCount);
        CheckVk(vkEnumerateInstanceLayerProperties(&layerCount, layers.data()));

        std::vector<const char *> enabledLayers;
        for (const auto &l : layers)
        {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0)
            {
                enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
            }
        }
        validationActive = !enabledLayers.empty();

        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "QuakeRay VolumetricSmoke GPU Test";
        app.apiVersion = VK_API_VERSION_1_3;

        VkDebugUtilsMessengerCreateInfoEXT debugInfo{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        debugInfo.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        debugInfo.messageType =
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debugInfo.pfnUserCallback = DebugCallback;
        debugInfo.pUserData = this;

        const char *instExt = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkInstanceCreateInfo ci{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        ci.pNext = &debugInfo;
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = 1;
        ci.ppEnabledExtensionNames = &instExt;
        ci.enabledLayerCount = static_cast<uint32_t>(enabledLayers.size());
        ci.ppEnabledLayerNames = enabledLayers.data();
        CheckVk(vkCreateInstance(&ci, nullptr, &instance));

        auto createFn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        CheckVk(createFn(instance, &debugInfo, nullptr, &messenger));
    }

    void InitDevice()
    {
        uint32_t devCount = 0;
        CheckVk(vkEnumeratePhysicalDevices(instance, &devCount, nullptr));
        Require(devCount > 0, "no Vulkan physical device");
        std::vector<VkPhysicalDevice> physDevices(devCount);
        CheckVk(vkEnumeratePhysicalDevices(instance, &devCount, physDevices.data()));

        VkPhysicalDevice physical = physDevices[0];
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(physical, &props);
        std::cout << "GPU: " << props.deviceName << "; validation=" << validationActive << '\n';

        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qCount, queues.data());
        uint32_t family = 0;
        while (family < qCount &&
               (queues[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) !=
                   (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
        {
            family++;
        }
        Require(family < qCount, "no graphics+compute queue");

        VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtPipeline{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR
        };
        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        rayQuery.pNext = &rtPipeline;
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR
        };
        accel.pNext = &rayQuery;
        VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        f13.pNext = &accel;
        VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        f12.pNext = &f13;
        VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f12;
        vkGetPhysicalDeviceFeatures2(physical, &f2);
        Require(rayQuery.rayQuery == VK_TRUE && accel.accelerationStructure == VK_TRUE &&
                    rtPipeline.rayTracingPipeline == VK_TRUE,
                "GPU lacks ray tracing / ray query / acceleration structure");

        const char *devExts[4] =
        {
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
        };
        float priority = 1.0f;
        VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        qci.queueFamilyIndex = family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;

        VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        dci.pNext = &f12;
        dci.pEnabledFeatures = &f2.features;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 4;
        dci.ppEnabledExtensionNames = devExts;
        CheckVk(vkCreateDevice(physical, &dci, nullptr, &vkDevice));

        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(vkDevice, family, 0, &queue);

        const char *instExt = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        qray::NvrhiDeviceInfo info;
        info.instance = instance;
        info.physicalDevice = physical;
        info.device = vkDevice;
        info.graphicsQueue = queue;
        info.graphicsQueueIndex = family;
        info.instanceExtensions = &instExt;
        info.instanceExtensionCount = 1;
        info.deviceExtensions = devExts;
        info.deviceExtensionCount = 4;
        info.bufferDeviceAddressSupported = f12.bufferDeviceAddress == VK_TRUE;

        std::string err;
        auto print = [this](const char *s)
        {
            std::cerr << s << '\n';
            if (std::strstr(s, "ERROR"))
            {
                errors++;
            }
        };
        Require(context.Init(info, print, err), err);
    }
};

struct LightSetup
{
    nvrhi::BindingLayoutHandle layout;
    nvrhi::BindingSetHandle set;
    nvrhi::BufferHandle lightSources;
    nvrhi::BufferHandle clusterSkyVis;
    nvrhi::BufferHandle dtalMembers;
    nvrhi::BufferHandle lightGridOffsets;
    nvrhi::BufferHandle lightGridIds;
    nvrhi::BufferHandle lightGridCounts;
    nvrhi::BufferHandle lightVolumeProbes;
    nvrhi::BufferHandle transparencyFroxels;
    nvrhi::BufferHandle lightVolumeLocal;
    nvrhi::TextureHandle lightVolumeOctaColor;
    nvrhi::TextureHandle lightVolumeOctaVis;
};

nvrhi::BufferHandle CreateGpuBuf(nvrhi::IDevice *dev, uint64_t bytes, uint32_t stride, bool uav, const char *name)
{
    nvrhi::BufferDesc d;
    d.byteSize = bytes;
    d.structStride = stride;
    d.canHaveUAVs = uav;
    d.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    d.keepInitialState = true;
    d.debugName = name;
    auto b = dev->createBuffer(d);
    Require(b != nullptr, std::string("createBuffer ") + name);
    return b;
}

LightSetup CreateLightSetup(nvrhi::IDevice *dev, const float sunDir[3], const float sunColor[3])
{
    LightSetup ls;
    nvrhi::BindingLayoutDesc ld;
    ld.visibility = nvrhi::ShaderType::All;
    ld.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                             .setShaderResourceOffset(0)
                             .setUnorderedAccessViewOffset(0));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS));
    ls.layout = dev->createBindingLayout(ld);

    ls.lightSources = CreateGpuBuf(dev, sizeof(qray::ShLightEncoded) * 4u, sizeof(qray::ShLightEncoded), false, "lights");
    ls.clusterSkyVis = CreateGpuBuf(dev, sizeof(uint32_t) * qray::LightManager::CLUSTER_SKY_VIS_WORD_COUNT, sizeof(uint32_t), false, "cSky");
    ls.dtalMembers = CreateGpuBuf(dev, sizeof(qray::ShDtalMember), sizeof(qray::ShDtalMember), false, "dtal");
    ls.lightGridOffsets = CreateGpuBuf(dev, sizeof(uint32_t) * 64u, sizeof(uint32_t), false, "lgOff");
    ls.lightGridIds = CreateGpuBuf(dev, sizeof(uint32_t) * 64u, sizeof(uint32_t), false, "lgIds");
    ls.lightGridCounts = CreateGpuBuf(dev, sizeof(uint32_t) * 64u, sizeof(uint32_t), false, "lgCnt");
    ls.lightVolumeProbes = CreateGpuBuf(dev, uint64_t(24576u) * 64u, 64u, true, "lvProbes");
    ls.transparencyFroxels = CreateGpuBuf(dev, uint64_t(32u * 32u * 16u) * 48u, 48u, true, "tFrox");
    ls.lightVolumeLocal = CreateGpuBuf(dev, 16u, 16u, false, "lvLocal");

    nvrhi::TextureDesc octaColDesc;
    octaColDesc.dimension = nvrhi::TextureDimension::Texture2D;
    octaColDesc.width = 10u;
    octaColDesc.height = 10u;
    octaColDesc.format = nvrhi::Format::R32_UINT;
    octaColDesc.isUAV = true;
    octaColDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    octaColDesc.keepInitialState = true;
    ls.lightVolumeOctaColor = dev->createTexture(octaColDesc);
    Require(ls.lightVolumeOctaColor != nullptr, "create octa color tex");

    nvrhi::TextureDesc octaVisDesc = octaColDesc;
    octaVisDesc.format = nvrhi::Format::RG16_FLOAT;
    ls.lightVolumeOctaVis = dev->createTexture(octaVisDesc);
    Require(ls.lightVolumeOctaVis != nullptr, "create octa vis tex");

    nvrhi::BindingSetDesc sd;
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES, ls.lightSources));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS, ls.clusterSkyVis));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS, ls.dtalMembers));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS, ls.lightGridOffsets));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS, ls.lightGridIds));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS, ls.lightGridCounts));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, ls.lightVolumeProbes));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, ls.transparencyFroxels));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL, ls.lightVolumeLocal));
    sd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, ls.lightVolumeOctaColor));
    sd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, ls.lightVolumeOctaVis));
    ls.set = dev->createBindingSet(sd, ls.layout);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->clearBufferUInt(ls.lightVolumeProbes, 0u);
    cmd->clearBufferUInt(ls.transparencyFroxels, 0u);
    cmd->clearBufferUInt(ls.lightGridOffsets, 0u);
    cmd->clearBufferUInt(ls.lightGridCounts, 0u);
    cmd->clearTextureUInt(ls.lightVolumeOctaColor, nvrhi::AllSubresources, 0u);
    cmd->clearTextureFloat(ls.lightVolumeOctaVis, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    qray::ShLightEncoded sun{};
    sun.lightType = LIGHT_TYPE_DIRECTIONAL;
    sun.color[0] = sunColor[0];
    sun.color[1] = sunColor[1];
    sun.color[2] = sunColor[2];
    sun.data_0[0] = sunDir[0];
    sun.data_0[1] = sunDir[1];
    sun.data_0[2] = sunDir[2];
    sun.data_0[3] = 0.05f;
    cmd->writeBuffer(ls.lightSources, &sun, sizeof(sun), 0);

    std::vector<uint32_t> skyVis(qray::LightManager::CLUSTER_SKY_VIS_WORD_COUNT, 0xFFFFFFFFu);
    cmd->writeBuffer(ls.clusterSkyVis, skyVis.data(), skyVis.size() * sizeof(uint32_t), 0);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return ls;
}

nvrhi::rt::AccelStructHandle CreateMinimalTlas(nvrhi::IDevice *dev)
{
    const float tri[9] = { 900.f, 900.f, -900.f, 901.f, 900.f, -900.f, 900.f, 901.f, -900.f };
    const uint32_t idx[3] = { 0u, 1u, 2u };

    nvrhi::BufferDesc vd;
    vd.byteSize = sizeof(tri);
    vd.isAccelStructBuildInput = true;
    vd.initialState = nvrhi::ResourceStates::CopyDest;
    vd.keepInitialState = true;
    auto vBuf = dev->createBuffer(vd);

    nvrhi::BufferDesc id;
    id.byteSize = sizeof(idx);
    id.isAccelStructBuildInput = true;
    id.initialState = nvrhi::ResourceStates::CopyDest;
    id.keepInitialState = true;
    auto iBuf = dev->createBuffer(id);

    nvrhi::rt::GeometryTriangles tris;
    tris.setVertexBuffer(vBuf).setVertexFormat(nvrhi::Format::RGB32_FLOAT)
        .setVertexStride(12).setVertexCount(3)
        .setIndexBuffer(iBuf).setIndexFormat(nvrhi::Format::R32_UINT).setIndexCount(3);
    nvrhi::rt::GeometryDesc geom;
    geom.setTriangles(tris);

    nvrhi::rt::AccelStructDesc blasDesc;
    blasDesc.bottomLevelGeometries = { geom };
    auto blas = dev->createAccelStruct(blasDesc);

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(1);
    auto tlas = dev->createAccelStruct(tlasDesc);

    nvrhi::rt::InstanceDesc inst;
    inst.setBLAS(blas.Get()).setInstanceMask(INSTANCE_MASK_WORLD_0);
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    inst.setTransform(identity);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(vBuf, tri, sizeof(tri));
    cmd->writeBuffer(iBuf, idx, sizeof(idx));
    cmd->buildBottomLevelAccelStruct(blas.Get(), &geom, 1);
    cmd->buildTopLevelAccelStruct(tlas.Get(), &inst, 1);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tlas;
}

qray::ShGlobalUniform BuildTestUniform(uint32_t w, uint32_t h, const float worldUp[3], float sunScale)
{
    qray::ShGlobalUniform u{};
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    qray::Matrix::GetViewMatrix(u.view, cam, 0.0f, 0.0f, 0.0f);
    qray::Matrix::Inverse(u.invView, u.view);
    qray::Matrix::MakeProjectionMatrix(u.projection, float(w) / float(h), 1.0f, 0.1f, 500.0f);
    qray::Matrix::Inverse(u.invProjection, u.projection);
    float volumeProj[16] = {};
    qray::Matrix::MakeProjectionMatrix(volumeProj, float(w) / float(h), 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(u.volumeViewProj, u.view, volumeProj);
    qray::Matrix::Inverse(u.volumeViewProjInv, u.volumeViewProj);
    u.volumeCameraNear = 0.1f;
    u.volumeCameraFar = 50.0f;
    u.renderWidth = static_cast<float>(w);
    u.renderHeight = static_cast<float>(h);
    u.upscaledRenderWidth = static_cast<float>(w);
    u.upscaledRenderHeight = static_cast<float>(h);
    u.rayLength = 500.0f;
    u.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    u.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    u.directionalLightExists = sunScale > 0.0f ? 1u : 0u;
    u.skyColorMultiplier = sunScale;
    u.skyLightMultiplier = sunScale;
    u.skyColorDefault[0] = 0.08f;
    u.skyColorDefault[1] = 0.09f;
    u.skyColorDefault[2] = 0.12f;
    u.worldUpVector[0] = worldUp[0];
    u.worldUpVector[1] = worldUp[1];
    u.worldUpVector[2] = worldUp[2];
    u.smokeWindX = 0.5f;
    u.smokeWindY = 0.2f;
    u.smokeWindZ = 0.8f;
    return u;
}

qray::VolumetricSmokePuff MakeTestPuff(float x, float y, float z, float radius, uint32_t color, float seed)
{
    qray::VolumetricSmokePuff p{};
    p.centerRadius[0] = x;
    p.centerRadius[1] = y;
    p.centerRadius[2] = z;
    p.centerRadius[3] = radius;
    p.ageSeedAlphaDens[0] = 0.15f;
    p.ageSeedAlphaDens[1] = seed;
    p.ageSeedAlphaDens[2] = 1.0f;
    p.ageSeedAlphaDens[3] = 2.2f;
    p.noiseParams[0] = 0.6f;
    p.noiseParams[1] = 1.2f;
    p.noiseParams[2] = 2.0f;
    p.noiseParams[3] = 0.4f;
    p.lookParams[0] = 0.35f;
    p.lookParams[1] = 0.25f;
    p.lookParams[2] = 1.3f;
    p.lookParams[3] = 1.4f;
    p.packedColor = color;
    p.cluster = 1u;
    return p;
}

struct SmokeTestEnv
{
    nvrhi::IDevice *dev = nullptr;
    qray::rhi::RhiFrameContext *fc = nullptr;
    qray::rhi::RhiTextureTable *tt = nullptr;
    qray::RhiVolumetricSmokePass *pass = nullptr;
    qray::RhiLightShaftVolumePass *froxelPass = nullptr;
    nvrhi::IBuffer *uBuf = nullptr;
    nvrhi::rt::IAccelStruct *tlas = nullptr;
    const LightSetup *ls = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
};

qray::RhiLightShaftVolumePass::Params BuildSmokeFroxelParams()
{
    qray::RhiLightShaftVolumePass::Params fp{};
    fp.volumeSizeX = qray::RhiLightShaftVolumePass::VOLUME_SIZE_X;
    fp.volumeSizeY = qray::RhiLightShaftVolumePass::VOLUME_SIZE_Y;
    fp.volumeSizeZ = qray::RhiLightShaftVolumePass::VOLUME_SIZE_Z;
    fp.lightListCapacity = qray::RhiLightShaftVolumePass::LIGHT_LIST_CAPACITY;
    fp.tilesX = (fp.volumeSizeX + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.tilesY = (fp.volumeSizeY + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.zBins = qray::RhiLightShaftVolumePass::LIGHT_LIST_Z_BINS;
    fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
    fp.mediumSigma = 0.0f;
    fp.mediumLocalScale = 0.0f;
    fp.lightShaftIntensity = 0.0f;
    fp.sunEnabled = 0u;
    fp.temporalEnabled = 0u;
    fp.smokeMacroScatteringScale = 1.15f;
    fp.smokeMacroExtinctionScale = 1.35f;
    fp.smokeAnisotropyG = 0.38f;
    fp.smokeMultiScatterAtten = 0.55f;
    fp.smokeScatterAlbedo = 0.88f;
    return fp;
}

float CompositeRed(const std::array<float, 4> &px)
{
    return 0.2f * px[3] + px[0];
}

std::vector<std::array<float, 4>> ReadIntegratedSlice(
    nvrhi::IDevice *dev, nvrhi::ITexture *tex, uint32_t zSlice)
{
    auto sliceDesc = tex->getDesc();
    sliceDesc.depth = 1u;
    sliceDesc.isUAV = false;
    sliceDesc.keepInitialState = false;
    auto staging = dev->createStagingTexture(sliceDesc, nvrhi::CpuAccessMode::Read);
    auto cmd = dev->createCommandList();
    cmd->open();
    const auto srcSlice = nvrhi::TextureSlice().setOrigin(0u, 0u, zSlice).setDepth(1u);
    const auto dstSlice = nvrhi::TextureSlice().setOrigin(0u, 0u, 0u).setDepth(1u);
    cmd->copyTexture(staging, dstSlice, tex, srcSlice);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *mapped = static_cast<const uint8_t *>(
        dev->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    std::vector<std::array<float, 4>> pixels(size_t(sliceDesc.width) * sliceDesc.height);
    for (uint32_t y = 0; y < sliceDesc.height; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(mapped + size_t(y) * pitch);
        for (uint32_t x = 0; x < sliceDesc.width; x++)
        {
            pixels[size_t(y) * sliceDesc.width + x] = {
                DecodeHalf(row[x * 4u + 0u]),
                DecodeHalf(row[x * 4u + 1u]),
                DecodeHalf(row[x * 4u + 2u]),
                DecodeHalf(row[x * 4u + 3u]),
            };
        }
    }
    dev->unmapStagingTexture(staging);
    return pixels;
}

void RunFroxelSmoke(
    const SmokeTestEnv &env,
    const std::vector<qray::VolumetricSmokePuff> &puffs,
    const qray::VolumetricSmokeParams &params,
    const qray::RhiLightShaftVolumePass::Params &fp)
{
    auto cmd = env.dev->createCommandList();
    cmd->open();
    qray::RhiVolumetricSmokePass::PrepareInput pi;
    pi.uniformBuffer = env.uBuf;
    pi.topLevel = env.tlas;
    pi.lightSet = env.ls->set.Get();
    pi.puffs = puffs.empty() ? nullptr : puffs.data();
    pi.puffCount = static_cast<uint32_t>(puffs.size());
    pi.params = params;
    Require(env.pass->PrepareAndLight(cmd, 0u, pi), "PrepareAndLight failed");

    const uint32_t activeCount = env.pass->GetActivePuffCount(0u);
    if (activeCount > 0u)
    {
        env.froxelPass->SetSmokeInput({
            env.pass->GetPuffBuffer(0u),
            env.pass->GetLitBuffer(0u),
            env.pass->GetNoise3DTexture(),
            env.pass->GetNoiseSampler(),
            activeCount,
        });
    }
    else
    {
        env.froxelPass->SetSmokeInput({});
    }
    Require(env.froxelPass->Render(cmd, 0u, env.uBuf, env.tlas, env.ls->set.Get(), fp),
            "RhiLightShaftVolumePass::Render failed");
    cmd->close();
    env.dev->executeCommandList(cmd);
    env.dev->waitForIdle();
}

void TestZeroAndPlumeCases(const SmokeTestEnv &env)
{
    qray::VolumetricSmokeParams baseParams{};
    baseParams.scatterAlbedo = 0.88f;
    baseParams.extinctionScale = 1.35f;
    baseParams.anisotropyG = 0.38f;
    baseParams.multiScatterAtten = 0.55f;

    const auto fp = BuildSmokeFroxelParams();
    const uint32_t zFinal = fp.volumeSizeZ - 1u;
    RunFroxelSmoke(env, {}, baseParams, fp);
    const auto zeroPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), zFinal);
    for (const auto &px : zeroPx)
    {
        Require(std::fabs(px[0]) < 1e-4f && std::fabs(px[3] - 1.0f) < 1e-3f,
                "zero puffs must leave froxel integrated transmittance=1 and inscatter=0");
    }

    const std::vector<qray::VolumetricSmokePuff> darkPlume = {
        MakeTestPuff(0.0f, 0.0f, -8.0f, 2.8f, 0xFF1A1A1Au, 1.5f)
    };
    RunFroxelSmoke(env, darkPlume, baseParams, fp);
    const auto darkPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), zFinal);
    float minVal = 10.0f;
    float maxVal = 0.0f;
    float minT = 1.0f;
    float maxT = 0.0f;
    for (const auto &px : darkPx)
    {
        Require(std::isfinite(px[0]) && std::isfinite(px[1]) && std::isfinite(px[2]) && std::isfinite(px[3]),
                "non-finite froxel pixel");
        minT = std::min(minT, px[3]);
        maxT = std::max(maxT, px[3]);
        const float comp = CompositeRed(px);
        minVal = std::min(minVal, comp);
        maxVal = std::max(maxVal, comp);
    }
    Require(minT < 0.70f && maxT > 0.99f && minVal < 0.16f && maxVal > 0.19f,
            "dark plume must attenuate background and show spatial variation");
}

void VerifyHemisphereLitDifference(
    const std::vector<std::array<float, 4>> &litPx, uint32_t w, uint32_t h)
{
    float minT = 1.0f;
    double sunSideSum = 0.0;
    double shadowSideSum = 0.0;
    uint32_t countLeft = 0u;
    uint32_t countRight = 0u;
    for (uint32_t y = h / 3u; y < (2u * h) / 3u; y++)
    {
        for (uint32_t x = w / 3u; x < w / 2u; x++)
        {
            const auto &px = litPx[size_t(y) * w + x];
            minT = std::min(minT, px[3]);
            shadowSideSum += CompositeRed(px);
            countLeft++;
        }
        for (uint32_t x = w / 2u; x < (2u * w) / 3u; x++)
        {
            const auto &px = litPx[size_t(y) * w + x];
            minT = std::min(minT, px[3]);
            sunSideSum += CompositeRed(px);
            countRight++;
        }
    }
    Require(minT < 0.80f, "central plume columns must show strong attenuation");
    Require((sunSideSum / double(countRight)) > (shadowSideSum / double(countLeft)) * 1.10,
            "sunlit +X hemisphere must be >10% brighter than shadowed -X hemisphere");
}

void TestDepthSliceOverlapAndSelfShadow(const SmokeTestEnv &env)
{
    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.90f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;
    const auto fp = BuildSmokeFroxelParams();
    const uint32_t w = fp.volumeSizeX;
    const uint32_t h = fp.volumeSizeY;
    const uint32_t zFinal = fp.volumeSizeZ - 1u;

    const std::vector<qray::VolumetricSmokePuff> brightPuff = {
        MakeTestPuff(0.0f, 0.0f, -8.0f, 3.5f, 0xFFF2F2F2u, 4.2f)
    };
    RunFroxelSmoke(env, brightPuff, params, fp);

    // Slice z=12 ends near ~0.95m, strictly in front of the z=-8m puff (radius 3.5m -> front ~4.5m).
    const auto nearPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), 12u);
    for (const auto &px : nearPx)
    {
        const float maxRad = std::max(std::fabs(px[0]), std::max(std::fabs(px[1]), std::fabs(px[2])));
        Require(maxRad < 1e-4f && std::fabs(px[3] - 1.0f) < 1e-3f,
                "near slice ahead of puff must remain clear");
    }

    const auto litPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), zFinal);
    VerifyHemisphereLitDifference(litPx, w, h);

    std::vector<qray::VolumetricSmokePuff> overlapPuffs;
    overlapPuffs.reserve(8);
    for (int i = 0; i < 8; i++)
    {
        overlapPuffs.push_back(MakeTestPuff(-0.6f + 0.2f * float(i), 0.1f * float(i), -7.5f - 0.4f * float(i),
                                            2.2f, 0xFFDCDCDCu, 2.0f + float(i)));
    }
    RunFroxelSmoke(env, overlapPuffs, params, fp);
    const auto overPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), zFinal);
    for (const auto &px : overPx)
    {
        Require(std::isfinite(px[0]) && px[0] < 100.0f && px[3] >= 0.0f && px[3] <= 1.0f,
                "overlapping smoke pixels finite and bounded");
    }
}

double BenchmarkSmokeGpuMs(
    const SmokeTestEnv &env,
    const std::vector<qray::VolumetricSmokePuff> &puffs,
    const qray::VolumetricSmokeParams &params)
{
    const auto fp = BuildSmokeFroxelParams();
    auto cmd = env.dev->createCommandList();
    auto timer = env.dev->createTimerQuery();
    qray::RhiVolumetricSmokePass::PrepareInput pi{
        env.uBuf, env.tlas, env.ls->set.Get(),
        puffs.empty() ? nullptr : puffs.data(), static_cast<uint32_t>(puffs.size()), params
    };

    auto recordOnce = [&](bool timed)
    {
        if (timed)
        {
            env.dev->resetTimerQuery(timer);
        }
        cmd->open();
        if (timed)
        {
            cmd->beginTimerQuery(timer);
        }
        Require(env.pass->PrepareAndLight(cmd, 0u, pi), "PrepareAndLight failed");
        const uint32_t activeCount = env.pass->GetActivePuffCount(0u);
        if (activeCount > 0u)
        {
            env.froxelPass->SetSmokeInput({
                env.pass->GetPuffBuffer(0u),
                env.pass->GetLitBuffer(0u),
                env.pass->GetNoise3DTexture(),
                env.pass->GetNoiseSampler(),
                activeCount,
            });
        }
        else
        {
            env.froxelPass->SetSmokeInput({});
        }
        Require(env.froxelPass->Render(cmd, 0u, env.uBuf, env.tlas, env.ls->set.Get(), fp),
                "RhiLightShaftVolumePass::Render failed");
        if (timed)
        {
            cmd->endTimerQuery(timer);
        }
        cmd->close();
        env.dev->executeCommandList(cmd);
        env.dev->waitForIdle();
    };

    for (int w = 0; w < 5; w++)
    {
        recordOnce(false);
    }

    constexpr int kBenchFrames = 20;
    std::vector<double> samplesMs;
    samplesMs.reserve(kBenchFrames);
    for (int f = 0; f < kBenchFrames; f++)
    {
        recordOnce(true);
        samplesMs.push_back(double(env.dev->getTimerQueryTime(timer)) * 1000.0);
    }

    std::sort(samplesMs.begin(), samplesMs.end());
    return samplesMs[samplesMs.size() / 2];
}

float ReadMaxInjectionExtinction(nvrhi::IDevice *dev, nvrhi::ITexture *injTex)
{
    auto injDesc = injTex->getDesc();
    injDesc.isUAV = false;
    injDesc.keepInitialState = false;
    auto injStaging = dev->createStagingTexture(injDesc, nvrhi::CpuAccessMode::Read);
    auto rcmd = dev->createCommandList();
    rcmd->open();
    for (uint32_t z = 0; z < injDesc.depth; z++)
    {
        const auto slice = nvrhi::TextureSlice().setOrigin(0u, 0u, z).setDepth(1u);
        rcmd->copyTexture(injStaging, slice, injTex, slice);
    }
    rcmd->close();
    dev->executeCommandList(rcmd);
    dev->waitForIdle();

    float maxExtinction = 0.0f;
    size_t pitch = 0;
    const auto *ptr = static_cast<const uint8_t *>(dev->mapStagingTexture(
        injStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    for (uint32_t z = 0; z < injDesc.depth; z++)
    {
        for (uint32_t y = 0; y < injDesc.height; y++)
        {
            const auto *row = reinterpret_cast<const uint16_t *>(
                ptr + (size_t(z) * injDesc.height + y) * pitch);
            for (uint32_t x = 0; x < injDesc.width; x++)
            {
                maxExtinction = std::max(maxExtinction, DecodeHalf(row[x * 4u + 3u]));
            }
        }
    }
    dev->unmapStagingTexture(injStaging);
    return maxExtinction;
}

void TestFroxelInjectionAndBenchmark(const SmokeTestEnv &env)
{
    std::vector<qray::VolumetricSmokePuff> puffs = {
        MakeTestPuff(0.0f, 0.0f, -8.0f, 3.0f, 0xFFFFFFFFu, 1.0f)
    };
    qray::VolumetricSmokeParams sp{};
    sp.scatterAlbedo = 0.88f;
    sp.extinctionScale = 1.35f;
    sp.anisotropyG = 0.38f;
    sp.multiScatterAtten = 0.55f;

    const auto fp = BuildSmokeFroxelParams();
    RunFroxelSmoke(env, puffs, sp, fp);
    const float maxExtinction = ReadMaxInjectionExtinction(
        env.dev, env.froxelPass->GetInjectionTexture(0u));
    Require(maxExtinction > 1e-4f, "froxel coupling must inject non-zero macro smoke extinction");

    const double zeroMs = BenchmarkSmokeGpuMs(env, {}, sp);
    puffs.clear();
    puffs.reserve(64u);
    for (uint32_t i = 0; i < 64u; i++)
    {
        const uint32_t col = i % 8u;
        const uint32_t row = (i / 8u) % 4u;
        const uint32_t layer = i / 32u;
        puffs.push_back(MakeTestPuff(
            -3.0f + float(col) * 0.8f,
            -1.5f + float(row) * 0.9f,
            -9.0f - float(layer) * 1.5f,
            1.6f, 0xFFE0E0E0u, float(i) * 1.37f));
    }
    const double activeMs = BenchmarkSmokeGpuMs(env, puffs, sp);
    std::cout << "VolumetricSmoke froxel 192x108x96 (0 puffs) GPU median: " << zeroMs
              << " ms; (64 puffs) GPU median: " << activeMs << " ms\n";
}

double ComputeCenterMetrics(
    const SmokeTestEnv &env,
    const std::vector<qray::VolumetricSmokePuff> &puffs,
    const qray::VolumetricSmokeParams &params,
    double &outExt)
{
    const auto fp = BuildSmokeFroxelParams();
    RunFroxelSmoke(env, puffs, params, fp);
    const auto px = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);
    const uint32_t w = fp.volumeSizeX;
    const uint32_t h = fp.volumeSizeY;
    double redSum = 0.0;
    double extSum = 0.0;
    uint32_t count = 0u;
    for (uint32_t y = h / 2u - 8u; y < h / 2u + 8u; y++)
    {
        for (uint32_t x = w / 2u - 8u; x < w / 2u + 8u; x++)
        {
            const auto &cell = px[size_t(y) * w + x];
            redSum += CompositeRed(cell);
            extSum += double(1.0f - cell[3]);
            count++;
        }
    }
    outExt = count > 0u ? (extSum / double(count)) : 0.0;
    return count > 0u ? (redSum / double(count)) : 0.0;
}

void TestLongitudinalStackAndCrossingPlumes(const SmokeTestEnv &env)
{
    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.90f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;

    const auto farPuff = MakeTestPuff(0.0f, 0.0f, -15.0f, 2.2f, 0xFFF0F0F0u, 3.1f);
    double aloneExt = 0.0;
    const double aloneCenter = ComputeCenterMetrics(env, { farPuff }, params, aloneExt);
    Require(aloneCenter > 0.25 && aloneExt > 0.15,
            "isolated far plume must fill central 16x16 froxel window");

    std::vector<qray::VolumetricSmokePuff> stackedPuffs;
    stackedPuffs.reserve(201u);
    stackedPuffs.push_back(farPuff);
    for (uint32_t i = 0u; i < 200u; i++)
    {
        auto faintPuff = MakeTestPuff(0.0f, 0.0f, -12.0f + 0.055f * float(i),
                                      0.35f, 0xFFF0F0F0u, 10.0f + float(i));
        faintPuff.ageSeedAlphaDens[2] = 0.002f;
        faintPuff.ageSeedAlphaDens[3] = 0.05f;
        stackedPuffs.push_back(faintPuff);
    }
    double stackExt = 0.0;
    const double stackCenter = ComputeCenterMetrics(env, stackedPuffs, params, stackExt);

    std::vector<qray::VolumetricSmokePuff> crossingPuffs;
    crossingPuffs.reserve(13u);
    crossingPuffs.push_back(farPuff);
    for (int i = 0; i < 12; i++)
    {
        crossingPuffs.push_back(MakeTestPuff(
            -1.1f + 0.2f * float(i), 0.0f, -1.2f, 0.32f, 0xFFF0F0F0u, 40.0f + float(i)));
    }
    double crossingExt = 0.0;
    const double crossingCenter = ComputeCenterMetrics(env, crossingPuffs, params, crossingExt);

    Require(std::fabs(stackCenter - aloneCenter) < 0.06 && stackExt >= aloneExt * 0.95,
            "longitudinal >128 puff stack must neither evict far plume nor dilute steps");
    Require(crossingCenter >= aloneCenter * 0.95 && crossingExt >= aloneExt * 0.95,
            "crossing foreground trail must not subtract first plume across empty air");
}

void AppendRoomQuad(
    std::vector<float> &verts,
    std::vector<uint32_t> &inds,
    const std::array<std::array<float, 3>, 4> &corners)
{
    const uint32_t base = static_cast<uint32_t>(verts.size() / 3u);
    for (const auto &c : corners)
    {
        verts.push_back(c[0]);
        verts.push_back(c[1]);
        verts.push_back(c[2]);
    }
    const uint32_t q[6] = { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u };
    inds.insert(inds.end(), q, q + 6);
}

nvrhi::rt::AccelStructHandle BuildMeshBlas(
    nvrhi::IDevice *dev,
    const std::vector<float> &verts,
    const std::vector<uint32_t> &inds)
{
    nvrhi::BufferDesc vd;
    vd.byteSize = verts.size() * sizeof(float);
    vd.isAccelStructBuildInput = true;
    vd.initialState = nvrhi::ResourceStates::CopyDest;
    vd.keepInitialState = true;
    auto vBuf = dev->createBuffer(vd);

    nvrhi::BufferDesc id;
    id.byteSize = inds.size() * sizeof(uint32_t);
    id.isAccelStructBuildInput = true;
    id.initialState = nvrhi::ResourceStates::CopyDest;
    id.keepInitialState = true;
    auto iBuf = dev->createBuffer(id);

    nvrhi::rt::GeometryTriangles tris;
    tris.setVertexBuffer(vBuf).setVertexFormat(nvrhi::Format::RGB32_FLOAT)
        .setVertexStride(12).setVertexCount(static_cast<uint32_t>(verts.size() / 3u))
        .setIndexBuffer(iBuf).setIndexFormat(nvrhi::Format::R32_UINT)
        .setIndexCount(static_cast<uint32_t>(inds.size()));
    nvrhi::rt::GeometryDesc geom;
    geom.setTriangles(tris);

    nvrhi::rt::AccelStructDesc blasDesc;
    blasDesc.bottomLevelGeometries = { geom };
    auto blas = dev->createAccelStruct(blasDesc);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(vBuf, verts.data(), vd.byteSize);
    cmd->writeBuffer(iBuf, inds.data(), id.byteSize);
    cmd->buildBottomLevelAccelStruct(blas.Get(), &geom, 1);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return blas;
}

nvrhi::rt::AccelStructHandle BuildRoomTlas(
    nvrhi::IDevice *dev,
    nvrhi::rt::IAccelStruct *wallsBlas,
    nvrhi::rt::IAccelStruct *ceilingBlas,
    bool ceilingIsSky)
{
    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(2);
    auto tlas = dev->createAccelStruct(tlasDesc);

    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    std::array<nvrhi::rt::InstanceDesc, 2> insts{};
    insts[0].setBLAS(wallsBlas).setInstanceMask(INSTANCE_MASK_WORLD_0).setInstanceID(0u);
    insts[0].setTransform(identity);
    insts[1].setBLAS(ceilingBlas)
        .setInstanceMask(ceilingIsSky ? INSTANCE_MASK_WORLD_2 : INSTANCE_MASK_WORLD_0)
        .setInstanceID(ceilingIsSky ? uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_SKY) : 0u);
    insts[1].setTransform(identity);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->buildTopLevelAccelStruct(tlas.Get(), insts.data(), 2);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tlas;
}

nvrhi::BufferHandle UploadTestUniformCopy(nvrhi::IDevice *dev, const qray::ShGlobalUniform &uData)
{
    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(qray::ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    ud.keepInitialState = true;
    auto uBuf = dev->createBuffer(ud);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(uBuf, &uData, sizeof(uData));
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return uBuf;
}

void TestIndoorCeilingBlocksSkyAndSun(const SmokeTestEnv &baseEnv)
{
    std::vector<float> wallVerts;
    std::vector<uint32_t> wallInds;
    AppendRoomQuad(wallVerts, wallInds, { { { -12.f, -6.f, 2.f }, { 12.f, -6.f, 2.f }, { 12.f, -6.f, -18.f }, { -12.f, -6.f, -18.f } } });
    AppendRoomQuad(wallVerts, wallInds, { { { -12.f, -6.f, 2.f }, { -12.f, 4.f, 2.f }, { -12.f, 4.f, -18.f }, { -12.f, -6.f, -18.f } } });
    AppendRoomQuad(wallVerts, wallInds, { { { 12.f, -6.f, 2.f }, { 12.f, 4.f, 2.f }, { 12.f, 4.f, -18.f }, { 12.f, -6.f, -18.f } } });
    AppendRoomQuad(wallVerts, wallInds, { { { -12.f, -6.f, -18.f }, { 12.f, -6.f, -18.f }, { 12.f, 4.f, -18.f }, { -12.f, 4.f, -18.f } } });
    AppendRoomQuad(wallVerts, wallInds, { { { -12.f, -6.f, 2.f }, { 12.f, -6.f, 2.f }, { 12.f, 4.f, 2.f }, { -12.f, 4.f, 2.f } } });

    std::vector<float> ceilVerts;
    std::vector<uint32_t> ceilInds;
    AppendRoomQuad(ceilVerts, ceilInds, { { { -12.f, 4.f, 2.f }, { 12.f, 4.f, 2.f }, { 12.f, 4.f, -18.f }, { -12.f, 4.f, -18.f } } });

    const auto wallsBlas = BuildMeshBlas(baseEnv.dev, wallVerts, wallInds);
    const auto ceilBlas = BuildMeshBlas(baseEnv.dev, ceilVerts, ceilInds);
    const auto closedTlas = BuildRoomTlas(baseEnv.dev, wallsBlas.Get(), ceilBlas.Get(), false);
    const auto skyCeilTlas = BuildRoomTlas(baseEnv.dev, wallsBlas.Get(), ceilBlas.Get(), true);

    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    qray::ShGlobalUniform uDark = BuildTestUniform(baseEnv.width, baseEnv.height, worldUp, 0.0f);
    uDark.rayCullMaskWorld = INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_2;
    uDark.skyColorDefault[0] = 2.5f;
    uDark.skyColorDefault[1] = 0.2f;
    uDark.skyColorDefault[2] = 3.0f;

    qray::ShGlobalUniform uBrightSky = BuildTestUniform(baseEnv.width, baseEnv.height, worldUp, 2.0f);
    uBrightSky.rayCullMaskWorld = INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_2;
    uBrightSky.skyColorDefault[0] = 2.5f;
    uBrightSky.skyColorDefault[1] = 0.2f;
    uBrightSky.skyColorDefault[2] = 3.0f;

    const auto uDarkBuf = UploadTestUniformCopy(baseEnv.dev, uDark);
    const auto uBrightBuf = UploadTestUniformCopy(baseEnv.dev, uBrightSky);

    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.90f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;

    const auto puffSkyPvs = MakeTestPuff(0.0f, 0.0f, -8.0f, 2.6f, 0xFFFFFFFFu, 1.25f);
    auto puffSolidCluster = puffSkyPvs;
    puffSolidCluster.cluster = 0u;

    SmokeTestEnv roomEnv = baseEnv;
    roomEnv.uBuf = uDarkBuf.Get();
    roomEnv.tlas = closedTlas.Get();
    double darkExt = 0.0;
    const double darkVal = ComputeCenterMetrics(roomEnv, { puffSkyPvs }, params, darkExt);

    roomEnv.uBuf = uBrightBuf.Get();
    double closedExt = 0.0;
    const double closedVal = ComputeCenterMetrics(roomEnv, { puffSkyPvs }, params, closedExt);
    Require(std::fabs(closedVal - darkVal) < 1e-3,
            "enclosed ceiling room must block 100% of sky/sun bleed despite sky PVS bit");

    roomEnv.tlas = skyCeilTlas.Get();
    double openSkyExt = 0.0;
    const double openSkyVal = ComputeCenterMetrics(roomEnv, { puffSkyPvs }, params, openSkyExt);
    const double darkInscatter = std::max(0.0, darkVal - 0.2 * (1.0 - darkExt));
    const double openSkyInscatter = std::max(0.0, openSkyVal - 0.2 * (1.0 - openSkyExt));
    Require(openSkyVal > darkVal + 0.08 && openSkyInscatter > darkInscatter * 8.0,
            "SURF_SKY portal ceiling must illuminate indoor-bounds smoke");

    roomEnv.tlas = baseEnv.tlas;
    double solidClusterExt = 0.0;
    const double solidClusterVal = ComputeCenterMetrics(roomEnv, { puffSolidCluster }, params, solidClusterExt);
    Require(std::fabs(solidClusterVal - darkVal) < 1e-3,
            "cluster 0 solid leaf puff must never receive sky or sun bleed");
}

void TestSmokeParameterResponses(const SmokeTestEnv &env)
{
    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.90f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;

    auto zeroGain = MakeTestPuff(0.0f, 0.0f, -8.0f, 2.6f, 0xFFE8E8E8u, 2.1f);
    zeroGain.lookParams[3] = 0.0f;
    double zeroGainExt = 0.0;
    ComputeCenterMetrics(env, { zeroGain }, params, zeroGainExt);
    Require(zeroGainExt < 1e-4, "zero edge_gain must yield zero smoke extinction");

    auto wholePuff = MakeTestPuff(0.0f, 0.0f, -8.0f, 2.8f, 0xFFE8E8E8u, 2.1f);
    wholePuff.ageSeedAlphaDens[0] = 0.70f;
    wholePuff.lookParams[0] = 0.4f;
    wholePuff.lookParams[1] = 0.0f;
    wholePuff.lookParams[2] = 1.5f;
    wholePuff.lookParams[3] = 1.6f;
    double wholeExt = 0.0;
    ComputeCenterMetrics(env, { wholePuff }, params, wholeExt);

    auto brokenPuff = wholePuff;
    brokenPuff.lookParams[1] = 1.8f;
    double brokenExt = 0.0;
    ComputeCenterMetrics(env, { brokenPuff }, params, brokenExt);
    Require(wholeExt > 0.03 && brokenExt < wholeExt * 0.80,
            "elevated breakup must erode aging smoke density compared to breakup=0");

    auto smoothPuff = MakeTestPuff(0.0f, 0.0f, -8.0f, 2.6f, 0xFFE8E8E8u, 2.1f);
    smoothPuff.noiseParams[0] = 0.0f;
    smoothPuff.noiseParams[1] = 0.0f;
    smoothPuff.noiseParams[2] = 0.0f;
    smoothPuff.noiseParams[3] = 0.0f;
    smoothPuff.lookParams[0] = 0.0f;
    smoothPuff.lookParams[1] = 0.0f;
    smoothPuff.lookParams[2] = 2.0f;
    smoothPuff.lookParams[3] = 1.4f;
    double smoothExt = 0.0;
    const double smoothVal = ComputeCenterMetrics(env, { smoothPuff }, params, smoothExt);
    Require(std::isfinite(smoothVal) && smoothExt > 0.15,
            "zero noise and displace parameters must render finite smooth smoke");
}

void TestObliqueCrossingTrailsNoTileCutout(const SmokeTestEnv &env)
{
    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.90f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;

    std::vector<qray::VolumetricSmokePuff> trail1;
    trail1.reserve(140u);
    for (uint32_t i = 0u; i < 140u; i++)
    {
        const float u = float(i) / 139.0f;
        trail1.push_back(MakeTestPuff(
            -4.5f + 9.0f * u, 0.0f, -11.0f, 0.65f, 0xFFE8E8E8u, 1.0f + 0.13f * float(i)));
    }

    const auto fp = BuildSmokeFroxelParams();
    RunFroxelSmoke(env, trail1, params, fp);
    const auto alonePx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);

    std::vector<qray::VolumetricSmokePuff> combined = trail1;
    combined.reserve(280u);
    for (uint32_t i = 0u; i < 140u; i++)
    {
        const float u = float(i) / 139.0f;
        combined.push_back(MakeTestPuff(
            -1.6f + 3.2f * u, -0.35f + 0.70f * u, -10.4f + 5.8f * u,
            0.55f, 0xFFDCDCDCu, 200.0f + 0.17f * float(i)));
    }

    RunFroxelSmoke(env, combined, params, fp);
    const auto crossPx = ReadIntegratedSlice(env.dev, env.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);

    const uint32_t midY = fp.volumeSizeY / 2u;
    const uint32_t w = fp.volumeSizeX;
    uint32_t activeCols = 0u;
    for (uint32_t x = w / 2u - 24u; x <= w / 2u + 24u; x++)
    {
        const float aloneExt = 1.0f - alonePx[size_t(midY) * w + x][3];
        const float crossExt = 1.0f - crossPx[size_t(midY) * w + x][3];
        if (aloneExt > 0.25f)
        {
            activeCols++;
        }
        Require(crossExt >= aloneExt - 0.04f,
                "oblique crossing second grenade trail must not punch tile dropouts into first trail");
    }
    Require(activeCols >= 32u, "first oblique grenade trail must remain solid across central tiles");
}

void TestBrightSunPreservesTranslucencyAndGradient(const SmokeTestEnv &baseEnv)
{
    const float len = std::sqrt(0.85f * 0.85f + 0.30f * 0.30f + 0.25f * 0.25f);
    const float sunDir[3] = { -0.85f / len, -0.30f / len, 0.25f / len };
    const float sunColor[3] = { 18.0f, 8.5f, 36.0f };
    const LightSetup brightLs = CreateLightSetup(baseEnv.dev, sunDir, sunColor);

    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    qray::ShGlobalUniform uBrightPurple = BuildTestUniform(baseEnv.width, baseEnv.height, worldUp, 2.5f);
    uBrightPurple.skyColorDefault[0] = 0.45f;
    uBrightPurple.skyColorDefault[1] = 0.18f;
    uBrightPurple.skyColorDefault[2] = 0.95f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, uBrightPurple);

    SmokeTestEnv brightEnv = baseEnv;
    brightEnv.uBuf = uBuf.Get();
    brightEnv.ls = &brightLs;

    qray::VolumetricSmokeParams params{};
    params.scatterAlbedo = 0.88f;
    params.extinctionScale = 1.35f;
    params.anisotropyG = 0.38f;
    params.multiScatterAtten = 0.55f;

    auto puff = MakeTestPuff(0.0f, 0.0f, -8.0f, 3.2f, 0xFF666666u, 2.7f);
    puff.ageSeedAlphaDens[3] = 1.6f;

    const auto fp = BuildSmokeFroxelParams();
    RunFroxelSmoke(brightEnv, { puff }, params, fp);
    const auto px = ReadIntegratedSlice(brightEnv.dev, brightEnv.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);

    const uint32_t w = fp.volumeSizeX;
    const uint32_t h = fp.volumeSizeY;
    uint32_t fringeCount = 0u;
    for (const auto &cell : px)
    {
        Require(std::isfinite(cell[0]) && std::isfinite(cell[1]) && std::isfinite(cell[2]) &&
                std::isfinite(cell[3]),
                "bright sun smoke pixels must remain finite");
        Require(cell[2] < 1.0f, "bright purple sun must not blow smoke blue channel past 1.0 HDR");
        const float t = cell[3];
        if (t > 0.55f && t < 0.92f)
        {
            const float peak = std::max(cell[0], std::max(cell[1], cell[2]));
            Require(peak <= 0.95f * (1.0f - t),
                    "semi-transparent fringe must stay translucent under bright sun");
            fringeCount++;
        }
    }
    Require(fringeCount > 0u, "expected semi-transparent fringe cells under bright sun test");

    double shadowSourceSum = 0.0;
    double sunSourceSum = 0.0;
    uint32_t shadowCount = 0u;
    uint32_t sunCount = 0u;
    for (uint32_t y = h / 3u; y < (2u * h) / 3u; y++)
    {
        for (uint32_t x = w / 3u; x < w / 2u; x++)
        {
            const auto &cell = px[size_t(y) * w + x];
            const float ext = 1.0f - cell[3];
            if (ext > 0.20f)
            {
                shadowSourceSum += double(cell[2]) / double(ext);
                shadowCount++;
            }
        }
        for (uint32_t x = w / 2u; x < (2u * w) / 3u; x++)
        {
            const auto &cell = px[size_t(y) * w + x];
            const float ext = 1.0f - cell[3];
            if (ext > 0.20f)
            {
                sunSourceSum += double(cell[2]) / double(ext);
                sunCount++;
            }
        }
    }

    Require(shadowCount > 0u && sunCount > 0u,
            "expected core cells with >0.20 extinction on both hemispheres");
    const double sunSourceMean = sunSourceSum / double(sunCount);
    const double shadowSourceMean = shadowSourceSum / double(shadowCount);
    Require(sunSourceMean > shadowSourceMean * 1.25,
            "bright sun must keep strong lit-to-shadowed self-shadow gradient (ratio=" +
                std::to_string(shadowSourceMean > 0.0 ? sunSourceMean / shadowSourceMean : 0.0) +
                ", sun=" + std::to_string(sunSourceMean) +
                ", shadow=" + std::to_string(shadowSourceMean) + ")");
}

uint32_t HashMix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint32_t PackLvCellTag(uint32_t volumeId, int32_t cx, int32_t cy, int32_t cz)
{
    uint32_t h = HashMix32(volumeId + 1u);
    h = HashMix32(h ^ static_cast<uint32_t>(cx));
    h = HashMix32(h ^ static_cast<uint32_t>(cy));
    h = HashMix32(h ^ static_cast<uint32_t>(cz));
    return (h & 0x1FFFFFFFu) | 0x40000000u;
}

void TestDryUnifiedFroxels(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    qray::RhiLightShaftVolumePass dryPass;
    Require(dryPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create dry froxel pass");
    Require(!dryPass.HasAllocatedTargets(), "fresh pass must not preallocate 3D medium targets");

    struct alignas(16) CpuLvProbe
    {
        float sh[4][3];
        float meta[4];
    };
    std::vector<CpuLvProbe> probes(4096u);
    for (int32_t z = -8; z < 8; z++)
    {
        for (int32_t y = -8; y < 8; y++)
        {
            for (int32_t x = -8; x < 8; x++)
            {
                const uint32_t sx = static_cast<uint32_t>(x) & 15u;
                const uint32_t sy = static_cast<uint32_t>(y) & 15u;
                const uint32_t sz = static_cast<uint32_t>(z) & 15u;
                const uint32_t idx = (sz * 16u + sy) * 16u + sx;
                probes[idx].sh[0][0] = 2.4f;
                probes[idx].sh[0][1] = 1.6f;
                probes[idx].sh[0][2] = 1.0f;
                probes[idx].meta[0] = 1.0f;
                probes[idx].meta[1] = 8.0f;
                probes[idx].meta[2] = 64.0f;
                probes[idx].meta[3] = std::bit_cast<float>(PackLvCellTag(0u, x, y, z));
            }
        }
    }

    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    qray::ShGlobalUniform uDry = BuildTestUniform(baseEnv.width, baseEnv.height, worldUp, 1.0f);
    uDry.volumeCameraNear = 0.05f;
    uDry.volumeCameraFar = 64.0f;
    float volProj[16] = {};
    qray::Matrix::MakeProjectionMatrix(volProj, float(baseEnv.width) / float(baseEnv.height), 1.0f, 0.05f, 64.0f);
    qray::Matrix::Multiply(uDry.volumeViewProj, uDry.view, volProj);
    qray::Matrix::Inverse(uDry.volumeViewProjInv, uDry.volumeViewProj);
    uDry.lightVolumeParams[0] = 1.0f;
    uDry.transparencyFroxelParams[0] = 1u;
    uDry.transparencyFroxelParams[1] = 16u;
    uDry.transparencyFroxelParams[2] = 12u;
    uDry.transparencyFroxelParams[3] = 8u;
    uDry.transparencyFroxelBlendParams[0] = 1.0f;

    const auto uDryBuf = UploadTestUniformCopy(baseEnv.dev, uDry);
    baseEnv.fc->BeginSlot(0u);
    auto *cmd = baseEnv.fc->GetCommandList(0u);
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(), probes.size() * sizeof(CpuLvProbe), 0);
    cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd);

    const qray::RhiLightShaftVolumePass::Params dryParams{};
    const uint32_t froxelDims[3] = { 16u, 12u, 8u };
    qray::RhiLightShaftVolumePass::VolumeRenderInputs dryInputs = {};
    dryInputs.pCommandList = cmd;
    dryInputs.frameIndex = 0u;
    dryInputs.pUniformBuffer = uDryBuf.Get();
    dryInputs.pTopLevel = baseEnv.tlas;
    dryInputs.pLightSet = baseEnv.ls->set.Get();
    dryInputs.pParams = &dryParams;
    dryInputs.mediumActive = false;
    dryInputs.froxelDims = froxelDims;
    Require(dryPass.RenderVolume(dryInputs),
            "dry unified froxel dispatch");
    baseEnv.fc->EndSlot(0u);
    baseEnv.fc->WaitForIdle();

    Require(!dryPass.HasAllocatedTargets(), "dry unified froxels must leave 3D medium targets unallocated");

    constexpr uint32_t kProbeCount = 16u * 12u * 8u;
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(kProbeCount) * 48u;
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto stageBuf = baseEnv.dev->createBuffer(stageDesc);
    auto copyCmd = baseEnv.dev->createCommandList();
    copyCmd->open();
    copyCmd->copyBuffer(stageBuf, 0, baseEnv.ls->transparencyFroxels, 0, stageDesc.byteSize);
    copyCmd->close();
    baseEnv.dev->executeCommandList(copyCmd);
    baseEnv.dev->waitForIdle();

    const auto *froxData = static_cast<const float *>(
        baseEnv.dev->mapBuffer(stageBuf, nvrhi::CpuAccessMode::Read));
    Require(froxData != nullptr, "map dry froxel readback");
    uint32_t litProbes = 0u;
    for (uint32_t i = 0u; i < kProbeCount; i++)
    {
        const float l0R = froxData[size_t(i) * 12u + 0u];
        Require(std::isfinite(l0R), "dry froxel SH must remain finite");
        if (l0R > 1.5f)
        {
            litProbes++;
        }
    }
    baseEnv.dev->unmapBuffer(stageBuf);
    Require(litProbes >= kProbeCount / 2u, "dry unified froxels must populate valid Chebyshev SH irradiance");
}

struct alignas(16) CpuLvProbeUniform
{
    float sh[4][3];
    float meta[4];
};

std::vector<CpuLvProbeUniform> BuildUniformCascade0Probes(float sh0R, float sh0G, float sh0B)
{
    std::vector<CpuLvProbeUniform> probes(4096u);
    for (int32_t z = -8; z < 8; z++)
    {
        for (int32_t y = -8; y < 8; y++)
        {
            for (int32_t x = -8; x < 8; x++)
            {
                const uint32_t sx = static_cast<uint32_t>(x) & 15u;
                const uint32_t sy = static_cast<uint32_t>(y) & 15u;
                const uint32_t sz = static_cast<uint32_t>(z) & 15u;
                const uint32_t idx = (sz * 16u + sy) * 16u + sx;
                probes[idx].sh[0][0] = sh0R;
                probes[idx].sh[0][1] = sh0G;
                probes[idx].sh[0][2] = sh0B;
                probes[idx].meta[0] = 1.0f;
                probes[idx].meta[1] = 8.0f;
                probes[idx].meta[2] = 64.0f;
                probes[idx].meta[3] = std::bit_cast<float>(PackLvCellTag(0u, x, y, z));
            }
        }
    }
    return probes;
}

qray::ShGlobalUniform BuildFroxelParityUniform(uint32_t w, uint32_t h, uint32_t froxelMode,
                                               float froxelBlend, bool lvEnabled)
{
    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    qray::ShGlobalUniform u = BuildTestUniform(w, h, worldUp, 1.0f);
    u.volumeCameraNear = 0.05f;
    u.volumeCameraFar = 64.0f;
    float volProj[16] = {};
    qray::Matrix::MakeProjectionMatrix(volProj, float(w) / float(h), 1.0f, 0.05f, 64.0f);
    qray::Matrix::Multiply(u.volumeViewProj, u.view, volProj);
    qray::Matrix::Inverse(u.volumeViewProjInv, u.volumeViewProj);
    u.lightVolumeParams[0] = lvEnabled ? 1.0f : 0.0f;
    u.transparencyFroxelParams[0] = froxelMode;
    u.transparencyFroxelParams[1] = 16u;
    u.transparencyFroxelParams[2] = 12u;
    u.transparencyFroxelParams[3] = 8u;
    u.transparencyFroxelBlendParams[0] = froxelBlend;
    return u;
}

qray::VolumetricSmokeLit ReadSingleSmokeLit(nvrhi::IDevice *dev, nvrhi::IBuffer *litBuf)
{
    nvrhi::BufferDesc sd;
    sd.byteSize = sizeof(qray::VolumetricSmokeLit);
    sd.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto stage = dev->createBuffer(sd);
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(stage, 0, litBuf, 0, sizeof(qray::VolumetricSmokeLit));
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    qray::VolumetricSmokeLit out{};
    const void *mapped = dev->mapBuffer(stage, nvrhi::CpuAccessMode::Read);
    Require(mapped != nullptr, "map smokeLit readback");
    std::memcpy(&out, mapped, sizeof(out));
    dev->unmapBuffer(stage);
    return out;
}

void TestCmSmokeLightFroxelParity(const SmokeTestEnv &baseEnv)
{
    const auto probes = BuildUniformCascade0Probes(2.4f, 1.6f, 1.0f);
    auto upCmd = baseEnv.dev->createCommandList();
    upCmd->open();
    upCmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                       probes.size() * sizeof(CpuLvProbeUniform), 0);
    upCmd->close();
    baseEnv.dev->executeCommandList(upCmd);
    baseEnv.dev->waitForIdle();

    const std::vector<qray::VolumetricSmokePuff> puffs = {
        MakeTestPuff(0.0f, 0.0f, -4.0f, 1.0f, 0xFFFFFFFFu, 1.0f)
    };
    qray::VolumetricSmokeParams sp{};
    sp.puffCount = 1u;
    sp.scatterAlbedo = 0.88f;
    sp.extinctionScale = 1.35f;
    sp.anisotropyG = 0.38f;
    sp.multiScatterAtten = 0.55f;

    auto runCase = [&](uint32_t mode, float blend, bool lvOn) {
        const auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, mode, blend, lvOn);
        const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);
        auto cmd = baseEnv.dev->createCommandList();
        cmd->open();
        qray::RhiVolumetricSmokePass::PrepareInput pi;
        pi.uniformBuffer = uBuf.Get();
        pi.topLevel = baseEnv.tlas;
        pi.lightSet = baseEnv.ls->set.Get();
        pi.puffs = puffs.data();
        pi.puffCount = 1u;
        pi.params = sp;
        Require(baseEnv.pass->PrepareAndLight(cmd, 0u, pi), "CmSmokeLight froxel case failed");
        cmd->close();
        baseEnv.dev->executeCommandList(cmd);
        baseEnv.dev->waitForIdle();
        return ReadSingleSmokeLit(baseEnv.dev, baseEnv.pass->GetLitBuffer(0u));
    };

    const auto litOff = runCase(0u, 1.0f, true);
    const auto litHalf = runCase(1u, 0.5f, true);
    const auto litFull = runCase(1u, 1.0f, true);
    const auto litFallback = runCase(1u, 1.0f, false);
    const auto litGreen = runCase(2u, 1.0f, true);

    // Expected isotropic in-scatter: Y00 * sh0 = E(0) / PI = 0.282095 * (2.4, 1.6, 1.0).
    constexpr float kY00 = 0.282095f;
    const float expR = 2.4f * kY00;
    const float expG = 1.6f * kY00;
    const float expB = 1.0f * kY00;
    const float expHalfR = 0.5f * litOff.ambientIrradiance[0] + 0.5f * expR;

    std::cout << "CmSmokeLight froxel parity: off=" << litOff.ambientIrradiance[0]
              << " half=" << litHalf.ambientIrradiance[0]
              << " full=(" << litFull.ambientIrradiance[0] << ","
              << litFull.ambientIrradiance[1] << "," << litFull.ambientIrradiance[2]
              << ",w=" << litFull.ambientIrradiance[3] << ") expected=("
              << expR << "," << expG << "," << expB << ") fallback="
              << litFallback.ambientIrradiance[0] << " greenG="
              << litGreen.ambientIrradiance[1] << '\n';

    Require(std::fabs(litOff.ambientIrradiance[3]) < 1e-4f,
            "CmSmokeLight disabled froxel weight must be 0");
    Require(std::fabs(litFull.ambientIrradiance[3] - 1.0f) < 1e-4f,
            "CmSmokeLight enabled froxel weight must be 1");
    Require(std::fabs(litFull.ambientIrradiance[0] - expR) < 0.02f &&
            std::fabs(litFull.ambientIrradiance[1] - expG) < 0.02f &&
            std::fabs(litFull.ambientIrradiance[2] - expB) < 0.02f,
            "CmSmokeLight froxel indirect must equal Y00*sh0 = E(0)/PI");
    Require(std::fabs(litHalf.ambientIrradiance[3] - 0.5f) < 1e-4f &&
            std::fabs(litHalf.ambientIrradiance[0] - expHalfR) < 0.02f,
            "CmSmokeLight blend=0.5 must linearly interpolate legacy and froxel");
    Require(std::fabs(litFallback.ambientIrradiance[3]) < 1e-4f &&
            std::fabs(litFallback.ambientIrradiance[0] - litOff.ambientIrradiance[0]) < 1e-3f,
            "CmSmokeLight invalid/disabled LightVolume must preserve legacy fallback");
    Require(litGreen.ambientIrradiance[1] > 9.0f,
            "CmSmokeLight debug mode 2 must emit green coverage signal");
}

std::array<float, 4> ReadInjectionVoxel(nvrhi::IDevice *dev, nvrhi::ITexture *injTex,
                                        uint32_t vx, uint32_t vy, uint32_t vz)
{
    const auto slice = ReadIntegratedSlice(dev, injTex, vz);
    const auto desc = injTex->getDesc();
    return slice[size_t(vy) * desc.width + vx];
}

struct FogCaseSpec
{
    uint32_t frox[3];
    uint32_t vol[3];
    float    sh0[3];
    uint32_t voxel[3];
};

qray::RhiLightShaftVolumePass::Params BuildFogNormalizationVolumeParams(const uint32_t vol[3])
{
    qray::RhiLightShaftVolumePass::Params fp = BuildSmokeFroxelParams();
    fp.volumeSizeX = vol[0];
    fp.volumeSizeY = vol[1];
    fp.volumeSizeZ = vol[2];
    fp.tilesX = (vol[0] + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.tilesY = (vol[1] + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
    fp.mediumSigma = 0.5f;
    fp.mediumAlbedo = 1.0f;
    fp.lightShaftIntensity = 1.0f;
    fp.sunEnabled = 0u;
    fp.temporalEnabled = 0u;
    return fp;
}

std::array<float, 4> RunFogCaseAndSample(const SmokeTestEnv &baseEnv,
                                         qray::RhiLightShaftVolumePass &fogPass,
                                         const FogCaseSpec &spec)
{
    const auto probes = BuildUniformCascade0Probes(spec.sh0[0], spec.sh0[1], spec.sh0[2]);
    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.transparencyFroxelParams[1] = spec.frox[0];
    u.transparencyFroxelParams[2] = spec.frox[1];
    u.transparencyFroxelParams[3] = spec.frox[2];
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);
    const qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(spec.vol);

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                     probes.size() * sizeof(CpuLvProbeUniform), 0);
    cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd);
    Require(fogPass.Render(cmd, 0u, uBuf.Get(), baseEnv.tlas, baseEnv.ls->set.Get(), fp),
            "fog froxel render failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();
    return ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u),
                              spec.voxel[0], spec.voxel[1], spec.voxel[2]);
}

void RunDecoupledPrepopulatedFogCase(const SmokeTestEnv &baseEnv,
                                     qray::RhiLightShaftVolumePass &fogPass,
                                     float expectedSunOnlyR)
{
    const auto zeroProbes = BuildUniformCascade0Probes(0.0f, 0.0f, 0.0f);
    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.transparencyFroxelParams[1] = 16u;
    u.transparencyFroxelParams[2] = 12u;
    u.transparencyFroxelParams[3] = 8u;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    const uint32_t dryDims[3] = { 16u, 12u, 8u };
    const qray::RhiLightShaftVolumePass::Params dryParams{};
    qray::RhiLightShaftVolumePass::VolumeRenderInputs dryInputs{};
    dryInputs.pUniformBuffer = uBuf.Get();
    dryInputs.pTopLevel = baseEnv.tlas;
    dryInputs.pLightSet = baseEnv.ls->set.Get();
    dryInputs.pParams = &dryParams;
    dryInputs.mediumActive = false;
    dryInputs.froxelDims = dryDims;

    const uint32_t volDims[3] = { 32u, 32u, 16u };
    const qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(volDims);
    qray::RhiLightShaftVolumePass::VolumeRenderInputs volInputs{};
    volInputs.pUniformBuffer = uBuf.Get();
    volInputs.pTopLevel = baseEnv.tlas;
    volInputs.pLightSet = baseEnv.ls->set.Get();
    volInputs.pParams = &fp;
    volInputs.mediumActive = true;
    volInputs.froxelDims = nullptr;
    volInputs.froxelPrepopulated = true;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, zeroProbes.data(),
                     zeroProbes.size() * sizeof(CpuLvProbeUniform), 0);
    cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd);

    dryInputs.pCommandList = cmd;
    dryInputs.frameIndex = 0u;
    Require(fogPass.RenderVolume(dryInputs), "decoupled dry froxel prefill failed");

    cmd->setBufferState(baseEnv.ls->transparencyFroxels, nvrhi::ResourceStates::UnorderedAccess);
    cmd->commitBarriers();

    volInputs.pCommandList = cmd;
    volInputs.frameIndex = 0u;
    Require(fogPass.RenderVolume(volInputs), "decoupled prepopulated fog volume failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto prepop = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 8u);
    const float prepopRadR = prepop[0] / std::max(prepop[3], 1e-5f);
    std::cout << "Fog froxel prepopulated L0: prepopRadR=" << prepopRadR
              << " expected=" << expectedSunOnlyR << '\n';
    Require(std::fabs(prepopRadR - expectedSunOnlyR) < expectedSunOnlyR * 0.12f,
            "Decoupled prepopulated L0 froxel lookup must match sun radiance");
}

void TestFogFroxelNormalizationAndSizeMismatch(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create fog normalization pass");
    fogPass.SetSmokeInput({});

    // Case 1: matched froxelDim == volumeSize == 32x32x16 with LV sh0=(2.4,1.6,1.0) + sun=(6,5.5,5).
    // Expected in-scatter / sigma = (LV_sh0 * Y00) + (sunE / 4PI) = froxelIrr / PI.
    constexpr float kY00 = 0.282095f;
    constexpr float kInv4Pi = 1.0f / (4.0f * 3.1415926535f);
    const FogCaseSpec matchedSpec = { { 32u, 32u, 16u }, { 32u, 32u, 16u }, { 2.4f, 1.6f, 1.0f }, { 16u, 16u, 8u } };
    const auto matched = RunFogCaseAndSample(baseEnv, fogPass, matchedSpec);
    const float matchedRadR = matched[0] / std::max(matched[3], 1e-5f);
    const float expectedMatchedR = 2.4f * kY00 + 6.0f * kInv4Pi;

    // Case 2: mismatched froxelDim (16x12x8) != volumeSize (32x32x16) with zero LV sh0 so all
    // energy comes from the direct sun. The fallback must NOT silently drop direct sun/grid light.
    const FogCaseSpec mismatchedSpec = { { 16u, 12u, 8u }, { 32u, 32u, 16u }, { 0.0f, 0.0f, 0.0f }, { 16u, 16u, 8u } };
    const auto mismatched = RunFogCaseAndSample(baseEnv, fogPass, mismatchedSpec);
    const float mismatchedRadR = mismatched[0] / std::max(mismatched[3], 1e-5f);
    const float expectedSunOnlyR = 6.0f * kInv4Pi;

    std::cout << "Fog froxel normalization: matchedRadR=" << matchedRadR
              << " expected=" << expectedMatchedR
              << " | mismatchedSunOnlyR=" << mismatchedRadR
              << " expected=" << expectedSunOnlyR << '\n';

    Require(std::fabs(matchedRadR - expectedMatchedR) < expectedMatchedR * 0.10f,
            "Fog froxel normalization must equal froxelIrr/PI (not divided by 4*PI)");
    Require(std::fabs(mismatchedRadR - expectedSunOnlyR) < expectedSunOnlyR * 0.12f,
            "Fog froxelDim != volumeSize fallback must preserve direct sun/grid light");

    // Case 3: decoupled two-pass froxelPrepopulated path (RenderDryFroxelsOnly at 16x12x8
    // followed by UAV barrier and RenderVolume at 32x32x16 reading L0 trilinearly).
    RunDecoupledPrepopulatedFogCase(baseEnv, fogPass, expectedSunOnlyR);
}

float ReadShadowDepthTexel(nvrhi::IDevice *dev, nvrhi::ITexture *depthTex, uint32_t x, uint32_t y)
{
    nvrhi::TextureDesc stageDesc;
    stageDesc.dimension = nvrhi::TextureDimension::Texture2D;
    stageDesc.format = nvrhi::Format::D32;
    stageDesc.width = 4u;
    stageDesc.height = 4u;
    stageDesc.mipLevels = 1u;
    stageDesc.arraySize = 1u;
    stageDesc.sampleCount = 1u;
    stageDesc.keepInitialState = false;
    auto staging = dev->createStagingTexture(stageDesc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "create D32 staging texture");

    auto cmd = dev->createCommandList();
    cmd->open();
    const auto dstSlice = nvrhi::TextureSlice().setOrigin(0u, 0u, 0u).setWidth(4u).setHeight(4u).setDepth(1u);
    const auto srcSlice = nvrhi::TextureSlice().setOrigin(x, y, 0u).setWidth(4u).setHeight(4u).setDepth(1u);
    cmd->copyTexture(staging, dstSlice, depthTex, srcSlice);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0u;
    const auto *mapped = static_cast<const float *>(
        dev->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(mapped != nullptr, "map D32 staging texture");
    const float value = mapped[0];
    dev->unmapStagingTexture(staging);
    return value;
}

void TestShadowMapStaticCache(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    std::string engineShaderDir = pShaderDir;
    const auto shaderBlobPath = std::filesystem::path(engineShaderDir) / "ShadowMap.vert.spv";
    Require(std::filesystem::exists(shaderBlobPath),
            "missing ShadowMap.vert.spv at " + shaderBlobPath.string());

    qray::RhiShadowMapPass shadowPass;
    Require(shadowPass.Create(baseEnv.dev, engineShaderDir.c_str(), nullptr), "create RhiShadowMapPass");

    // Two opposite-winding triangles at z = 0 around origin so front-face culling keeps one at ~0.5 depth.
    std::array<QrVertex, 6> verts{};
    const float coords[6][3] = {
        { -5.0f, -5.0f, 0.0f }, {  6.0f, -5.0f, 0.0f }, { -5.0f,  6.0f, 0.0f },
        { -5.0f, -5.0f, 0.0f }, { -5.0f,  6.0f, 0.0f }, {  6.0f, -5.0f, 0.0f },
    };
    for (size_t i = 0; i < 6; i++)
    {
        verts[i].position[0] = coords[i][0];
        verts[i].position[1] = coords[i][1];
        verts[i].position[2] = coords[i][2];
    }
    const std::array<uint32_t, 6> indices = { 0u, 1u, 2u, 3u, 4u, 5u };

    nvrhi::BufferDesc vbDesc;
    vbDesc.byteSize = uint64_t(verts.size() * sizeof(QrVertex));
    vbDesc.isVertexBuffer = true;
    vbDesc.initialState = nvrhi::ResourceStates::CopyDest;
    vbDesc.keepInitialState = true;
    vbDesc.debugName = "ShadowMap test VB";
    auto vb = baseEnv.dev->createBuffer(vbDesc);

    nvrhi::BufferDesc ibDesc;
    ibDesc.byteSize = uint64_t(indices.size() * sizeof(uint32_t));
    ibDesc.isIndexBuffer = true;
    ibDesc.initialState = nvrhi::ResourceStates::CopyDest;
    ibDesc.keepInitialState = true;
    ibDesc.debugName = "ShadowMap test IB";
    auto ib = baseEnv.dev->createBuffer(ibDesc);
    Require(vb != nullptr && ib != nullptr, "create ShadowMap test geometry buffers");

    auto upCmd = baseEnv.dev->createCommandList();
    upCmd->open();
    upCmd->writeBuffer(vb, verts.data(), vbDesc.byteSize, 0u);
    upCmd->writeBuffer(ib, indices.data(), ibDesc.byteSize, 0u);
    upCmd->close();
    baseEnv.dev->executeCommandList(upCmd);
    baseEnv.dev->waitForIdle();

    qray::RhiShadowMapPass::GeometryBuffers geomBufs{};
    geomBufs.staticVertices = vb;
    geomBufs.staticIndices = ib;

    qray::VertexCollector::GeometryDrawInfo instDraw{};
    instDraw.baseVertex = 0u;
    instDraw.firstIndex = 0u;
    instDraw.indexCount = 6u;
    instDraw.vertexCount = 6u;
    instDraw.model[0] = 1.0f;
    instDraw.model[5] = 1.0f;
    instDraw.model[10] = 1.0f;
    instDraw.model[15] = 1.0f;
    std::vector<qray::VertexCollector::GeometryDrawInfo> instancedDraws = { instDraw };

    const float sunDir[3] = { 0.0f, 0.0f, -1.0f };
    const float aabbMin[3] = { -10.0f, -10.0f, -10.0f };
    const float aabbMax[3] = {  10.0f,  10.0f,  10.0f };
    float vp[16] = {};
    float depthScale = 0.0f;

    auto renderOnce = [&]() {
        qray::RhiShadowMapPass::RenderInputs inputs = {};
        inputs.sunDirection = sunDir;
        inputs.aabbMin = aabbMin;
        inputs.aabbMax = aabbMax;
        inputs.geometryBuffers = geomBufs;
        inputs.instancedDraws = &instancedDraws;

        auto cmd = baseEnv.dev->createCommandList();
        cmd->open();
        Require(shadowPass.Render(cmd, inputs, vp, &depthScale),
                "ShadowMap Render failed");
        cmd->close();
        baseEnv.dev->executeCommandList(cmd);
        baseEnv.dev->waitForIdle();
    };

    // Frame 1: cache miss (populates staticDepthTexture and copies to depthTexture)
    renderOnce();
    const float depth1 = ReadShadowDepthTexel(baseEnv.dev, shadowPass.GetTexture(), 2048u, 2048u);
    const float corner1 = ReadShadowDepthTexel(baseEnv.dev, shadowPass.GetTexture(), 4u, 4u);
    Require(depth1 > 0.25f && depth1 < 0.75f, "Frame 1 center shadow depth must hit ~0.5");
    Require(std::fabs(corner1 - 1.0f) < 1e-4f, "Frame 1 corner shadow depth must stay clear at 1.0");

    // Frame 2: cache hit (identical VP & instanced draws)
    renderOnce();
    const float depth2 = ReadShadowDepthTexel(baseEnv.dev, shadowPass.GetTexture(), 2048u, 2048u);
    Require(std::fabs(depth2 - depth1) < 1e-5f, "Frame 2 cached shadow depth must match Frame 1");

    // Frame 3: cache invalidation via instanced model translation in +Z (+4 units -> shallower depth)
    instancedDraws[0].model[14] = 4.0f;
    renderOnce();
    const float depth3 = ReadShadowDepthTexel(baseEnv.dev, shadowPass.GetTexture(), 2048u, 2048u);
    std::cout << "ShadowMap static cache: d1=" << depth1 << " d2=" << depth2
              << " d3=" << depth3 << " corner=" << corner1 << '\n';
    Require(depth3 < depth1 - 0.1f, "Frame 3 invalidated static cache must update depth");
}

void TestVolumetricLevelFogTint(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create volumetric level fog test pass");
    fogPass.SetSmokeInput({});

    const auto probes = BuildUniformCascade0Probes(2.0f, 2.0f, 2.0f);
    qray::RhiLightShaftVolumePass::Params fp = BuildSmokeFroxelParams();
    fp.volumeSizeX = 32u;
    fp.volumeSizeY = 32u;
    fp.volumeSizeZ = 16u;
    fp.tilesX = (fp.volumeSizeX + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.tilesY = (fp.volumeSizeY + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
    fp.mediumSigma = 0.5f;
    fp.mediumAlbedo = 1.0f;
    fp.lightShaftIntensity = 1.0f;
    fp.sunEnabled = 0u;
    fp.temporalEnabled = 0u;

    auto runCase = [&](bool tintOn) {
        auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
        u.transparencyFroxelParams[1] = 32u;
        u.transparencyFroxelParams[2] = 32u;
        u.transparencyFroxelParams[3] = 16u;
        u.levelFogColorDensity[0] = 0.8f;
        u.levelFogColorDensity[1] = 0.4f;
        u.levelFogColorDensity[2] = 0.2f;
        u.levelFogColorDensity[3] = 0.0f;
        u.levelFogSkyBlend[1] = tintOn ? 1.0f : 0.0f;
        const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

        auto cmd = baseEnv.dev->createCommandList();
        cmd->open();
        cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                         probes.size() * sizeof(CpuLvProbeUniform), 0);
        cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
        baseEnv.tt->TrackPendingTextures(cmd);
        Require(fogPass.Render(cmd, 0u, uBuf.Get(), baseEnv.tlas, baseEnv.ls->set.Get(), fp),
                "volumetric level fog render failed");
        cmd->close();
        baseEnv.dev->executeCommandList(cmd);
        baseEnv.dev->waitForIdle();
        return std::pair{
            ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 8u),
            ReadIntegratedSlice(baseEnv.dev, fogPass.GetTexture(0u), 8u)[size_t(16u) * 32u + 16u],
        };
    };

    const auto [baseVox, baseInteg] = runCase(false);
    const auto [tintVox, tintInteg] = runCase(true);
    const auto edgeVox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 0u, 16u, 8u);
    const float gainR = tintVox[0] / std::max(baseVox[0], 1e-6f);
    const float gainG = tintVox[1] / std::max(baseVox[1], 1e-6f);
    const float gainB = tintVox[2] / std::max(baseVox[2], 1e-6f);
    std::cout << "Volumetric level fog tint: gains=(" << gainR << "," << gainG << "," << gainB
              << ") baseT=" << baseInteg[3] << " tintT=" << tintInteg[3]
              << " edgeR=" << edgeVox[0] << '\n';
    Require(tintVox[0] > 0.05f && baseVox[0] > 0.05f && edgeVox[0] > 0.05f,
            "Volumetric level fog must produce positive scattering at center and screen edges");
    Require(std::fabs(gainR - 0.8f) < 0.03f &&
            std::fabs(gainG - 0.4f) < 0.03f &&
            std::fabs(gainB - 0.2f) < 0.03f,
            "Volumetric level fog must apply exact RGB tint relative to untinted baseline");
    Require(tintInteg[3] < 0.99f && tintInteg[0] > 0.05f,
            "Volumetric level fog must produce <1.0 transmittance and integrated scatter");
}

void TestVolumetricAutoFroxelSunPerFroxelAndScale(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    std::vector<float> roofVerts;
    std::vector<uint32_t> roofInds;
    AppendRoomQuad(roofVerts, roofInds,
                   { { { 0.55f, 2.0f, 1.0f }, { 50.0f, 2.0f, 1.0f }, { 50.0f, 2.0f, -50.0f }, { 0.55f, 2.0f, -50.0f } } });
    const auto roofBlas = BuildMeshBlas(baseEnv.dev, roofVerts, roofInds);

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(1);
    auto roofTlas = baseEnv.dev->createAccelStruct(tlasDesc);
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    nvrhi::rt::InstanceDesc inst;
    inst.setBLAS(roofBlas.Get()).setInstanceMask(INSTANCE_MASK_WORLD_0).setInstanceID(0u);
    inst.setTransform(identity);

    auto buildCmd = baseEnv.dev->createCommandList();
    buildCmd->open();
    buildCmd->buildTopLevelAccelStruct(roofTlas.Get(), &inst, 1);
    buildCmd->close();
    baseEnv.dev->executeCommandList(buildCmd);
    baseEnv.dev->waitForIdle();

    qray::RhiLightShaftVolumePass sunPass;
    Require(sunPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create auto-froxel sun test pass");
    sunPass.SetSmokeInput({});

    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 0u, 1.0f, false);
    u.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    u.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    qray::RhiLightShaftVolumePass::Params fp = BuildSmokeFroxelParams();
    fp.volumeSizeX = 32u;
    fp.volumeSizeY = 32u;
    fp.volumeSizeZ = 16u;
    fp.tilesX = 4u;
    fp.tilesY = 4u;
    fp.zBins = 8u;
    fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
    fp.mediumSigma = 0.0f;
    fp.sunEnabled = 2u;
    fp.temporalEnabled = 0u;
    fp.worldHalfSizeInv[0] = 0.02f;
    fp.worldHalfSizeInv[1] = 0.02f;
    fp.worldHalfSizeInv[2] = 0.02f;
    fp.sunDirection[0] = 0.0f;
    fp.sunDirection[1] = 1.0f;
    fp.sunDirection[2] = 0.0f;
    fp.sunColor[0] = 8.0f * 0.0001f;
    fp.sunColor[1] = 8.0f * 0.0001f;
    fp.sunColor[2] = 8.0f * 0.0001f;
    fp.sunColor[3] = 0.75f;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    baseEnv.tt->TrackPendingTextures(cmd);
    Require(sunPass.Render(cmd, 0u, uBuf.Get(), roofTlas.Get(), baseEnv.ls->set.Get(), fp),
            "auto-froxel sun render failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    // Cells (17, 16, 8) and (22, 16, 8) share cluster tile (2, 2, 4).
    const auto litVox = ReadInjectionVoxel(baseEnv.dev, sunPass.GetInjectionTexture(0u), 17u, 16u, 8u);
    const auto shdVox = ReadInjectionVoxel(baseEnv.dev, sunPass.GetInjectionTexture(0u), 22u, 16u, 8u);
    std::cout << "Auto-froxel sun per-froxel check: litR=" << litVox[0] << " shdR=" << shdVox[0] << '\n';
    Require(litVox[0] > 1e-6f && litVox[0] < 0.05f,
            "Auto-froxel sun must emit bounded CmGodRays-scaled scatter in lit froxel");
    Require(shdVox[0] < 1e-6f,
            "Auto-froxel sun must evaluate visibility per froxel within the same 8x8 tile");
}

void TestLightShaftsIsolatedWithoutLevelFog(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    qray::RhiLightShaftVolumePass shaftPass;
    Require(shaftPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create light-shaft isolation test pass");
    shaftPass.SetSmokeInput({});

    const auto probes = BuildUniformCascade0Probes(2.4f, 1.6f, 1.0f);
    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.transparencyFroxelParams[1] = 32u;
    u.transparencyFroxelParams[2] = 32u;
    u.transparencyFroxelParams[3] = 16u;
    u.levelFogSkyBlend[1] = 0.0f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    qray::RhiLightShaftVolumePass::Params fp = BuildSmokeFroxelParams();
    fp.volumeSizeX = 32u;
    fp.volumeSizeY = 32u;
    fp.volumeSizeZ = 16u;
    fp.tilesX = (fp.volumeSizeX + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.tilesY = (fp.volumeSizeY + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
    fp.mediumSigma = 0.0f;
    fp.mediumEmissive[3] = 0.08f;
    fp.mediumAlbedo = 1.0f;
    fp.lightShaftIntensity = 1.0f;
    fp.lightShaftCount = 1u;
    fp.sunEnabled = 0u;
    fp.temporalEnabled = 0u;
    fp.worldHalfSizeInv[0] = 0.01f;
    fp.worldHalfSizeInv[1] = 0.01f;
    fp.worldHalfSizeInv[2] = 0.01f;

    // Localized spot shaft on the left side (-X), pointing right (+X) with finite 2.5m reach.
    // Froxel at (9, 16, 10) (~z=-6m, x~-2m) lies inside the beam; (30, 16, 14) (~z=-34m, x~+22m) is far outside.
    fp.lightShafts[0].position[0] = -3.0f;
    fp.lightShafts[0].position[1] = 0.0f;
    fp.lightShafts[0].position[2] = -6.0f;
    fp.lightShafts[0].position[3] = 0.25f;
    fp.lightShafts[0].direction[0] = 1.0f;
    fp.lightShafts[0].direction[1] = 0.0f;
    fp.lightShafts[0].direction[2] = 0.0f;
    fp.lightShafts[0].color[0] = 40.0f;
    fp.lightShafts[0].color[1] = 20.0f;
    fp.lightShafts[0].color[2] = 10.0f;
    fp.lightShafts[0].cone[0] = std::cos(0.5f);
    fp.lightShafts[0].cone[1] = std::cos(0.9f);
    fp.lightShafts[0].emission[1] = 2.5f;
    fp.lightShafts[0].emission[2] = 1.0f;
    fp.lightShafts[0].source[2] = 2.75f;
    fp.lightShafts[0].source[3] = 0.25f;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                     probes.size() * sizeof(CpuLvProbeUniform), 0);
    cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd);
    Require(shaftPass.Render(cmd, 0u, uBuf.Get(), baseEnv.tlas, baseEnv.ls->set.Get(), fp),
            "light-shaft isolation render failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto insideInj = ReadInjectionVoxel(baseEnv.dev, shaftPass.GetInjectionTexture(0u), 10u, 16u, 10u);
    const auto outsideInj = ReadInjectionVoxel(baseEnv.dev, shaftPass.GetInjectionTexture(0u), 30u, 16u, 14u);
    const auto outsideInteg = ReadIntegratedSlice(baseEnv.dev, shaftPass.GetTexture(0u), 15u)[size_t(16u) * 32u + 30u];
    std::cout << "Light shaft isolation (fog OFF): insideR=" << insideInj[0]
              << " insideExt=" << insideInj[3]
              << " outsideR=" << outsideInj[0]
              << " outsideExt=" << outsideInj[3]
              << " outsideT=" << outsideInteg[3] << '\n';
    Require(insideInj[0] > 1e-4f && insideInj[3] < 1e-5f,
            "Light shaft without level fog must scatter inside beam with zero extinction");
    Require(outsideInj[0] < 1e-5f && outsideInj[3] < 1e-5f && outsideInteg[3] > 0.999f,
            "Light shaft without level fog must leave unlit level cells clear with zero GI haze or extinction");
}

nvrhi::rt::AccelStructHandle BuildEnclosedWallTestTlas(nvrhi::IDevice *dev, float wallZ)
{
    std::vector<float> verts;
    std::vector<uint32_t> inds;
    AppendRoomQuad(verts, inds, { { { -12.f, -6.f, wallZ }, { 12.f, -6.f, wallZ }, { 12.f, 6.f, wallZ }, { -12.f, 6.f, wallZ } } });
    AppendRoomQuad(verts, inds, { { { -12.f, -6.f, 4.f }, { 12.f, -6.f, 4.f }, { 12.f, 6.f, 4.f }, { -12.f, 6.f, 4.f } } });
    AppendRoomQuad(verts, inds, { { { -12.f, -6.f, wallZ }, { -12.f, 6.f, wallZ }, { -12.f, 6.f, 4.f }, { -12.f, -6.f, 4.f } } });
    AppendRoomQuad(verts, inds, { { { 12.f, -6.f, wallZ }, { 12.f, 6.f, wallZ }, { 12.f, 6.f, 4.f }, { 12.f, -6.f, 4.f } } });
    AppendRoomQuad(verts, inds, { { { -12.f, 6.f, wallZ }, { 12.f, 6.f, wallZ }, { 12.f, 6.f, 4.f }, { -12.f, 6.f, 4.f } } });
    AppendRoomQuad(verts, inds, { { { -12.f, -6.f, wallZ }, { 12.f, -6.f, wallZ }, { 12.f, -6.f, 4.f }, { -12.f, -6.f, 4.f } } });

    const auto blas = BuildMeshBlas(dev, verts, inds);
    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(1);
    auto tlas = dev->createAccelStruct(tlasDesc);
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    nvrhi::rt::InstanceDesc inst;
    inst.setBLAS(blas.Get()).setInstanceMask(INSTANCE_MASK_WORLD_0).setInstanceID(0u);
    inst.setTransform(identity);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->buildTopLevelAccelStruct(tlas.Get(), &inst, 1);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tlas;
}

std::vector<CpuLvProbeUniform> BuildSplitWallCascade0Probes(float splitZ, float inSh0, float outSh0)
{
    std::vector<CpuLvProbeUniform> probes(4096u);
    for (int32_t z = -8; z < 8; z++)
    {
        const float probeZ = static_cast<float>(z) + 0.5f;
        const float val = (probeZ > splitZ) ? inSh0 : outSh0;
        for (int32_t y = -8; y < 8; y++)
        {
            for (int32_t x = -8; x < 8; x++)
            {
                const uint32_t sx = static_cast<uint32_t>(x) & 15u;
                const uint32_t sy = static_cast<uint32_t>(y) & 15u;
                const uint32_t sz = static_cast<uint32_t>(z) & 15u;
                const uint32_t idx = (sz * 16u + sy) * 16u + sx;
                probes[idx].sh[0][0] = val;
                probes[idx].sh[0][1] = val;
                probes[idx].sh[0][2] = val;
                probes[idx].meta[0] = 1.0f;
                probes[idx].meta[1] = 8.0f;
                probes[idx].meta[2] = 64.0f;
                probes[idx].meta[3] = std::bit_cast<float>(PackLvCellTag(0u, x, y, z));
            }
        }
    }
    return probes;
}

nvrhi::rt::AccelStructHandle BuildBspSkyTestTlas(
    nvrhi::IDevice *dev, bool includeWall, float wallZ, bool includeSky, float skyZ)
{
    std::vector<nvrhi::rt::AccelStructHandle> blasKeepAlive;
    std::vector<nvrhi::rt::InstanceDesc> instances;
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };

    if (includeWall)
    {
        std::vector<float> verts;
        std::vector<uint32_t> inds;
        AppendRoomQuad(verts, inds, { { { -12.f, -6.f, wallZ }, { 12.f, -6.f, wallZ },
                                          { 12.f, 6.f, wallZ }, { -12.f, 6.f, wallZ } } });
        blasKeepAlive.push_back(BuildMeshBlas(dev, verts, inds));
        nvrhi::rt::InstanceDesc inst;
        inst.setBLAS(blasKeepAlive.back().Get())
            .setInstanceMask(INSTANCE_MASK_WORLD_0)
            .setInstanceID(0u)
            .setTransform(identity);
        instances.push_back(inst);
    }

    if (includeSky)
    {
        std::vector<float> verts;
        std::vector<uint32_t> inds;
        AppendRoomQuad(verts, inds, { { { -12.f, -6.f, skyZ }, { 12.f, -6.f, skyZ },
                                          { 12.f, 6.f, skyZ }, { -12.f, 6.f, skyZ } } });
        blasKeepAlive.push_back(BuildMeshBlas(dev, verts, inds));
        nvrhi::rt::InstanceDesc inst;
        inst.setBLAS(blasKeepAlive.back().Get())
            .setInstanceMask(INSTANCE_MASK_WORLD_2)
            .setInstanceID(INSTANCE_CUSTOM_INDEX_FLAG_SKY)
            .setTransform(identity);
        instances.push_back(inst);
    }

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(static_cast<uint32_t>(std::max<size_t>(instances.size(), 1u)));
    auto tlas = dev->createAccelStruct(tlasDesc);
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->buildTopLevelAccelStruct(tlas.Get(), instances.data(), instances.size());
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tlas;
}

void TestVolumetricFogNoWallLeak(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    constexpr float kWallZ = -4.0f;
    const auto roomTlas = BuildEnclosedWallTestTlas(baseEnv.dev, kWallZ);
    const auto probes = BuildSplitWallCascade0Probes(kWallZ, 0.02f, 20.0f);

    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create fog wall-leak test pass");
    fogPass.SetSmokeInput({});

    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.transparencyFroxelParams[1] = 16u;
    u.transparencyFroxelParams[2] = 12u;
    u.transparencyFroxelParams[3] = 8u;
    u.levelFogSkyBlend[1] = 0.0f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    const uint32_t volDims[3] = { 32u, 32u, 16u };
    qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(volDims);
    fp.mediumSigma = 0.25f;
    fp.sunEnabled = 2u;
    fp.sunDirection[0] = 0.0f;
    fp.sunDirection[1] = 0.0f;
    fp.sunDirection[2] = -1.0f;
    fp.sunColor[0] = 10.0f;
    fp.sunColor[1] = 10.0f;
    fp.sunColor[2] = 10.0f;
    fp.sunColor[3] = 0.75f;

    const uint32_t dryDims[3] = { 16u, 12u, 8u };
    const qray::RhiLightShaftVolumePass::Params dryParams{};
    qray::RhiLightShaftVolumePass::VolumeRenderInputs dryInputs{};
    dryInputs.pUniformBuffer = uBuf.Get();
    dryInputs.pTopLevel = roomTlas.Get();
    dryInputs.pLightSet = baseEnv.ls->set.Get();
    dryInputs.pParams = &dryParams;
    dryInputs.mediumActive = false;
    dryInputs.froxelDims = dryDims;

    qray::RhiLightShaftVolumePass::VolumeRenderInputs volInputs{};
    volInputs.pUniformBuffer = uBuf.Get();
    volInputs.pTopLevel = roomTlas.Get();
    volInputs.pLightSet = baseEnv.ls->set.Get();
    volInputs.pParams = &fp;
    volInputs.mediumActive = true;
    volInputs.froxelPrepopulated = true;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                     probes.size() * sizeof(CpuLvProbeUniform), 0);
    cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd);
    dryInputs.pCommandList = cmd;
    dryInputs.frameIndex = 0u;
    Require(fogPass.RenderVolume(dryInputs), "wall-leak dry froxel pass failed");
    cmd->setBufferState(baseEnv.ls->transparencyFroxels, nvrhi::ResourceStates::UnorderedAccess);
    cmd->commitBarriers();
    volInputs.pCommandList = cmd;
    volInputs.frameIndex = 0u;
    Require(fogPass.RenderVolume(volInputs), "wall-leak prepopulated fog pass failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    // Slice 9 (~z=-3.50m, in front of wall z=-4.0m) straddles outdoor probes & cz=5 dry froxel.
    const auto prepopVox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 9u);
    const float prepopRadR = prepopVox[0] / std::max(prepopVox[3], 1e-5f);

    // Also verify inline mismatch path (no prepopulated froxels) blocks behind-wall LightVolume & sun.
    auto cmd2 = baseEnv.dev->createCommandList();
    cmd2->open();
    cmd2->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
    baseEnv.tt->TrackPendingTextures(cmd2);
    Require(fogPass.Render(cmd2, 0u, uBuf.Get(), roomTlas.Get(), baseEnv.ls->set.Get(), fp),
            "wall-leak inline fog pass failed");
    cmd2->close();
    baseEnv.dev->executeCommandList(cmd2);
    baseEnv.dev->waitForIdle();

    const auto inlineVox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 9u);
    const float inlineRadR = inlineVox[0] / std::max(inlineVox[3], 1e-5f);

    std::cout << "Fog wall-leak check: prepopIndoorRadR=" << prepopRadR
              << " inlineIndoorRadR=" << inlineRadR << '\n';
    Require(prepopRadR < 0.03f,
            "Volumetric fog prepopulated froxels must not leak exterior sun or GI through walls");
    Require(inlineRadR < 0.03f,
            "Volumetric fog inline LightVolume fallback must not leak exterior sun or GI through walls");
}

struct HalfResUpscaleRig
{
    static constexpr uint32_t kW = 128u;
    static constexpr uint32_t kH = 72u;
    static constexpr uint32_t kHalfW = (kW + 1u) / 2u;
    static constexpr uint32_t kHalfH = (kH + 1u) / 2u;

    nvrhi::BindingLayoutHandle volLayout;
    nvrhi::BindingLayoutHandle histLayout;
    nvrhi::BindingLayoutHandle accumFbLayout;
    nvrhi::BindingLayoutHandle blurFbLayout;
    nvrhi::BindingLayoutHandle filterFbLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle bnLayout;
    nvrhi::BindingLayoutHandle paramsLayout;
    nvrhi::BindingLayoutHandle blurLayout;
    nvrhi::BindingLayoutHandle scatterLayout;
    nvrhi::BindingLayoutHandle emptyLayout;

    nvrhi::ComputePipelineHandle accumPso;
    nvrhi::ComputePipelineHandle blurPso;
    nvrhi::ComputePipelineHandle filterPso;

    nvrhi::TextureHandle historyTex;
    nvrhi::TextureHandle historyPrevTex;
    nvrhi::TextureHandle blurTex;
    nvrhi::TextureHandle filteredTex;
    nvrhi::TextureHandle halfGodRaysTex;
    nvrhi::TextureHandle depthWorldTex;
    nvrhi::TextureHandle q2DepthTex;
    nvrhi::TextureHandle surfPosTex;
    nvrhi::TextureHandle dummyFbTex;
    nvrhi::TextureHandle dummyOccTex;
    nvrhi::TextureHandle volTex;
    nvrhi::TextureHandle noiseTex;
    nvrhi::TextureHandle bnTex;
    nvrhi::TextureHandle depthBoundsTex;
    nvrhi::SamplerHandle linearClamp;
    nvrhi::BufferHandle gpBuf;

    nvrhi::BindingSetHandle volSet;
    nvrhi::BindingSetHandle histSet;
    nvrhi::BindingSetHandle accumFbSet;
    nvrhi::BindingSetHandle blurFbSet;
    nvrhi::BindingSetHandle filterFbSet;
    nvrhi::BindingSetHandle uniformSet;
    nvrhi::BindingSetHandle bnSet;
    nvrhi::BindingSetHandle paramsSet;
    nvrhi::BindingSetHandle blurHSet;
    nvrhi::BindingSetHandle blurVSet;
    nvrhi::BindingSetHandle scatterSet;
    nvrhi::BindingSetHandle emptySet;
};

nvrhi::BindingLayoutHandle CreateTestComputeLayout(
    nvrhi::IDevice *dev,
    std::initializer_list<nvrhi::BindingLayoutItem> items,
    const nvrhi::VulkanBindingOffsets *pOffsets = nullptr)
{
    nvrhi::BindingLayoutDesc d;
    d.visibility = nvrhi::ShaderType::Compute;
    const nvrhi::VulkanBindingOffsets zeroOffsets = nvrhi::VulkanBindingOffsets()
                                                         .setShaderResourceOffset(0)
                                                         .setUnorderedAccessViewOffset(0)
                                                         .setSamplerOffset(0)
                                                         .setConstantBufferOffset(0);
    d.setBindingOffsets(pOffsets != nullptr ? *pOffsets : zeroOffsets);
    for (const auto &it : items)
    {
        d.addItem(it);
    }
    return dev->createBindingLayout(d);
}

nvrhi::TextureHandle CreateTestTex2D(nvrhi::IDevice *dev,
                                     uint32_t w,
                                     uint32_t h,
                                     nvrhi::Format fmt,
                                     bool uav,
                                     nvrhi::ResourceStates state)
{
    nvrhi::TextureDesc d;
    d.dimension = nvrhi::TextureDimension::Texture2D;
    d.format = fmt;
    d.width = w;
    d.height = h;
    d.mipLevels = 1;
    d.isUAV = uav;
    d.initialState = state;
    d.keepInitialState = true;
    return dev->createTexture(d);
}

uint32_t FbSrvBinding(qray::FramebufferImageIndex idx)
{
    return qray::ShFramebuffers_Sampled_Bindings[idx] - qray::ShFramebuffers_Count;
}

uint32_t FbUavBinding(qray::FramebufferImageIndex idx)
{
    return qray::ShFramebuffers_Bindings[idx];
}

void CreateHalfResUpscaleLayoutsAndPipelines(const SmokeTestEnv &baseEnv,
                                             const std::string &shaderDir,
                                             HalfResUpscaleRig &rig)
{
    const auto fbOffsets = nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(qray::ShFramebuffers_Count)
                               .setUnorderedAccessViewOffset(0);

    rig.volLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(1),
        nvrhi::BindingLayoutItem::Texture_SRV(2),
        nvrhi::BindingLayoutItem::Texture_SRV(3),
        nvrhi::BindingLayoutItem::Sampler(4),
        nvrhi::BindingLayoutItem::Texture_SRV(5),
        nvrhi::BindingLayoutItem::Texture_SRV(6),
    });
    rig.histLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_UAV(1),
        nvrhi::BindingLayoutItem::Sampler(2),
    });
    rig.accumFbLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_NORMAL)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_NORMAL_PREV)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD_PREV)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_MOTION)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH)),
    }, &fbOffsets);
    rig.blurFbLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH)),
    }, &fbOffsets);
    rig.filterFbLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_UAV(FbUavBinding(qray::FB_IMAGE_INDEX_GOD_RAYS_FILTERED)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_GOD_RAYS)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION)),
    }, &fbOffsets);
    rig.uniformLayout = CreateTestComputeLayout(
        baseEnv.dev, { nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM) });
    rig.bnLayout = CreateTestComputeLayout(
        baseEnv.dev, { nvrhi::BindingLayoutItem::Texture_SRV(BINDING_BLUE_NOISE) });
    rig.paramsLayout = CreateTestComputeLayout(
        baseEnv.dev, { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0) });
    rig.blurLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_UAV(1),
        nvrhi::BindingLayoutItem::Texture_SRV(2),
        nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)),
    });
    rig.scatterLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_SRV(1),
    });
    rig.emptyLayout = CreateTestComputeLayout(baseEnv.dev, {});

    auto accumShader = qray::rhi::loadShader(
        baseEnv.dev, shaderDir + "CmLightShaftAccum.comp.spv", nvrhi::ShaderType::Compute, "test accum");
    auto blurShader = qray::rhi::loadShader(
        baseEnv.dev, shaderDir + "CmLightShaftBlur.comp.spv", nvrhi::ShaderType::Compute, "test blur");
    auto filterShader = qray::rhi::loadShader(
        baseEnv.dev, shaderDir + "CmGodRaysFilter.comp.spv", nvrhi::ShaderType::Compute, "test filter");
    Require(accumShader != nullptr && blurShader != nullptr && filterShader != nullptr, "load half-res shaders");

    nvrhi::ComputePipelineDesc accumDesc;
    accumDesc.setComputeShader(accumShader);
    accumDesc.addBindingLayout(rig.volLayout).addBindingLayout(rig.histLayout)
             .addBindingLayout(rig.accumFbLayout).addBindingLayout(rig.uniformLayout)
             .addBindingLayout(rig.bnLayout).addBindingLayout(rig.paramsLayout);
    rig.accumPso = qray::rhi::createComputePipeline(baseEnv.dev, accumDesc, "test accum pso");

    nvrhi::ComputePipelineDesc blurDesc;
    blurDesc.setComputeShader(blurShader);
    blurDesc.addBindingLayout(rig.blurLayout).addBindingLayout(rig.paramsLayout)
            .addBindingLayout(rig.blurFbLayout).addBindingLayout(rig.uniformLayout);
    rig.blurPso = qray::rhi::createComputePipeline(baseEnv.dev, blurDesc, "test blur pso");

    nvrhi::ComputePipelineDesc filterDesc;
    filterDesc.setComputeShader(filterShader);
    filterDesc.addBindingLayout(rig.emptyLayout).addBindingLayout(rig.paramsLayout)
              .addBindingLayout(rig.filterFbLayout).addBindingLayout(rig.uniformLayout)
              .addBindingLayout(rig.scatterLayout);
    rig.filterPso = qray::rhi::createComputePipeline(baseEnv.dev, filterDesc, "test filter pso");
    Require(rig.accumPso != nullptr && rig.blurPso != nullptr && rig.filterPso != nullptr,
            "create half-res PSOs");
}

void CreateHalfResUpscaleTextures(const SmokeTestEnv &baseEnv, HalfResUpscaleRig &rig)
{
    constexpr uint32_t kW = HalfResUpscaleRig::kW;
    constexpr uint32_t kH = HalfResUpscaleRig::kH;
    constexpr uint32_t kHalfW = HalfResUpscaleRig::kHalfW;
    constexpr uint32_t kHalfH = HalfResUpscaleRig::kHalfH;

    rig.historyTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA16_FLOAT, true, nvrhi::ResourceStates::UnorderedAccess);
    rig.historyPrevTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA16_FLOAT, true, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.blurTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA16_FLOAT, true, nvrhi::ResourceStates::UnorderedAccess);
    rig.filteredTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA16_FLOAT, true, nvrhi::ResourceStates::UnorderedAccess);
    rig.halfGodRaysTex = CreateTestTex2D(
        baseEnv.dev, kHalfW, kHalfH, nvrhi::Format::R32_UINT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.depthWorldTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::R32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.q2DepthTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::R32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.surfPosTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.dummyFbTex = CreateTestTex2D(
        baseEnv.dev, kW, kH, nvrhi::Format::RGBA16_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.dummyOccTex = CreateTestTex2D(
        baseEnv.dev, 1u, 1u, nvrhi::Format::R32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);

    nvrhi::TextureDesc volDesc;
    volDesc.dimension = nvrhi::TextureDimension::Texture3D;
    volDesc.format = nvrhi::Format::RGBA16_FLOAT;
    volDesc.width = 16u;
    volDesc.height = 16u;
    volDesc.depth = 8u;
    volDesc.mipLevels = 1u;
    volDesc.isUAV = true;
    volDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    volDesc.keepInitialState = true;
    rig.volTex = baseEnv.dev->createTexture(volDesc);

    nvrhi::TextureDesc noiseDesc;
    noiseDesc.dimension = nvrhi::TextureDimension::Texture3D;
    noiseDesc.format = nvrhi::Format::RGBA8_UNORM;
    noiseDesc.width = 1u;
    noiseDesc.height = 1u;
    noiseDesc.depth = 1u;
    noiseDesc.isShaderResource = true;
    noiseDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    noiseDesc.keepInitialState = true;
    rig.noiseTex = baseEnv.dev->createTexture(noiseDesc);

    nvrhi::TextureDesc bnDesc;
    bnDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    bnDesc.format = nvrhi::Format::RGBA8_UNORM;
    bnDesc.width = 1u;
    bnDesc.height = 1u;
    bnDesc.arraySize = 1u;
    bnDesc.isShaderResource = true;
    bnDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    bnDesc.keepInitialState = true;
    rig.bnTex = baseEnv.dev->createTexture(bnDesc);

    rig.depthBoundsTex = CreateTestTex2D(
        baseEnv.dev, 16u, 16u, nvrhi::Format::RG32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);

    rig.linearClamp = baseEnv.dev->createSampler(
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setMipFilter(false)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));

    nvrhi::BufferDesc gpDesc;
    gpDesc.byteSize = qray::RhiRtGodRaysPass::GOD_RAYS_PARAMS_STRIDE;
    gpDesc.structStride = qray::RhiRtGodRaysPass::GOD_RAYS_PARAMS_STRIDE;
    gpDesc.initialState = nvrhi::ResourceStates::CopyDest;
    gpDesc.keepInitialState = true;
    rig.gpBuf = baseEnv.dev->createBuffer(gpDesc);
}

void BuildHalfResBindingSets(const SmokeTestEnv &baseEnv,
                             nvrhi::IBuffer *uBuf,
                             HalfResUpscaleRig &rig)
{
    rig.volSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.volTex))
            .addItem(nvrhi::BindingSetItem::Sampler(1, rig.linearClamp))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, rig.volTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(3, rig.noiseTex))
            .addItem(nvrhi::BindingSetItem::Sampler(4, rig.linearClamp))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(5, rig.dummyOccTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(6, rig.depthBoundsTex)),
        rig.volLayout);
    rig.histSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.historyPrevTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, rig.historyTex))
            .addItem(nvrhi::BindingSetItem::Sampler(2, rig.linearClamp)),
        rig.histLayout);
    rig.accumFbSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD), rig.depthWorldTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION), rig.surfPosTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_NORMAL), rig.dummyFbTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_NORMAL_PREV), rig.dummyFbTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD_PREV), rig.depthWorldTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_MOTION), rig.dummyFbTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH), rig.q2DepthTex)),
        rig.accumFbLayout);
    rig.blurFbSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH), rig.q2DepthTex)),
        rig.blurFbLayout);
    rig.filterFbSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(FbUavBinding(qray::FB_IMAGE_INDEX_GOD_RAYS_FILTERED), rig.filteredTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_GOD_RAYS), rig.halfGodRaysTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH), rig.q2DepthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION), rig.surfPosTex)),
        rig.filterFbLayout);
    rig.uniformSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, uBuf)),
        rig.uniformLayout);
    rig.bnSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_BLUE_NOISE, rig.bnTex)),
        rig.bnLayout);
    rig.paramsSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, rig.gpBuf)),
        rig.paramsLayout);
    rig.blurHSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.historyTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, rig.blurTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, rig.dummyOccTex)),
        rig.blurLayout);
    rig.blurVSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.blurTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, rig.historyTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, rig.dummyOccTex)),
        rig.blurLayout);
    rig.scatterSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.historyTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(1, rig.dummyOccTex)),
        rig.scatterLayout);
    rig.emptySet = baseEnv.dev->createBindingSet(nvrhi::BindingSetDesc(), rig.emptyLayout);
}

void BuildHalfResDepthAndSurfBuffers(std::vector<float> &depthBuf, std::vector<float> &surfBuf)
{
    constexpr uint32_t kW = HalfResUpscaleRig::kW;
    constexpr uint32_t kH = HalfResUpscaleRig::kH;
    constexpr uint32_t kWeaponX0 = 80u;
    constexpr uint32_t kWeaponX1 = 96u;
    constexpr uint32_t kWeaponY0 = 24u;
    constexpr uint32_t kWeaponY1 = 40u;

    depthBuf.assign(size_t(kW) * kH, 8.0f);
    surfBuf.assign(size_t(kW) * kH * 4u, 0.0f);
    for (uint32_t y = 0u; y < kH; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const uint32_t isOdd = (x + (y % 2u)) % 2u;
            const uint32_t cbX = isOdd * (kW / 2u) + (x / 2u);
            const size_t cbIdx = size_t(y) * kW + cbX;
            const bool isWeapon = (x >= kWeaponX0 && x < kWeaponX1 && y >= kWeaponY0 && y < kWeaponY1);
            const float zVal = isWeapon ? 0.25f : 8.0f;
            depthBuf[cbIdx] = zVal;
            surfBuf[cbIdx * 4u + 2u] = -zVal;
            surfBuf[cbIdx * 4u + 3u] = isWeapon
                ? std::bit_cast<float>(uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON))
                : 0.0f;
        }
    }
}

void DispatchHalfResUpscaleAndVerify(const SmokeTestEnv &baseEnv,
                                     const HalfResUpscaleRig &rig,
                                     const std::vector<float> &depthBuf,
                                     const std::vector<float> &surfBuf)
{
    constexpr uint32_t kW = HalfResUpscaleRig::kW;
    constexpr uint32_t kH = HalfResUpscaleRig::kH;
    constexpr uint32_t kHalfW = HalfResUpscaleRig::kHalfW;
    constexpr uint32_t kHalfH = HalfResUpscaleRig::kHalfH;

    qray::RhiRtGodRaysPass::Params gp{};
    gp.accumVolumeSizeX = 16u;
    gp.accumVolumeSizeY = 16u;
    gp.accumVolumeSizeZ = 8u;
    gp.volumeActive = 1u;
    gp.accumPad0 = 1u;

    std::vector<float> defaultBounds(16u * 16u * 2u, 0.0f);
    for (size_t i = 0u; i < 16u * 16u; i++)
    {
        defaultBounds[i * 2u + 1u] = 1e6f;
    }

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(rig.gpBuf, &gp, sizeof(gp));
    cmd->clearTextureFloat(rig.volTex, nvrhi::AllSubresources, nvrhi::Color(0.3f, 0.2f, 0.1f, 0.6f));
    cmd->writeTexture(rig.depthBoundsTex, 0u, 0u, defaultBounds.data(), 16u * 2u * sizeof(float));
    cmd->clearTextureFloat(rig.historyPrevTex, nvrhi::AllSubresources, nvrhi::Color(0.0f, 0.0f, 0.0f, 1.0f));
    cmd->clearTextureUInt(rig.halfGodRaysTex, nvrhi::AllSubresources, 0u);
    cmd->clearTextureFloat(rig.dummyFbTex, nvrhi::AllSubresources, nvrhi::Color(0.0f, 0.0f, 0.0f, 0.0f));
    const float zeroOcc = 0.0f;
    cmd->writeTexture(rig.dummyOccTex, 0u, 0u, &zeroOcc, sizeof(zeroOcc));
    cmd->setTextureState(rig.dummyOccTex, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    cmd->clearTextureFloat(rig.noiseTex, nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.5f, 0.5f, 0.5f));
    cmd->clearTextureFloat(rig.bnTex, nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.5f, 0.5f, 0.5f));
    cmd->writeTexture(rig.depthWorldTex, 0u, 0u, depthBuf.data(), size_t(kW) * sizeof(float));
    cmd->writeTexture(rig.q2DepthTex, 0u, 0u, depthBuf.data(), size_t(kW) * sizeof(float));
    cmd->writeTexture(rig.surfPosTex, 0u, 0u, surfBuf.data(), size_t(kW) * 4u * sizeof(float));

    const uint32_t halfGx = (kHalfW + 15u) / 16u;
    const uint32_t halfGy = (kHalfH + 15u) / 16u;
    const uint32_t fullGx = (kW + 15u) / 16u;
    const uint32_t fullGy = (kH + 15u) / 16u;

    nvrhi::ComputeState cs;
    cs.setPipeline(rig.accumPso);
    cs.addBindingSet(rig.volSet).addBindingSet(rig.histSet).addBindingSet(rig.accumFbSet)
      .addBindingSet(rig.uniformSet).addBindingSet(rig.bnSet).addBindingSet(rig.paramsSet);
    cmd->setComputeState(cs);
    cmd->dispatch(halfGx, halfGy, 1u);

    const uint32_t axisH = 0u;
    cs = nvrhi::ComputeState();
    cs.setPipeline(rig.blurPso);
    cs.addBindingSet(rig.blurHSet).addBindingSet(rig.paramsSet)
      .addBindingSet(rig.blurFbSet).addBindingSet(rig.uniformSet);
    cmd->setComputeState(cs);
    cmd->setPushConstants(&axisH, sizeof(axisH));
    cmd->dispatch(halfGx, halfGy, 1u);

    const uint32_t axisV = 1u;
    cs = nvrhi::ComputeState();
    cs.setPipeline(rig.blurPso);
    cs.addBindingSet(rig.blurVSet).addBindingSet(rig.paramsSet)
      .addBindingSet(rig.blurFbSet).addBindingSet(rig.uniformSet);
    cmd->setComputeState(cs);
    cmd->setPushConstants(&axisV, sizeof(axisV));
    cmd->dispatch(halfGx, halfGy, 1u);

    cs = nvrhi::ComputeState();
    cs.setPipeline(rig.filterPso);
    cs.addBindingSet(rig.emptySet).addBindingSet(rig.paramsSet).addBindingSet(rig.filterFbSet)
      .addBindingSet(rig.uniformSet).addBindingSet(rig.scatterSet);
    cmd->setComputeState(cs);
    cmd->dispatch(fullGx, fullGy, 1u);
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto outPixels = ReadIntegratedSlice(baseEnv.dev, rig.filteredTex, 0u);
    const auto &worldPx = outPixels[size_t(32u) * kW + 32u];
    const auto &weaponPx = outPixels[size_t(32u) * kW + 88u];
    const auto &nearEdgeWorldPx = outPixels[size_t(32u) * kW + 78u];
    std::cout << "Half-res godrays upscale: world=(" << worldPx[0] << "," << worldPx[1] << "," << worldPx[2]
              << ",ext=" << worldPx[3] << ") weapon=(" << weaponPx[0] << "," << weaponPx[1] << ","
              << weaponPx[2] << ",ext=" << weaponPx[3] << ") edgeWorld=(" << nearEdgeWorldPx[0]
              << ",ext=" << nearEdgeWorldPx[3] << ")\n";
    Require(worldPx[0] > 0.25f && worldPx[0] < 0.35f &&
            worldPx[3] > 0.35f && worldPx[3] < 0.45f,
            "Half-res upscale must preserve world scatter and extinction");
    Require(std::fabs(weaponPx[0]) < 1e-5f && std::fabs(weaponPx[1]) < 1e-5f &&
            std::fabs(weaponPx[2]) < 1e-5f && std::fabs(weaponPx[3]) < 1e-5f,
            "First-person weapon pixels must stay exactly zero after bilateral upscale");
    Require(nearEdgeWorldPx[0] > 0.25f && nearEdgeWorldPx[3] > 0.35f,
            "World pixels adjacent to first-person weapon must not bleed weapon zeroes");
}

void TestGodRaysHalfResUpscale(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    const std::string shaderDir = pShaderDir;
    qray::RhiRtGodRaysPass godRaysPass;
    Require(godRaysPass.Create(baseEnv.dev, baseEnv.fc, shaderDir.c_str(), nullptr),
            "create RhiRtGodRaysPass");

    HalfResUpscaleRig rig;
    CreateHalfResUpscaleLayoutsAndPipelines(baseEnv, shaderDir, rig);
    CreateHalfResUpscaleTextures(baseEnv, rig);

    std::vector<float> depthBuf;
    std::vector<float> surfBuf;
    BuildHalfResDepthAndSurfBuffers(depthBuf, surfBuf);

    qray::ShGlobalUniform u = BuildFroxelParityUniform(
        HalfResUpscaleRig::kW, HalfResUpscaleRig::kH, 0u, 1.0f, false);
    u.rayLength = 100.0f;
    u.volumeCameraNear = 0.05f;
    u.volumeCameraFar = 64.0f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    BuildHalfResBindingSets(baseEnv, uBuf.Get(), rig);
    DispatchHalfResUpscaleAndVerify(baseEnv, rig, depthBuf, surfBuf);
}

void TestVolumetricFogBspSkyContract(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    constexpr float kWallZ = -4.0f;
    const auto wallSkyTlas = BuildBspSkyTestTlas(baseEnv.dev, true, kWallZ, true, -20.0f);
    const auto openSkyTlas = BuildBspSkyTestTlas(baseEnv.dev, false, kWallZ, true, -20.0f);
    const auto probes = BuildSplitWallCascade0Probes(kWallZ, 0.02f, 20.0f);

    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create BSP sky contract fog pass");
    fogPass.SetSmokeInput({});

    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.transparencyFroxelParams[1] = 16u;
    u.transparencyFroxelParams[2] = 12u;
    u.transparencyFroxelParams[3] = 8u;
    u.levelFogSkyBlend[1] = 0.0f;
    u.rayCullMaskWorld = INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_2;
    u.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    const uint32_t volDims[3] = { 32u, 32u, 16u };
    const uint32_t dryDims[3] = { 16u, 12u, 8u };
    auto runCase = [&](nvrhi::rt::IAccelStruct *tlas, float sx, float sy, float sz, uint32_t sliceIdx) {
        qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(volDims);
        fp.mediumSigma = 0.25f;
        fp.sunEnabled = 2u;
        fp.sunDirection[0] = sx;
        fp.sunDirection[1] = sy;
        fp.sunDirection[2] = sz;
        fp.sunColor[0] = 10.0f;
        fp.sunColor[1] = 10.0f;
        fp.sunColor[2] = 10.0f;
        fp.sunColor[3] = 0.75f;

        const qray::RhiLightShaftVolumePass::Params dryParams{};
        qray::RhiLightShaftVolumePass::VolumeRenderInputs dryIn{};
        dryIn.pUniformBuffer = uBuf.Get();
        dryIn.pTopLevel = tlas;
        dryIn.pLightSet = baseEnv.ls->set.Get();
        dryIn.pParams = &dryParams;
        dryIn.mediumActive = false;
        dryIn.froxelDims = dryDims;

        qray::RhiLightShaftVolumePass::VolumeRenderInputs volIn{};
        volIn.pUniformBuffer = uBuf.Get();
        volIn.pTopLevel = tlas;
        volIn.pLightSet = baseEnv.ls->set.Get();
        volIn.pParams = &fp;
        volIn.mediumActive = true;
        volIn.froxelPrepopulated = true;

        auto cmd = baseEnv.dev->createCommandList();
        cmd->open();
        cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(),
                         probes.size() * sizeof(CpuLvProbeUniform), 0);
        cmd->clearBufferUInt(baseEnv.ls->transparencyFroxels, 0u);
        baseEnv.tt->TrackPendingTextures(cmd);
        dryIn.pCommandList = cmd;
        dryIn.frameIndex = 0u;
        Require(fogPass.RenderVolume(dryIn), "BSP sky dry pass failed");
        cmd->setBufferState(baseEnv.ls->transparencyFroxels, nvrhi::ResourceStates::UnorderedAccess);
        cmd->commitBarriers();
        volIn.pCommandList = cmd;
        volIn.frameIndex = 0u;
        Require(fogPass.RenderVolume(volIn), "BSP sky fog pass failed");
        cmd->close();
        baseEnv.dev->executeCommandList(cmd);
        baseEnv.dev->waitForIdle();
        return ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, sliceIdx);
    };

    const auto frontWall = runCase(wallSkyTlas.Get(), 0.0f, 0.0f, -1.0f, 8u);
    const auto behindWall = runCase(wallSkyTlas.Get(), 0.0f, 0.0f, -1.0f, 12u);
    const auto voidMiss = runCase(wallSkyTlas.Get(), 0.0f, 1.0f, 0.0f, 8u);
    const auto openCourtyard = runCase(openSkyTlas.Get(), 0.0f, 0.0f, -1.0f, 9u);

    const float frontRadR = frontWall[0] / std::max(frontWall[3], 1e-5f);
    const float voidRadR = voidMiss[0] / std::max(voidMiss[3], 1e-5f);
    const float openRadR = openCourtyard[0] / std::max(openCourtyard[3], 1e-5f);

    std::cout << "BSP sky contract: frontWallRadR=" << frontRadR
              << " behindWallR=" << behindWall[0]
              << " voidMissRadR=" << voidRadR
              << " openSkyRadR=" << openRadR << '\n';
    Require(frontRadR < 0.03f, "Single-sided WORLD_0 wall must block sun behind it");
    Require(behindWall[0] < 1e-4f && behindWall[3] < 1e-4f, "Behind-wall slice must be clipped to zero");
    Require(voidRadR < 0.03f, "Hollow BSP void miss must not admit sunlight when WORLD_2 sky exists");
    Require(openRadR > 0.1f, "Open WORLD_2 sky courtyard must scatter sunlight normally");
}

void TestBilateralAccumWallSilhouette(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    constexpr uint32_t kW = HalfResUpscaleRig::kW;
    constexpr uint32_t kH = HalfResUpscaleRig::kH;

    HalfResUpscaleRig rig;
    CreateHalfResUpscaleLayoutsAndPipelines(baseEnv, pShaderDir, rig);
    CreateHalfResUpscaleTextures(baseEnv, rig);

    auto u = BuildFroxelParityUniform(kW, kH, 0u, 1.0f, false);
    u.rayLength = 100.0f;
    u.volumeCameraNear = 0.05f;
    u.volumeCameraFar = 64.0f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);
    BuildHalfResBindingSets(baseEnv, uBuf.Get(), rig);

    std::vector<uint16_t> volData(16u * 16u * 8u * 4u, 0u);
    for (uint32_t z = 0u; z < 8u; z++)
    {
        for (uint32_t y = 0u; y < 16u; y++)
        {
            for (uint32_t x = 0u; x < 16u; x++)
            {
                const size_t idx = ((size_t(z) * 16u + y) * 16u + x) * 4u;
                const uint16_t rgbHalf = (x >= 8u) ? 0x4000u : 0x0000u;
                volData[idx + 0u] = rgbHalf;
                volData[idx + 1u] = rgbHalf;
                volData[idx + 2u] = rgbHalf;
                volData[idx + 3u] = 0x3C00u;
            }
        }
    }

    std::vector<float> boundsData(16u * 16u * 2u, 0.0f);
    for (uint32_t y = 0u; y < 16u; y++)
    {
        for (uint32_t x = 0u; x < 16u; x++)
        {
            const float d = (x < 8u) ? 3.0f : 20.0f;
            const size_t idx = (size_t(y) * 16u + x) * 2u;
            boundsData[idx + 0u] = d;
            boundsData[idx + 1u] = d;
        }
    }

    std::vector<float> depthBuf(size_t(kW) * kH, 0.0f);
    std::vector<float> surfBuf(size_t(kW) * kH * 4u, 0.0f);
    for (uint32_t y = 0u; y < kH; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const uint32_t isOdd = (x + (y % 2u)) % 2u;
            const uint32_t cbX = isOdd * (kW / 2u) + (x / 2u);
            const size_t cbIdx = size_t(y) * kW + cbX;
            const float zVal = (x < kW / 2u) ? 3.0f : 20.0f;
            depthBuf[cbIdx] = zVal;
            surfBuf[cbIdx * 4u + 2u] = -zVal;
        }
    }

    qray::RhiRtGodRaysPass::Params gp{};
    gp.accumVolumeSizeX = 16u;
    gp.accumVolumeSizeY = 16u;
    gp.accumVolumeSizeZ = 8u;
    gp.volumeActive = 1u;
    gp.accumPad0 = 0u;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(rig.gpBuf, &gp, sizeof(gp));
    cmd->clearTextureFloat(rig.historyPrevTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 1.f));
    cmd->clearTextureFloat(rig.dummyFbTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    const float zeroOcc = 0.0f;
    cmd->writeTexture(rig.dummyOccTex, 0u, 0u, &zeroOcc, sizeof(zeroOcc));
    cmd->setTextureState(rig.dummyOccTex, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    cmd->clearTextureFloat(rig.noiseTex, nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.5f, 0.5f, 0.5f));
    cmd->clearTextureFloat(rig.bnTex, nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.5f, 0.5f, 0.5f));
    cmd->writeTexture(rig.volTex, 0u, 0u, volData.data(), 16u * 4u * sizeof(uint16_t), 16u * 16u * 4u * sizeof(uint16_t));
    cmd->writeTexture(rig.depthBoundsTex, 0u, 0u, boundsData.data(), 16u * 2u * sizeof(float));
    cmd->writeTexture(rig.depthWorldTex, 0u, 0u, depthBuf.data(), size_t(kW) * sizeof(float));
    cmd->writeTexture(rig.q2DepthTex, 0u, 0u, depthBuf.data(), size_t(kW) * sizeof(float));
    cmd->writeTexture(rig.surfPosTex, 0u, 0u, surfBuf.data(), size_t(kW) * 4u * sizeof(float));

    nvrhi::ComputeState cs;
    cs.setPipeline(rig.accumPso);
    cs.addBindingSet(rig.volSet).addBindingSet(rig.histSet).addBindingSet(rig.accumFbSet)
      .addBindingSet(rig.uniformSet).addBindingSet(rig.bnSet).addBindingSet(rig.paramsSet);
    cmd->setComputeState(cs);
    cmd->dispatch((kW + 15u) / 16u, (kH + 15u) / 16u, 1u);
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto px = ReadIntegratedSlice(baseEnv.dev, rig.historyTex, 0u);
    const auto &wallPx = px[size_t(kH / 2u) * kW + (kW / 2u - 1u)];
    const auto &openPx = px[size_t(kH / 2u) * kW + (kW / 2u)];
    std::cout << "Bilateral accum silhouette: wallEdgeR=" << wallPx[0]
              << " openEdgeR=" << openPx[0] << '\n';
    Require(wallPx[0] < 0.01f, "Bilateral XY lookup must prevent sunlit opening bleed onto foreground wall");
    Require(openPx[0] > 1.9f, "Bilateral XY lookup must preserve open courtyard radiance next to wall edge");
}

void TestFogTemporalHistoryWallReject(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    constexpr float kWallZ = -4.0f;
    const auto roomTlas = BuildEnclosedWallTestTlas(baseEnv.dev, kWallZ);

    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create temporal wall-reject fog pass");
    fogPass.SetSmokeInput({});

    auto u0 = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u0.levelFogSkyBlend[1] = 0.0f;
    auto u1 = u0;
    std::memcpy(u1.volumeViewProj_Prev, u0.volumeViewProj, sizeof(u1.volumeViewProj_Prev));
    u1.frameId = 1u;
    const auto uBuf0 = UploadTestUniformCopy(baseEnv.dev, u0);
    const auto uBuf1 = UploadTestUniformCopy(baseEnv.dev, u1);

    const uint32_t volDims[3] = { 32u, 32u, 16u };
    qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(volDims);
    fp.mediumSigma = 0.25f;
    fp.sunEnabled = 2u;
    fp.sunDirection[0] = 0.0f;
    fp.sunDirection[1] = 0.0f;
    fp.sunDirection[2] = -1.0f;
    fp.sunColor[0] = 10.0f;
    fp.sunColor[1] = 10.0f;
    fp.sunColor[2] = 10.0f;
    fp.sunColor[3] = 0.75f;
    fp.temporalEnabled = 1u;
    fp.historyValid = 0u;
    fp.mediumHistoryWeight = 0.9f;

    auto cmd0 = baseEnv.dev->createCommandList();
    cmd0->open();
    baseEnv.tt->TrackPendingTextures(cmd0);
    Require(fogPass.Render(cmd0, 0u, uBuf0.Get(), baseEnv.tlas, baseEnv.ls->set.Get(), fp),
            "temporal frame 0 open render failed");
    cmd0->close();
    baseEnv.dev->executeCommandList(cmd0);
    baseEnv.dev->waitForIdle();

    const auto f0Vox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 9u);
    const float f0RadR = f0Vox[0] / std::max(f0Vox[3], 1e-5f);
    Require(f0RadR > 0.1f, "Temporal frame 0 open sky must produce bright fog history");

    fp.historyValid = 1u;
    auto cmd1 = baseEnv.dev->createCommandList();
    cmd1->open();
    baseEnv.tt->TrackPendingTextures(cmd1);
    Require(fogPass.Render(cmd1, 1u, uBuf1.Get(), roomTlas.Get(), baseEnv.ls->set.Get(), fp),
            "temporal frame 1 wall render failed");
    cmd1->close();
    baseEnv.dev->executeCommandList(cmd1);
    baseEnv.dev->waitForIdle();

    const auto boundaryVox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(1u), 16u, 16u, 9u);
    const auto behindVox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(1u), 16u, 16u, 12u);
    const float boundaryRadR = boundaryVox[0] / std::max(boundaryVox[3], 1e-5f);

    std::cout << "Temporal wall-reject check: frame0OpenRadR=" << f0RadR
              << " frame1BoundaryRadR=" << boundaryRadR
              << " frame1BehindR=" << behindVox[0] << '\n';
    Require(behindVox[0] < 1e-4f && behindVox[3] < 1e-4f,
            "Behind-wall slice must return empty without blending temporal history");
    Require(boundaryRadR < 0.06f,
            "Boundary-straddling slice must cap temporal history across wall disocclusion");
}

void TestFogNearLightFireflyCap(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    const auto probes = BuildSplitWallCascade0Probes(-100.0f, 0.02f, 0.02f);

    const auto lSources = CreateGpuBuf(
        baseEnv.dev, sizeof(qray::ShLightEncoded) * 2u, sizeof(qray::ShLightEncoded), false, "nearFireflyLights");
    const uint32_t offsetsWords = Q2_LIGHT_GRID_HEADER_WORDS + Q2_LIGHT_GRID_CELLS;
    const auto lgOffsets = CreateGpuBuf(
        baseEnv.dev, uint64_t(offsetsWords) * sizeof(uint32_t), sizeof(uint32_t), false, "nearFireflyLgOff");
    const auto lgCounts = CreateGpuBuf(
        baseEnv.dev, uint64_t(Q2_LIGHT_GRID_CELLS) * sizeof(uint32_t), sizeof(uint32_t), false, "nearFireflyLgCnt");
    const auto lgIds = CreateGpuBuf(
        baseEnv.dev, 64u * sizeof(uint32_t), sizeof(uint32_t), false, "nearFireflyLgIds");

    std::vector<qray::ShLightEncoded> lights(2u);
    lights[1].lightType = LIGHT_TYPE_SPHERE;
    lights[1].color[0] = 5000.0f;
    lights[1].color[1] = 5000.0f;
    lights[1].color[2] = 5000.0f;
    lights[1].data_0[0] = 0.0f;
    lights[1].data_0[1] = 0.0f;
    lights[1].data_0[2] = -4.08f;
    lights[1].data_0[3] = 0.05f;

    std::vector<uint32_t> offData(offsetsWords, 0u);
    offData[0] = 1u;
    offData[1] = 1u;
    offData[2] = std::bit_cast<uint32_t>(-50.0f);
    offData[3] = std::bit_cast<uint32_t>(-50.0f);
    offData[4] = std::bit_cast<uint32_t>(-100.0f);
    offData[2u + Q2_LIGHT_GRID_CASCADES * 3u] = std::bit_cast<uint32_t>(100.0f);
    std::vector<uint32_t> cntData(Q2_LIGHT_GRID_CELLS, 0u);
    cntData[0] = 1u;
    const uint32_t idWord = LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET;

    nvrhi::BindingSetDesc sd;
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES, lSources));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS, baseEnv.ls->clusterSkyVis));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS, baseEnv.ls->dtalMembers));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS, lgOffsets));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS, lgIds));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS, lgCounts));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, baseEnv.ls->lightVolumeProbes));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, baseEnv.ls->transparencyFroxels));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL, baseEnv.ls->lightVolumeLocal));
    sd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, baseEnv.ls->lightVolumeOctaColor));
    sd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, baseEnv.ls->lightVolumeOctaVis));
    auto lightSet = baseEnv.dev->createBindingSet(sd, baseEnv.ls->layout);

    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create near-light firefly fog pass");
    fogPass.SetSmokeInput({});

    auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
    u.lightCount = 1u;
    u.levelFogSkyBlend[1] = 0.0f;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    const uint32_t volDims[3] = { 32u, 32u, 16u };
    qray::RhiLightShaftVolumePass::Params fp = BuildFogNormalizationVolumeParams(volDims);
    fp.mediumSigma = 0.25f;
    fp.sunEnabled = 2u;
    fp.sunDirection[0] = 0.0f;
    fp.sunDirection[1] = 0.0f;
    fp.sunDirection[2] = -1.0f;
    fp.sunColor[3] = 0.75f;

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(baseEnv.ls->lightVolumeProbes, probes.data(), probes.size() * sizeof(CpuLvProbeUniform), 0);
    cmd->writeBuffer(lSources, lights.data(), lights.size() * sizeof(qray::ShLightEncoded), 0);
    cmd->writeBuffer(lgOffsets, offData.data(), offData.size() * sizeof(uint32_t), 0);
    cmd->writeBuffer(lgCounts, cntData.data(), cntData.size() * sizeof(uint32_t), 0);
    cmd->writeBuffer(lgIds, &idWord, sizeof(idWord), 0);
    baseEnv.tt->TrackPendingTextures(cmd);
    Require(fogPass.Render(cmd, 0u, uBuf.Get(), baseEnv.tlas, lightSet.Get(), fp),
            "near-light firefly fog render failed");
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto vox = ReadInjectionVoxel(baseEnv.dev, fogPass.GetInjectionTexture(0u), 16u, 16u, 9u);
    const float radR = vox[0] / std::max(vox[3], 1e-5f);
    std::cout << "Near-light firefly cap check: radR=" << radR << '\n';
    Require(radR > 0.2f, "Near LightGrid sphere light must still illuminate nearby fog");
    Require(radR < 5.0f, "Soft-core regularization and cap must prevent near-field 1/d^2 froxel firefly");
}

void VerifyLiquidCloudDarkRoomNoFloor(const SmokeTestEnv &waterEnv,
                                      const qray::VolumetricSmokeParams &sp,
                                      const qray::RhiLightShaftVolumePass::Params &fp,
                                      const float worldUp[3])
{
    qray::ShGlobalUniform darkU = BuildTestUniform(waterEnv.width, waterEnv.height, worldUp, 0.0f);
    darkU.directionalLightExists = 0u;
    darkU.lightCount = 0u;
    darkU.lightVolumeParams[0] = 0.0f;
    darkU.skyColorMultiplier = 0.0f;
    darkU.skyLightMultiplier = 0.0f;
    darkU.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    darkU.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    const auto darkUBuf = UploadTestUniformCopy(waterEnv.dev, darkU);

    SmokeTestEnv darkEnv = waterEnv;
    darkEnv.uBuf = darkUBuf.Get();

    auto darkCloudPuff = MakeTestPuff(-1.5f, 0.2f, -8.0f, 1.0f, 0xFF010124u, 4.4f);
    darkCloudPuff.flags = qray::SMOKE_PUFF_FLAG_LIQUID_CLOUD;
    auto darkSmokePuff = MakeTestPuff(1.5f, 0.2f, -8.0f, 1.0f, 0xFFD0D0D0u, 5.5f);
    darkSmokePuff.flags = 0u;

    RunFroxelSmoke(darkEnv, { darkCloudPuff, darkSmokePuff }, sp, fp);

    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = sizeof(qray::VolumetricSmokeLit) * 2u;
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto stage = waterEnv.dev->createBuffer(stageDesc);
    auto cmd = waterEnv.dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(stage, 0, darkEnv.pass->GetLitBuffer(0u), 0, stageDesc.byteSize);
    cmd->close();
    waterEnv.dev->executeCommandList(cmd);
    waterEnv.dev->waitForIdle();

    const auto *ptr = static_cast<const qray::VolumetricSmokeLit *>(
        waterEnv.dev->mapBuffer(stage, nvrhi::CpuAccessMode::Read));
    Require(ptr != nullptr, "map dark-room liquid cloud litBuffer");
    const float cloudAmb[3] = { ptr[0].ambientIrradiance[0], ptr[0].ambientIrradiance[1], ptr[0].ambientIrradiance[2] };
    const float smokeAmbR = ptr[1].ambientIrradiance[0];
    waterEnv.dev->unmapBuffer(stage);
    Require(cloudAmb[0] < 1e-4f && cloudAmb[1] < 1e-4f && cloudAmb[2] < 1e-4f,
            "LIQUID_CLOUD in unlit water must not self-glow with VOL_SMOKE_MIN_LIGHT floor");
    Require(smokeAmbR >= 0.01f, "Regular volumetric smoke must retain ambient floor");
}

void VerifyRealisticUnderwaterLiquidClouds(
    const SmokeTestEnv &waterEnv,
    const qray::VolumetricSmokeParams &sp,
    const qray::RhiLightShaftVolumePass::Params &fp,
    const float worldUp[3],
    float maxBloodRatio,
    float maxAcidRatio)
{
    const std::vector<QrMediumVolume> waterPool = [] {
        QrMediumVolume v{};
        v.worldFromLocal.matrix[0][0] = 6.0f;
        v.worldFromLocal.matrix[1][1] = 3.0f;
        v.worldFromLocal.matrix[2][2] = 6.0f;
        v.worldFromLocal.matrix[1][3] = 0.5f;
        v.worldFromLocal.matrix[2][3] = -6.0f;
        v.kind = QR_PARTICLE_MEDIUM_WATER;
        return std::vector<QrMediumVolume>{ v };
    }();
    qray::UnderwaterLiquidClouds cloudMgr;
    qray::LiquidCloudEvent bEv;
    bEv.kind = qray::LiquidCloudKind::Blood;
    bEv.position[0] = -1.2f;
    bEv.position[1] = 0.2f;
    bEv.position[2] = -4.5f;
    bEv.size = 0.03f;
    cloudMgr.AddEvent(bEv, waterPool, worldUp);
    qray::LiquidCloudEvent aEv;
    aEv.kind = qray::LiquidCloudKind::Acid;
    aEv.position[0] = 1.2f;
    aEv.position[1] = 0.2f;
    aEv.position[2] = -4.5f;
    aEv.size = 0.03f;
    cloudMgr.AddEvent(aEv, waterPool, worldUp);
    std::vector<qray::VolumetricSmokePuff> realPuffs;
    for (int st = 0; st < 8; st++)
    {
        cloudMgr.Step(0.10f, waterPool, worldUp, realPuffs);
    }
    Require(realPuffs.size() == 2u, "Realistic underwater blood + acid clouds must both be active");
    RunFroxelSmoke(waterEnv, realPuffs, sp, fp);
    const auto realPx = ReadIntegratedSlice(waterEnv.dev, waterEnv.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);
    float minRealTrans = 1.0f;
    float maxBloodR = 0.0f, maxAcidG = 0.0f;
    for (uint32_t y = fp.volumeSizeY / 4u; y < (3u * fp.volumeSizeY) / 4u; y++)
    {
        for (uint32_t x = 0u; x < fp.volumeSizeX; x++)
        {
            const auto &c = realPx[size_t(y) * fp.volumeSizeX + x];
            minRealTrans = std::min(minRealTrans, c[3]);
            if (x < fp.volumeSizeX / 2u)
            {
                maxBloodR = std::max(maxBloodR, c[0]);
            }
            else
            {
                maxAcidG = std::max(maxAcidG, c[1]);
            }
        }
    }
    std::cout << "Underwater liquid clouds: ext=" << (1.0f - minRealTrans)
              << " maxBloodR=" << maxBloodR << " maxAcidG=" << maxAcidG
              << " maxBloodRatio=" << maxBloodRatio << " maxAcidRatio=" << maxAcidRatio << '\n';
    Require((1.0f - minRealTrans) >= 0.25f &&
                maxBloodR > 0.003f && maxBloodR <= 0.025f &&
                maxAcidG > 0.006f && maxAcidG <= 0.055f,
            "Realistic 0.35-0.45m blood and acid clouds must show strong extinction without washing out under bright sun");
}

void TestUnderwaterLiquidCloudsChromaAndWaterLighting(const SmokeTestEnv &baseEnv)
{
    // Place an overhead water-surface plane tagged with INSTANCE_MASK_REFRACT above y = 0.6 puffs.
    std::vector<float> waterVerts;
    std::vector<uint32_t> waterInds;
    AppendRoomQuad(waterVerts, waterInds, { { { -8.f, 2.0f, 0.f }, { 8.f, 2.0f, 0.f }, { 8.f, 2.0f, -16.f }, { -8.f, 2.0f, -16.f } } });
    const auto waterBlas = BuildMeshBlas(baseEnv.dev, waterVerts, waterInds);

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(1);
    auto waterTlas = baseEnv.dev->createAccelStruct(tlasDesc);
    nvrhi::rt::InstanceDesc inst;
    inst.setBLAS(waterBlas.Get()).setInstanceMask(INSTANCE_MASK_REFRACT).setInstanceID(0u);
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    inst.setTransform(identity);
    auto tlasCmd = baseEnv.dev->createCommandList();
    tlasCmd->open();
    tlasCmd->buildTopLevelAccelStruct(waterTlas.Get(), &inst, 1);
    tlasCmd->close();
    baseEnv.dev->executeCommandList(tlasCmd);
    baseEnv.dev->waitForIdle();

    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    const LightSetup overheadSun = CreateLightSetup(
        baseEnv.dev,
        std::array<float, 3>{ 0.0f, -1.0f, 0.0f }.data(),
        std::array<float, 3>{ 8.0f, 7.8f, 7.5f }.data());

    qray::ShGlobalUniform u = BuildTestUniform(baseEnv.width, baseEnv.height, worldUp, 1.5f);
    u.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    u.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    SmokeTestEnv waterEnv = baseEnv;
    waterEnv.tlas = waterTlas.Get();
    waterEnv.uBuf = uBuf.Get();
    waterEnv.ls = &overheadSun;

    auto bloodPuff = MakeTestPuff(-2.2f, 0.2f, -8.0f, 1.5f, 0xFF00000Eu, 1.1f);
    bloodPuff.flags = qray::SMOKE_PUFF_FLAG_LIQUID_CLOUD;
    auto acidPuff = MakeTestPuff(2.2f, 0.2f, -8.0f, 1.5f, 0xFF01240Au, 2.2f);
    acidPuff.flags = qray::SMOKE_PUFF_FLAG_LIQUID_CLOUD;
    auto blockedSmokePuff = MakeTestPuff(0.0f, 0.2f, -8.0f, 1.2f, 0xFFD0D0D0u, 3.3f);
    blockedSmokePuff.flags = 0u;

    qray::VolumetricSmokeParams sp{};
    sp.scatterAlbedo = 0.88f;
    sp.extinctionScale = 1.35f;
    sp.anisotropyG = 0.38f;
    sp.multiScatterAtten = 0.55f;

    const std::vector<qray::VolumetricSmokePuff> puffs = { bloodPuff, acidPuff, blockedSmokePuff };
    const auto fp = BuildSmokeFroxelParams();
    RunFroxelSmoke(waterEnv, puffs, sp, fp);

    // Readback CmSmokeLight buffer: LIQUID_CLOUD puffs must receive sun through water quad.
    nvrhi::BufferDesc litStageDesc;
    litStageDesc.byteSize = sizeof(qray::VolumetricSmokeLit) * 3u;
    litStageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto litStage = baseEnv.dev->createBuffer(litStageDesc);
    auto cpy = baseEnv.dev->createCommandList();
    cpy->open();
    cpy->copyBuffer(litStage, 0, waterEnv.pass->GetLitBuffer(0u), 0, litStageDesc.byteSize);
    cpy->close();
    baseEnv.dev->executeCommandList(cpy);
    baseEnv.dev->waitForIdle();

    const auto *litPtr = static_cast<const qray::VolumetricSmokeLit *>(
        baseEnv.dev->mapBuffer(litStage, nvrhi::CpuAccessMode::Read));
    Require(litPtr != nullptr, "map liquid cloud litBuffer");
    const float bloodSunR = litPtr[0].sunAndSky[0];
    const float acidSunG = litPtr[1].sunAndSky[1];
    const float normalSmokeSun = litPtr[2].sunAndSky[0];
    baseEnv.dev->unmapBuffer(litStage);
    Require(bloodSunR > 0.20f && acidSunG > 0.20f && normalSmokeSun < 1e-4f,
            "LIQUID_CLOUD puffs must receive sun through water surface while regular smoke blocks on refract");

    // Verify blood stays deep crimson and acid stays vivid green in integrated froxels.
    const auto px = ReadIntegratedSlice(baseEnv.dev, waterEnv.froxelPass->GetTexture(0u), fp.volumeSizeZ - 1u);
    const uint32_t bloodIdx = size_t(fp.volumeSizeY / 2u) * fp.volumeSizeX + fp.volumeSizeX / 3u;
    const uint32_t acidIdx = size_t(fp.volumeSizeY / 2u) * fp.volumeSizeX + (2u * fp.volumeSizeX) / 3u;
    Require(bloodIdx < px.size() && acidIdx < px.size(), "liquid cloud sample pixel indices valid");
    float maxBloodRatio = 0.0f, maxAcidRatio = 0.0f;
    for (uint32_t y = fp.volumeSizeY / 3u; y < (2u * fp.volumeSizeY) / 3u; y++)
    {
        for (uint32_t x = 0u; x < fp.volumeSizeX; x++)
        {
            const auto &c = px[size_t(y) * fp.volumeSizeX + x];
            if (x < fp.volumeSizeX / 2u && c[0] > 0.003f)
            {
                maxBloodRatio = std::max(maxBloodRatio, c[0] / std::max(c[1] + c[2], 1e-4f));
            }
            if (x > fp.volumeSizeX / 2u && c[1] > 0.008f)
            {
                maxAcidRatio = std::max(maxAcidRatio, c[1] / std::max(c[0] + c[2], 1e-4f));
            }
        }
    }
    Require(maxBloodRatio > 10.0f && maxAcidRatio > 2.0f,
            "Underwater blood cloud must stay saturated crimson and acid cloud saturated green in froxels");

    VerifyRealisticUnderwaterLiquidClouds(waterEnv, sp, fp, worldUp, maxBloodRatio, maxAcidRatio);
    VerifyLiquidCloudDarkRoomNoFloor(waterEnv, sp, fp, worldUp);
}

float DecodeRgb9E5Channel(uint32_t packed, uint32_t shift)
{
    const uint32_t mant = (packed >> shift) & 0x1FFu;
    const int expBits = int((packed >> 27u) & 0x1Fu);
    return float(mant) * std::ldexp(1.0f, expBits - 15 - 9);
}

nvrhi::rt::AccelStructHandle BuildLiquidPoolTlas(nvrhi::IDevice *dev, float liquidZ, float solidZ)
{
    std::vector<float> solidVerts, liquidVerts;
    std::vector<uint32_t> solidInds, liquidInds;
    AppendRoomQuad(solidVerts, solidInds, { {
        { -30.f, -30.f, solidZ }, { 30.f, -30.f, solidZ },
        { 30.f, 30.f, solidZ }, { -30.f, 30.f, solidZ } } });
    AppendRoomQuad(liquidVerts, liquidInds, { {
        { -30.f, -30.f, liquidZ }, { 30.f, -30.f, liquidZ },
        { 30.f, 30.f, liquidZ }, { -30.f, 30.f, liquidZ } } });

    const auto solidBlas = BuildMeshBlas(dev, solidVerts, solidInds);
    const auto liquidBlas = BuildMeshBlas(dev, liquidVerts, liquidInds);
    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.setTopLevelMaxInstances(2);
    auto tlas = dev->createAccelStruct(tlasDesc);
    const nvrhi::rt::AffineTransform identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    nvrhi::rt::InstanceDesc inst[2];
    inst[0].setBLAS(solidBlas.Get()).setInstanceMask(INSTANCE_MASK_WORLD_0).setInstanceID(0u);
    inst[0].setTransform(identity);
    inst[1].setBLAS(liquidBlas.Get()).setInstanceMask(INSTANCE_MASK_REFRACT).setInstanceID(1u);
    inst[1].setTransform(identity);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->buildTopLevelAccelStruct(tlas, inst, 2);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tlas;
}

std::array<float, 2> ReadRG32Texel(nvrhi::IDevice *dev, nvrhi::ITexture *tex, uint32_t tx, uint32_t ty)
{
    auto desc = tex->getDesc();
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = dev->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), tex, nvrhi::TextureSlice());
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *mapped = static_cast<const uint8_t *>(
        dev->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    const auto *row = reinterpret_cast<const float *>(mapped + size_t(ty) * pitch);
    const std::array<float, 2> val = { row[tx * 2u], row[tx * 2u + 1u] };
    dev->unmapStagingTexture(staging);
    return val;
}

std::vector<uint32_t> ReadR32UIntTex2D(nvrhi::IDevice *dev, nvrhi::ITexture *tex)
{
    auto desc = tex->getDesc();
    desc.isUAV = false;
    desc.keepInitialState = false;
    auto staging = dev->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyTexture(staging, nvrhi::TextureSlice(), tex, nvrhi::TextureSlice());
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *mapped = static_cast<const uint8_t *>(
        dev->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    std::vector<uint32_t> out(size_t(desc.width) * desc.height);
    for (uint32_t y = 0; y < desc.height; y++)
    {
        std::memcpy(out.data() + size_t(y) * desc.width, mapped + size_t(y) * pitch,
                    size_t(desc.width) * sizeof(uint32_t));
    }
    dev->unmapStagingTexture(staging);
    return out;
}

struct DepthBoundsTestRig
{
    static constexpr uint32_t kW = 128u;
    static constexpr uint32_t kH = 72u;
    static constexpr uint32_t kVolW = 32u;
    static constexpr uint32_t kVolH = 18u;

    nvrhi::BindingLayoutHandle dbLayout, uLayout, tlasLayout;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::TextureHandle depthWorldTex, occTex, primFlagsTex, outBoundsTex;
};

DepthBoundsTestRig CreateDepthBoundsTestRig(nvrhi::IDevice *dev, const std::string &shaderDir)
{
    DepthBoundsTestRig rig;
    auto shader = qray::rhi::loadShader(
        dev, shaderDir + "CmLightShaftDepthBounds.comp.spv", nvrhi::ShaderType::Compute, "test depth bounds");
    Require(shader != nullptr, "load CmLightShaftDepthBounds.comp.spv");

    rig.dbLayout = CreateTestComputeLayout(dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Texture_UAV(1),
        nvrhi::BindingLayoutItem::Texture_SRV(2),
        nvrhi::BindingLayoutItem::Texture_SRV(3),
        nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)),
    });
    rig.uLayout = CreateTestComputeLayout(dev, { nvrhi::BindingLayoutItem::ConstantBuffer(0) });
    nvrhi::BindingLayoutDesc tlasDesc;
    tlasDesc.visibility = nvrhi::ShaderType::All;
    tlasDesc.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(0));
    rig.tlasLayout = dev->createBindingLayout(tlasDesc);

    nvrhi::ComputePipelineDesc pd;
    pd.setComputeShader(shader)
        .addBindingLayout(rig.dbLayout)
        .addBindingLayout(rig.uLayout)
        .addBindingLayout(rig.tlasLayout);
    rig.pipeline = dev->createComputePipeline(pd);
    Require(rig.pipeline != nullptr, "create depth bounds test pipeline");

    rig.depthWorldTex = CreateTestTex2D(
        dev, DepthBoundsTestRig::kW, DepthBoundsTestRig::kH, nvrhi::Format::R32_FLOAT,
        false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.occTex = CreateTestTex2D(
        dev, 1u, 1u, nvrhi::Format::R32_FLOAT,
        false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.primFlagsTex = CreateTestTex2D(
        dev, DepthBoundsTestRig::kW, DepthBoundsTestRig::kH, nvrhi::Format::RGBA32_UINT,
        false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.outBoundsTex = CreateTestTex2D(
        dev, DepthBoundsTestRig::kVolW, DepthBoundsTestRig::kVolH, nvrhi::Format::RG32_FLOAT,
        true, nvrhi::ResourceStates::UnorderedAccess);
    return rig;
}

std::array<float, 2> RunLiquidDepthBoundsCase(nvrhi::IDevice *dev,
                                              const DepthBoundsTestRig &rig,
                                              nvrhi::rt::IAccelStruct *tlas,
                                              const qray::ShGlobalUniform &u,
                                              float primaryDist,
                                              uint32_t pushFlags)
{
    constexpr size_t kPx = size_t(DepthBoundsTestRig::kW) * DepthBoundsTestRig::kH;
    std::vector<float> depths(kPx, primaryDist);
    std::vector<uint32_t> flags(kPx * 4u, 0u);
    for (size_t i = 0; i < kPx; i++)
    {
        flags[i * 4u] = GEOM_INST_FLAG_MEDIA_TYPE_WATER;
    }
    const float zeroOcc = 0.0f;
    const auto uBuf = UploadTestUniformCopy(dev, u);

    auto dbSet = dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.depthWorldTex))
            .addItem(nvrhi::BindingSetItem::Texture_UAV(1, rig.outBoundsTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(2, rig.occTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(3, rig.primFlagsTex)),
        rig.dbLayout);
    auto uSet = dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::ConstantBuffer(0, uBuf)),
        rig.uLayout);
    auto tlasSet = dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, tlas)),
        rig.tlasLayout);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeTexture(rig.depthWorldTex, 0, 0, depths.data(),
                      size_t(DepthBoundsTestRig::kW) * sizeof(float));
    cmd->writeTexture(rig.occTex, 0, 0, &zeroOcc, sizeof(zeroOcc));
    cmd->writeTexture(rig.primFlagsTex, 0, 0, flags.data(),
                      size_t(DepthBoundsTestRig::kW) * 4u * sizeof(uint32_t));
    nvrhi::ComputeState state;
    state.setPipeline(rig.pipeline).addBindingSet(dbSet).addBindingSet(uSet).addBindingSet(tlasSet);
    cmd->setComputeState(state);
    cmd->setPushConstants(&pushFlags, sizeof(pushFlags));
    cmd->dispatch(DepthBoundsTestRig::kVolW, DepthBoundsTestRig::kVolH, 1u);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return ReadRG32Texel(dev, rig.outBoundsTex, DepthBoundsTestRig::kVolW / 2u, DepthBoundsTestRig::kVolH / 2u);
}

struct MixedGodRaysRig
{
    static constexpr uint32_t kW = 32u;
    static constexpr uint32_t kH = 32u;
    static constexpr uint32_t kHalfW = kW / 2u;
    static constexpr uint32_t kHalfH = kH / 2u;

    nvrhi::ComputePipelineHandle pipe;
    nvrhi::TextureHandle shadowTex, grTex, depthTex, surfTex, viewDirTex, throughputTex, q2DepthTex, segTex, bnTex;
    nvrhi::BufferHandle uBuf, gpBuf;
    nvrhi::BindingSetHandle shadowSet, paramsSet, fbSet, uSet, bnSet;
    qray::rhi::RhiCloudShadowBinding cloudBinding;
};

MixedGodRaysRig CreateMixedGodRaysRig(const SmokeTestEnv &baseEnv, const std::string &shaderDir)
{
    MixedGodRaysRig rig;
    auto grShader = qray::rhi::loadShader(
        baseEnv.dev, shaderDir + "CmGodRays.comp.spv", nvrhi::ShaderType::Compute, "test mixed god rays");
    Require(grShader != nullptr, "load CmGodRays.comp.spv");

    const auto fbOffsets = nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(qray::ShFramebuffers_Count)
                               .setUnorderedAccessViewOffset(0);
    auto shadowLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(1),
    });
    auto paramsLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
    });
    auto fbLayout = CreateTestComputeLayout(baseEnv.dev, {
        nvrhi::BindingLayoutItem::Texture_UAV(FbUavBinding(qray::FB_IMAGE_INDEX_GOD_RAYS)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_VIEW_DIRECTION)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_THROUGHPUT)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH)),
        nvrhi::BindingLayoutItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST)),
    }, &fbOffsets);
    auto uLayout = CreateTestComputeLayout(baseEnv.dev, { nvrhi::BindingLayoutItem::ConstantBuffer(0) });
    auto bnLayout = CreateTestComputeLayout(baseEnv.dev, { nvrhi::BindingLayoutItem::Texture_SRV(0) });
    Require(rig.cloudBinding.Create(baseEnv.dev, baseEnv.fc, nvrhi::ShaderType::Compute, 4u),
            "create cloud shadow binding");

    nvrhi::ComputePipelineDesc pd;
    pd.setComputeShader(grShader)
        .addBindingLayout(shadowLayout).addBindingLayout(paramsLayout)
        .addBindingLayout(fbLayout).addBindingLayout(uLayout)
        .addBindingLayout(bnLayout).addBindingLayout(rig.cloudBinding.GetLayout());
    rig.pipe = baseEnv.dev->createComputePipeline(pd);
    Require(rig.pipe != nullptr, "create mixed god rays pipeline");

    rig.shadowTex = CreateTestTex2D(baseEnv.dev, 4u, 4u, nvrhi::Format::R32_FLOAT,
                                    false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.grTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kHalfW, MixedGodRaysRig::kHalfH,
                                nvrhi::Format::R32_UINT, true, nvrhi::ResourceStates::UnorderedAccess);
    rig.depthTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                   nvrhi::Format::R32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.surfTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                  nvrhi::Format::RGBA32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.viewDirTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                     nvrhi::Format::RGBA32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.throughputTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                        nvrhi::Format::RGBA32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.q2DepthTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                     nvrhi::Format::R32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    rig.segTex = CreateTestTex2D(baseEnv.dev, MixedGodRaysRig::kW, MixedGodRaysRig::kH,
                                 nvrhi::Format::RGBA32_FLOAT, false, nvrhi::ResourceStates::NonPixelShaderResource);
    nvrhi::TextureDesc bnDesc;
    bnDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    bnDesc.format = nvrhi::Format::RGBA8_UNORM;
    bnDesc.width = 128u;
    bnDesc.height = 128u;
    bnDesc.arraySize = 128u;
    bnDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    bnDesc.keepInitialState = true;
    rig.bnTex = baseEnv.dev->createTexture(bnDesc);
    auto samp = baseEnv.dev->createSampler(
        nvrhi::SamplerDesc().setAllFilters(false).setAllAddressModes(nvrhi::SamplerAddressMode::Clamp));

    nvrhi::BufferDesc gpDesc;
    gpDesc.byteSize = qray::RhiRtGodRaysPass::GOD_RAYS_PARAMS_STRIDE;
    gpDesc.structStride = qray::RhiRtGodRaysPass::GOD_RAYS_PARAMS_STRIDE;
    gpDesc.initialState = nvrhi::ResourceStates::CopyDest;
    gpDesc.keepInitialState = true;
    rig.gpBuf = baseEnv.dev->createBuffer(gpDesc);

    qray::ShGlobalUniform u = BuildFroxelParityUniform(MixedGodRaysRig::kW, MixedGodRaysRig::kH, 0u, 1.0f, false);
    u.rayLength = 100.0f;
    u.cameraMediaType = MEDIA_TYPE_VACUUM;
    u.waterColorAndDensity[0] = 0.6f;
    u.waterColorAndDensity[1] = 0.85f;
    u.waterColorAndDensity[2] = 0.9f;
    u.waterColorAndDensity[3] = 1.0f;
    u.waterWaveSpeed = 1.0f;
    u.time = 1.25f;
    rig.uBuf = UploadTestUniformCopy(baseEnv.dev, u);

    rig.shadowSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.shadowTex))
            .addItem(nvrhi::BindingSetItem::Sampler(1, samp)), shadowLayout);
    rig.paramsSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, rig.gpBuf)), paramsLayout);
    rig.fbSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc()
            .addItem(nvrhi::BindingSetItem::Texture_UAV(FbUavBinding(qray::FB_IMAGE_INDEX_GOD_RAYS), rig.grTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_DEPTH_WORLD), rig.depthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_SURFACE_POSITION), rig.surfTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_VIEW_DIRECTION), rig.viewDirTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_THROUGHPUT), rig.throughputTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_VIEW_DEPTH), rig.q2DepthTex))
            .addItem(nvrhi::BindingSetItem::Texture_SRV(FbSrvBinding(qray::FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST), rig.segTex)),
        fbLayout);
    rig.uSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::ConstantBuffer(0, rig.uBuf)), uLayout);
    rig.bnSet = baseEnv.dev->createBindingSet(
        nvrhi::BindingSetDesc().addItem(nvrhi::BindingSetItem::Texture_SRV(0, rig.bnTex)), bnLayout);
    return rig;
}

void VerifyMixedGodRaysPass1(const SmokeTestEnv &baseEnv, const std::string &shaderDir)
{
    constexpr uint32_t kW = MixedGodRaysRig::kW;
    constexpr uint32_t kH = MixedGodRaysRig::kH;
    constexpr uint32_t kHalfW = MixedGodRaysRig::kHalfW;
    constexpr uint32_t kHalfH = MixedGodRaysRig::kHalfH;
    MixedGodRaysRig rig = CreateMixedGodRaysRig(baseEnv, shaderDir);

    qray::RhiRtGodRaysPass::Params gp{};
    gp.sunDirection[2] = -1.0f;
    gp.sunColor[0] = gp.sunColor[1] = gp.sunColor[2] = 10.0f;
    gp.sunColor[3] = 1.0f;
    gp.worldHalfSizeInv[0] = gp.worldHalfSizeInv[1] = gp.worldHalfSizeInv[2] = 0.02f;
    gp.shadowMapVP[0] = gp.shadowMapVP[5] = gp.shadowMapVP[10] = gp.shadowMapVP[15] = 1.0f;
    gp.godRaysIntensity = 1.0f;
    gp.godRaysEccentricity = 0.5f;
    gp.godRaysEnabled = 1u;
    gp.sunStepScale = 1.0f;

    constexpr size_t kPx = size_t(kW) * kH;
    std::vector<float> shadowVals(16u, 100.0f);
    std::vector<float> depths(kPx, 6.0f);
    std::vector<float> q2Depths(kPx, -5.0f);
    std::vector<float> surf(kPx * 4u, 0.0f);
    std::vector<float> viewDir(kPx * 4u, 0.0f);
    std::vector<float> throughput(kPx * 4u, 1.0f);
    std::vector<float> seg(kPx * 4u, 1.0f);
    for (uint32_t y = 0; y < kH; y++)
    {
        for (uint32_t x = 0; x < kW; x++)
        {
            const size_t idx = (size_t(y) * kW + x) * 4u;
            surf[idx + 2u] = -6.0f;
            viewDir[idx + 2u] = -1.0f;
            throughput[idx + 3u] = ((y & 1u) != 0u) ? -2.0f : -1.0f;
            seg[idx + 3u] = 4.0f;
        }
    }

    auto cmd = baseEnv.dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(rig.gpBuf, &gp, sizeof(gp));
    cmd->clearTextureUInt(rig.grTex, nvrhi::AllSubresources, 0u);
    cmd->writeTexture(rig.shadowTex, 0, 0, shadowVals.data(), 4u * sizeof(float));
    cmd->writeTexture(rig.depthTex, 0, 0, depths.data(), kW * sizeof(float));
    cmd->writeTexture(rig.q2DepthTex, 0, 0, q2Depths.data(), kW * sizeof(float));
    cmd->writeTexture(rig.surfTex, 0, 0, surf.data(), kW * 4u * sizeof(float));
    cmd->writeTexture(rig.viewDirTex, 0, 0, viewDir.data(), kW * 4u * sizeof(float));
    cmd->writeTexture(rig.throughputTex, 0, 0, throughput.data(), kW * 4u * sizeof(float));
    cmd->writeTexture(rig.segTex, 0, 0, seg.data(), kW * 4u * sizeof(float));
    const uint32_t passIndex = 1u;
    nvrhi::ComputeState state;
    state.setPipeline(rig.pipe)
        .addBindingSet(rig.shadowSet).addBindingSet(rig.paramsSet)
        .addBindingSet(rig.fbSet).addBindingSet(rig.uSet)
        .addBindingSet(rig.bnSet).addBindingSet(rig.cloudBinding.GetSet());
    cmd->setComputeState(state);
    cmd->setPushConstants(&passIndex, sizeof(passIndex));
    cmd->dispatch((kHalfW + 15u) / 16u, (kHalfH + 15u) / 16u, 1u);
    cmd->close();
    baseEnv.dev->executeCommandList(cmd);
    baseEnv.dev->waitForIdle();

    const auto out = ReadR32UIntTex2D(baseEnv.dev, rig.grTex);
    uint32_t litWater = 0u;
    uint32_t litVacuum = 0u;
    for (uint32_t y = 0; y < kHalfH; y++)
    {
        for (uint32_t x = 0; x < kHalfW; x++)
        {
            const uint32_t packed = out[size_t(y) * kHalfW + x];
            const float r = DecodeRgb9E5Channel(packed, 0u);
            const float g = DecodeRgb9E5Channel(packed, 9u);
            const float b = DecodeRgb9E5Channel(packed, 18u);
            Require(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "mixed god rays output finite");
            if (r + g + b > 1e-6f)
            {
                const int fullY = int(y) * 2 + (1 - (int(x) & 1));
                ((fullY & 1) != 0 ? litWater : litVacuum)++;
            }
        }
    }
    std::cout << "Mixed checkerboard CmGodRays(pass=1): litWater=" << litWater
              << " litVacuum=" << litVacuum << '\n';
    Require(litWater > 0u && litVacuum > 0u,
            "Mixed checkerboard CmGodRays(pass=1) must produce positive inscatter on both water and vacuum pixels");
}

void TestLiquidDepthBoundsAndGodRays(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    const std::string shaderDir = pShaderDir;
    const DepthBoundsTestRig rig = CreateDepthBoundsTestRig(baseEnv.dev, shaderDir);

    const auto poolTlas = BuildLiquidPoolTlas(baseEnv.dev, -4.0f, -6.0f);
    qray::ShGlobalUniform aboveU = BuildFroxelParityUniform(
        DepthBoundsTestRig::kW, DepthBoundsTestRig::kH, 0u, 1.0f, false);
    aboveU.volumeCameraNear = 0.05f;
    aboveU.volumeCameraFar = 64.0f;
    aboveU.rayLength = 100.0f;
    aboveU.cameraMediaType = MEDIA_TYPE_VACUUM;
    aboveU.rayCullMaskWorld = INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_1 | INSTANCE_MASK_WORLD_2;
    aboveU.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_1;

    const auto aboveBounds = RunLiquidDepthBoundsCase(baseEnv.dev, rig, poolTlas.Get(), aboveU, 4.0f, 1u);
    std::cout << "Liquid depthBounds above-water: min=" << aboveBounds[0]
              << " max=" << aboveBounds[1] << '\n';
    Require(aboveBounds[0] >= 5.5f && aboveBounds[0] <= 6.2f &&
            aboveBounds[1] >= 6.0f && aboveBounds[1] < 10.0f,
            "Above-water liquid column must tighten depthBounds to the opaque bottom (~6m), not 4m..80m");

    const auto snellTlas = BuildLiquidPoolTlas(baseEnv.dev, -2.0f, -8.0f);
    qray::ShGlobalUniform subU = aboveU;
    subU.cameraMediaType = MEDIA_TYPE_WATER;
    const auto subBounds = RunLiquidDepthBoundsCase(baseEnv.dev, rig, snellTlas.Get(), subU, 2.0f, 1u);
    std::cout << "Liquid depthBounds submerged: min=" << subBounds[0]
              << " max=" << subBounds[1] << '\n';
    Require(subBounds[0] <= 2.2f && subBounds[1] >= 8.0f && subBounds[1] < 12.0f,
            "Submerged liquid column must keep minDepth at water exit (~2m) and tighten maxDepth (~8m)");

    const auto dryBounds = RunLiquidDepthBoundsCase(baseEnv.dev, rig, poolTlas.Get(), aboveU, 4.0f, 0u);
    std::cout << "Liquid depthBounds dry fast-path: min=" << dryBounds[0]
              << " max=" << dryBounds[1] << '\n';
    Require(std::fabs(dryBounds[0] - 4.0f) < 0.05f && std::fabs(dryBounds[1] - 4.0f) < 0.05f,
            "Dry fast-path (flags=0) must ignore stale liquid flags in primaryToReflRefrTex");

    VerifyMixedGodRaysPass1(baseEnv, shaderDir);
}

int RunAllSmokeGpuTests(const char *pShaderPath)
{
    Require(pShaderPath != nullptr && pShaderPath[0] != '\0',
            "usage: qray_volumetric_smoke_gpu <shader-dir>");
    std::string shaderDir = pShaderPath;
    if (!shaderDir.empty() && shaderDir.back() != '/' && shaderDir.back() != '\\')
    {
        shaderDir.push_back('/');
    }

    RtVulkanTestContext vk;
    nvrhi::IDevice *dev = vk.context.GetDevice();
    qray::rhi::RhiFrameContext fc;
    Require(fc.Create(dev, qray::MAX_FRAMES_IN_FLIGHT), "create frame context");
    qray::rhi::RhiTextureTable tt;
    Require(tt.Create(dev, 32u, &fc), "create texture table");

    const float sunDir[3] = { -0.85f, -0.25f, 0.20f };
    const float sunColor[3] = { 6.0f, 5.5f, 5.0f };
    const LightSetup ls = CreateLightSetup(dev, sunDir, sunColor);
    const nvrhi::rt::AccelStructHandle tlas = CreateMinimalTlas(dev);

    qray::RhiVolumetricSmokePass smokePass;
    qray::RhiVolumetricSmokePass::CreateInfo ci;
    ci.device = dev;
    ci.frameContext = &fc;
    ci.textureTable = &tt;
    ci.lightLayout = ls.layout.Get();
    ci.shaderFolderPath = shaderDir.c_str();
    Require(smokePass.Create(ci), "create volumetric smoke pass");

    qray::RhiLightShaftVolumePass froxelPass;
    Require(froxelPass.Create(dev, &fc, &tt, ls.layout.Get(), shaderDir.c_str(), nullptr),
            "create froxel pass");

    constexpr uint32_t kWidth = 1280u;
    constexpr uint32_t kHeight = 720u;
    const float worldUp[3] = { 0.0f, 1.0f, 0.0f };
    const qray::ShGlobalUniform uData = BuildTestUniform(kWidth, kHeight, worldUp, 2.0f);

    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(qray::ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    ud.keepInitialState = true;
    auto uBuf = dev->createBuffer(ud);
    auto initCmd = dev->createCommandList();
    initCmd->open();
    initCmd->writeBuffer(uBuf, &uData, sizeof(uData));
    initCmd->close();
    dev->executeCommandList(initCmd);
    dev->waitForIdle();

    SmokeTestEnv env;
    env.dev = dev;
    env.fc = &fc;
    env.tt = &tt;
    env.pass = &smokePass;
    env.froxelPass = &froxelPass;
    env.uBuf = uBuf;
    env.tlas = tlas.Get();
    env.ls = &ls;
    env.width = kWidth;
    env.height = kHeight;

    TestZeroAndPlumeCases(env);
    TestDepthSliceOverlapAndSelfShadow(env);
    TestLongitudinalStackAndCrossingPlumes(env);
    TestIndoorCeilingBlocksSkyAndSun(env);
    TestSmokeParameterResponses(env);
    TestObliqueCrossingTrailsNoTileCutout(env);
    TestBrightSunPreservesTranslucencyAndGradient(env);
    TestFroxelInjectionAndBenchmark(env);
    TestDryUnifiedFroxels(env, shaderDir.c_str());
    TestCmSmokeLightFroxelParity(env);
    TestFogFroxelNormalizationAndSizeMismatch(env, shaderDir.c_str());
    TestShadowMapStaticCache(env, shaderDir.c_str());
    TestVolumetricLevelFogTint(env, shaderDir.c_str());
    TestVolumetricAutoFroxelSunPerFroxelAndScale(env, shaderDir.c_str());
    TestLightShaftsIsolatedWithoutLevelFog(env, shaderDir.c_str());
    TestVolumetricFogNoWallLeak(env, shaderDir.c_str());
    TestGodRaysHalfResUpscale(env, shaderDir.c_str());
    TestVolumetricFogBspSkyContract(env, shaderDir.c_str());
    TestBilateralAccumWallSilhouette(env, shaderDir.c_str());
    TestFogTemporalHistoryWallReject(env, shaderDir.c_str());
    TestFogNearLightFireflyCap(env, shaderDir.c_str());
    TestUnderwaterLiquidCloudsChromaAndWaterLighting(env);
    TestLiquidDepthBoundsAndGodRays(env, shaderDir.c_str());

    dev->waitForIdle();
    Require(vk.errors == 0u, "Vulkan validation errors observed");
    std::cout << "VolumetricSmokeGpu PASSED (validation errors: " << vk.errors.load() << ")\n";
    return 0;
}

}

int main(int argc, char **argv)
{
    try
    {
        return RunAllSmokeGpuTests(argc >= 2 ? argv[1] : "");
    }
    catch (const std::exception &e)
    {
        std::cerr << "VolumetricSmokeGpu FAILED: " << e.what() << '\n';
        return 1;
    }
}
