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
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Common.h"
#include "Matrix.h"
#include "RHI/NvrhiContext.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiPipeline.h"
#include "RHI/RhiResources.h"
#include "RHI/RhiSurfaceStainBinding.h"
#include "RHI/RhiSurfaceStainPass.h"
#include "RHI/RhiTextureTable.h"
#include "RHI/NvrhiRequirements.h"
#include "VertexCollector.h"
#include "Generated/ShaderCommonC.h"

namespace
{

using qray::ShGeometryInstance;
using qray::ShGlobalUniform;
using qray::ShVertex;

void Require(bool cond, const std::string &msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

uint32_t MakeStainKeyLo(int32_t cellU, int32_t cellV)
{
    return (uint32_t(cellU + 32768) & 0xFFFFu) | ((uint32_t(cellV + 32768) & 0xFFFFu) << 16u);
}

uint32_t MakeStainKeyHi(int32_t cellN, uint32_t axis)
{
    return (uint32_t(cellN + 32768) & 0xFFFFu) | ((axis & 7u) << 16u) | (1u << 31u);
}

uint32_t HashStainKey(uint32_t keyLo, uint32_t keyHi)
{
    uint32_t h = keyLo ^ (keyHi * 0x9E3779B9u);
    h ^= h >> 16u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13u;
    h *= 0xC2B2AE35u;
    h ^= h >> 16u;
    return h & (qray::RhiSurfaceStainPass::HASH_CAPACITY - 1u);
}

uint32_t FindHashTileStrict(const std::vector<qray::RhiSurfaceStainPass::ShStainHashEntry> &table,
                            uint32_t keyLo, uint32_t keyHi, bool *outCleanProbe = nullptr)
{
    const uint32_t mask = qray::RhiSurfaceStainPass::HASH_CAPACITY - 1u;
    uint32_t slot = HashStainKey(keyLo, keyHi);
    for (uint32_t probe = 0u; probe < 128u; probe++)
    {
        const auto &e = table[slot];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            if (outCleanProbe != nullptr)
            {
                *outCleanProbe = false;
            }
            return UINT32_MAX;
        }
        if (e.keyLo == keyLo && e.keyHi == keyHi)
        {
            if (outCleanProbe != nullptr)
            {
                *outCleanProbe = true;
            }
            return e.tileIndex;
        }
        slot = (slot + 1u) & mask;
    }
    if (outCleanProbe != nullptr)
    {
        *outCleanProbe = false;
    }
    return UINT32_MAX;
}

class RtSmokeContext
{
public:
    std::atomic_uint errors = 0;
    qray::NvrhiContext nvrhi;

    bool Init()
    {
        uint32_t layerCount = 0;
        if (vkEnumerateInstanceLayerProperties(&layerCount, nullptr) != VK_SUCCESS)
        {
            return false;
        }
        std::vector<VkLayerProperties> layers(layerCount);
        vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
        std::vector<const char *> enabledLayers;
        for (const auto &l : layers)
        {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0)
            {
                enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
            }
        }

        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "QuakeRay surface stains smoke";
        app.apiVersion = VK_API_VERSION_1_3;

        VkDebugUtilsMessengerCreateInfoEXT debug{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        debug.pfnUserCallback = DebugCallback;
        debug.pUserData = this;

        VkInstanceCreateInfo instInfo{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        instInfo.pNext = &debug;
        instInfo.pApplicationInfo = &app;
        instInfo.enabledExtensionCount = 1;
        instInfo.ppEnabledExtensionNames = m_instExts;
        instInfo.enabledLayerCount = uint32_t(enabledLayers.size());
        instInfo.ppEnabledLayerNames = enabledLayers.data();
        if (vkCreateInstance(&instInfo, nullptr, &m_instance) != VK_SUCCESS)
        {
            return false;
        }

        auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
        if (createMessenger != nullptr)
        {
            createMessenger(m_instance, &debug, nullptr, &m_messenger);
        }

        uint32_t gpuCount = 0;
        vkEnumeratePhysicalDevices(m_instance, &gpuCount, nullptr);
        if (gpuCount == 0u)
        {
            return false;
        }
        std::vector<VkPhysicalDevice> gpus(gpuCount);
        vkEnumeratePhysicalDevices(m_instance, &gpuCount, gpus.data());

        for (VkPhysicalDevice candidate : gpus)
        {
            if (TryCreateRtDevice(candidate))
            {
                return true;
            }
        }
        return false;
    }

    ~RtSmokeContext()
    {
        nvrhi.Shutdown();
        if (m_vkDevice != VK_NULL_HANDLE)
        {
            vkDestroyDevice(m_vkDevice, nullptr);
        }
        if (m_messenger != VK_NULL_HANDLE)
        {
            auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroyMessenger != nullptr)
            {
                destroyMessenger(m_instance, m_messenger, nullptr);
            }
        }
        if (m_instance != VK_NULL_HANDLE)
        {
            vkDestroyInstance(m_instance, nullptr);
        }
    }

private:
    const char *m_instExts[1] = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME };
    VkInstance m_instance = VK_NULL_HANDLE;
    VkDevice m_vkDevice = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;

    static bool HasExtension(const std::vector<VkExtensionProperties> &exts, const char *name)
    {
        for (const auto &e : exts)
        {
            if (std::strcmp(e.extensionName, name) == 0)
            {
                return true;
            }
        }
        return false;
    }

    bool TryCreateRtDevice(VkPhysicalDevice physical)
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &extCount, exts.data());

        const char *reqExts[4] = {
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
            VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
        };
        for (uint32_t i = 0; i < 3u; i++)
        {
            if (!HasExtension(exts, reqExts[i]))
            {
                return false;
            }
        }
        const bool hasRtPipe = HasExtension(exts, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);

        const qray::NvrhiRequirements reqs = qray::QueryNvrhiRequirements(physical);
        if (!reqs.IsCriticalSupported())
        {
            return false;
        }

        VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtPipe{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR
        };
        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR
        };
        VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        rtPipe.pNext = nullptr;
        rayQuery.pNext = hasRtPipe ? &rtPipe : nullptr;
        accel.pNext = &rayQuery;
        f13.pNext = &accel;
        f12.pNext = &f13;
        VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f12;
        vkGetPhysicalDeviceFeatures2(physical, &f2);
        if (!f12.bufferDeviceAddress || !accel.accelerationStructure || !rayQuery.rayQuery)
        {
            return false;
        }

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
        if (family >= qCount)
        {
            return false;
        }

        float priority = 1.0f;
        VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        qi.queueFamilyIndex = family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;

        VkDeviceCreateInfo di{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        di.pNext = &f12;
        di.pEnabledFeatures = &f2.features;
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        di.enabledExtensionCount = hasRtPipe ? 4u : 3u;
        di.ppEnabledExtensionNames = reqExts;
        if (vkCreateDevice(physical, &di, nullptr, &m_vkDevice) != VK_SUCCESS)
        {
            return false;
        }

        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(m_vkDevice, family, 0, &queue);

        qray::NvrhiDeviceInfo info;
        info.instance = m_instance;
        info.physicalDevice = physical;
        info.device = m_vkDevice;
        info.graphicsQueue = queue;
        info.graphicsQueueIndex = family;
        info.instanceExtensions = m_instExts;
        info.instanceExtensionCount = 1;
        info.deviceExtensions = reqExts;
        info.deviceExtensionCount = hasRtPipe ? 4u : 3u;
        info.bufferDeviceAddressSupported = true;
        info.uniformBufferUpdateAfterBindSupported = reqs.descriptorBindingUniformBufferUpdateAfterBind;

        std::string error;
        auto print = [this](const char *s)
        {
            std::cerr << s << '\n';
            if (std::strstr(s, "ERROR") != nullptr)
            {
                errors++;
            }
        };
        return nvrhi.Init(info, print, error);
    }

    static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT *data,
        void *user)
    {
        auto *self = static_cast<RtSmokeContext *>(user);
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
        {
            self->errors++;
        }
        std::cerr << data->pMessage << '\n';
        return VK_FALSE;
    }
};

struct alignas(16) ProbeParams
{
    float posAndLod[4];
    float normalAndCustomIdx[4];
    float albedoAndMetallic[4];
    float roughnessAndGeomFlags[4];
    float shadingNormalAndPad[4];
    float model[16];
};

struct ProbeResult
{
    float albedo[3];
    float metallic;
    float roughness;
    float emis[3];
    float shadingNormal[3];
    float subsurface[4];
};

struct SmokeScene
{
    nvrhi::BufferHandle staticVerts;
    nvrhi::BufferHandle staticIndices;
    nvrhi::BufferHandle dynamicVerts;
    nvrhi::BufferHandle dynamicIndices;
    nvrhi::BufferHandle geomInstances;
    nvrhi::BufferHandle matchPrev;
    nvrhi::BufferHandle uniformBuf;

    nvrhi::rt::AccelStructHandle blasFloor;
    nvrhi::rt::AccelStructHandle blasWater;
    nvrhi::rt::AccelStructHandle blasDynamic;
    nvrhi::rt::AccelStructHandle blasMovable;
    nvrhi::rt::AccelStructHandle blasDynBrush;
    nvrhi::rt::AccelStructHandle tlas;

    qray::rhi::RhiSurfaceStainBinding stainBinding;
    nvrhi::ShaderHandle probeShader;
    nvrhi::BindingLayoutHandle probeLayout;
    nvrhi::ComputePipelineHandle probePipeline;
    nvrhi::BufferHandle probeParamsBuf;
    nvrhi::BufferHandle probeOutBuf;
    nvrhi::BufferHandle probeReadbackBuf;
    nvrhi::BindingSetHandle probeSet;
};

QrTransform MakeRotZTranslation(float cosZ, float sinZ, float tx, float ty, float tz)
{
    QrTransform t = {};
    t.matrix[0][0] = cosZ;
    t.matrix[0][1] = -sinZ;
    t.matrix[0][3] = tx;
    t.matrix[1][0] = sinZ;
    t.matrix[1][1] = cosZ;
    t.matrix[1][3] = ty;
    t.matrix[2][2] = 1.0f;
    t.matrix[2][3] = tz;
    return t;
}

nvrhi::BufferHandle MakeStructBuf(nvrhi::IDevice *dev, uint64_t bytes, uint32_t stride,
                                  nvrhi::ResourceStates state, const char *name,
                                  bool uav = false, bool accelInput = false)
{
    nvrhi::BufferDesc d;
    d.byteSize = bytes;
    d.structStride = stride;
    d.canHaveUAVs = uav;
    d.isAccelStructBuildInput = accelInput;
    d.keepInitialState = true;
    d.initialState = state;
    d.debugName = name;
    return dev->createBuffer(d);
}

void FillQuadVerts(std::array<ShVertex, 4> &verts, float x0, float x1, float y0, float y1, float z)
{
    const float coords[4][3] = {
        { x0, y0, z },
        { x1, y0, z },
        { x1, y1, z },
        { x0, y1, z },
    };
    for (int i = 0; i < 4; i++)
    {
        verts[size_t(i)] = {};
        verts[size_t(i)].posX = coords[i][0];
        verts[size_t(i)].posY = coords[i][1];
        verts[size_t(i)].posZ = coords[i][2];
        verts[size_t(i)].packedNormal = qray::PackOctNormalSnorm16(0.0f, 0.0f, 1.0f);
    }
}

struct SceneMeshInputs
{
    std::array<ShVertex, 12> staticVerts = {};
    std::array<uint32_t, 18> staticIndices = {};
    std::array<ShVertex, 8> dynVerts = {};
    std::array<uint32_t, 12> dynIndices = {};
    std::array<ShGeometryInstance, 5> gis = {};
    QrTransform movableInitTransform = {};
    QrTransform dynBrushInitTransform = {};
    ShGlobalUniform gu = {};
};

void BuildSceneAccelStructs(nvrhi::IDevice *dev, const SceneMeshInputs &in, SmokeScene &s)
{
    auto makeBlas = [&](nvrhi::IBuffer *vb, uint32_t vCount, nvrhi::IBuffer *ib, uint32_t iOffset) {
        nvrhi::rt::GeometryDesc gd;
        gd.geometryType = nvrhi::rt::GeometryType::Triangles;
        gd.flags = nvrhi::rt::GeometryFlags::Opaque;
        gd.geometryData.triangles
            .setVertexBuffer(vb)
            .setVertexOffset(0)
            .setVertexStride(sizeof(ShVertex))
            .setVertexCount(vCount)
            .setVertexFormat(nvrhi::Format::RGB32_FLOAT)
            .setIndexBuffer(ib)
            .setIndexOffset(iOffset * sizeof(uint32_t))
            .setIndexCount(6)
            .setIndexFormat(nvrhi::Format::R32_UINT);
        nvrhi::rt::AccelStructDesc bd;
        bd.isTopLevel = false;
        bd.bottomLevelGeometries = { gd };
        return std::make_pair(dev->createAccelStruct(bd), gd);
    };

    auto [bf, gdf] = makeBlas(s.staticVerts, 12u, s.staticIndices, 0u);
    auto [bw, gdw] = makeBlas(s.staticVerts, 12u, s.staticIndices, 6u);
    auto [bdDyn, gdd] = makeBlas(s.dynamicVerts, 8u, s.dynamicIndices, 0u);
    auto [bm, gdm] = makeBlas(s.staticVerts, 12u, s.staticIndices, 12u);
    auto [bdb, gddb] = makeBlas(s.dynamicVerts, 8u, s.dynamicIndices, 6u);
    s.blasFloor = bf;
    s.blasWater = bw;
    s.blasDynamic = bdDyn;
    s.blasMovable = bm;
    s.blasDynBrush = bdb;
    Require(s.blasFloor != nullptr && s.blasWater != nullptr && s.blasDynamic != nullptr &&
                s.blasMovable != nullptr && s.blasDynBrush != nullptr,
            "create BLAS");

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.isTopLevel = true;
    tlasDesc.topLevelMaxInstances = 5;
    s.tlas = dev->createAccelStruct(tlasDesc);
    Require(s.tlas != nullptr, "create TLAS");

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(s.staticVerts, in.staticVerts.data(), sizeof(in.staticVerts));
    cmd->writeBuffer(s.staticIndices, in.staticIndices.data(), sizeof(in.staticIndices));
    cmd->writeBuffer(s.dynamicVerts, in.dynVerts.data(), sizeof(in.dynVerts));
    cmd->writeBuffer(s.dynamicIndices, in.dynIndices.data(), sizeof(in.dynIndices));
    cmd->writeBuffer(s.geomInstances, in.gis.data(), sizeof(in.gis));
    cmd->writeBuffer(s.uniformBuf, &in.gu, sizeof(in.gu));
    cmd->buildBottomLevelAccelStruct(s.blasFloor, &gdf, 1);
    cmd->buildBottomLevelAccelStruct(s.blasWater, &gdw, 1);
    cmd->buildBottomLevelAccelStruct(s.blasDynamic, &gdd, 1);
    cmd->buildBottomLevelAccelStruct(s.blasMovable, &gdm, 1);
    cmd->buildBottomLevelAccelStruct(s.blasDynBrush, &gddb, 1);

    std::array<nvrhi::rt::InstanceDesc, 5> insts = {};
    for (int i = 0; i < 5; i++)
    {
        std::memcpy(insts[size_t(i)].transform, nvrhi::rt::c_IdentityTransform, sizeof(insts[0].transform));
        insts[size_t(i)].instanceMask = INSTANCE_MASK_WORLD_0;
        insts[size_t(i)].flags = nvrhi::rt::InstanceFlags::None;
    }
    insts[0].instanceID = 0u;
    insts[0].setBLAS(s.blasFloor);
    insts[1].instanceID = 0u;
    insts[1].setBLAS(s.blasWater);
    insts[2].instanceID = INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    insts[2].setBLAS(s.blasDynamic);
    insts[3].instanceID = 0u;
    insts[3].setBLAS(s.blasMovable);
    std::memcpy(insts[3].transform, &in.movableInitTransform, sizeof(insts[3].transform));
    insts[4].instanceID = INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    insts[4].setBLAS(s.blasDynBrush);
    std::memcpy(insts[4].transform, &in.dynBrushInitTransform, sizeof(insts[4].transform));
    cmd->buildTopLevelAccelStruct(s.tlas, insts.data(), 5);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
}

void BuildSceneProbe(nvrhi::IDevice *dev, qray::rhi::RhiFrameContext &frameCtx,
                     const std::string &probeSpvPath, SmokeScene &s)
{
    Require(s.stainBinding.Create(dev, &frameCtx, nvrhi::ShaderType::Compute), "RhiSurfaceStainBinding::Create");
    s.probeShader = qray::rhi::loadShader(dev, probeSpvPath, nvrhi::ShaderType::Compute, "SurfaceStainsProbe");
    Require(s.probeShader != nullptr, "Load SurfaceStainsProbe.comp.spv");

    nvrhi::BindingLayoutDesc d;
    d.visibility = nvrhi::ShaderType::Compute;
    d.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                            .setConstantBufferOffset(0)
                            .setUnorderedAccessViewOffset(0));
    d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
    d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
    s.probeLayout = dev->createBindingLayout(d);

    nvrhi::ComputePipelineDesc pDesc;
    pDesc.CS = s.probeShader;
    pDesc.bindingLayouts.push_back(s.stainBinding.GetLayout());
    pDesc.bindingLayouts.push_back(s.probeLayout);
    s.probePipeline = dev->createComputePipeline(pDesc);
    Require(s.probePipeline != nullptr, "Create SurfaceStainsProbe pipeline");

    nvrhi::BufferDesc cbd;
    cbd.byteSize = sizeof(ProbeParams);
    cbd.isConstantBuffer = true;
    cbd.initialState = nvrhi::ResourceStates::ConstantBuffer;
    cbd.keepInitialState = true;
    s.probeParamsBuf = dev->createBuffer(cbd);
    s.probeOutBuf = MakeStructBuf(dev, 64u, 16u, nvrhi::ResourceStates::UnorderedAccess, "probeOut", true);

    nvrhi::BufferDesc rbd;
    rbd.byteSize = 64u;
    rbd.cpuAccess = nvrhi::CpuAccessMode::Read;
    rbd.initialState = nvrhi::ResourceStates::CopyDest;
    rbd.keepInitialState = true;
    s.probeReadbackBuf = dev->createBuffer(rbd);

    nvrhi::BindingSetDesc bsd;
    bsd.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, s.probeParamsBuf));
    bsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, s.probeOutBuf));
    s.probeSet = dev->createBindingSet(bsd, s.probeLayout);
    Require(s.probeSet != nullptr, "Create probe binding set");
}

void BuildScene(nvrhi::IDevice *dev, qray::rhi::RhiFrameContext &frameCtx,
                const std::string &probeSpvPath, SmokeScene &s)
{
    SceneMeshInputs in;
    std::array<ShVertex, 4> floorV = {};
    std::array<ShVertex, 4> waterV = {};
    std::array<ShVertex, 4> movableV = {};
    FillQuadVerts(floorV, -5.0f, 5.0f, -5.0f, 5.0f, 0.0f);
    FillQuadVerts(waterV, -4.0f, -2.0f, -1.0f, 1.0f, 1.0f);
    FillQuadVerts(movableV, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f);
    std::copy_n(floorV.data(), 4, in.staticVerts.data() + 0);
    std::copy_n(waterV.data(), 4, in.staticVerts.data() + 4);
    std::copy_n(movableV.data(), 4, in.staticVerts.data() + 8);
    in.staticIndices = {
        0u, 1u, 2u, 0u, 2u, 3u,
        4u, 5u, 6u, 4u, 6u, 7u,
        8u, 9u, 10u, 8u, 10u, 11u,
    };

    std::array<ShVertex, 4> dynRejectV = {};
    std::array<ShVertex, 4> dynBrushV = {};
    FillQuadVerts(dynRejectV, 2.0f, 4.0f, -1.0f, 1.0f, 1.0f);
    FillQuadVerts(dynBrushV, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f);
    std::copy_n(dynRejectV.data(), 4, in.dynVerts.data() + 0);
    std::copy_n(dynBrushV.data(), 4, in.dynVerts.data() + 4);
    in.dynIndices = {
        0u, 1u, 2u, 0u, 2u, 3u,
        4u, 5u, 6u, 4u, 6u, 7u,
    };

    in.movableInitTransform = MakeRotZTranslation(0.0f, 1.0f, 0.0f, -3.5f, 1.0f);
    in.dynBrushInitTransform = MakeRotZTranslation(0.0f, 1.0f, 3.0f, -3.5f, 1.0f);

    for (size_t i = 0; i < in.gis.size(); i++)
    {
        in.gis[i].model[0] = in.gis[i].model[5] =
            in.gis[i].model[10] = in.gis[i].model[15] = 1.0f;
        in.gis[i].prevModel[0] = in.gis[i].prevModel[5] =
            in.gis[i].prevModel[10] = in.gis[i].prevModel[15] = 1.0f;
        in.gis[i].prevBaseVertexIndex = UINT32_MAX;
        in.gis[i].clusterOverride = 2u;
        in.gis[i].materialColors[0][0] = in.gis[i].materialColors[0][1] =
            in.gis[i].materialColors[0][2] = in.gis[i].materialColors[0][3] = 1.0f;
    }
    in.gis[1].baseIndexIndex = 6u;
    in.gis[1].flags = GEOM_INST_FLAG_MEDIA_TYPE_WATER;

    in.gis[3].baseIndexIndex = 12u;
    in.gis[3].flags = GEOM_INST_FLAG_IS_MOVABLE;
    in.gis[3].portalIndex = uint32_t(PORTAL_FLAG_RECEIVE_DECALS) | (17u << 16u);
    qray::Matrix::ToMat4Transposed(in.gis[3].model, in.movableInitTransform);
    std::memcpy(in.gis[3].prevModel, in.gis[3].model, sizeof(in.gis[3].prevModel));

    in.gis[4].baseIndexIndex = 6u;
    in.gis[4].portalIndex = uint32_t(PORTAL_FLAG_RECEIVE_DECALS) | (29u << 16u);
    qray::Matrix::ToMat4Transposed(in.gis[4].model, in.dynBrushInitTransform);
    std::memcpy(in.gis[4].prevModel, in.gis[4].model, sizeof(in.gis[4].prevModel));

    s.staticVerts = MakeStructBuf(dev, sizeof(in.staticVerts), sizeof(ShVertex),
                                  nvrhi::ResourceStates::ShaderResource, "stainStaticVerts", false, true);
    s.staticIndices = MakeStructBuf(dev, sizeof(in.staticIndices), sizeof(uint32_t),
                                    nvrhi::ResourceStates::ShaderResource, "stainStaticIndices", false, true);
    s.dynamicVerts = MakeStructBuf(dev, sizeof(in.dynVerts), sizeof(ShVertex),
                                   nvrhi::ResourceStates::ShaderResource, "stainDynVerts", false, true);
    s.dynamicIndices = MakeStructBuf(dev, sizeof(in.dynIndices), sizeof(uint32_t),
                                     nvrhi::ResourceStates::ShaderResource, "stainDynIndices", false, true);
    s.geomInstances = MakeStructBuf(dev, sizeof(in.gis), sizeof(ShGeometryInstance),
                                    nvrhi::ResourceStates::ShaderResource, "stainGeomInst");
    s.matchPrev = MakeStructBuf(dev, sizeof(int32_t) * 8u, sizeof(int32_t),
                                nvrhi::ResourceStates::ShaderResource, "stainMatchPrev");

    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.keepInitialState = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    s.uniformBuf = dev->createBuffer(ud);

    const float camPos[3] = { 0.0f, -4.0f, 2.0f };
    std::copy_n(camPos, 3, in.gu.cameraPosition);
    qray::Matrix::GetViewMatrix(in.gu.view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::Inverse(in.gu.invView, in.gu.view);
    qray::Matrix::MakeProjectionMatrix(in.gu.projection, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Inverse(in.gu.invProjection, in.gu.projection);
    in.gu.renderWidth = in.gu.renderHeight = in.gu.upscaledRenderWidth = in.gu.upscaledRenderHeight = 64.0f;
    in.gu.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    in.gu.worldUpVector[2] = 1.0f;
    for (int i = 0; i < 5; i++)
    {
        in.gu.instanceGeomInfoOffset[i] = i;
        in.gu.instanceGeomCount[i] = 1;
    }

    BuildSceneAccelStructs(dev, in, s);
    BuildSceneProbe(dev, frameCtx, probeSpvPath, s);
}

struct ProbeQuery
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float lod = 0.0f;
    uint32_t instCustomIdx = 0u;
    uint32_t geomFlags = 0u;
    float baseAlbedoRgb = 0.5f;
    const float *shadingNormal = nullptr;
    const float *geomNormal = nullptr;
    uint32_t portalIndex = 0u;
    const QrTransform *model = nullptr;
    bool enableWetReflections = true;
};

ProbeResult RunProbeEx(nvrhi::IDevice *dev, SmokeScene &s, const ProbeQuery &q)
{
    ProbeParams p = {};
    p.posAndLod[0] = q.x;
    p.posAndLod[1] = q.y;
    p.posAndLod[2] = q.z;
    p.posAndLod[3] = q.lod;
    if (q.geomNormal != nullptr)
    {
        p.normalAndCustomIdx[0] = q.geomNormal[0];
        p.normalAndCustomIdx[1] = q.geomNormal[1];
        p.normalAndCustomIdx[2] = q.geomNormal[2];
    }
    else
    {
        p.normalAndCustomIdx[2] = 1.0f;
    }
    p.normalAndCustomIdx[3] = std::bit_cast<float>(q.instCustomIdx);
    p.albedoAndMetallic[0] = q.baseAlbedoRgb;
    p.albedoAndMetallic[1] = q.baseAlbedoRgb;
    p.albedoAndMetallic[2] = q.baseAlbedoRgb;
    p.albedoAndMetallic[3] = 0.2f;
    p.roughnessAndGeomFlags[0] = 0.8f;
    p.roughnessAndGeomFlags[1] = std::bit_cast<float>(q.geomFlags);
    p.roughnessAndGeomFlags[2] = std::bit_cast<float>(q.portalIndex);
    if (q.shadingNormal != nullptr)
    {
        p.shadingNormalAndPad[0] = q.shadingNormal[0];
        p.shadingNormalAndPad[1] = q.shadingNormal[1];
        p.shadingNormalAndPad[2] = q.shadingNormal[2];
    }
    p.shadingNormalAndPad[3] = q.enableWetReflections ? 1.0f : 0.0f;
    const QrTransform identityT = MakeRotZTranslation(1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    qray::Matrix::ToMat4Transposed(p.model, q.model != nullptr ? *q.model : identityT);

    auto cmd = dev->createCommandList();
    cmd->open();
    s.stainBinding.EnsureFallbackInitialized(cmd);
    cmd->writeBuffer(s.probeParamsBuf, &p, sizeof(p));
    nvrhi::ComputeState cs;
    cs.pipeline = s.probePipeline;
    cs.addBindingSet(s.stainBinding.GetSet());
    cs.addBindingSet(s.probeSet);
    cmd->setComputeState(cs);
    cmd->dispatch(1u, 1u, 1u);
    cmd->copyBuffer(s.probeReadbackBuf, 0u, s.probeOutBuf, 0u, 64u);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *mapped = static_cast<const float *>(dev->mapBuffer(s.probeReadbackBuf, nvrhi::CpuAccessMode::Read));
    Require(mapped != nullptr, "map probe readback");
    ProbeResult res = {};
    std::copy_n(mapped, 3, res.albedo);
    res.metallic = mapped[3];
    res.roughness = mapped[4];
    std::copy_n(mapped + 5, 3, res.emis);
    std::copy_n(mapped + 8, 3, res.shadingNormal);
    std::copy_n(mapped + 12, 4, res.subsurface);
    dev->unmapBuffer(s.probeReadbackBuf);
    return res;
}

ProbeResult RunProbe(nvrhi::IDevice *dev, SmokeScene &s, float x, float y,
                     uint32_t instCustomIdx = 0u, uint32_t geomFlags = 0u)
{
    return RunProbeEx(dev, s, { x, y, 0.0f, 0.0f, instCustomIdx, geomFlags, 0.5f, nullptr });
}

template <typename T>
std::vector<T> ReadbackStructBuffer(nvrhi::IDevice *dev, nvrhi::IBuffer *src, uint32_t count)
{
    nvrhi::BufferDesc d;
    d.byteSize = uint64_t(count) * sizeof(T);
    d.cpuAccess = nvrhi::CpuAccessMode::Read;
    nvrhi::BufferHandle stage = dev->createBuffer(d);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(stage, 0u, src, 0u, d.byteSize);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    std::vector<T> out(count);
    const void *mapped = dev->mapBuffer(stage, nvrhi::CpuAccessMode::Read);
    Require(mapped != nullptr, "map structured buffer readback");
    std::memcpy(out.data(), mapped, d.byteSize);
    dev->unmapBuffer(stage);
    return out;
}

std::vector<uint8_t> ReadbackTileMip(nvrhi::IDevice *dev, nvrhi::ITexture *tex,
                                     uint32_t tileIdx, uint32_t mip, uint32_t channels)
{
    const uint32_t ext = qray::RhiSurfaceStainPass::TILE_RES >> mip;
    nvrhi::TextureDesc td;
    td.dimension = nvrhi::TextureDimension::Texture2D;
    td.width = ext;
    td.height = ext;
    td.format = channels == 4u ? nvrhi::Format::RGBA8_UNORM : nvrhi::Format::RG8_UNORM;
    nvrhi::StagingTextureHandle st = dev->createStagingTexture(td, nvrhi::CpuAccessMode::Read);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyTexture(st, nvrhi::TextureSlice(),
                     tex, nvrhi::TextureSlice().setArraySlice(tileIdx).setMipLevel(mip));
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0u;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(st, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map tile mip readback");

    std::vector<uint8_t> out(size_t(ext) * ext * channels);
    for (uint32_t y = 0u; y < ext; y++)
    {
        std::memcpy(out.data() + size_t(y) * ext * channels, px + size_t(y) * pitch, size_t(ext) * channels);
    }
    dev->unmapStagingTexture(st);
    return out;
}

struct SmokeRunner
{
    nvrhi::IDevice *dev = nullptr;
    qray::rhi::RhiFrameContext *frameCtx = nullptr;
    qray::rhi::RhiTextureTable *texTable = nullptr;
    qray::RhiGpuParticlePass *partPass = nullptr;
    qray::RhiSurfaceStainPass *stainPass = nullptr;
    SmokeScene *scene = nullptr;
    uint32_t step = 0u;
};

struct StepInputs
{
    float dt = 0.016f;
    const qray::RhiGpuParticlePass::SpawnSubmission *spawns = nullptr;
    uint32_t spawnCount = 0u;
    const QrSurfaceStainInfo *cpuStains = nullptr;
    uint32_t cpuStainCount = 0u;
    const QrMediumVolume *mediumVolumes = nullptr;
    uint32_t mediumVolumeCount = 0u;
};

void StepFrame(SmokeRunner &r, const StepInputs &in = {})
{
    const uint32_t fi = r.step % qray::MAX_FRAMES_IN_FLIGHT;
    r.frameCtx->BeginSlot(fi);
    nvrhi::ICommandList *cmd = r.frameCtx->GetCommandList(fi);
    r.texTable->TrackPendingTextures(cmd);

    r.stainPass->PrepareForFrame(cmd);

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.scene->staticVerts;
    vb.dynamicVertices = r.scene->dynamicVerts;
    vb.staticIndices = r.scene->staticIndices;
    vb.dynamicIndices = r.scene->dynamicIndices;
    vb.geometryInstances = r.scene->geomInstances;
    vb.geometryInstancesMatchPrev = r.scene->matchPrev;
    vb.previousDynamicVertices = r.scene->dynamicVerts;
    vb.previousDynamicIndices = r.scene->dynamicIndices;

    qray::RhiGpuParticlePass::SimInputs si = {};
    si.frameIndex = fi;
    si.pUniformBuffer = r.scene->uniformBuf;
    si.pTopLevel = r.scene->tlas;
    si.vertexData = vb;
    si.pSpawns = in.spawns;
    si.spawnCount = in.spawnCount;
    si.pStainCountersBuffer = r.stainPass->GetCountersBuffer();
    si.pStainEventBuffer = r.stainPass->GetGpuEventBuffer();
    si.dt = std::min(in.dt, 0.1f);
    si.time = float(r.step) * si.dt;
    si.worldUp[2] = 1.0f;
    si.enableCollision = true;
    si.pMediumVolumes = in.mediumVolumes;
    si.mediumVolumeCount = in.mediumVolumeCount;
    Require(r.partPass->Simulate(cmd, si), "RhiGpuParticlePass::Simulate");

    qray::RhiSurfaceStainPass::UpdateInputs su = {};
    su.frameIndex = fi;
    su.dt = in.dt;
    su.hasGpuStainCandidates = r.partPass->HasStainCapableParticles();
    su.pCpuStains = in.cpuStains;
    su.cpuStainCount = in.cpuStainCount;
    Require(r.stainPass->Update(cmd, su), "RhiSurfaceStainPass::Update");

    r.frameCtx->EndSlot(fi);
    r.step++;
}

void ClearAndSettle(SmokeRunner &r)
{
    r.partPass->RequestReset();
    r.stainPass->RequestClear();
    StepFrame(r);
    r.dev->waitForIdle();
}

void StepIdleFrames(SmokeRunner &r, int count, float dt)
{
    for (int f = 0; f < count; f++)
    {
        StepFrame(r, { dt });
    }
    r.dev->waitForIdle();
}

void RunScenario1_BloodParticles(SmokeRunner &r)
{
    qray::RhiGpuParticlePass::SpawnSubmission blood = {};
    blood.burst.origin = { { 0.5f, 0.5f, 0.35f } };
    blood.burst.direction = { { 0.0f, 0.0f, -1.0f } };
    blood.burst.coneHalfAngleRadians = 0.05f;
    blood.burst.count = 16u;
    blood.burst.speedMin = 3.0f;
    blood.burst.speedMax = 4.0f;
    blood.burst.sizeStartMin = blood.burst.sizeStartMax = 0.08f;
    blood.burst.sizeEndScale = 1.0f;
    blood.burst.lifetimeMin = blood.burst.lifetimeMax = 1.5f;
    blood.burst.gravityScale = 1.0f;
    blood.burst.restitution = 0.1f;
    blood.burst.friction = 0.8f;
    blood.burst.colorStart = { { 0.6f, 0.02f, 0.02f, 1.0f } };
    blood.burst.colorEnd = { { 0.4f, 0.01f, 0.01f, 1.0f } };
    blood.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    blood.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    blood.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    blood.burst.stain.radius = 0.22f;
    blood.burst.stain.opacity = 0.90f;
    blood.burst.stain.wetness = 0.90f;
    blood.burst.stain.color = { { 0.30f, 0.008f, 0.008f } };

    StepFrame(r, { 0.03f, &blood, 1u, nullptr, 0u });
    StepIdleFrames(r, 14, 0.03f);
    r.partPass->RequestReset();
    StepIdleFrames(r, 3, 0.03f);

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] >= 1u && counters[5] == 1u,
            "Blood particle hits must leave persistent stain after particle reset");
    Require(r.stainPass->GetStats().activeTiles >= 1u, "GetStats activeTiles must reflect live stains");

    const ProbeResult pr = RunProbe(r.dev, *r.scene, 0.5f, 0.5f);
    // Blood reflections are temporarily disabled, so wet blood stays matte dielectric.
    Require(pr.albedo[0] > pr.albedo[1] * 2.5f && pr.roughness >= 0.85f && pr.metallic < 0.01f,
            "Persistent blood stain did not darken/redden/stay matte on probed floor");
}

void RunScenario2_WaterDecay(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo water = {};
    water.position = { { 2.5f, 2.5f, 0.0f } };
    water.normal = { { 0.0f, 0.0f, 1.0f } };
    water.radius = 0.24f;
    water.opacity = 0.0f;
    water.wetness = 0.90f;
    water.kind = QR_SURFACE_STAIN_WATER;

    StepFrame(r, { 0.016f, nullptr, 0u, &water, 1u });
    r.dev->waitForIdle();

    const auto hashPre = ReadbackStructBuffer<qray::RhiSurfaceStainPass::ShStainHashEntry>(
        r.dev, r.stainPass->GetHashTableBuffer(), qray::RhiSurfaceStainPass::HASH_CAPACITY);
    const uint32_t wTile = FindHashTileStrict(hashPre, MakeStainKeyLo(2, 2), MakeStainKeyHi(0, 4u));
    Require(wTile < qray::RhiSurfaceStainPass::MAX_TILES, "Water stamp tile lookup failed");

    const auto alPixels = ReadbackTileMip(r.dev, r.stainPass->GetAlbedoTexture(), wTile, 0u, 4u);
    const auto sfPixels = ReadbackTileMip(r.dev, r.stainPass->GetSurfaceTexture(), wTile, 0u, 2u);
    const size_t mid = size_t(32u) * 64u + 32u;
    Require(alPixels[mid * 4u + 3u] == 0u && sfPixels[mid * 2u + 0u] > 128u,
            "Water stamp must set wetness > 0.5 while keeping pigment alpha == 0");

    const ProbeResult wetPr = RunProbe(r.dev, *r.scene, 2.5f, 2.5f);
    Require(wetPr.albedo[0] < 0.40f && wetPr.roughness < 0.15f,
            "Water wetness must darken floor and lower roughness to glossy film");

    StepIdleFrames(r, 110, 0.6f);

    const auto countersPost = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(countersPost[4] == 0u && countersPost[5] == 0u,
            "Dried water tile must be reclaimed so activeTiles == 0 and hasAnyStains == 0");
    const ProbeResult dryPr = RunProbe(r.dev, *r.scene, 2.5f, 2.5f);
    Require(std::abs(dryPr.albedo[0] - 0.5f) < 1e-3f && std::abs(dryPr.roughness - 0.8f) < 1e-3f,
            "Dried floor must return to unstained albedo/roughness");
}

void RunScenario3_LavaCooling(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo lava = {};
    lava.position = { { 3.5f, 3.5f, 0.0f } };
    lava.normal = { { 0.0f, 0.0f, 1.0f } };
    lava.radius = 0.25f;
    lava.color = { { 0.03f, 0.025f, 0.025f } };
    lava.opacity = 0.85f;
    lava.wetness = 0.15f;
    lava.heat = 1.0f;
    lava.kind = QR_SURFACE_STAIN_LAVA;

    StepFrame(r, { 0.016f, nullptr, 0u, &lava, 1u });
    r.dev->waitForIdle();

    const ProbeResult hotPr = RunProbe(r.dev, *r.scene, 3.5f, 3.5f);
    Require(hotPr.emis[0] > 0.08f && hotPr.emis[0] < 0.30f && hotPr.albedo[0] < 0.2f,
            "Fresh lava stain must emit bounded volcanic glow and apply dark pigment");

    StepIdleFrames(r, 50, 0.4f);

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] >= 1u && counters[5] == 1u,
            "Cooled lava crust tile must remain active after cooling");
    const ProbeResult coolPr = RunProbe(r.dev, *r.scene, 3.5f, 3.5f);
    Require(coolPr.emis[0] < 1e-4f && coolPr.albedo[0] < 0.15f,
            "Cooled lava must have zero emission while preserving dark crust albedo");
}

void RunScenario4_Rejection(SmokeRunner &r)
{
    ClearAndSettle(r);

    qray::RhiGpuParticlePass::SpawnSubmission dynHit = {};
    dynHit.burst.origin = { { 3.0f, 0.0f, 1.3f } };
    dynHit.burst.direction = { { 0.0f, 0.0f, -1.0f } };
    dynHit.burst.count = 8u;
    dynHit.burst.speedMin = dynHit.burst.speedMax = 3.0f;
    dynHit.burst.sizeStartMin = dynHit.burst.sizeStartMax = 0.08f;
    dynHit.burst.lifetimeMin = dynHit.burst.lifetimeMax = 0.35f;
    dynHit.burst.gravityScale = 1.0f;
    dynHit.burst.colorStart = { { 0.8f, 0.1f, 0.1f, 1.0f } };
    dynHit.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    dynHit.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    dynHit.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    dynHit.burst.stain.radius = 0.2f;
    dynHit.burst.stain.opacity = 0.9f;

    qray::RhiGpuParticlePass::SpawnSubmission watHit = dynHit;
    watHit.burst.origin = { { -3.0f, 0.0f, 1.3f } };
    const std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> rejectSpawns = { dynHit, watHit };

    StepFrame(r, { 0.025f, rejectSpawns.data(), 2u, nullptr, 0u });
    StepIdleFrames(r, 9, 0.025f);

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] == 0u && counters[5] == 0u,
            "Particles hitting dynamic or water quads must not allocate any stain tiles");
}

void VerifySeamMip(nvrhi::IDevice *dev, qray::RhiSurfaceStainPass &stainPass,
                  uint32_t tile0, uint32_t tile1, uint32_t mip)
{
    const uint32_t ext = qray::RhiSurfaceStainPass::TILE_RES >> mip;
    const uint32_t gutter = qray::RhiSurfaceStainPass::TILE_GUTTER >> mip;
    const uint32_t interior = qray::RhiSurfaceStainPass::TILE_INTERIOR >> mip;
    const auto al0 = ReadbackTileMip(dev, stainPass.GetAlbedoTexture(), tile0, mip, 4u);
    const auto al1 = ReadbackTileMip(dev, stainPass.GetAlbedoTexture(), tile1, mip, 4u);
    const auto sf0 = ReadbackTileMip(dev, stainPass.GetSurfaceTexture(), tile0, mip, 2u);
    const auto sf1 = ReadbackTileMip(dev, stainPass.GetSurfaceTexture(), tile1, mip, 2u);

    uint8_t maxSeamDiff = 0u;
    uint8_t maxPeakAlpha = 0u;
    for (uint32_t y = gutter; y < ext - gutter; y++)
    {
        for (uint32_t ox = 0u; ox < gutter * 2u; ox++)
        {
            const size_t i0 = size_t(y) * ext + interior + ox;
            const size_t i1 = size_t(y) * ext + ox;
            maxPeakAlpha = std::max(maxPeakAlpha, al0[i0 * 4u + 3u]);
            for (int c = 0; c < 4; c++)
            {
                maxSeamDiff = uint8_t(std::max<int>(maxSeamDiff, std::abs(int(al0[i0 * 4u + c]) - int(al1[i1 * 4u + c]))));
            }
            for (int c = 0; c < 2; c++)
            {
                maxSeamDiff = uint8_t(std::max<int>(maxSeamDiff, std::abs(int(sf0[i0 * 2u + c]) - int(sf1[i1 * 2u + c]))));
            }
        }
    }
    Require(maxPeakAlpha > 50u && maxSeamDiff <= 2u,
            "Tile boundary gutter mismatch across adjacent tiles at mip " + std::to_string(mip));
}

void RunScenario5_TileBoundaryMips(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo seam = {};
    seam.position = { { 1.0f, 0.5f, 0.0f } };
    seam.normal = { { 0.0f, 0.0f, 1.0f } };
    seam.radius = 0.28f;
    seam.color = { { 0.80f, 0.10f, 0.05f } };
    seam.opacity = 0.95f;
    seam.wetness = 0.85f;
    seam.heat = 0.50f;
    seam.kind = QR_SURFACE_STAIN_BLOOD;

    StepFrame(r, { 0.016f, nullptr, 0u, &seam, 1u });
    r.dev->waitForIdle();

    const auto hash = ReadbackStructBuffer<qray::RhiSurfaceStainPass::ShStainHashEntry>(
        r.dev, r.stainPass->GetHashTableBuffer(), qray::RhiSurfaceStainPass::HASH_CAPACITY);
    const uint32_t tile0 = FindHashTileStrict(hash, MakeStainKeyLo(0, 0), MakeStainKeyHi(0, 4u));
    const uint32_t tile1 = FindHashTileStrict(hash, MakeStainKeyLo(1, 0), MakeStainKeyHi(0, 4u));
    Require(tile0 < qray::RhiSurfaceStainPass::MAX_TILES &&
                tile1 < qray::RhiSurfaceStainPass::MAX_TILES && tile0 != tile1,
            "Seam stamp must allocate adjacent tiles cu=0 and cu=1");

    const ProbeResult dynRead = RunProbe(r.dev, *r.scene, 1.0f, 0.5f, INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC, 0u);
    const ProbeResult watRead = RunProbe(r.dev, *r.scene, 1.0f, 0.5f, 0u, GEOM_INST_FLAG_MEDIA_TYPE_WATER);
    Require(std::abs(dynRead.albedo[0] - 0.5f) < 1e-3f && std::abs(watRead.albedo[0] - 0.5f) < 1e-3f,
            "surfaceStainCanReceive must reject stain reads on dynamic/water geometry");

    for (uint32_t mip = 0u; mip < qray::RhiSurfaceStainPass::MIP_COUNT; mip++)
    {
        VerifySeamMip(r.dev, *r.stainPass, tile0, tile1, mip);
    }
}

void RunScenario6_ClearAndQuietZeroWork(SmokeRunner &r)
{
    ClearAndSettle(r);
    StepIdleFrames(r, 4, 0.016f);
    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] == 0u && counters[5] == 0u, "Clear must reset counters to 0");
    Require(!r.stainPass->DidLastFrameDispatchWork(), "Quiet frames must dispatch 0 compute work");
}

void RunScenario7_LruEviction(SmokeRunner &r)
{
    ClearAndSettle(r);

    constexpr uint32_t kTotalTiles = 1150u;
    std::vector<QrSurfaceStainInfo> batch;
    for (uint32_t base = 0u; base < kTotalTiles; base += 100u)
    {
        batch.clear();
        const uint32_t count = std::min(100u, kTotalTiles - base);
        for (uint32_t j = 0u; j < count; j++)
        {
            const uint32_t idx = base + j;
            QrSurfaceStainInfo st = {};
            st.position = { { float(idx) + 0.5f, 0.5f, 0.0f } };
            st.normal = { { 0.0f, 0.0f, 1.0f } };
            st.radius = 0.05f;
            st.color = { { 0.4f, 0.05f, 0.05f } };
            st.opacity = 0.80f;
            st.kind = QR_SURFACE_STAIN_BLOOD;
            batch.push_back(st);
        }
        StepFrame(r, { 0.016f, nullptr, 0u, batch.data(), uint32_t(batch.size()) });
    }
    r.dev->waitForIdle();

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] == qray::RhiSurfaceStainPass::MAX_TILES,
            "LRU cap must keep activeTiles == MAX_TILES (1024)");

    const auto hash = ReadbackStructBuffer<qray::RhiSurfaceStainPass::ShStainHashEntry>(
        r.dev, r.stainPass->GetHashTableBuffer(), qray::RhiSurfaceStainPass::HASH_CAPACITY);
    const auto metas = ReadbackStructBuffer<qray::RhiSurfaceStainPass::ShStainTileMeta>(
        r.dev, r.stainPass->GetTileMetaBuffer(), qray::RhiSurfaceStainPass::MAX_TILES);

    for (uint32_t t = 0u; t < qray::RhiSurfaceStainPass::MAX_TILES; t++)
    {
        Require((metas[t].flags & 1u) != 0u, "Active pool slot missing ACTIVE flag after eviction");
        bool cleanProbe = false;
        const uint32_t found = FindHashTileStrict(hash, metas[t].keyLo, metas[t].keyHi, &cleanProbe);
        Require(cleanProbe && found == t,
                "Hash probe chain broken after backward-shift LRU deletion for tile " + std::to_string(t));
    }

    const uint32_t latestTile = FindHashTileStrict(hash, MakeStainKeyLo(1149, 0), MakeStainKeyHi(0, 4u));
    Require(latestTile < qray::RhiSurfaceStainPass::MAX_TILES,
            "Most recently stamped tile (cu=1149) missing after LRU eviction");
}

void RunScenario8_TranslucentPbrAndSeamDecay(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo blood = {};
    blood.position = { { 1.0f, 0.5f, 0.0f } };
    blood.normal = { { 0.0f, 0.0f, 1.0f } };
    blood.radius = 0.24f;
    blood.color = { { 0.055f, 0.0018f, 0.0018f } };
    blood.opacity = 0.55f;
    blood.wetness = 0.95f;
    blood.kind = QR_SURFACE_STAIN_BLOOD;

    StepFrame(r, { 0.016f, nullptr, 0u, &blood, 1u });
    r.dev->waitForIdle();

    const float tiltedStoneNormal[3] = { 0.45f, 0.0f, 0.893f };
    const ProbeResult mortarPr = RunProbeEx(r.dev, *r.scene, { 0.98f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.02f, tiltedStoneNormal });
    const ProbeResult brickPr = RunProbeEx(r.dev, *r.scene, { 0.98f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.14f, tiltedStoneNormal });
    Require(mortarPr.albedo[0] < brickPr.albedo[0] * 0.70f && brickPr.albedo[0] < 0.08f,
            "Translucent blood stain must preserve dark mortar contrast and stay deep venous red");
    Require(brickPr.roughness >= 0.85f && brickPr.metallic < 0.01f,
            "Wet blood stain with reflections temporarily disabled must stay matte dielectric");
    Require(brickPr.subsurface[3] > 0.02f && brickPr.subsurface[0] > brickPr.subsurface[1] * 4.0f,
            "Wet blood stain must inject a red subsurface mean free path");

    StepIdleFrames(r, 35, 0.45f);
    QrSurfaceStainInfo overlap = blood;
    overlap.position = { { 0.88f, 0.5f, 0.0f } };
    StepFrame(r, { 0.016f, nullptr, 0u, &overlap, 1u });
    StepIdleFrames(r, 40, 0.45f);

    const ProbeResult leftSeam = RunProbeEx(r.dev, *r.scene, { 0.9995f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.12f, nullptr });
    const ProbeResult rightSeam = RunProbeEx(r.dev, *r.scene, { 1.0005f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.12f, nullptr });
    Require(std::abs(leftSeam.roughness - rightSeam.roughness) < 0.04f &&
                std::abs(leftSeam.albedo[0] - rightSeam.albedo[0]) < 0.015f,
            "Partial decay + re-stamp must not introduce a 1m tile border seam");
    Require(leftSeam.albedo[0] < 0.10f,
            "Partially dried blood crust must stay dark instead of fading into the stone");
}

void RunScenario9_LegacyZeroColorFallback(SmokeRunner &r)
{
    ClearAndSettle(r);

    auto makeLegacyBurst = [](float x, float y, float z, QrSurfaceStainKind kind) {
        qray::RhiGpuParticlePass::SpawnSubmission burst = {};
        burst.burst.origin = { { x, y, z } };
        burst.burst.direction = { { 0.0f, 0.0f, -1.0f } };
        burst.burst.coneHalfAngleRadians = 0.05f;
        burst.burst.count = 12u;
        burst.burst.speedMin = 3.0f;
        burst.burst.speedMax = 4.0f;
        burst.burst.sizeStartMin = burst.burst.sizeStartMax = 0.08f;
        burst.burst.sizeEndScale = 1.0f;
        burst.burst.lifetimeMin = burst.burst.lifetimeMax = 1.5f;
        burst.burst.gravityScale = 1.0f;
        burst.burst.restitution = 0.1f;
        burst.burst.friction = 0.8f;
        burst.burst.colorStart = kind == QR_SURFACE_STAIN_ACID
                                     ? QrFloat4D{ { 0.35f, 0.90f, 0.14f, 1.0f } }
                                     : QrFloat4D{ { 0.62f, 0.04f, 0.03f, 1.0f } };
        burst.burst.colorEnd = burst.burst.colorStart;
        burst.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
        burst.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
        burst.burst.stain.kind = kind;
        burst.burst.stain.radius = 0.22f;
        return burst;
    };

    const std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> legacy = {
        makeLegacyBurst(3.5f, 3.5f, 0.35f, QR_SURFACE_STAIN_BLOOD),
        makeLegacyBurst(-3.5f, 3.5f, 0.35f, QR_SURFACE_STAIN_ACID),
    };
    StepFrame(r, { 0.03f, legacy.data(), 2u, nullptr, 0u });
    StepIdleFrames(r, 14, 0.03f);
    r.partPass->RequestReset();
    StepIdleFrames(r, 3, 0.03f);

    const ProbeResult legacyBlood = RunProbe(r.dev, *r.scene, 3.5f, 3.5f);
    const ProbeResult legacyAcid = RunProbe(r.dev, *r.scene, -3.5f, 3.5f);
    Require(legacyBlood.albedo[0] > legacyBlood.albedo[1] * 2.5f && legacyBlood.albedo[0] < 0.24f,
            "Zero-colour blood fallback must stay deep translucent red, not use colorStart");
    Require(legacyAcid.albedo[1] > legacyAcid.albedo[0] * 1.5f && legacyAcid.albedo[1] < 0.24f,
            "Zero-colour acid fallback must stay deep olive-green, not use colorStart");

    const ProbeResult quakeBlood = RunProbeEx(r.dev, *r.scene, { 3.5f, 3.5f, 0.0f, 0.0f, 0u, 0u, 0.06f, nullptr });
    const ProbeResult quakeAcid = RunProbeEx(r.dev, *r.scene, { -3.5f, 3.5f, 0.0f, 0.0f, 0u, 0u, 0.06f, nullptr });
    Require(quakeBlood.albedo[0] > 0.015f && quakeBlood.albedo[0] < 0.035f,
            "Wet blood over dark Quake stone (0.06) must stay visible deep crimson without crushing black");
    Require(quakeAcid.albedo[1] > quakeAcid.albedo[0] * 3.0f && quakeAcid.albedo[1] > 0.015f,
            "Wet acid over dark Quake stone (0.06) must stay clearly green without crushing black");
    Require(legacyAcid.subsurface[3] > 0.01f && legacyAcid.subsurface[1] > legacyAcid.subsurface[0] * 4.0f,
            "Acid stain must inject a green subsurface mean free path");
}

void VerifyDropletTransect(SmokeRunner &r, float cx, float cy, float lod, const float normal[3],
                           bool expectFlatMirror = true)
{
    int mirrorCount = 0;
    int dryCount = 0;
    const float maxWetRough = expectFlatMirror ? 0.012f : 0.025f;
    const float minFlatZ = expectFlatMirror ? 0.999f : 0.96f;
    for (int i = 0; i < 25; i++)
    {
        const float offset = float(i) * 0.0125f;
        const ProbeResult pr = RunProbeEx(r.dev, *r.scene, { cx + offset, cy, 0.0f, lod, 0u, 0u, 0.35f, normal });
        const bool isMirror = (pr.roughness <= maxWetRough);
        const bool isDry = (pr.roughness >= 0.78f);
        Require(isMirror || isDry, "Intermediate grey-rim roughness detected across droplet transect");
        if (isMirror)
        {
            Require(pr.metallic < 0.01f && pr.shadingNormal[2] >= minFlatZ,
                    "Wet liquid sample must stay dielectric and within mirror/glossy normal bounds");
            mirrorCount++;
        }
        else
        {
            dryCount++;
        }
    }
    Require(mirrorCount >= 4 && dryCount >= 4,
            "Droplet transect did not cover both mirror-liquid core and dry stone exterior");
}

void RunScenario10_BinaryRoughnessAndCoalescence(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo water = {};
    water.position = { { 0.5f, 0.5f, 0.0f } };
    water.normal = { { 0.0f, 0.0f, 1.0f } };
    water.radius = 0.24f;
    water.wetness = 0.95f;
    water.kind = QR_SURFACE_STAIN_WATER;

    QrSurfaceStainInfo blood = {};
    blood.position = { { 2.5f, 2.5f, 0.0f } };
    blood.normal = { { 0.0f, 0.0f, 1.0f } };
    blood.radius = 0.24f;
    blood.color = { { 0.045f, 0.0015f, 0.0012f } };
    blood.opacity = 0.45f;
    blood.wetness = 0.85f;
    blood.kind = QR_SURFACE_STAIN_BLOOD;

    const std::array<QrSurfaceStainInfo, 2> droplets = { water, blood };
    StepFrame(r, { 0.016f, nullptr, 0u, droplets.data(), uint32_t(droplets.size()) });
    r.dev->waitForIdle();

    const float tiltedStoneNormal[3] = { 0.45f, 0.0f, 0.893f };
    for (const float lod : { 0.0f, 1.0f })
    {
        VerifyDropletTransect(r, 0.5f, 0.5f, lod, tiltedStoneNormal, true);
        for (int i = 0; i < 25; i++)
        {
            const float offset = float(i) * 0.0125f;
            const ProbeResult bp = RunProbeEx(
                r.dev, *r.scene, { 2.5f + offset, 2.5f, 0.0f, lod, 0u, 0u, 0.35f, tiltedStoneNormal });
            Require(bp.roughness >= 0.78f && bp.metallic < 0.21f,
                    "Matte blood droplet transect must avoid intermediate grey-rim roughness");
        }
    }

    ClearAndSettle(r);
    QrSurfaceStainInfo pair[2] = { blood, blood };
    pair[0].position = { { 0.40f, 0.5f, 0.0f } };
    pair[1].position = { { 0.60f, 0.5f, 0.0f } };
    StepFrame(r, { 0.016f, nullptr, 0u, pair, 2u });
    r.dev->waitForIdle();

    const ProbeResult midPool = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.35f, tiltedStoneNormal });
    Require(midPool.roughness >= 0.85f && midPool.metallic < 0.01f,
            "Overlapping blood droplets with reflections temporarily disabled must stay matte dielectric");

    QrSurfaceStainInfo skirtDrop = water;
    skirtDrop.wetness = 0.35f;
    skirtDrop.position = { { 2.38f, 2.5f, 0.0f } };
    StepFrame(r, { 0.016f, nullptr, 0u, &skirtDrop, 1u });
    r.dev->waitForIdle();
    const ProbeResult singleSkirt = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.35f, tiltedStoneNormal });
    Require(singleSkirt.roughness >= 0.78f,
            "Single water droplet outer skirt must stay below the standing-liquid cutoff");

    skirtDrop.position = { { 2.62f, 2.5f, 0.0f } };
    StepFrame(r, { 0.016f, nullptr, 0u, &skirtDrop, 1u });
    r.dev->waitForIdle();
    const ProbeResult pooledSkirt = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.35f, tiltedStoneNormal });
    Require(pooledSkirt.roughness <= 0.012f && pooledSkirt.shadingNormal[2] > 0.999f,
            "Overlapping water droplet skirts must pool above the standing-liquid cutoff");

    StepIdleFrames(r, 120, 0.6f);
    const ProbeResult driedPool = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.35f, tiltedStoneNormal });
    Require(driedPool.roughness >= 0.85f && driedPool.albedo[0] < 0.08f,
            "Fully dried blood puddle must become matte rough dark crust");
}

void RunScenario11_MonotonicDryingAndPooling(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo blood = {};
    blood.position = { { 0.5f, 0.5f, 0.0f } };
    blood.normal = { { 0.0f, 0.0f, 1.0f } };
    blood.radius = 0.24f;
    blood.color = { { 0.045f, 0.0015f, 0.0012f } };
    blood.opacity = 0.55f;
    blood.wetness = 0.90f;
    blood.kind = QR_SURFACE_STAIN_BLOOD;

    QrSurfaceStainInfo acid = {};
    acid.position = { { 2.5f, 2.5f, 0.0f } };
    acid.normal = { { 0.0f, 0.0f, 1.0f } };
    acid.radius = 0.24f;
    acid.color = { { 0.009f, 0.0375f, 0.0025f } };
    acid.opacity = 0.45f;
    acid.wetness = 0.85f;
    acid.kind = QR_SURFACE_STAIN_ACID;

    const std::array<QrSurfaceStainInfo, 2> pair = { blood, acid };
    StepFrame(r, { 0.016f, nullptr, 0u, pair.data(), uint32_t(pair.size()) });
    r.dev->waitForIdle();

    auto probeLuma = [](const ProbeResult &p) {
        return 0.2126f * p.albedo[0] + 0.7152f * p.albedo[1] + 0.0722f * p.albedo[2];
    };

    const ProbeResult wetBlood = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });
    const ProbeResult wetAcid = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });

    StepIdleFrames(r, 36, 0.5f);
    const ProbeResult midBlood = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });
    const ProbeResult midAcid = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });

    StepIdleFrames(r, 36, 0.5f);
    const ProbeResult lowBlood = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });
    const ProbeResult lowAcid = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });

    StepIdleFrames(r, 60, 0.6f);
    const ProbeResult dryBlood = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });
    const ProbeResult dryAcid = RunProbeEx(r.dev, *r.scene, { 2.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.25f, nullptr });

    Require(probeLuma(dryBlood) < probeLuma(lowBlood) &&
                probeLuma(lowBlood) < probeLuma(midBlood) &&
                probeLuma(midBlood) < probeLuma(wetBlood),
            "Blood must darken monotonically across evaporation instead of lightening");
    Require(probeLuma(dryAcid) < probeLuma(lowAcid) &&
                probeLuma(lowAcid) < probeLuma(midAcid) &&
                probeLuma(midAcid) < probeLuma(wetAcid),
            "Acid must darken monotonically across evaporation instead of lightening");
    Require(dryBlood.albedo[0] < wetBlood.albedo[0] * 0.35f && dryBlood.albedo[0] < 0.045f &&
                dryBlood.subsurface[3] < 0.01f,
            "Dried blood must coagulate to a very dark non-glowing stain");
    Require(dryAcid.albedo[1] < wetAcid.albedo[1] * 0.42f && dryAcid.subsurface[3] < 0.01f,
            "Dried acid must darken substantially relative to fresh wet acid");

    const ProbeResult dryQuakeBlood = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.06f, nullptr });
    Require(dryQuakeBlood.albedo[0] < 0.012f, "Dried blood on Quake stone (0.06) must be nearly black");

    ClearAndSettle(r);
    std::array<QrSurfaceStainInfo, 8> pooledStack;
    pooledStack.fill(blood);
    StepFrame(r, { 0.016f, nullptr, 0u, pooledStack.data(), uint32_t(pooledStack.size()) });
    r.dev->waitForIdle();

    const float tiltedStoneNormal[3] = { 0.45f, 0.0f, 0.893f };
    const ProbeResult wetMortar = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.02f, tiltedStoneNormal });
    const ProbeResult wetBrick = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.14f, tiltedStoneNormal });
    Require(wetBrick.albedo[0] / std::max(wetMortar.albedo[0], 1e-6f) > 5.0f,
            "Heavily pooled wet blood must preserve underlying brick/mortar Multiply contrast");
    Require(wetBrick.roughness >= 0.85f && wetBrick.metallic < 0.01f,
            "Wet pooled blood with reflections temporarily disabled must stay matte dielectric");

    StepIdleFrames(r, 120, 0.6f);
    const ProbeResult dryMortar = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.02f, tiltedStoneNormal });
    const ProbeResult dryBrick = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.14f, tiltedStoneNormal });
    Require(dryBrick.albedo[0] / std::max(dryMortar.albedo[0], 1e-6f) > 5.0f &&
                dryBrick.albedo[0] < wetBrick.albedo[0] * 0.35f,
            "Heavily pooled dried blood must keep Multiply texture detail and be much darker than wet blood");
}

void RunScenario12_MatteWetWithoutReflections(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo water = {};
    water.position = { { 0.5f, 0.5f, 0.0f } };
    water.normal = { { 0.0f, 0.0f, 1.0f } };
    water.radius = 0.24f;
    water.opacity = 0.0f;
    water.wetness = 0.90f;
    water.kind = QR_SURFACE_STAIN_WATER;

    QrSurfaceStainInfo acid = {};
    acid.position = { { 2.5f, 0.5f, 0.0f } };
    acid.normal = { { 0.0f, 0.0f, 1.0f } };
    acid.radius = 0.24f;
    acid.color = { { 0.009f, 0.0375f, 0.0025f } };
    acid.opacity = 0.45f;
    acid.wetness = 0.85f;
    acid.kind = QR_SURFACE_STAIN_ACID;

    QrSurfaceStainInfo blood = {};
    blood.position = { { 0.5f, 2.5f, 0.0f } };
    blood.normal = { { 0.0f, 0.0f, 1.0f } };
    blood.radius = 0.24f;
    blood.color = { { 0.045f, 0.0015f, 0.0012f } };
    blood.opacity = 0.55f;
    blood.wetness = 0.90f;
    blood.kind = QR_SURFACE_STAIN_BLOOD;

    const std::array<QrSurfaceStainInfo, 3> batch = { water, acid, blood };
    StepFrame(r, { 0.016f, nullptr, 0u, batch.data(), uint32_t(batch.size()) });
    r.dev->waitForIdle();

    const float tiltedStoneNormal[3] = { 0.45f, 0.0f, 0.893f };
    const ProbeResult wetWater = RunProbeEx(
        r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });
    const ProbeResult wetAcid = RunProbeEx(
        r.dev, *r.scene, { 2.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });
    const ProbeResult wetBlood = RunProbeEx(
        r.dev, *r.scene, { 0.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });

    Require(wetWater.albedo[0] < 0.40f &&
                std::abs(wetWater.roughness - 0.8f) < 1e-3f &&
                std::abs(wetWater.shadingNormal[0] - 0.45f) < 1e-3f &&
                std::abs(wetWater.shadingNormal[2] - 0.893f) < 1e-3f,
            "Matte wet water must darken albedo without mirror roughness or normal flattening");
    Require(wetAcid.albedo[1] > wetAcid.albedo[0] * 1.5f && wetAcid.albedo[1] < 0.35f &&
                std::abs(wetAcid.roughness - 0.8f) < 1e-3f &&
                std::abs(wetAcid.shadingNormal[0] - 0.45f) < 1e-3f,
            "Matte wet acid must darken/tint stone without mirror roughness or normal flattening");
    Require(wetBlood.albedo[0] > wetBlood.albedo[1] * 2.5f && wetBlood.albedo[0] < 0.35f &&
                wetBlood.roughness >= 0.85f &&
                std::abs(wetBlood.shadingNormal[0] - 0.45f) < 1e-3f,
            "Matte wet blood must darken/tint stone without mirror roughness or normal flattening");

    StepIdleFrames(r, 110, 0.6f);

    const ProbeResult dryWater = RunProbeEx(
        r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });
    const ProbeResult dryAcid = RunProbeEx(
        r.dev, *r.scene, { 2.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });
    const ProbeResult dryBlood = RunProbeEx(
        r.dev, *r.scene, { 0.5f, 2.5f, 0.0f, 0.0f, 0u, 0u, 0.5f, tiltedStoneNormal, nullptr, 0u, nullptr, false });

    Require(std::abs(dryWater.albedo[0] - 0.5f) < 1e-3f && std::abs(dryWater.roughness - 0.8f) < 1e-3f,
            "Clear water in matte mode must still evaporate back to unstained albedo/roughness");
    Require(dryAcid.albedo[1] < wetAcid.albedo[1] * 0.5f && dryAcid.roughness >= 0.85f,
            "Dried acid in matte mode must darken into matte crust");
    Require(dryBlood.albedo[0] < wetBlood.albedo[0] * 0.5f && dryBlood.roughness >= 0.85f,
            "Dried blood in matte mode must darken into matte crust");
}

float VerifyScenario12WetPhase(SmokeRunner &r, const float floorNormal[3], const float wallNormal[3])
{
    const ProbeResult floorPr = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.20f, nullptr, floorNormal });
    const ProbeResult wallPr = RunProbeEx(r.dev, *r.scene, { 0.0f, 2.5f, 2.5f, 0.0f, 0u, 0u, 0.20f, nullptr, wallNormal });

    Require(floorPr.albedo[0] > 0.08f && floorPr.albedo[1] < 1e-4f && floorPr.albedo[2] < 1e-4f,
            "Pure-R wet floor blood stain must eliminate G/B bleed while keeping red albedo");
    Require(wallPr.albedo[0] > 0.08f && wallPr.albedo[1] < 1e-4f && wallPr.albedo[2] < 1e-4f,
            "Pure-R wet wall blood stain must eliminate G/B bleed while keeping red albedo");
    Require(floorPr.subsurface[3] > 0.02f && floorPr.subsurface[0] > 0.01f &&
                floorPr.subsurface[1] < 1e-6f && floorPr.subsurface[2] < 1e-6f,
            "Wet blood subsurface must inject pure R without G/B contamination");

    const float wallRatio = wallPr.albedo[0] / std::max(floorPr.albedo[0], 1e-6f);
    Require(wallRatio > 1.08f && wallRatio < 1.18f,
            "Vertical wall blood stain must be ~5% perceptually brighter (~12% linear) than floor stain");
    Require(floorPr.roughness >= 0.85f && floorPr.metallic < 0.01f &&
                wallPr.roughness >= 0.85f && wallPr.metallic < 0.01f,
            "Wet blood floor and wall stains must stay matte dielectric while reflections are disabled");
    return floorPr.albedo[0];
}

void RunScenario12_PureRedBloodAndWallLift(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrSurfaceStainInfo floorBlood = {};
    floorBlood.position = { { 0.5f, 0.5f, 0.0f } };
    floorBlood.normal = { { 0.0f, 0.0f, 1.0f } };
    floorBlood.radius = 0.24f;
    floorBlood.color = { { 0.068f, 0.0f, 0.0f } };
    floorBlood.opacity = 0.68f;
    floorBlood.wetness = 0.92f;
    floorBlood.kind = QR_SURFACE_STAIN_BLOOD;

    QrSurfaceStainInfo wallBlood = floorBlood;
    wallBlood.position = { { 0.0f, 2.5f, 2.5f } };
    wallBlood.normal = { { 1.0f, 0.0f, 0.0f } };

    const std::array<QrSurfaceStainInfo, 2> stains = { floorBlood, wallBlood };
    StepFrame(r, { 0.016f, nullptr, 0u, stains.data(), uint32_t(stains.size()) });
    r.dev->waitForIdle();

    const float floorNormal[3] = { 0.0f, 0.0f, 1.0f };
    const float wallNormal[3] = { 1.0f, 0.0f, 0.0f };
    const float wetFloorRed = VerifyScenario12WetPhase(r, floorNormal, wallNormal);

    StepIdleFrames(r, 120, 0.6f);
    const ProbeResult dryFloorPr = RunProbeEx(r.dev, *r.scene, { 0.5f, 0.5f, 0.0f, 0.0f, 0u, 0u, 0.20f, nullptr, floorNormal });
    const ProbeResult dryWallPr = RunProbeEx(r.dev, *r.scene, { 0.0f, 2.5f, 2.5f, 0.0f, 0u, 0u, 0.20f, nullptr, wallNormal });

    Require(dryFloorPr.albedo[0] > 0.005f && dryFloorPr.albedo[0] < wetFloorRed * 0.35f &&
                dryFloorPr.albedo[1] < 1e-5f && dryFloorPr.albedo[2] < 1e-5f,
            "Dried floor blood must darken to pure R crimson without brownish G/B tint");
    Require(dryWallPr.albedo[0] > dryFloorPr.albedo[0] * 1.08f &&
                dryWallPr.albedo[1] < 1e-5f && dryWallPr.albedo[2] < 1e-5f,
            "Dried wall blood must keep pure R tint and remain brighter than floor blood");
}

void RunScenario13_SubmergedBloodNoStain(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrMediumVolume waterVol = {};
    waterVol.worldFromLocal.matrix[0][0] = 1.0f;
    waterVol.worldFromLocal.matrix[1][1] = 1.0f;
    waterVol.worldFromLocal.matrix[2][2] = 0.5f;
    waterVol.worldFromLocal.matrix[0][3] = 1.0f;
    waterVol.worldFromLocal.matrix[1][3] = 1.0f;
    waterVol.worldFromLocal.matrix[2][3] = 0.5f;
    waterVol.kind = QR_PARTICLE_MEDIUM_WATER;
    waterVol.flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;

    auto makeMediaBurst = [](float x, float y, float z) {
        qray::RhiGpuParticlePass::SpawnSubmission sub = {};
        sub.burst.origin = { { x, y, z } };
        sub.burst.direction = { { 0.0f, 0.0f, -1.0f } };
        sub.burst.coneHalfAngleRadians = 0.05f;
        sub.burst.count = 16u;
        sub.burst.speedMin = 3.0f;
        sub.burst.speedMax = 4.0f;
        sub.burst.sizeStartMin = sub.burst.sizeStartMax = 0.08f;
        sub.burst.sizeEndScale = 1.0f;
        sub.burst.lifetimeMin = sub.burst.lifetimeMax = 1.5f;
        sub.burst.gravityScale = 1.0f;
        sub.burst.restitution = 0.1f;
        sub.burst.friction = 0.8f;
        sub.burst.colorStart = { { 0.6f, 0.0f, 0.0f, 1.0f } };
        sub.burst.colorEnd = { { 0.3f, 0.0f, 0.0f, 1.0f } };
        sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
        sub.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                          QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT |
                          QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                          QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT;
        sub.burst.mediumResponse = { 0.2f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f };
        sub.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
        sub.burst.stain.radius = 0.22f;
        sub.burst.stain.opacity = 0.85f;
        sub.burst.stain.wetness = 0.90f;
        sub.burst.stain.color = { { 0.068f, 0.0f, 0.0f } };
        return sub;
    };

    const qray::RhiGpuParticlePass::SpawnSubmission wetBurst = makeMediaBurst(1.0f, 1.0f, 0.35f);
    StepFrame(r, { 0.03f, &wetBurst, 1u, nullptr, 0u, &waterVol, 1u });
    for (int i = 0; i < 16; i++)
    {
        StepFrame(r, { 0.03f, nullptr, 0u, nullptr, 0u, &waterVol, 1u });
    }
    r.dev->waitForIdle();

    const auto wetCounters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(wetCounters[4] == 0u && wetCounters[5] == 0u,
            "Submerged blood hits inside a water volume must not stamp surface stains");

    const qray::RhiGpuParticlePass::SpawnSubmission dryBurst = makeMediaBurst(3.5f, 3.5f, 0.35f);
    StepFrame(r, { 0.03f, &dryBurst, 1u, nullptr, 0u, &waterVol, 1u });
    for (int i = 0; i < 16; i++)
    {
        StepFrame(r, { 0.03f, nullptr, 0u, nullptr, 0u, &waterVol, 1u });
    }
    r.dev->waitForIdle();

    const auto dryCounters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(dryCounters[4] >= 1u && dryCounters[5] == 1u,
            "Dry blood hits outside the water volume must still stamp surface stains");
}

void RunScenario14_ImpactStainKillAndClear(SmokeRunner &r)
{
    ClearAndSettle(r);

    qray::RhiGpuParticlePass::SpawnSubmission blood = {};
    blood.burst.origin = { { 0.5f, 0.5f, 0.25f } };
    blood.burst.direction = { { 0.0f, 0.0f, -1.0f } };
    blood.burst.coneHalfAngleRadians = 0.05f;
    blood.burst.count = 16u;
    blood.burst.speedMin = 4.0f;
    blood.burst.speedMax = 5.0f;
    blood.burst.sizeStartMin = blood.burst.sizeStartMax = 0.08f;
    blood.burst.sizeEndScale = 1.0f;
    blood.burst.lifetimeMin = 1.6f;
    blood.burst.lifetimeMax = 2.8f;
    blood.burst.gravityScale = 1.0f;
    blood.burst.colorStart = { { 0.068f, 0.0f, 0.0f, 1.0f } };
    blood.burst.colorEnd = { { 0.022f, 0.0f, 0.0f, 1.0f } };
    blood.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    blood.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                        QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT |
                        QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT;
    blood.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    blood.burst.stain.radius = 0.20f;
    blood.burst.stain.opacity = 0.85f;
    blood.burst.stain.wetness = 0.90f;
    blood.burst.stain.color = { { 0.068f, 0.0f, 0.0f } };

    StepFrame(r, { 0.03f, &blood, 1u, nullptr, 0u });
    StepIdleFrames(r, 12, 0.03f);

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] >= 1u && counters[5] == 1u,
            "Impact-kill blood particles must emit persistent surface stain");
    const ProbeResult floorRes = RunProbe(r.dev, *r.scene, 0.5f, 0.5f);
    Require(floorRes.albedo[0] > floorRes.albedo[1] * 2.5f && floorRes.albedo[0] > floorRes.albedo[2] * 2.5f,
            "Impact-kill blood stain must darken floor with red blood pigment");

    const auto pool = ReadbackStructBuffer<qray::RhiGpuParticlePass::ShGpuParticle>(
        r.dev, r.partPass->GetParticlePoolBuffer(), 16u);
    for (uint32_t i = 0u; i < 16u; i++)
    {
        Require(pool[i].velAndLife[3] == 0.0f && pool[i].posAndAge[3] == 0.0f &&
                    pool[i].posAndAge[0] == 0.0f && pool[i].colorStart[0] == 0.0f,
                "Impact-kill blood particle slot must clear immediately on surface contact");
    }
}

void RunScenario15_MovingBrushStains(SmokeRunner &r)
{
    ClearAndSettle(r);

    auto makeImpactBlood = [](float x, float y, float z) {
        qray::RhiGpuParticlePass::SpawnSubmission sub = {};
        sub.burst.origin = { { x, y, z } };
        sub.burst.direction = { { 0.0f, 0.0f, -1.0f } };
        sub.burst.coneHalfAngleRadians = 0.04f;
        sub.burst.count = 8u;
        sub.burst.speedMin = 4.0f;
        sub.burst.speedMax = 5.0f;
        sub.burst.sizeStartMin = sub.burst.sizeStartMax = 0.08f;
        sub.burst.sizeEndScale = 1.0f;
        sub.burst.lifetimeMin = 1.6f;
        sub.burst.lifetimeMax = 2.8f;
        sub.burst.gravityScale = 1.0f;
        sub.burst.colorStart = { { 0.068f, 0.0f, 0.0f, 1.0f } };
        sub.burst.colorEnd = { { 0.022f, 0.0f, 0.0f, 1.0f } };
        sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
        sub.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                          QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT |
                          QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT;
        sub.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
        sub.burst.stain.radius = 0.22f;
        sub.burst.stain.opacity = 0.85f;
        sub.burst.stain.wetness = 0.90f;
        sub.burst.stain.color = { { 0.068f, 0.0f, 0.0f } };
        return sub;
    };

    const std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> bursts = {
        makeImpactBlood(0.30f, -3.25f, 1.25f),
        makeImpactBlood(3.30f, -3.25f, 1.25f),
    };
    StepFrame(r, { 0.03f, bursts.data(), uint32_t(bursts.size()), nullptr, 0u });
    StepIdleFrames(r, 12, 0.03f);

    const auto pool = ReadbackStructBuffer<qray::RhiGpuParticlePass::ShGpuParticle>(
        r.dev, r.partPass->GetParticlePoolBuffer(), 16u);
    for (uint32_t i = 0u; i < 16u; i++)
    {
        Require(pool[i].velAndLife[3] == 0.0f && pool[i].posAndAge[3] == 0.0f &&
                    pool[i].posAndAge[0] == 0.0f && pool[i].colorStart[0] == 0.0f,
                "Impact-kill blood on moving brushes must clear pool slots immediately");
    }

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] >= 2u && counters[5] == 1u,
            "Moving movable and decal-receiving dynamic brushes must allocate surface stain tiles");

    const QrTransform T0Mov = MakeRotZTranslation(0.0f, 1.0f, 0.0f, -3.5f, 1.0f);
    const QrTransform T0Dyn = MakeRotZTranslation(0.0f, 1.0f, 3.0f, -3.5f, 1.0f);
    const QrTransform T1 = MakeRotZTranslation(1.0f, 0.0f, 2.0f, 1.0f, 4.5f);

    const uint32_t movPortal = uint32_t(PORTAL_FLAG_RECEIVE_DECALS) | (17u << 16u);
    const uint32_t dynPortal = uint32_t(PORTAL_FLAG_RECEIVE_DECALS) | (29u << 16u);

    const uint32_t movFlags = uint32_t(GEOM_INST_FLAG_IS_MOVABLE);
    const uint32_t movWaterFlags = uint32_t(GEOM_INST_FLAG_IS_MOVABLE) | uint32_t(GEOM_INST_FLAG_MEDIA_TYPE_WATER);

    const ProbeResult movAtT0 = RunProbeEx(r.dev, *r.scene,
        { 0.30f, -3.25f, 1.0f, 0.0f, 0u, movFlags, 0.5f, nullptr, nullptr, movPortal, &T0Mov });
    const ProbeResult movAtT1 = RunProbeEx(r.dev, *r.scene,
        { 2.25f, 0.70f, 4.5f, 0.0f, 0u, movFlags, 0.5f, nullptr, nullptr, movPortal, &T1 });
    Require(movAtT0.albedo[0] > movAtT0.albedo[1] * 2.5f && movAtT0.roughness >= 0.85f &&
                movAtT1.albedo[0] > movAtT1.albedo[1] * 2.5f && movAtT1.roughness >= 0.85f &&
                std::abs(movAtT0.albedo[0] - movAtT1.albedo[0]) < 0.03f,
            "Movable brush blood stain must stay attached after translation and rotation");

    const ProbeResult dynAtT0 = RunProbeEx(r.dev, *r.scene,
        { 3.30f, -3.25f, 1.0f, 0.0f, INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC, 0u, 0.5f, nullptr, nullptr, dynPortal, &T0Dyn });
    const ProbeResult dynAtT1 = RunProbeEx(r.dev, *r.scene,
        { 2.25f, 0.70f, 4.5f, 0.0f, INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC, 0u, 0.5f, nullptr, nullptr, dynPortal, &T1 });
    Require(dynAtT0.albedo[0] > dynAtT0.albedo[1] * 2.5f && dynAtT0.roughness >= 0.85f &&
                dynAtT1.albedo[0] > dynAtT1.albedo[1] * 2.5f && dynAtT1.roughness >= 0.85f &&
                std::abs(dynAtT0.albedo[0] - dynAtT1.albedo[0]) < 0.03f,
            "Decal-receiving dynamic brush blood stain must stay attached after translation and rotation");

    const ProbeResult movVacated = RunProbeEx(r.dev, *r.scene,
        { 0.30f, -3.25f, 1.0f, 0.0f, 0u, movFlags, 0.5f, nullptr, nullptr, movPortal, &T1 });
    Require(std::abs(movVacated.albedo[0] - 0.5f) < 1e-3f,
            "Moved brush must not carry stains at the vacated world coordinates");

    const ProbeResult worldFloor = RunProbeEx(r.dev, *r.scene, { 0.30f, -3.25f, 0.0f, 0.0f, 0u, 0u, 0.5f });
    Require(std::abs(worldFloor.albedo[0] - 0.5f) < 1e-3f,
            "Static floor beneath movable brush must stay completely unstained");

    const uint32_t wrongObjPortal = uint32_t(PORTAL_FLAG_RECEIVE_DECALS) | (18u << 16u);
    const ProbeResult wrongObj = RunProbeEx(r.dev, *r.scene,
        { 2.25f, 0.70f, 4.5f, 0.0f, 0u, movFlags, 0.5f, nullptr, nullptr, wrongObjPortal, &T1 });
    Require(std::abs(wrongObj.albedo[0] - 0.5f) < 1e-3f,
            "Other movable object ID must not share stain tiles");

    const ProbeResult dynMonsterReject = RunProbeEx(r.dev, *r.scene,
        { 2.25f, 0.70f, 4.5f, 0.0f, INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC, 0u, 0.5f, nullptr, nullptr, 0u, &T1 });
    const ProbeResult movableWaterReject = RunProbeEx(r.dev, *r.scene,
        { 2.25f, 0.70f, 4.5f, 0.0f, 0u, movWaterFlags, 0.5f,
          nullptr, nullptr, movPortal, &T1 });
    Require(std::abs(dynMonsterReject.albedo[0] - 0.5f) < 1e-3f &&
                std::abs(movableWaterReject.albedo[0] - 0.5f) < 1e-3f,
            "Non-decal dynamic entities and movable water must still reject stains");
}

void RunScenario16_PermanentWaterContactWetness(SmokeRunner &r)
{
    ClearAndSettle(r);

    QrMediumVolume waterVol = {};
    waterVol.worldFromLocal.matrix[0][0] = 2.0f;
    waterVol.worldFromLocal.matrix[1][1] = 2.0f;
    waterVol.worldFromLocal.matrix[2][2] = 1.0f;
    waterVol.worldFromLocal.matrix[2][3] = -1.0f;
    waterVol.kind = QR_PARTICLE_MEDIUM_WATER;
    const float upZ[3] = { 0.0f, 0.0f, 1.0f };

    auto uploadWater = [&](const QrMediumVolume *vols, uint32_t count, uint64_t version)
    {
        auto cmd = r.dev->createCommandList();
        cmd->open();
        r.stainPass->UpdateWaterWetVolumes(cmd, vols, count, upZ, version);
        cmd->close();
        r.dev->executeCommandList(cmd);
        r.dev->waitForIdle();
    };

    uploadWater(&waterVol, 1u, 1u);

    const auto counters = ReadbackStructBuffer<uint32_t>(r.dev, r.stainPass->GetCountersBuffer(), 16u);
    Require(counters[4] == 0u && counters[5] == 0u && !r.stainPass->DidLastFrameDispatchWork(),
            "Water-contact wetness must not allocate dynamic stain tiles or run decay");

    const float inWaterN[3] = { -1.0f, 0.0f, 0.0f };
    const float outWaterN[3] = { 1.0f, 0.0f, 0.0f };
    const float upFloorN[3] = { 0.0f, 0.0f, 1.0f };

    const ProbeResult submergedWall = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, -0.8f, 0.0f, 0u, 0u, 0.5f, nullptr, inWaterN, 0u, nullptr, true });
    Require(submergedWall.albedo[0] < 0.30f && submergedWall.roughness >= 0.79f,
            "Submerged wall must darken without turning into mirror reflections");

    const ProbeResult thinWallBack = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, -0.8f, 0.0f, 0u, 0u, 0.5f, nullptr, outWaterN, 0u, nullptr, true });
    Require(std::abs(thinWallBack.albedo[0] - 0.5f) < 1e-3f,
            "Dry back face of thin wall must stay completely dry");

    const ProbeResult submergedFloor = RunProbeEx(r.dev, *r.scene,
        { 0.0f, 0.0f, -2.0f, 0.0f, 0u, 0u, 0.5f, nullptr, upFloorN, 0u, nullptr, true });
    Require(std::abs(submergedFloor.albedo[0] - submergedWall.albedo[0]) < 1e-3f,
            "Submerged pool floor must match submerged wall wetness darkening");

    const ProbeResult capillaryBand = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, 0.02f, 0.0f, 0u, 0u, 0.5f, nullptr, inWaterN, 0u, nullptr, true });
    const ProbeResult dryUpperWall = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, 0.35f, 0.0f, 0u, 0u, 0.5f, nullptr, inWaterN, 0u, nullptr, true });
    const ProbeResult dryWalkwayDeck = RunProbeEx(r.dev, *r.scene,
        { 0.0f, 0.0f, 0.02f, 0.0f, 0u, 0u, 0.5f, nullptr, upFloorN, 0u, nullptr, true });
    Require(capillaryBand.albedo[0] < 0.45f && capillaryBand.albedo[0] >= submergedWall.albedo[0] - 1e-3f,
            "Capillary waterline band above water must darken wall smoothly");
    Require(std::abs(dryUpperWall.albedo[0] - 0.5f) < 1e-3f &&
                std::abs(dryWalkwayDeck.albedo[0] - 0.5f) < 1e-3f,
            "Dry upper wall and flat walkway top above water must stay dry");

    QrSurfaceStainInfo waterSplash = {};
    waterSplash.position = { { 2.0f, 0.0f, -0.8f } };
    waterSplash.normal = { { -1.0f, 0.0f, 0.0f } };
    waterSplash.radius = 0.25f;
    waterSplash.kind = QR_SURFACE_STAIN_WATER;
    waterSplash.opacity = 0.0f;
    waterSplash.wetness = 0.90f;
    StepFrame(r, { 0.016f, nullptr, 0u, &waterSplash, 1u });
    const ProbeResult overlap = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, -0.8f, 0.0f, 0u, 0u, 0.5f, nullptr, inWaterN, 0u, nullptr, true });
    Require(std::abs(overlap.albedo[0] - submergedWall.albedo[0]) < 1e-3f,
            "Water splash overlapping submerged wall must not double-darken albedo");

    ClearAndSettle(r);
    uploadWater(nullptr, 0u, 2u);
    const ProbeResult cleared = RunProbeEx(r.dev, *r.scene,
        { 2.0f, 0.0f, -0.8f, 0.0f, 0u, 0u, 0.5f, nullptr, inWaterN, 0u, nullptr, true });
    Require(std::abs(cleared.albedo[0] - 0.5f) < 1e-3f,
            "Clearing medium volumes must restore dry wall albedo immediately");
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        const std::string shaderDir = argc > 1 ? (std::string(argv[1]) + "/") : "Build/";
        const std::string probeDir = argc > 2 ? (std::string(argv[2]) + "/") : "Tests/";
        const std::string probeSpv = probeDir + "SurfaceStainsProbe.comp.spv";

        RtSmokeContext ctx;
        if (!ctx.Init())
        {
            std::cout << "qray_surface_stains_smoke: skipped (RayQuery / AccelerationStructure unavailable)\n";
            return 0;
        }

        nvrhi::IDevice *dev = ctx.nvrhi.GetDevice();
        qray::rhi::RhiFrameContext frameCtx;
        Require(frameCtx.Create(dev, qray::MAX_FRAMES_IN_FLIGHT), "RhiFrameContext::Create");
        qray::rhi::RhiTextureTable texTable;
        Require(texTable.Create(dev, 64u, &frameCtx), "RhiTextureTable::Create");

        SmokeScene scene;
        BuildScene(dev, frameCtx, probeSpv, scene);

        qray::RhiGpuParticlePass partPass;
        qray::RhiGpuParticlePass::CreateInfo pci = {};
        pci.pDevice = dev;
        pci.pFrameContext = &frameCtx;
        pci.pTextureTable = &texTable;
        pci.pShaderFolderPath = shaderDir.c_str();
        pci.maxParticles = 256u;
        Require(partPass.Create(pci), "RhiGpuParticlePass::Create");

        qray::RhiSurfaceStainPass stainPass;
        qray::RhiSurfaceStainPass::CreateInfo sci = {};
        sci.pDevice = dev;
        sci.pFrameContext = &frameCtx;
        sci.pShaderFolderPath = shaderDir.c_str();
        Require(stainPass.Create(sci), "RhiSurfaceStainPass::Create");
        Require(!stainPass.AreFullResourcesAllocated(),
                "RhiSurfaceStainPass must start with placeholder resources");
        Require(stainPass.GetAlbedoTexture() != nullptr &&
                    stainPass.GetAlbedoTexture()->getDesc().width == 1u &&
                    stainPass.GetAlbedoTexture()->getDesc().arraySize == 1u &&
                    stainPass.GetAlbedoTexture()->getDesc().mipLevels == 1u &&
                    stainPass.GetSurfaceTexture() != nullptr &&
                    stainPass.GetSurfaceTexture()->getDesc().width == 1u &&
                    stainPass.GetCountersBuffer() != nullptr &&
                    stainPass.GetHashTableBuffer() != nullptr &&
                    stainPass.GetGpuEventBuffer() != nullptr &&
                    stainPass.GetWaterWetVolumesBuffer() != nullptr &&
                    stainPass.GetTracedDecalsBuffer() != nullptr,
                "RhiSurfaceStainPass placeholders must be valid 1x1x1 textures and non-null buffers");

        uint32_t allocCallbackCount = 0u;
        stainPass.SetOnResourcesAllocated([&]() {
            allocCallbackCount++;
            Require(scene.stainBinding.SetResources(
                        stainPass.GetCountersBuffer(), stainPass.GetHashTableBuffer(),
                        stainPass.GetAlbedoTexture(), stainPass.GetSurfaceTexture(), stainPass.GetSampler(),
                        stainPass.GetWaterWetVolumesBuffer(), stainPass.GetTracedDecalsBuffer()),
                    "Rebind RhiSurfaceStainBinding on lazy allocation");
        });

        SmokeRunner r{ dev, &frameCtx, &texTable, &partPass, &stainPass, &scene, 0u };

        const ProbeResult fb = RunProbe(dev, scene, 0.5f, 0.5f);
        Require(std::abs(fb.albedo[0] - 0.5f) < 1e-3f && std::abs(fb.roughness - 0.8f) < 1e-3f,
                "Fallback stain binding must leave unstained material unchanged");
        Require(scene.stainBinding.SetResources(
                    stainPass.GetCountersBuffer(), stainPass.GetHashTableBuffer(),
                    stainPass.GetAlbedoTexture(), stainPass.GetSurfaceTexture(), stainPass.GetSampler(),
                    stainPass.GetWaterWetVolumesBuffer(), stainPass.GetTracedDecalsBuffer()),
                "SetResources on RhiSurfaceStainBinding");

        {
            auto cmd = dev->createCommandList();
            cmd->open();
            qray::RhiSurfaceStainPass::UpdateInputs idle = {};
            idle.frameIndex = 0u;
            idle.dt = 0.016f;
            Require(stainPass.Update(cmd, idle), "Idle RhiSurfaceStainPass::Update");
            const float upZ[3] = { 0.0f, 0.0f, 1.0f };
            stainPass.UpdateWaterWetVolumes(cmd, nullptr, 0u, upZ, 0u);
            stainPass.UpdateTracedDecals(cmd, nullptr, 0u);
            cmd->close();
            dev->executeCommandList(cmd);
            dev->waitForIdle();
            Require(!stainPass.AreFullResourcesAllocated() && allocCallbackCount == 0u,
                    "Idle updates with zero stains/wet-volumes/decals must stay on placeholders");
        }

        const ProbeResult phProbe = RunProbe(dev, scene, 0.5f, 0.5f);
        Require(std::abs(phProbe.albedo[0] - 0.5f) < 1e-3f && std::abs(phProbe.roughness - 0.8f) < 1e-3f,
                "Placeholder stain binding must leave unstained material unchanged");

        RunScenario1_BloodParticles(r);
        Require(stainPass.AreFullResourcesAllocated() && allocCallbackCount == 1u &&
                    stainPass.GetAlbedoTexture()->getDesc().width == qray::RhiSurfaceStainPass::TILE_RES &&
                    stainPass.GetAlbedoTexture()->getDesc().arraySize == qray::RhiSurfaceStainPass::MAX_TILES &&
                    stainPass.GetAlbedoTexture()->getDesc().mipLevels == qray::RhiSurfaceStainPass::MIP_COUNT,
                "First active stain event must lazily allocate full 1024-tile stain pool and fire callback once");
        RunScenario2_WaterDecay(r);
        RunScenario3_LavaCooling(r);
        RunScenario4_Rejection(r);
        RunScenario5_TileBoundaryMips(r);
        RunScenario6_ClearAndQuietZeroWork(r);
        RunScenario7_LruEviction(r);
        RunScenario8_TranslucentPbrAndSeamDecay(r);
        RunScenario9_LegacyZeroColorFallback(r);
        RunScenario10_BinaryRoughnessAndCoalescence(r);
        RunScenario11_MonotonicDryingAndPooling(r);
        RunScenario12_MatteWetWithoutReflections(r);
        RunScenario12_PureRedBloodAndWallLift(r);
        RunScenario13_SubmergedBloodNoStain(r);
        RunScenario14_ImpactStainKillAndClear(r);
        RunScenario15_MovingBrushStains(r);
        RunScenario16_PermanentWaterContactWetness(r);
        Require(allocCallbackCount == 1u, "Lazy allocation callback must fire only once");

        {
            qray::RhiSurfaceStainPass wetLazy;
            Require(wetLazy.Create(sci), "wetLazy RhiSurfaceStainPass::Create");
            uint32_t wetAllocCalls = 0u;
            wetLazy.SetOnResourcesAllocated([&]() { wetAllocCalls++; });
            Require(!wetLazy.AreFullResourcesAllocated(), "wetLazy must start on placeholders");

            QrMediumVolume waterVol = {};
            waterVol.worldFromLocal.matrix[0][0] = 1.0f;
            waterVol.worldFromLocal.matrix[1][1] = 1.0f;
            waterVol.worldFromLocal.matrix[2][2] = 1.0f;
            waterVol.kind = QR_PARTICLE_MEDIUM_WATER;
            const float upZ[3] = { 0.0f, 0.0f, 1.0f };
            auto cmd = dev->createCommandList();
            cmd->open();
            wetLazy.UpdateWaterWetVolumes(cmd, &waterVol, 1u, upZ, 1u);
            cmd->close();
            dev->executeCommandList(cmd);
            dev->waitForIdle();
            Require(wetLazy.AreFullResourcesAllocated() && wetAllocCalls == 1u,
                    "UpdateWaterWetVolumes with water volume must lazily allocate full stain resources");
            wetLazy.ReleaseTargets();
            Require(!wetLazy.AreFullResourcesAllocated(),
                    "ReleaseTargets must reset fullResourcesAllocated");
        }

        {
            nvrhi::TextureDesc td;
            td.dimension = nvrhi::TextureDimension::Texture2D;
            td.width = 1u;
            td.height = 1u;
            td.mipLevels = 1u;
            td.format = nvrhi::Format::RGBA8_UNORM;
            td.isShaderResource = true;
            td.initialState = nvrhi::ResourceStates::ShaderResource;
            td.keepInitialState = true;
            nvrhi::TextureHandle t0 = dev->createTexture(td);
            nvrhi::TextureHandle t1 = dev->createTexture(td);
            Require(t0 != nullptr && t1 != nullptr, "create dummy textures for batched table test");

            texTable.SetSamplerDesc(0u, nvrhi::SamplerDesc().setAllFilters(true));
            const VkImage img0 = reinterpret_cast<VkImage>(
                static_cast<uintptr_t>(t0->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer));
            const VkImage img1 = reinterpret_cast<VkImage>(
                static_cast<uintptr_t>(t1->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer));
            texTable.SetSlot({ .slot = 62u, .image = img0, .format = VK_FORMAT_R8G8B8A8_UNORM,
                               .width = 1u, .height = 1u, .mipLevels = 1u, .samplerIndex = 0u });
            texTable.SetSlot({ .slot = 63u, .image = img1, .format = VK_FORMAT_R8G8B8A8_UNORM,
                               .width = 1u, .height = 1u, .mipLevels = 1u, .samplerIndex = 0u });
            texTable.FlushPendingWrites();
            texTable.RebuildSamplers();
            texTable.ResetSlot(62u, true);
            texTable.ResetSlot(63u, true);
        }

        stainPass.ReleaseTargets();
        partPass.ReleaseTargets();
        scene.stainBinding = {};
        scene = {};
        frameCtx.WaitForIdle();

        Require(ctx.errors == 0u, "Vulkan validation reported errors during surface stain smoke test");
        std::cout << "qray_surface_stains_smoke: all 17 scenarios passed with 0 validation errors\n";
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::cerr << "qray_surface_stains_smoke failed: " << ex.what() << '\n';
        return 1;
    }
}
