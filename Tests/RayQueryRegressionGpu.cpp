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

#include <qray/qray.h>

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    #include <windows.h>
#else
    #include <X11/Xlib.h>
    #undef None
    #undef Success
    #undef Always
    #undef Bool
    #undef True
    #undef False
    #undef Status
    #undef Convex
    #undef Complex
    #undef TileShape
#endif

#include "RHI/NvrhiContext.h"
#include "RHI/NvrhiRequirements.h"
#include "RHI/RhiDescriptors.h"
#include "RHI/RhiPipeline.h"
#include "RHI/RhiResources.h"
#include "Generated/ShaderCommonC.h"
#include "VertexCollector.h"
#include "VulkanValidationConfig.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

using qray::ShGeometryInstance;
using qray::ShGlobalUniform;
using qray::ShVertex;

struct Float4
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

constexpr uint32_t kSafeIdWall = 0u;
constexpr uint32_t kSafeIdGlassPrimary = 2u;
constexpr uint32_t kSafeIdCutoutFail = 4u;
constexpr uint32_t kSafeIdCutoutPass = 6u;
constexpr uint32_t kSafeIdShadowGlassNm = 16u;
constexpr uint32_t kSafeIdBlockerNm = 18u;
constexpr uint32_t kSafeIdShadowGlassFlat = 20u;
constexpr uint32_t kSafeIdBlockerFlat = 22u;
constexpr uint32_t kSafeIdMultiGlass = 24u;
constexpr uint32_t kSafeIdIgnoreRefractGlass = 26u;
constexpr uint32_t kSafeIdOpaqueBlocker = 28u;
constexpr uint32_t kSafeIdThinGlass = 30u;

struct alignas(16) ProbeParams
{
    uint32_t testId = 0u;
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
    uint32_t pad2 = 0u;
    float rayOriginOrStart[4] = {};
    float rayDirOrEnd[4] = {};
};
static_assert(sizeof(ProbeParams) == 48u, "ProbeParams must match the HLSL layout");

class ProbeGpuContext
{
public:
    std::atomic_uint errors = 0;
    bool rtSupported = false;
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
        app.pApplicationName = "QuakeRay RayQuery regression";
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
                rtSupported = true;
                return true;
            }
        }
        return false;
    }

    ~ProbeGpuContext()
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

    static bool HasRequiredProbeExtensions(const std::vector<VkExtensionProperties> &exts,
                                           const char *const *reqExts, uint32_t count)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            if (!HasExtension(exts, reqExts[i]))
            {
                return false;
            }
        }
        return true;
    }

    static uint32_t FindGraphicsComputeQueueFamily(VkPhysicalDevice physical)
    {
        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qCount, queues.data());
        const VkQueueFlags wanted = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        for (uint32_t family = 0; family < qCount; family++)
        {
            if ((queues[family].queueFlags & wanted) == wanted)
            {
                return family;
            }
        }
        return UINT32_MAX;
    }

    bool TryCreateRtDevice(VkPhysicalDevice physical)
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &extCount, exts.data());

        const char *reqExts[3] = {
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        };
        const qray::NvrhiRequirements reqs = qray::QueryNvrhiRequirements(physical);
        if (!HasRequiredProbeExtensions(exts, reqExts, 3u) || !reqs.IsCriticalSupported())
        {
            return false;
        }

        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR
        };
        VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        accel.pNext = &rayQuery;
        f13.pNext = &accel;
        f12.pNext = &f13;
        VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f12;
        vkGetPhysicalDeviceFeatures2(physical, &f2);
        const uint32_t family = FindGraphicsComputeQueueFamily(physical);
        if (!f12.bufferDeviceAddress || !accel.accelerationStructure || !rayQuery.rayQuery ||
            family == UINT32_MAX)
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
        di.enabledExtensionCount = 3u;
        di.ppEnabledExtensionNames = reqExts;
        if (vkCreateDevice(physical, &di, nullptr, &m_vkDevice) != VK_SUCCESS)
        {
            return false;
        }

        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(m_vkDevice, family, 0, &queue);
        return InitProbeNvrhiContext(physical, queue, family, reqExts, reqs);
    }

    bool InitProbeNvrhiContext(VkPhysicalDevice physical, VkQueue queue, uint32_t family,
                               const char **reqExts, const qray::NvrhiRequirements &reqs)
    {
        qray::NvrhiDeviceInfo info;
        info.instance = m_instance;
        info.physicalDevice = physical;
        info.device = m_vkDevice;
        info.graphicsQueue = queue;
        info.graphicsQueueIndex = family;
        info.instanceExtensions = m_instExts;
        info.instanceExtensionCount = 1;
        info.deviceExtensions = reqExts;
        info.deviceExtensionCount = 3u;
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
        auto *self = static_cast<ProbeGpuContext *>(user);
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
        {
            self->errors++;
        }
        std::cerr << data->pMessage << '\n';
        return VK_FALSE;
    }
};

void Require(bool cond, const std::string &msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

struct ProbeBufferSpec
{
    uint64_t bytes = 0u;
    uint32_t stride = 0u;
    nvrhi::ResourceStates state = nvrhi::ResourceStates::ShaderResource;
    const char *name = "";
    bool uav = false;
    bool accelInput = false;
};

nvrhi::BufferHandle MakeBuffer(nvrhi::IDevice *dev, const ProbeBufferSpec &spec)
{
    nvrhi::BufferDesc d;
    d.byteSize = spec.bytes;
    d.structStride = spec.stride;
    d.canHaveUAVs = spec.uav;
    d.isConstantBuffer = (spec.state == nvrhi::ResourceStates::ConstantBuffer);
    d.isAccelStructBuildInput = spec.accelInput;
    d.keepInitialState = true;
    d.initialState = spec.state;
    d.debugName = spec.name;
    nvrhi::BufferHandle b = dev->createBuffer(d);
    Require(b != nullptr, std::string("create buffer ") + spec.name);
    return b;
}

nvrhi::BindingLayoutHandle MakeLayout(nvrhi::IDevice *dev,
                                      std::initializer_list<nvrhi::BindingLayoutItem> items,
                                      const char *name)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setSamplerOffset(0)
                               .setConstantBufferOffset(0)
                               .setUnorderedAccessViewOffset(0));
    for (const nvrhi::BindingLayoutItem &item : items)
    {
        desc.addItem(item);
    }
    nvrhi::BindingLayoutHandle layout = dev->createBindingLayout(desc);
    Require(layout != nullptr, std::string("create layout ") + name);
    return layout;
}

struct ProbeScene
{
    nvrhi::BufferHandle staticVerts;
    nvrhi::BufferHandle staticIndices;
    nvrhi::BufferHandle dynVerts;
    nvrhi::BufferHandle dynIndices;
    nvrhi::BufferHandle geomInstances;
    nvrhi::BufferHandle matchPrev;

    nvrhi::BufferHandle paramsBuf;
    nvrhi::BufferHandle uniformBuf;
    nvrhi::BufferHandle outBuf;
    nvrhi::rt::AccelStructHandle tlas;
    std::vector<nvrhi::rt::AccelStructHandle> blases;

    nvrhi::BindingLayoutHandle layout0;
    nvrhi::BindingLayoutHandle layout1;
    nvrhi::BindingLayoutHandle layout2;
    nvrhi::BindingLayoutHandle layout3;
    nvrhi::BindingLayoutHandle textureLayout;
    nvrhi::DescriptorTableHandle textureTable;
    nvrhi::TextureHandle whiteTex;
    nvrhi::TextureHandle normalTex;
    nvrhi::SamplerHandle sampler;

    nvrhi::BindingSetHandle set0;
    nvrhi::BindingSetHandle set1;
    nvrhi::BindingSetHandle set2;
    nvrhi::BindingSetHandle set3;
    nvrhi::ComputePipelineHandle pipeline;
};

struct ProbeQuad
{
    float x0;
    float x1;
    float y0;
    float y1;
    float z;
    uint32_t customId;
    uint32_t flags;
    std::array<float, 4> color0;
    std::array<float, 4> color1;
    std::array<float, 4> color2;
    uint32_t mat0A;
    uint32_t mat0B;
    uint32_t mat0C;
    uint32_t mat1A = 0u;
    float roughness = 0.8f;
};

void AddQuad(std::vector<ShVertex> &verts, std::vector<uint32_t> &indices,
             std::vector<ShGeometryInstance> &gis, std::vector<uint32_t> &customIds,
             const ProbeQuad &quad)
{
    const uint32_t vertexStart = uint32_t(verts.size());
    const uint32_t indexStart = uint32_t(indices.size());
    const float px[4] = { quad.x0, quad.x1, quad.x1, quad.x0 };
    const float py[4] = { quad.y0, quad.y0, quad.y1, quad.y1 };
    const float uv[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        ShVertex v = {};
        v.posX = px[i];
        v.posY = py[i];
        v.posZ = quad.z;
        v.packedNormal = qray::PackOctNormalSnorm16(0.0f, 0.0f, 1.0f);
        v.texCoordU = uv[i][0];
        v.texCoordV = uv[i][1];
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = 1u;
        verts.push_back(v);
    }
    const uint32_t localIdx[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    for (uint32_t idx : localIdx)
    {
        indices.push_back(idx);
    }

    ShGeometryInstance gi = {};
    gi.model[0] = gi.model[5] = gi.model[10] = gi.model[15] = 1.0f;
    gi.prevModel[0] = gi.prevModel[5] = gi.prevModel[10] = gi.prevModel[15] = 1.0f;
    std::copy(quad.color0.begin(), quad.color0.end(), gi.materialColors[0]);
    std::copy(quad.color1.begin(), quad.color1.end(), gi.materialColors[1]);
    std::copy(quad.color2.begin(), quad.color2.end(), gi.materialColors[2]);
    gi.materials0A = quad.mat0A;
    gi.materials0B = quad.mat0B;
    gi.materials0C = quad.mat0C;
    gi.materials1A = quad.mat1A;
    gi.materials1B = 0u;
    gi.portalIndex = 0u;
    gi.materials2A = 0u;
    gi.materials2B = 0u;
    gi.clusterOverride = 0u;
    gi.flags = quad.flags;
    gi.baseVertexIndex = vertexStart;
    gi.baseIndexIndex = indexStart;
    gi.prevBaseVertexIndex = UINT32_MAX;
    gi.prevBaseIndexIndex = UINT32_MAX;
    gi.vertexCount = 4u;
    gi.indexCount = 6u;
    gi.defaultRoughness = quad.roughness;
    gi.defaultMetallicity = 0.0f;
    gi.defaultEmission = 0.0f;
    gi.subsurfacePacked = 0u;
    gis.push_back(gi);
    customIds.push_back(quad.customId);
}

std::array<Float4, 4> RunProbe(nvrhi::IDevice *dev, const ProbeScene &s,
                               const ProbeParams &params, const ShGlobalUniform &gu)
{
    nvrhi::CommandListHandle cmd = dev->createCommandList();
    Require(cmd != nullptr, "create probe command list");
    cmd->open();
    cmd->writeBuffer(s.paramsBuf, &params, sizeof(params));
    cmd->writeBuffer(s.uniformBuf, &gu, sizeof(gu));

    nvrhi::ComputeState state;
    state.pipeline = s.pipeline;
    state.addBindingSet(s.set0);
    state.addBindingSet(s.set1);
    state.addBindingSet(s.set2);
    state.addBindingSet(s.set3);
    state.addBindingSet(s.textureTable);
    cmd->setComputeState(state);
    cmd->dispatch(1u, 1u, 1u);

    const uint64_t bytes = sizeof(Float4) * 4u;
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = bytes;
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stageDesc.debugName = "probeOutStaging";
    nvrhi::BufferHandle stage = dev->createBuffer(stageDesc);
    Require(stage != nullptr, "create probe readback staging buffer");
    cmd->copyBuffer(stage, 0u, s.outBuf, 0u, bytes);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *mapped = static_cast<const Float4 *>(dev->mapBuffer(stage, nvrhi::CpuAccessMode::Read));
    Require(mapped != nullptr, "map probe readback buffer");
    std::array<Float4, 4> out = {};
    for (int i = 0; i < 4; i++)
    {
        out[i] = mapped[i];
    }
    dev->unmapBuffer(stage);
    return out;
}

bool IsProbeObjectOpaque(uint32_t index)
{
    return index == 0u || index == 5u || index == 7u || index == 11u;
}

nvrhi::rt::GeometryDesc MakeProbeGeometryDesc(const nvrhi::BufferHandle &staticVerts,
                                              const nvrhi::BufferHandle &staticIndices,
                                              const ShGeometryInstance &gi,
                                              bool opaque)
{
    nvrhi::rt::GeometryDesc geomDesc;
    geomDesc.geometryType = nvrhi::rt::GeometryType::Triangles;
    geomDesc.flags = opaque ? nvrhi::rt::GeometryFlags::Opaque
                            : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation;
    geomDesc.geometryData.triangles
        .setVertexBuffer(staticVerts)
        .setVertexOffset(uint64_t(gi.baseVertexIndex) * sizeof(ShVertex))
        .setVertexStride(sizeof(ShVertex))
        .setVertexCount(4u)
        .setVertexFormat(nvrhi::Format::RGB32_FLOAT)
        .setIndexBuffer(staticIndices)
        .setIndexOffset(uint64_t(gi.baseIndexIndex) * sizeof(uint32_t))
        .setIndexCount(6u)
        .setIndexFormat(nvrhi::Format::R32_UINT);
    return geomDesc;
}

void DefineProbeGeometry(std::vector<ShVertex> &verts, std::vector<uint32_t> &indices,
                         std::vector<ShGeometryInstance> &gis, std::vector<uint32_t> &customIds)
{
    const std::array<float, 4> white = { 1.0f, 1.0f, 1.0f, 1.0f };
    const std::array<float, 4> noGlass = { 0.0f, 0.0f, 0.0f, 0.0f };
    const std::array<float, 4> glassTint = { 0.5f, 0.5f, 0.5f, 0.0f };
    const std::array<float, 4> glassIor = { 1.5f, 0.0f, 0.0f, 0.0f };
    const std::array<float, 4> thickNm = { 1.5f, 1.0f, 0.0f, 0.0f };
    const std::array<float, 4> thickFlat = { 1.5f, 1.0f, 0.0f, 0.0f };
    const std::array<float, 4> thickMulti = { 1.5f, 0.5f, 0.0f, 0.0f };
    const std::array<float, 4> cutoutFail = { 0.2f, 0.2f, 0.2f, 0.2f };
    const std::array<float, 4> cutoutPass = { 0.2f, 0.2f, 0.2f, 1.0f };

    // 0: opaque back wall behind all primary/ray probes.
    AddQuad(verts, indices, gis, customIds,
            { -20.0f, 36.0f, -10.0f, 10.0f, -2.0f, kSafeIdWall, 0u, white, noGlass, glassIor, 0u, 0u, 0u });
    // 1: plain glass pane for primary/secondary glassBlur pass-through tests.
    AddQuad(verts, indices, gis, customIds,
            { -6.0f, -4.0f, -2.0f, 2.0f, 0.0f, kSafeIdGlassPrimary, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, glassIor, 0u, 0u, 0u, 0u, 0.05f });
    // 2: untextured cutout that must reject (materialColors[0].a = 0.2).
    AddQuad(verts, indices, gis, customIds,
            { -2.0f, 0.0f, -2.0f, 2.0f, 0.0f, kSafeIdCutoutFail, 0u, cutoutFail, noGlass, glassIor, 0u, 0u, 0u });
    // 3: untextured cutout that passes (materialColors[0].a = 1.0).
    AddQuad(verts, indices, gis, customIds,
            { 0.0f, 2.0f, -2.0f, 2.0f, 0.0f, kSafeIdCutoutPass, 0u, cutoutPass, noGlass, glassIor, 0u, 0u, 0u });
    // 4: thick normal-mapped glass pane for shadow refraction bending.
    AddQuad(verts, indices, gis, customIds,
            { 4.5f, 7.5f, -3.0f, 3.0f, 3.0f, kSafeIdShadowGlassNm, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, thickNm, 0u, 0u, 1u, 0u, 0.05f });
    // 5: small opaque blocker (ForceOpaque) on the normal-mapped refracted shadow path.
    AddQuad(verts, indices, gis, customIds,
            { 5.92f, 5.94f, -1.0f, 1.0f, 0.5f, kSafeIdBlockerNm, 0u, white, noGlass, glassIor, 0u, 0u, 0u });
    // 6: flat thick glass pane for the control shadow ray.
    AddQuad(verts, indices, gis, customIds,
            { 9.5f, 12.5f, -3.0f, 3.0f, 3.0f, kSafeIdShadowGlassFlat, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, thickFlat, 0u, 0u, 0u, 0u, 0.05f });
    // 7: opaque blocker (ForceOpaque) at the same off-axis offset for the flat glass control ray.
    AddQuad(verts, indices, gis, customIds,
            { 10.92f, 10.94f, -1.0f, 1.0f, 0.5f, kSafeIdBlockerFlat, 0u, white, noGlass, glassIor, 0u, 0u, 0u });
    // 8 + 9: two stacked thick glass panes for multi-segment shadow transmission.
    AddQuad(verts, indices, gis, customIds,
            { 14.5f, 17.5f, -3.0f, 3.0f, 3.0f, kSafeIdMultiGlass, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, thickMulti, 0u, 0u, 0u, 0u, 0.05f });
    AddQuad(verts, indices, gis, customIds,
            { 14.5f, 17.5f, -3.0f, 3.0f, 1.5f, kSafeIdMultiGlass, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, thickMulti, 0u, 0u, 0u, 0u, 0.05f });
    // 10: glass pane with IGNORE_REFRACT_AFTER (always commits on primary and blocks shadows).
    AddQuad(verts, indices, gis, customIds,
            { 19.5f, 22.5f, -3.0f, 3.0f, 1.0f, kSafeIdIgnoreRefractGlass,
              GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_IGNORE_REFRACT_AFTER,
              white, glassTint, glassIor, 0u, 0u, 0u, 0u, 0.05f });
    // 11: ForceOpaque blocker for lightweight traceInlineShadowRay early-out check.
    AddQuad(verts, indices, gis, customIds,
            { 24.5f, 27.5f, -3.0f, 3.0f, 1.0f, kSafeIdOpaqueBlocker, 0u, white, noGlass, glassIor, 0u, 0u, 0u });
    // 12: thin tinted glass pane for lightweight traceInlineShadowRay transmission check.
    AddQuad(verts, indices, gis, customIds,
            { 29.5f, 32.5f, -3.0f, 3.0f, 1.0f, kSafeIdThinGlass, GEOM_INST_FLAG_MEDIA_TYPE_GLASS,
              white, glassTint, glassIor, 0u, 0u, 0u, 0u, 0.05f });
}

void BuildProbeAccelStructs(nvrhi::IDevice *dev,
                            nvrhi::CommandListHandle &cmd,
                            const std::vector<ShGeometryInstance> &gis,
                            const std::vector<uint32_t> &customIds,
                            ProbeScene &s)
{
    s.blases.resize(gis.size());
    std::vector<nvrhi::rt::InstanceDesc> instances(gis.size());
    for (uint32_t i = 0; i < uint32_t(gis.size()); i++)
    {
        const bool opaque = IsProbeObjectOpaque(i);
        nvrhi::rt::GeometryDesc geomDesc = MakeProbeGeometryDesc(
            s.staticVerts, s.staticIndices, gis[i], opaque);
        nvrhi::rt::AccelStructDesc blasDesc;
        blasDesc.isTopLevel = false;
        blasDesc.bottomLevelGeometries = { geomDesc };
        s.blases[i] = dev->createAccelStruct(blasDesc);
        Require(s.blases[i] != nullptr, "create probe BLAS");

        nvrhi::rt::InstanceDesc inst;
        std::memcpy(inst.transform, nvrhi::rt::c_IdentityTransform, sizeof(inst.transform));
        inst.setInstanceID(customIds[i]);
        inst.setInstanceMask(0xFFu);
        inst.setFlags(opaque ? nvrhi::rt::InstanceFlags::ForceOpaque
                             : nvrhi::rt::InstanceFlags::ForceNonOpaque);
        inst.setBLAS(s.blases[i]);
        instances[i] = inst;
    }

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.isTopLevel = true;
    tlasDesc.topLevelMaxInstances = uint32_t(instances.size());
    s.tlas = dev->createAccelStruct(tlasDesc);
    Require(s.tlas != nullptr, "create probe TLAS");

    for (uint32_t i = 0; i < uint32_t(gis.size()); i++)
    {
        const nvrhi::rt::GeometryDesc geomDesc = MakeProbeGeometryDesc(
            s.staticVerts, s.staticIndices, gis[i], IsProbeObjectOpaque(i));
        cmd->buildBottomLevelAccelStruct(s.blases[i], &geomDesc, 1u);
    }
    cmd->buildTopLevelAccelStruct(s.tlas, instances.data(), uint32_t(instances.size()));
}

void CreateProbeBindings(nvrhi::IDevice *dev, ProbeScene &s)
{
    s.layout0 = MakeLayout(dev,
                           { nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
                             nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1) },
                           "probeLayout0");
    s.layout1 = MakeLayout(dev, { nvrhi::BindingLayoutItem::ConstantBuffer(0) }, "probeLayout1");
    s.layout2 = MakeLayout(dev, { nvrhi::BindingLayoutItem::ConstantBuffer(0) }, "probeLayout2");
    s.layout3 = MakeLayout(dev,
                           { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6),
                             nvrhi::BindingLayoutItem::StructuredBuffer_SRV(7) },
                           "probeLayout3");
    s.textureLayout = qray::rhi::createTextureTableLayout(dev, 4u, "probeTextureLayout");
    Require(s.textureLayout != nullptr, "create probe texture table layout");
    s.textureTable = qray::rhi::createTextureTable(dev, s.textureLayout, "probeTextureTable");
    Require(s.textureTable != nullptr, "create probe texture table");

    nvrhi::SamplerDesc samplerDesc;
    samplerDesc.minFilter = true;
    samplerDesc.magFilter = true;
    samplerDesc.mipFilter = false;
    samplerDesc.addressU = nvrhi::SamplerAddressMode::Clamp;
    samplerDesc.addressV = nvrhi::SamplerAddressMode::Clamp;
    s.sampler = qray::rhi::createSampler(dev, samplerDesc, "probeSampler");
    Require(s.sampler != nullptr, "create probe sampler");
    Require(qray::rhi::setTexture(dev, s.textureTable, 0u, s.whiteTex), "set probe white texture");
    Require(qray::rhi::setSampler(dev, s.textureTable, 0u, s.sampler), "set probe white sampler");
    Require(qray::rhi::setTexture(dev, s.textureTable, 1u, s.normalTex), "set probe normal texture");
    Require(qray::rhi::setSampler(dev, s.textureTable, 1u, s.sampler), "set probe normal sampler");

    nvrhi::BindingSetDesc set0Desc;
    set0Desc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, s.tlas));
    set0Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, s.outBuf));
    s.set0 = dev->createBindingSet(set0Desc, s.layout0);
    Require(s.set0 != nullptr, "create probe set 0");

    nvrhi::BindingSetDesc set1Desc;
    set1Desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, s.paramsBuf));
    s.set1 = dev->createBindingSet(set1Desc, s.layout1);
    Require(s.set1 != nullptr, "create probe set 1");

    nvrhi::BindingSetDesc set2Desc;
    set2Desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, s.uniformBuf));
    s.set2 = dev->createBindingSet(set2Desc, s.layout2);
    Require(s.set2 != nullptr, "create probe set 2");

    nvrhi::BindingSetDesc set3Desc;
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, s.staticVerts));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, s.dynVerts));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, s.staticIndices));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, s.dynIndices));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, s.geomInstances));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, s.matchPrev));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, s.dynVerts));
    set3Desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(7, s.dynIndices));
    s.set3 = dev->createBindingSet(set3Desc, s.layout3);
    Require(s.set3 != nullptr, "create probe set 3");
}

void CreateProbePipeline(nvrhi::IDevice *dev, const std::string &probeSpvPath, ProbeScene &s)
{
    nvrhi::ShaderHandle shader = qray::rhi::loadShader(
        dev, probeSpvPath, nvrhi::ShaderType::Compute, "RayQueryRegressionProbe");
    Require(shader != nullptr, "load RayQueryRegressionProbe shader: " + probeSpvPath);
    nvrhi::ComputePipelineDesc pipelineDesc;
    pipelineDesc.CS = shader;
    pipelineDesc.bindingLayouts.push_back(s.layout0);
    pipelineDesc.bindingLayouts.push_back(s.layout1);
    pipelineDesc.bindingLayouts.push_back(s.layout2);
    pipelineDesc.bindingLayouts.push_back(s.layout3);
    pipelineDesc.bindingLayouts.push_back(s.textureLayout);
    s.pipeline = qray::rhi::createComputePipeline(dev, pipelineDesc, "RayQueryRegressionProbe");
    Require(s.pipeline != nullptr, "create RayQueryRegressionProbe pipeline");
}

void CreateProbeScene(nvrhi::IDevice *dev, const std::string &probeSpvPath, ProbeScene &s)
{
    std::vector<ShVertex> verts;
    std::vector<uint32_t> indices;
    std::vector<ShGeometryInstance> gis;
    std::vector<uint32_t> customIds;
    DefineProbeGeometry(verts, indices, gis, customIds);

    const uint64_t vertsBytes = uint64_t(verts.size()) * sizeof(ShVertex);
    const uint64_t idxBytes = uint64_t(indices.size()) * sizeof(uint32_t);
    s.staticVerts = MakeBuffer(dev, { vertsBytes, sizeof(ShVertex),
                                      nvrhi::ResourceStates::ShaderResource, "probeStaticVerts",
                                      false, true });
    s.staticIndices = MakeBuffer(dev, { idxBytes, sizeof(uint32_t),
                                        nvrhi::ResourceStates::ShaderResource, "probeStaticIndices",
                                        false, true });
    s.dynVerts = MakeBuffer(dev, { sizeof(ShVertex), sizeof(ShVertex),
                                   nvrhi::ResourceStates::ShaderResource, "probeDynVerts" });
    s.dynIndices = MakeBuffer(dev, { sizeof(uint32_t), sizeof(uint32_t),
                                     nvrhi::ResourceStates::ShaderResource, "probeDynIndices" });
    s.geomInstances = MakeBuffer(dev, { uint64_t(gis.size()) * sizeof(ShGeometryInstance),
                                        sizeof(ShGeometryInstance),
                                        nvrhi::ResourceStates::ShaderResource, "probeGeomInstances" });
    s.matchPrev = MakeBuffer(dev, { uint64_t(gis.size()) * sizeof(int32_t), sizeof(int32_t),
                                    nvrhi::ResourceStates::ShaderResource, "probeMatchPrev" });

    s.paramsBuf = MakeBuffer(dev, { sizeof(ProbeParams), sizeof(ProbeParams),
                                    nvrhi::ResourceStates::ConstantBuffer, "probeParams" });
    s.uniformBuf = MakeBuffer(dev, { sizeof(ShGlobalUniform), 0u,
                                     nvrhi::ResourceStates::ConstantBuffer, "probeUniform" });
    s.outBuf = MakeBuffer(dev, { sizeof(Float4) * 4u, sizeof(Float4),
                                 nvrhi::ResourceStates::UnorderedAccess, "probeOut", true });

    ShGlobalUniform gu = {};
    gu.rayLength = 100.0f;
    gu.sceneUnitsPerHostUnit = 1.0f;
    gu.indexOfRefractionGlass = 1.5f;
    gu.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    gu.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    gu.renderWidth = 64.0f;
    gu.renderHeight = 64.0f;
    gu.reflectRefractMaxDepth = 2u;
    gu.glassBlur = 1u;
    gu.sceneFeatureParams[0] = SCENE_FEATURE_HAS_GLASS | SCENE_FEATURE_HAS_ALPHA_TESTED;
    gu.worldUpVector[1] = 1.0f;
    gu.instanceGeomInfoOffsetPrev[0] = 0;
    for (uint32_t i = 0; i < uint32_t(gis.size()) && i < 64u; i++)
    {
        gu.instanceGeomInfoOffset[i] = int32_t(i);
        gu.instanceGeomCount[i] = 1;
    }

    nvrhi::TextureDesc whiteDesc;
    whiteDesc.dimension = nvrhi::TextureDimension::Texture2D;
    whiteDesc.width = 1u;
    whiteDesc.height = 1u;
    whiteDesc.format = nvrhi::Format::RGBA8_UNORM;
    whiteDesc.isShaderResource = true;
    whiteDesc.keepInitialState = true;
    whiteDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    s.whiteTex = dev->createTexture(whiteDesc);
    Require(s.whiteTex != nullptr, "create white texture");
    nvrhi::TextureDesc normalDesc = whiteDesc;
    s.normalTex = dev->createTexture(normalDesc);
    Require(s.normalTex != nullptr, "create normal texture");

    const uint8_t whitePixel[4] = { 255u, 255u, 255u, 255u };
    const uint8_t normalPixel[4] = { 140u, 128u, 255u, 255u };
    nvrhi::CommandListHandle cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(s.staticVerts, verts.data(), vertsBytes);
    cmd->writeBuffer(s.staticIndices, indices.data(), idxBytes);
    cmd->writeBuffer(s.geomInstances, gis.data(), uint64_t(gis.size()) * sizeof(ShGeometryInstance));
    cmd->writeBuffer(s.uniformBuf, &gu, sizeof(gu));
    cmd->writeTexture(s.whiteTex, 0u, 0u, whitePixel, 4u);
    cmd->writeTexture(s.normalTex, 0u, 0u, normalPixel, 4u);
    BuildProbeAccelStructs(dev, cmd, gis, customIds, s);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    CreateProbeBindings(dev, s);
    CreateProbePipeline(dev, probeSpvPath, s);
}

ShGlobalUniform MakeProbeBaseUniform()
{
    ShGlobalUniform baseUniform = {};
    baseUniform.rayLength = 100.0f;
    baseUniform.sceneUnitsPerHostUnit = 1.0f;
    baseUniform.indexOfRefractionGlass = 1.5f;
    baseUniform.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    baseUniform.rayCullMaskWorld_Shadow = INSTANCE_MASK_WORLD_0;
    baseUniform.renderWidth = 64.0f;
    baseUniform.renderHeight = 64.0f;
    baseUniform.reflectRefractMaxDepth = 2u;
    baseUniform.sceneFeatureParams[0] = SCENE_FEATURE_HAS_GLASS | SCENE_FEATURE_HAS_ALPHA_TESTED;
    baseUniform.worldUpVector[1] = 1.0f;
    baseUniform.instanceGeomInfoOffsetPrev[0] = 0;
    for (uint32_t i = 0; i < 64u; i++)
    {
        baseUniform.instanceGeomInfoOffset[i] = int32_t(i);
        baseUniform.instanceGeomCount[i] = 1;
    }
    return baseUniform;
}

void RunGlassBlurProbes(nvrhi::IDevice *dev, const ProbeScene &scene, const ShGlobalUniform &baseUniform)
{
    ProbeParams params = {};
    params.testId = 0u;
    params.rayOriginOrStart[0] = -5.0f;
    params.rayOriginOrStart[2] = 5.0f;
    params.rayDirOrEnd[2] = -1.0f;

    ShGlobalUniform gu = baseUniform;
    gu.glassBlur = 1u;
    const std::array<Float4, 4> blurOn = RunProbe(dev, scene, params, gu);
    std::printf("Probe glassBlur=1: even=(id %.0f z %.1f dist %.3f) odd=(id %.0f z %.1f dist %.3f) sec=(id %.0f)\n",
                blurOn[0].x, blurOn[0].y, blurOn[0].z, blurOn[1].x, blurOn[1].y, blurOn[1].z, blurOn[2].x);
    Require(blurOn[0].x == float(kSafeIdGlassPrimary), "glassBlur=1 even primary pixel commits glass hit");
    Require(blurOn[0].y == 1.0f, "glassBlur=1 even primary records glassFilter.z");
    Require(std::fabs(blurOn[0].z - 5.0f) < 0.05f, "glassBlur=1 even primary records glassDistance");
    Require(blurOn[1].x == float(kSafeIdWall), "glassBlur=1 odd primary pixel passes through glass to wall");
    Require(blurOn[1].y == 1.0f, "glassBlur=1 odd primary still records nearest glass metadata");
    Require(std::fabs(blurOn[1].z - 5.0f) < 0.05f, "glassBlur=1 odd primary records glassDistance");
    Require(blurOn[2].x == float(kSafeIdWall), "glassBlur=1 secondary ray ignores glass pass-through");

    gu.glassBlur = 0u;
    const std::array<Float4, 4> blurOff = RunProbe(dev, scene, params, gu);
    std::printf("Probe glassBlur=0: even=(id %.0f z %.1f) odd=(id %.0f z %.1f) sec=(id %.0f)\n",
                blurOff[0].x, blurOff[0].y, blurOff[1].x, blurOff[1].y, blurOff[2].x);
    Require(blurOff[0].x == float(kSafeIdGlassPrimary) && blurOff[1].x == float(kSafeIdGlassPrimary),
            "glassBlur=0 primary rays hit glass");
    Require(blurOff[0].y == 0.0f && blurOff[1].y == 0.0f, "glassBlur=0 leaves shader glass metadata unset");
    Require(blurOff[2].x == float(kSafeIdGlassPrimary), "glassBlur=0 secondary ray hits glass");
}

void RunCutoutProbes(nvrhi::IDevice *dev, const ProbeScene &scene, const ShGlobalUniform &baseUniform)
{
    ProbeParams params = {};
    params.testId = 1u;
    params.rayOriginOrStart[0] = -1.0f;
    params.rayOriginOrStart[2] = 5.0f;
    params.rayDirOrEnd[2] = -1.0f;
    const std::array<Float4, 4> cutFail = RunProbe(dev, scene, params, baseUniform);
    params.rayOriginOrStart[0] = 1.0f;
    const std::array<Float4, 4> cutPass = RunProbe(dev, scene, params, baseUniform);
    std::printf("Probe cutout(no texture): a=0.2 id=%.0f | a=1.0 id=%.0f\n", cutFail[0].x, cutPass[0].x);
    Require(cutFail[0].x == float(kSafeIdWall),
            "MATERIAL_NO_TEXTURE cutout with materialColors[0].a < 0.5 must reject the hit");
    Require(cutPass[0].x == float(kSafeIdCutoutPass),
            "MATERIAL_NO_TEXTURE cutout with materialColors[0].a = 1.0 must accept the hit");
}

void RunIgnoreRefractAndShadowProbes(nvrhi::IDevice *dev, const ProbeScene &scene,
                                     const ShGlobalUniform &baseUniform)
{
    ShGlobalUniform guBlur = baseUniform;
    guBlur.glassBlur = 1u;
    ProbeParams prim = {};
    prim.testId = 0u;
    prim.rayOriginOrStart[0] = 21.0f;
    prim.rayOriginOrStart[2] = 5.0f;
    prim.rayDirOrEnd[2] = -1.0f;
    const std::array<Float4, 4> ignorePrim = RunProbe(dev, scene, prim, guBlur);

    ProbeParams shadow = {};
    shadow.rayOriginOrStart[0] = 21.0f;
    shadow.rayOriginOrStart[2] = 4.0f;
    shadow.rayDirOrEnd[0] = 21.0f;
    shadow.testId = 2u;
    const std::array<Float4, 4> ignoreFull = RunProbe(dev, scene, shadow, baseUniform);
    shadow.testId = 4u;
    const std::array<Float4, 4> ignoreLight = RunProbe(dev, scene, shadow, baseUniform);

    shadow.rayOriginOrStart[0] = 26.0f;
    shadow.rayDirOrEnd[0] = 26.0f;
    const std::array<Float4, 4> opaqueLight = RunProbe(dev, scene, shadow, baseUniform);

    shadow.rayOriginOrStart[0] = 31.0f;
    shadow.rayDirOrEnd[0] = 31.0f;
    const std::array<Float4, 4> thinLight = RunProbe(dev, scene, shadow, baseUniform);

    std::printf("Probe ignoreRefract+lightShadow: oddId=%.0f full=%.3f light=%.3f opaque=%.3f thin=%.3f\n",
                ignorePrim[1].x, ignoreFull[0].x, ignoreLight[0].x, opaqueLight[0].x, thinLight[0].x);
    Require(ignorePrim[1].x == float(kSafeIdIgnoreRefractGlass),
            "IGNORE_REFRACT_AFTER glass commits on odd primary pixel even when glassBlur=1");
    Require(ignoreFull[0].x < 0.01f && ignoreLight[0].x < 0.01f,
            "IGNORE_REFRACT_AFTER glass blocks both full and lightweight inline shadow rays");
    Require(opaqueLight[0].x < 0.01f,
            "ForceOpaque blocker terminates lightweight inline shadow ray");
    Require(thinLight[0].x > 0.45f && thinLight[0].x < 0.55f,
            "thin tinted glass transmits light in lightweight inline shadow ray");
}

void RunThickGlassShadowProbes(nvrhi::IDevice *dev, const ProbeScene &scene,
                               const ShGlobalUniform &baseUniform)
{
    ProbeParams texParams = {};
    texParams.testId = 3u;
    const std::array<Float4, 4> texProbe = RunProbe(dev, scene, texParams, baseUniform);
    std::printf("Probe texture table: normal=(%.3f,%.3f,%.3f,%.3f) white=(%.3f,%.3f,%.3f,%.3f)\n",
                texProbe[0].x, texProbe[0].y, texProbe[0].z, texProbe[0].w,
                texProbe[1].x, texProbe[1].y, texProbe[1].z, texProbe[1].w);
    Require(std::fabs(texProbe[0].x - 140.0f / 255.0f) < 0.01f &&
                std::fabs(texProbe[0].z - 1.0f) < 0.01f,
            "probe texture table binds the normal-map texture at slot 1");
    Require(texProbe[1].x > 0.99f && texProbe[1].y > 0.99f && texProbe[1].z > 0.99f,
            "probe texture table binds the white fallback texture at slot 0");

    ProbeParams params = {};
    params.testId = 2u;
    params.rayOriginOrStart[0] = 6.0f;
    params.rayOriginOrStart[2] = 4.0f;
    params.rayDirOrEnd[0] = 6.0f;
    const std::array<Float4, 4> normalMapped = RunProbe(dev, scene, params, baseUniform);

    ProbeParams noBlockerParams = params;
    noBlockerParams.rayDirOrEnd[2] = 0.8f;
    const std::array<Float4, 4> normalMappedNoBlocker = RunProbe(dev, scene, noBlockerParams, baseUniform);

    params.rayOriginOrStart[0] = 11.0f;
    params.rayDirOrEnd[0] = 11.0f;
    const std::array<Float4, 4> flatControl = RunProbe(dev, scene, params, baseUniform);

    params.rayOriginOrStart[0] = 16.0f;
    params.rayOriginOrStart[2] = 4.5f;
    params.rayDirOrEnd[0] = 16.0f;
    const std::array<Float4, 4> multiPane = RunProbe(dev, scene, params, baseUniform);

    std::printf("Probe thick glass shadow: normalMapped=(%.3f) noBlocker=%.3f flatControl=(%.3f) multiPane=%.3f\n",
                normalMapped[0].x, normalMappedNoBlocker[0].x, flatControl[0].x, multiPane[0].x);
    Require(normalMappedNoBlocker[0].x > 0.45f && normalMappedNoBlocker[0].x < 0.55f,
            "unobstructed thick normal-mapped glass transmits tinted shadow light");
    Require(normalMapped[0].x < 0.01f,
            "thick normal-mapped glass shadow refraction bends into the ForceOpaque off-axis blocker");
    Require(flatControl[0].x > 0.45f && flatControl[0].x < 0.55f,
            "flat thick glass control shadow ray misses the off-axis blocker and transmits tint");
    Require(std::fabs(multiPane[0].x - 0.25f) < 0.05f,
            "two stacked thick glass panes accumulate transmission across shadow segments");
}

void RunShaderParityProbes(nvrhi::IDevice *dev, const std::string &probeSpvPath)
{
    ProbeScene scene;
    CreateProbeScene(dev, probeSpvPath, scene);
    const ShGlobalUniform baseUniform = MakeProbeBaseUniform();
    RunGlassBlurProbes(dev, scene, baseUniform);
    RunCutoutProbes(dev, scene, baseUniform);
    RunIgnoreRefractAndShadowProbes(dev, scene, baseUniform);
    RunThickGlassShadowProbes(dev, scene, baseUniform);
}

// ---------------------------------------------------------------------------
// Dynamic framebufQ2ParticleLayer clearing probe (public API)
// ---------------------------------------------------------------------------

constexpr uint32_t kE2eWidth = 640u;
constexpr uint32_t kE2eHeight = 360u;

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

void E2eOpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *data = nullptr;
    *size = 0u;
    *fileHandle = nullptr;
    if (path == nullptr)
    {
        return;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        return;
    }
    const std::streamsize length = file.tellg();
    if (length <= 0)
    {
        return;
    }
    auto *blob = new FileBlob();
    blob->bytes.resize(size_t(length));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(blob->bytes.data()), length);
    if (!file)
    {
        delete blob;
        return;
    }
    *data = blob->bytes.data();
    *size = uint32_t(blob->bytes.size());
    *fileHandle = blob;
}

void E2eCloseFile(void *fileHandle, void *)
{
    delete static_cast<FileBlob *>(fileHandle);
}

struct E2eWindow
{
#ifdef _WIN32
    HWND handle = nullptr;
#else
    Display *display = nullptr;
    ::Window handle = 0;
#endif

    ~E2eWindow()
    {
#ifdef _WIN32
        if (handle != nullptr)
        {
            DestroyWindow(handle);
        }
#else
        if (display != nullptr)
        {
            if (handle != 0)
            {
                XDestroyWindow(display, handle);
            }
            XCloseDisplay(display);
        }
#endif
    }

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayRayQueryRegression";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay RayQuery regression",
                                 WS_OVERLAPPEDWINDOW, 0, 0, int(kE2eWidth), int(kE2eHeight),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        return handle != nullptr;
#else
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            return false;
        }
        XSetWindowAttributes attrs = {};
        attrs.override_redirect = 1;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000,
                               kE2eWidth, kE2eHeight, 0, CopyFromParent, InputOutput,
                               CopyFromParent, CWOverrideRedirect, &attrs);
        if (handle == 0)
        {
            return false;
        }
        XMapWindow(display, handle);
        XSync(display, 0);
        return true;
#endif
    }
};

struct E2eImage
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<float> rgba;
};

struct E2eRoiStats
{
    double meanLum = 0.0;
    uint32_t nonFiniteCount = 0u;
};

E2eRoiStats AnalyzeE2eRoi(const E2eImage &img, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    E2eRoiStats out;
    const uint32_t ex0 = std::min(x0, img.width);
    const uint32_t ey0 = std::min(y0, img.height);
    const uint32_t ex1 = std::min(x1, img.width);
    const uint32_t ey1 = std::min(y1, img.height);
    double sum = 0.0;
    uint64_t count = 0u;
    for (uint32_t y = ey0; y < ey1; y++)
    {
        for (uint32_t x = ex0; x < ex1; x++)
        {
            const size_t idx = (size_t(y) * img.width + x) * 4u;
            const float r = img.rgba[idx + 0u];
            const float g = img.rgba[idx + 1u];
            const float b = img.rgba[idx + 2u];
            const float a = img.rgba[idx + 3u];
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(a))
            {
                out.nonFiniteCount++;
                continue;
            }
            sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            count++;
        }
    }
    if (count > 0u)
    {
        out.meanLum = sum / double(count);
    }
    return out;
}

void LookAtRhZUp(const float eye[3], const float target[3], float outView[16])
{
    const float fx = target[0] - eye[0];
    const float fy = target[1] - eye[1];
    const float fz = target[2] - eye[2];
    const float flen = std::sqrt(fx * fx + fy * fy + fz * fz);
    const float fwd[3] = { fx / flen, fy / flen, fz / flen };
    float sx = fwd[1];
    float sy = -fwd[0];
    const float slen = std::sqrt(sx * sx + sy * sy);
    sx /= slen;
    sy /= slen;
    const float ux = -sy * fwd[2];
    const float uy = sx * fwd[2];
    const float uz = sx * fwd[1] - sy * fwd[0];
    outView[0] = sx;
    outView[1] = ux;
    outView[2] = -fwd[0];
    outView[3] = 0.0f;
    outView[4] = sy;
    outView[5] = uy;
    outView[6] = -fwd[1];
    outView[7] = 0.0f;
    outView[8] = 0.0f;
    outView[9] = uz;
    outView[10] = -fwd[2];
    outView[11] = 0.0f;
    outView[12] = -(sx * eye[0] + sy * eye[1]);
    outView[13] = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    outView[14] = fwd[0] * eye[0] + fwd[1] * eye[1] + fwd[2] * eye[2];
    outView[15] = 1.0f;
}

void MakeIdentityTransform(QrTransform &t)
{
    t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
}

struct E2eQuadSpec
{
    QrMaterial mat0 = QR_NO_MATERIAL;
    QrMaterial mat1 = QR_NO_MATERIAL;
    uint64_t uniqueID = 0ull;
    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    float pts[4][3] = {};
    float normal[3] = {};
    float color[3] = {};
    float roughness = 0.7f;
    float glassThickness = 0.0f;
};

bool UploadE2eQuad(QrInstance instance, const E2eQuadSpec &spec)
{
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = spec.pts[i][0];
        verts[i].position[1] = spec.pts[i][1];
        verts[i].position[2] = spec.pts[i][2];
        verts[i].normal[0] = spec.normal[0];
        verts[i].normal[1] = spec.normal[1];
        verts[i].normal[2] = spec.normal[2];
        verts[i].texCoord[0] = uvs[i][0];
        verts[i].texCoord[1] = uvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = spec.uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_STATIC;
    geom.passThroughType = spec.passThrough;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4u;
    geom.pVertices = verts;
    geom.indexCount = 6u;
    geom.pIndices = indices;
    geom.layerColors[0] = { spec.color[0], spec.color[1], spec.color[2], 1.0f };
    if (spec.passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT)
    {
        geom.layerColors[1] = { 0.90f, 0.94f, 0.98f, 0.0f };
        geom.layerColors[2] = { 1.5f, spec.glassThickness, 0.0f, 0.0f };
    }
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = spec.mat0;
    geom.geomMaterial.layerMaterials[1] = spec.mat1;
    geom.defaultRoughness = spec.roughness;
    MakeIdentityTransform(geom.transform);
    return qrUploadGeometry(instance, &geom) == QR_SUCCESS;
}

bool UploadE2eSpherical(QrInstance instance, uint64_t uniqueID, const float pos[3], const float color[3])
{
    QrSphericalLightUploadInfo light = {};
    light.uniqueID = uniqueID;
    light.color = { { color[0], color[1], color[2] } };
    light.position = { { pos[0], pos[1], pos[2] } };
    light.radius = 0.2f;
    return qrUploadSphericalLight(instance, &light) == QR_SUCCESS;
}

class ParticleLayerClearHarness
{
public:
    ~ParticleLayerClearHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_whiteMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_whiteMat);
            }
            if (m_paintMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_paintMat);
            }
            qrDestroyInstance(m_instance);
        }
    }

    bool Init(const std::string &shaderDir)
    {
        m_validationConfig = std::make_unique<qray::test::ScopedVulkanValidationConfig>("ray_query_clear");
        if (!m_validationConfig->IsActive())
        {
            std::fprintf(stderr, "Vulkan validation layer unavailable\n");
            return false;
        }
        if (!m_window.Create())
        {
            std::fprintf(stderr, "failed to create X11 test window\n");
            return false;
        }
        std::filesystem::path blueNoise =
            std::filesystem::path(shaderDir).parent_path() / "Assets/textures/BlueNoise_LDR_RGBA_128.png";
        if (!std::filesystem::is_regular_file(blueNoise))
        {
            std::fprintf(stderr, "missing blue noise texture: %s\n", blueNoise.string().c_str());
            return false;
        }
        m_blueNoisePath = blueNoise.string();
        m_shaderDir = shaderDir;
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }

#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay RayQuery regression";
        info.pAppGUID = "6d2f3b7a-5c41-4c8e-9a03-rayqueryclear";
        info.pConfigPath = m_validationConfig->ConfigPath();
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pfnPrint = Print;
        info.pUserPrintData = &m_validationErrors;
        info.pfnOpenFile = E2eOpenFile;
        info.pfnCloseFile = E2eCloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = 1;
        info.allowGeometryWithSkyFlag = 1;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = 1;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 256;
        info.textureSamplerForceMinificationFilterLinear = 1;
        info.textureSamplerForceNormalMapFilterLinear = 1;
        info.originalAlbedoAlphaTextureIsSRGB = 1;
        info.overridenAlbedoAlphaTextureIsSRGB = 1;
        if (qrCreateInstance(&info, &m_instance) != QR_SUCCESS)
        {
            std::fprintf(stderr, "qrCreateInstance failed\n");
            return false;
        }
        QrSpatialConvention conv = {};
        conv.size = sizeof(QrSpatialConvention);
        conv.version = QR_SPATIAL_CONVENTION_VERSION;
        conv.sceneXAxis = QR_AXIS_POSITIVE_X;
        conv.sceneYAxis = QR_AXIS_POSITIVE_Y;
        conv.sceneZAxis = QR_AXIS_POSITIVE_Z;
        conv.hostIsRightHanded = QR_TRUE;
        if (qrSetSpatialConvention(m_instance, &conv) != QR_SUCCESS)
        {
            return false;
        }
        return CreateMaterials() && UploadScene();
    }

    struct CameraPose
    {
        float eye[3] = {};
        float target[3] = {};
    };

    bool RunCheck()
    {
        const CameraPose glassPose = { { 0.0f, 0.2f, 1.3f }, { 0.0f, 6.0f, 1.3f } };
        const CameraPose panPose = { { -2.0f, 0.2f, 1.3f }, { -2.8f, 6.0f, 1.3f } };
        QrDrawFrameIlluminationParams illum = MakeBaseIllum();

        RgbaData imgWith, imgPanned, imgDryRef, imgCleared, imgBaseline;
        if (!RunFramesAndCapture(8u, glassPose, illum, true, imgWith) ||
            !RunFramesAndCapture(1u, panPose, illum, true, imgPanned) ||
            !RunFramesAndCapture(4u, panPose, illum, false, imgDryRef) ||
            !RunFramesAndCapture(8u, glassPose, illum, true, imgWith) ||
            !RunFramesAndCapture(1u, glassPose, illum, false, imgCleared) ||
            !RunFramesAndCapture(4u, glassPose, illum, false, imgBaseline))
        {
            return false;
        }

        const E2eRoiStats with = AnalyzeE2eRoi(imgWith, 420u, 95u, 490u, 150u);
        const E2eRoiStats panned = AnalyzeE2eRoi(imgPanned, 420u, 95u, 490u, 150u);
        const E2eRoiStats dryRef = AnalyzeE2eRoi(imgDryRef, 420u, 95u, 490u, 150u);
        const E2eRoiStats cleared = AnalyzeE2eRoi(imgCleared, 420u, 95u, 490u, 150u);
        const E2eRoiStats baseline = AnalyzeE2eRoi(imgBaseline, 420u, 95u, 490u, 150u);
        std::printf("ParticleLayerClear: with=%.4f cleared=%.4f baseline=%.4f pan=%.4f dryRef=%.4f vuidErrs=%u\n",
                    with.meanLum, cleared.meanLum, baseline.meanLum,
                    panned.meanLum, dryRef.meanLum, m_validationErrors.load());

        Require(with.meanLum > cleared.meanLum + 0.01,
                "particle proxy behind glass is visible in framebufQ2ParticleLayer");
        Require(std::fabs(cleared.meanLum - baseline.meanLum) < 0.02,
                "framebufQ2ParticleLayer clears immediately when the particle is removed");
        Require(std::fabs(panned.meanLum - dryRef.meanLum) < 0.02,
                "framebufQ2ParticleLayer clears in CmPrimary when panning onto skipped dry tiles");
        Require(with.nonFiniteCount == 0u && cleared.nonFiniteCount == 0u &&
                    baseline.nonFiniteCount == 0u && panned.nonFiniteCount == 0u &&
                    dryRef.nonFiniteCount == 0u,
                "particle layer probe frames contain no NaN/Inf pixels");
        Require(m_validationErrors.load() == 0u && m_validationConfig->IsActive(),
                "particle layer probe produced zero Vulkan/NVRHI validation errors");
        return true;
    }

private:
    using RgbaData = E2eImage;

    QrDrawFrameIlluminationParams MakeBaseIllum() const
    {
        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_TRUE;
        illum.directDiffuseSensitivityToChange = 0.5f;
        illum.indirectDiffuseSensitivityToChange = 0.5f;
        illum.specularSensitivityToChange = 0.5f;
        illum.q2DepthGradMode = 1u;
        illum.reflRefrEarlyOut = QR_TRUE;
        illum.restirCandidates = 8u;
        illum.radianceCacheCellSize = 0.25f;
        illum.radianceCacheLodDistance = 25.6f;
        illum.radianceCacheAge = 30.0f;
        illum.lightVolumeWeight = 0.25f;
        illum.lightVolumeRays = 16u;
        illum.transparencyFroxelQuality = 1u;
        illum.transparencyFroxelBlend = 1.0f;
        illum.lightGridEnabled = 1u;
        illum.restirEnabled = QR_TRUE;
        illum.restirGiEnabled = 0u;
        illum.finalGatherEnabled = 1u;
        illum.lightVolumeEnabled = 1u;
        illum.radianceCacheEnabled = 1u;
        illum.radianceCacheSplitEnabled = 1u;
        return illum;
    }

    static void Print(const char *message, void *userData)
    {
        if (message == nullptr)
        {
            return;
        }
        if (userData != nullptr && qray::test::IsValidationErrorMessage(message))
        {
            auto *count = static_cast<std::atomic<uint32_t> *>(userData);
            count->fetch_add(1u, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }

    bool CreateMaterials()
    {
        const uint8_t white[16] = {
            255, 255, 255, 255, 255, 255, 255, 255,
            255, 255, 255, 255, 255, 255, 255, 255,
        };
        const uint8_t paint[16] = {
            235, 235, 235, 200, 235, 235, 235, 200,
            235, 235, 235, 200, 235, 235, 235, 200,
        };
        QrMaterialCreateInfo whiteInfo = {};
        whiteInfo.size = { 2, 2 };
        whiteInfo.textures.pDataAlbedoAlpha = white;
        whiteInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        whiteInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        whiteInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        QrMaterialCreateInfo paintInfo = whiteInfo;
        paintInfo.textures.pDataAlbedoAlpha = paint;
        return qrCreateMaterial(m_instance, &whiteInfo, &m_whiteMat) == QR_SUCCESS &&
               qrCreateMaterial(m_instance, &paintInfo, &m_paintMat) == QR_SUCCESS;
    }

    bool UploadScene()
    {
        if (qrBeginStaticGeometries(m_instance) != QR_SUCCESS)
        {
            return false;
        }
        const std::array<E2eQuadSpec, 7> quads = { {
            { m_whiteMat, QR_NO_MATERIAL, 1ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { -3.2f, -0.5f, 0.0f }, { 3.2f, -0.5f, 0.0f }, { 3.2f, 7.5f, 0.0f }, { -3.2f, 7.5f, 0.0f } },
              { 0.0f, 0.0f, 1.0f }, { 0.65f, 0.65f, 0.65f }, 0.85f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 2ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { -3.2f, 7.5f, 3.4f }, { 3.2f, 7.5f, 3.4f }, { 3.2f, -0.5f, 3.4f }, { -3.2f, -0.5f, 3.4f } },
              { 0.0f, 0.0f, -1.0f }, { 0.72f, 0.72f, 0.72f }, 0.90f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 3ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { -3.2f, -0.5f, 0.0f }, { -3.2f, 7.5f, 0.0f }, { -3.2f, 7.5f, 3.4f }, { -3.2f, -0.5f, 3.4f } },
              { 1.0f, 0.0f, 0.0f }, { 0.70f, 0.30f, 0.28f }, 0.80f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 4ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { 3.2f, 7.5f, 0.0f }, { 3.2f, -0.5f, 0.0f }, { 3.2f, -0.5f, 3.4f }, { 3.2f, 7.5f, 3.4f } },
              { -1.0f, 0.0f, 0.0f }, { 0.28f, 0.38f, 0.70f }, 0.80f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 5ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { -3.2f, 7.5f, 0.0f }, { 3.2f, 7.5f, 0.0f }, { 3.2f, 7.5f, 3.4f }, { -3.2f, 7.5f, 3.4f } },
              { 0.0f, -1.0f, 0.0f }, { 0.60f, 0.60f, 0.62f }, 0.80f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 6ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              { { 3.2f, -0.5f, 0.0f }, { -3.2f, -0.5f, 0.0f }, { -3.2f, -0.5f, 3.4f }, { 3.2f, -0.5f, 3.4f } },
              { 0.0f, 1.0f, 0.0f }, { 0.55f, 0.55f, 0.55f }, 0.85f, 0.0f },
            { m_whiteMat, m_paintMat, 7ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
              { { 0.5f, 2.8f, 1.3f }, { 2.1f, 2.8f, 1.3f }, { 2.1f, 2.8f, 2.3f }, { 0.5f, 2.8f, 2.3f } },
              { 0.0f, -1.0f, 0.0f }, { 0.90f, 0.92f, 0.95f }, 0.08f, 0.02f },
        } };
        for (const E2eQuadSpec &spec : quads)
        {
            if (!UploadE2eQuad(m_instance, spec))
            {
                return false;
            }
        }
        return qrSubmitStaticGeometries(m_instance) == QR_SUCCESS;
    }

    bool UploadFrameLightsAndParticle(bool uploadParticle) const
    {
        const float pPart[3] = { -1.1f, 2.8f, 2.75f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.75f };
        const float sym[3] = { 2.5f, 2.5f, 2.5f };
        if (!UploadE2eSpherical(m_instance, 9061ull, pPart, sym) ||
            !UploadE2eSpherical(m_instance, 9062ull, pGlass, sym))
        {
            return false;
        }
        if (!uploadParticle)
        {
            return true;
        }
        QrParticlePoint pt = {};
        pt.position[0] = 0.70f;
        pt.position[1] = 3.4f;
        pt.position[2] = 1.35f;
        pt.packedColor = 0xE8E8E8E8u;
        pt.size = 0.85f;
        pt.cluster = 1u;
        QrParticleUploadInfo info = {};
        info.pPoints = &pt;
        info.count = 1u;
        info.material = m_whiteMat;
        info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                             QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                             QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                             QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
        info.smokeLook = { { 0.0f, 1.0f, 0.35f, 0.0f } };
        info.viewRight = { { 1.0f, 0.0f, 0.0f } };
        info.viewUp = { { 0.0f, 0.0f, 1.0f } };
        return qrUploadParticles(m_instance, &info) == QR_SUCCESS;
    }

    bool SubmitFrame(const CameraPose &pose, const QrDrawFrameIlluminationParams &illum)
    {
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { kE2eWidth, kE2eHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { { 0.0f, 0.0f, 0.0f } };
        sky.skyColorMultiplier = 0.0f;
        sky.skyLightMultiplier = 0.0f;

        QrDrawFrameTexturesParams tex = {};
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.minRoughness = 0.05f;
        std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

        QrDrawFrameReflectRefractParams rr = {};
        rr.maxReflectRefractDepth = 2u;
        rr.indexOfRefractionGlass = 1.5f;
        rr.indexOfRefractionWater = 1.33f;
        rr.glassParticles = QR_TRUE;

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 8.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 1.0f;
        tm.minAdaptedLuminance = 0.25f;
        tm.maxAdaptedLuminance = 0.25f;

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(pose.eye, pose.target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = double(m_frameCounter) / 60.0;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pReflectRefractParams = &rr;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = &illum;
        return qrDrawFrame(m_instance, &draw) == QR_SUCCESS;
    }

    bool RequestReadback(RgbaData &outImage)
    {
        uint32_t rowPitch = 0u;
        uint64_t bufferSize = 0u;
        if (qrGetFrameReadbackRequirements(m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
                                           QR_TRUE, &outImage.width, &outImage.height,
                                           &rowPitch, &bufferSize) != QR_SUCCESS)
        {
            return false;
        }
        m_readbackRowPitch = rowPitch;
        m_readbackRaw.assign(size_t(bufferSize), 0u);
        outImage.rgba.assign(size_t(outImage.width) * outImage.height * 4u, 0.0f);
        QrFrameReadbackInfo rb = {};
        rb.width = outImage.width;
        rb.height = outImage.height;
        rb.rowPitch = rowPitch;
        rb.bufferSize = bufferSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackRaw.data();
        rb.frameId = QR_FRAME_ID_LATEST;
        const QrResult res = qrRequestFrameReadback(m_instance, &rb, &m_readbackId);
        if (res == QR_SUCCESS)
        {
            m_readbackActive = true;
            return true;
        }
        return res == QR_READBACK_BUSY;
    }

    bool TryCompleteReadback(RgbaData &outImage, bool &completed)
    {
        completed = false;
        if (!m_readbackActive)
        {
            return true;
        }
        QrBool32 done = QR_FALSE;
        if (qrGetFrameReadbackStatus(m_instance, m_readbackId, &done) != QR_SUCCESS)
        {
            return false;
        }
        if (done == QR_FALSE)
        {
            return true;
        }
        m_readbackActive = false;
        for (uint32_t y = 0; y < outImage.height; y++)
        {
            const uint8_t *row = m_readbackRaw.data() + size_t(y) * m_readbackRowPitch;
            for (uint32_t x = 0; x < outImage.width; x++)
            {
                const size_t src = size_t(x) * 4u;
                const size_t dst = (size_t(y) * outImage.width + x) * 4u;
                for (int c = 0; c < 4; c++)
                {
                    outImage.rgba[dst + size_t(c)] = float(row[src + size_t(c)]) / 255.0f;
                }
            }
        }
        completed = true;
        return true;
    }

    bool RunFramesAndCapture(uint32_t frameCount, const CameraPose &pose,
                             const QrDrawFrameIlluminationParams &illum, bool uploadParticle,
                             RgbaData &outImage)
    {
        for (uint32_t i = 0; i < frameCount + 6u; i++)
        {
            QrStartFrameInfo start = {};
            start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
            start.maxFrameLatency = 1;
            start.hasFocus = 1;
            if (qrStartFrame(m_instance, &start) != QR_SUCCESS ||
                qrAcquireFrame(m_instance) != QR_SUCCESS ||
                !UploadFrameLightsAndParticle(uploadParticle))
            {
                return false;
            }
            if (i + 1u >= frameCount && !m_readbackActive && !RequestReadback(outImage))
            {
                return false;
            }
            if (!SubmitFrame(pose, illum))
            {
                return false;
            }
            m_frameCounter++;
            bool completed = false;
            if (!TryCompleteReadback(outImage, completed))
            {
                return false;
            }
            if (completed)
            {
                return true;
            }
        }
        return false;
    }

    std::unique_ptr<qray::test::ScopedVulkanValidationConfig> m_validationConfig;
    E2eWindow m_window;
    std::string m_shaderDir;
    std::string m_blueNoisePath;
    QrInstance m_instance = nullptr;
    QrMaterial m_whiteMat = QR_NO_MATERIAL;
    QrMaterial m_paintMat = QR_NO_MATERIAL;
    std::atomic<uint32_t> m_validationErrors{ 0u };
    uint32_t m_frameCounter = 0u;
    uint32_t m_readbackRowPitch = 0u;
    uint64_t m_readbackId = 0ull;
    bool m_readbackActive = false;
    std::vector<uint8_t> m_readbackRaw;
};

void RunParticleLayerClearProbe(const std::string &shaderDir)
{
    ParticleLayerClearHarness harness;
    Require(harness.Init(shaderDir), "initialize particle layer clearing probe harness");
    Require(harness.RunCheck(), "particle layer clearing probe checks");
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        Require(argc >= 2, "usage: qray_ray_query_regression_gpu <shader_build_dir> <probe.compute.spv>");
        const std::string shaderBuildDir = argv[1];
        const std::string probeSpvPath = argc >= 3 ? argv[2] : (shaderBuildDir + "/RayQueryRegressionProbe.comp.spv");

        {
            ProbeGpuContext gpu;
            Require(gpu.Init() && gpu.rtSupported, "create ray-query GPU device with validation");
            nvrhi::IDevice *dev = gpu.nvrhi.GetDevice();
            Require(dev != nullptr, "NVRHI device");
            RunShaderParityProbes(dev, probeSpvPath);
            Require(dev->waitForIdle(), "finish RayQuery probe GPU work");
            Require(gpu.errors.load() == 0u, "zero Vulkan/NVRHI validation errors");
        }

        RunParticleLayerClearProbe(shaderBuildDir);
        std::cout << "PASS: RayQuery regression (glassBlur, cutout, thick glass shadows, particle layer clear)\n";
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
