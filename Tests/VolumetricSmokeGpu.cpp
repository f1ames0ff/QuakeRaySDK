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
#include "RHI/RhiTextureTable.h"
#include "RHI/RhiVolumetricSmokePass.h"
#include "VolumetricSmoke.h"
#include "Generated/ShaderCommonC.h"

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
    nvrhi::BufferHandle clusterOffsets;
    nvrhi::BufferHandle clusterLights;
    nvrhi::BufferHandle clusterStats;
    nvrhi::BufferHandle clusterSkyVis;
    nvrhi::BufferHandle dtalMembers;
    nvrhi::BufferHandle tailOffsets;
    nvrhi::BufferHandle tail;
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
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_OFFSETS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_LIGHTS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL_OFFSETS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS));
    ls.layout = dev->createBindingLayout(ld);

    ls.lightSources = CreateGpuBuf(dev, sizeof(qray::ShLightEncoded) * 4u, sizeof(qray::ShLightEncoded), false, "lights");
    ls.clusterOffsets = CreateGpuBuf(dev, sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1u), sizeof(uint32_t), false, "cOff");
    ls.clusterLights = CreateGpuBuf(dev, sizeof(uint32_t) * 16u, sizeof(uint32_t), false, "cLights");
    ls.clusterStats = CreateGpuBuf(dev, sizeof(uint32_t) * 16u, sizeof(uint32_t), true, "cStats");
    ls.clusterSkyVis = CreateGpuBuf(dev, sizeof(uint32_t) * qray::LightManager::CLUSTER_SKY_VIS_WORD_COUNT, sizeof(uint32_t), false, "cSky");
    ls.dtalMembers = CreateGpuBuf(dev, sizeof(qray::ShDtalMember), sizeof(qray::ShDtalMember), false, "dtal");
    ls.tailOffsets = CreateGpuBuf(dev, sizeof(uint32_t) * 4u, sizeof(uint32_t), false, "tOff");
    ls.tail = CreateGpuBuf(dev, sizeof(qray::ShQ2LightTail), sizeof(qray::ShQ2LightTail), false, "tail");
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
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_OFFSETS, ls.clusterOffsets));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_LIGHTS, ls.clusterLights));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS, ls.clusterStats));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS, ls.clusterSkyVis));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS, ls.dtalMembers));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL_OFFSETS, ls.tailOffsets));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL, ls.tail));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS, ls.lightGridOffsets));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS, ls.lightGridIds));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS, ls.lightGridCounts));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, ls.lightVolumeProbes));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, ls.transparencyFroxels));
    sd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL, ls.lightVolumeLocal));
    sd.addItem(nvrhi::BindingSetItem::Texture_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, ls.lightVolumeOctaColor));
    sd.addItem(nvrhi::BindingSetItem::Texture_UAV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, ls.lightVolumeOctaVis));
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
    std::vector<uint32_t> zeros(Q2_MAX_CLUSTERS + 1u, 0u);
    cmd->writeBuffer(ls.clusterOffsets, zeros.data(), zeros.size() * sizeof(uint32_t), 0);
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

void TestFogFroxelNormalizationAndSizeMismatch(const SmokeTestEnv &baseEnv, const char *pShaderDir)
{
    qray::RhiLightShaftVolumePass fogPass;
    Require(fogPass.Create(baseEnv.dev, baseEnv.fc, baseEnv.tt, baseEnv.ls->layout.Get(), pShaderDir, nullptr),
            "create fog normalization pass");
    fogPass.SetSmokeInput({});

    auto runFog = [&](const FogCaseSpec &spec) {
        const auto probes = BuildUniformCascade0Probes(spec.sh0[0], spec.sh0[1], spec.sh0[2]);
        auto u = BuildFroxelParityUniform(baseEnv.width, baseEnv.height, 1u, 1.0f, true);
        u.transparencyFroxelParams[1] = spec.frox[0];
        u.transparencyFroxelParams[2] = spec.frox[1];
        u.transparencyFroxelParams[3] = spec.frox[2];
        const auto uBuf = UploadTestUniformCopy(baseEnv.dev, u);

        qray::RhiLightShaftVolumePass::Params fp = BuildSmokeFroxelParams();
        fp.volumeSizeX = spec.vol[0];
        fp.volumeSizeY = spec.vol[1];
        fp.volumeSizeZ = spec.vol[2];
        fp.tilesX = (spec.vol[0] + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                    qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
        fp.tilesY = (spec.vol[1] + qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
                    qray::RhiLightShaftVolumePass::LIGHT_LIST_TILE;
        fp.lightListClusterCount = fp.tilesX * fp.tilesY * fp.zBins;
        fp.mediumSigma = 0.5f;
        fp.mediumAlbedo = 1.0f;
        fp.lightShaftIntensity = 1.0f;
        fp.sunEnabled = 0u;
        fp.temporalEnabled = 0u;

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
    };

    // Case 1: matched froxelDim == volumeSize == 32x32x16 with LV sh0=(2.4,1.6,1.0) + sun=(6,5.5,5).
    // Expected in-scatter / sigma = (LV_sh0 * Y00) + (sunE / 4PI) = froxelIrr / PI.
    constexpr float kY00 = 0.282095f;
    constexpr float kInv4Pi = 1.0f / (4.0f * 3.1415926535f);
    const FogCaseSpec matchedSpec = { { 32u, 32u, 16u }, { 32u, 32u, 16u }, { 2.4f, 1.6f, 1.0f }, { 16u, 16u, 8u } };
    const auto matched = runFog(matchedSpec);
    const float matchedRadR = matched[0] / std::max(matched[3], 1e-5f);
    const float expectedMatchedR = 2.4f * kY00 + 6.0f * kInv4Pi;

    // Case 2: mismatched froxelDim (16x12x8) != volumeSize (32x32x16) with zero LV sh0 so all
    // energy comes from the direct sun. The fallback must NOT silently drop direct sun/grid light.
    const FogCaseSpec mismatchedSpec = { { 16u, 12u, 8u }, { 32u, 32u, 16u }, { 0.0f, 0.0f, 0.0f }, { 16u, 16u, 8u } };
    const auto mismatched = runFog(mismatchedSpec);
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
