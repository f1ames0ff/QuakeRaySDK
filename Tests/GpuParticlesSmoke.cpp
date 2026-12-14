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
#include "RHI/NvrhiRequirements.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiSurfaceStainPass.h"
#include "RHI/RhiTextureTable.h"
#include "SpatialFrame.h"
#include "Generated/ShaderCommonC.h"

namespace
{

using qray::ShGeometryInstance;
using qray::ShGlobalUniform;
using qray::ShLightEncoded;
using qray::ShVertex;

void Require(bool cond, const std::string &msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

float HalfToFloat(uint16_t bits)
{
    const uint32_t exp = (bits >> 10u) & 31u;
    float value = 0.0f;
    if (exp == 0u)
    {
        value = std::ldexp(float(bits & 1023u), -24);
    }
    else if (exp == 31u)
    {
        value = std::bit_cast<float>(uint32_t(0x7F800000u | ((bits & 1023u) << 13u)));
    }
    else
    {
        value = std::ldexp(1.0f + float(bits & 1023u) / 1024.0f, int(exp) - 15);
    }
    return (bits & 0x8000u) != 0u ? -value : value;
}

uint16_t FloatToHalf(float value)
{
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const uint32_t mant = bits & 0x007FFFFFu;
    const int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
    if (exp <= 0)
    {
        return uint16_t(sign);
    }
    if (exp >= 31)
    {
        return uint16_t(sign | 0x7C00u);
    }
    return uint16_t(sign | (uint32_t(exp) << 10u) | (mant >> 13u));
}

uint32_t PackE5B9G9R9(float r, float g, float b)
{
    constexpr int kMantBits = 9;
    constexpr int kExpBias = 15;
    constexpr float kMaxVal = 65408.0f;
    r = std::clamp(r, 0.0f, kMaxVal);
    g = std::clamp(g, 0.0f, kMaxVal);
    b = std::clamp(b, 0.0f, kMaxVal);
    const float maxC = std::max(r, std::max(g, b));
    if (maxC == 0.0f)
    {
        return 0u;
    }
    const int expP = std::max(-kExpBias - 1, int(std::floor(std::log2(maxC)))) + 1 + kExpBias;
    const int maxS = int(std::lround(maxC * std::exp2(-float(expP - kExpBias - kMantBits))));
    const int expShared = (maxS != (1 << kMantBits)) ? expP : (expP + 1);
    const float s = std::exp2(-float(expShared - kExpBias - kMantBits));
    const uint32_t ur = std::min(511u, uint32_t(std::lround(r * s)));
    const uint32_t ug = std::min(511u, uint32_t(std::lround(g * s)));
    const uint32_t ub = std::min(511u, uint32_t(std::lround(b * s)));
    return (uint32_t(expShared) << 27u) | (ub << 18u) | (ug << 9u) | ur;
}

uint32_t PackRgbE32(float r, float g, float b)
{
    const float maxC = std::max(0.0f, std::max(r, std::max(g, b)));
    if (maxC <= 0.0f)
    {
        return 0u;
    }
    const float exponent = std::clamp(std::floor(std::log2(maxC)), -20.0f, 11.0f);
    const uint32_t resExp = uint32_t(exponent + 20.0f) << 27u;
    const float scale = std::pow(2.0f, -exponent) * 256.0f;
    const uint32_t vr = std::min(511u, uint32_t(std::lround(std::max(0.0f, r) * scale)));
    const uint32_t vg = std::min(511u, uint32_t(std::lround(std::max(0.0f, g) * scale)));
    const uint32_t vb = std::min(511u, uint32_t(std::lround(std::max(0.0f, b) * scale)));
    return resExp | vr | (vg << 9u) | (vb << 18u);
}

class RtSmokeContext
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
        app.pApplicationName = "QuakeRay GPU particles smoke";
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

struct SmokeSceneResources
{
    nvrhi::BufferHandle staticVerts;
    nvrhi::BufferHandle staticIndices;
    nvrhi::BufferHandle dynamicDummy;
    nvrhi::BufferHandle indexDummy;
    nvrhi::BufferHandle geomInstances;
    nvrhi::BufferHandle matchPrev;
    nvrhi::BufferHandle uniformBuf;
    nvrhi::rt::AccelStructHandle blas;
    nvrhi::rt::AccelStructHandle tlas;

    nvrhi::BindingLayoutHandle lightLayout;
    nvrhi::BindingLayoutHandle rayStatsLayout;
    nvrhi::BufferHandle lightDummy;
    nvrhi::BufferHandle lightVolumeProbesDummy;
    nvrhi::BufferHandle transparencyFroxelsBuf;
    nvrhi::BufferHandle lightVolumeLocalDummy;
    nvrhi::TextureHandle lightVolumeOctaColorDummy;
    nvrhi::TextureHandle lightVolumeOctaVisDummy;
    nvrhi::BufferHandle rayStatsDummy;
    nvrhi::BindingSetHandle lightSet;
    nvrhi::BindingSetHandle rayStatsSet;

    nvrhi::TextureHandle color0;
    nvrhi::TextureHandle color1;
    nvrhi::TextureHandle depthTex;
    nvrhi::TextureHandle depthWorld;
    nvrhi::TextureHandle preFinal;
    nvrhi::TextureHandle pingSh;
    nvrhi::TextureHandle pingCocg;
    nvrhi::FramebufferHandle framebuffer;
};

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

void AppendSmokeQuadVerts(std::vector<ShVertex> &verts, std::vector<uint32_t> &indices,
                          const float coords[4][3])
{
    const uint32_t base = static_cast<uint32_t>(verts.size());
    for (int i = 0; i < 4; i++)
    {
        ShVertex v = {};
        std::memcpy(v.position, coords[i], sizeof(coords[i]));
        v.normal[1] = 1.0f;
        verts.push_back(v);
    }
    indices.insert(indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });
}

void BuildSmokeFloorGeom(nvrhi::IDevice *dev, SmokeSceneResources &r, bool includeLavaCrust = false,
                         uint32_t portalIndex = 0u)
{
    // 4-vertex horizontal floor at y = 0 (X/Z spanning [-10, +10] in Y-up camera space),
    // plus an optional opaque lava surface at y = 2 (x in [4, 8], z in [-4, 4]).
    std::vector<ShVertex> verts;
    std::vector<uint32_t> indices;
    const float floorCoords[4][3] = {
        { -10.0f, 0.0f, -10.0f }, {  10.0f, 0.0f, -10.0f },
        {  10.0f, 0.0f,  10.0f }, { -10.0f, 0.0f,  10.0f },
    };
    AppendSmokeQuadVerts(verts, indices, floorCoords);
    if (includeLavaCrust)
    {
        const float lavaCoords[4][3] = {
            { 4.0f, 2.0f, -4.0f }, { 8.0f, 2.0f, -4.0f },
            { 8.0f, 2.0f,  4.0f }, { 4.0f, 2.0f,  4.0f },
        };
        AppendSmokeQuadVerts(verts, indices, lavaCoords);
    }

    ShGeometryInstance gi = {};
    gi.model[0] = gi.model[5] = gi.model[10] = gi.model[15] = 1.0f;
    gi.prevModel[0] = gi.prevModel[5] = gi.prevModel[10] = gi.prevModel[15] = 1.0f;
    gi.baseVertexIndex = 0u;
    gi.baseIndexIndex = 0u;
    gi.prevBaseVertexIndex = UINT32_MAX;
    gi.clusterOverride = 2u;
    gi.portalIndex = portalIndex;
    gi.materialColors[0][0] = 0.08f;
    gi.materialColors[0][1] = 0.42f;
    gi.materialColors[0][2] = 0.10f;
    gi.materialColors[0][3] = 1.0f;

    const uint64_t vertsBytes = uint64_t(verts.size()) * sizeof(ShVertex);
    const uint64_t idxBytes = uint64_t(indices.size()) * sizeof(uint32_t);
    r.staticVerts = MakeStructBuf(dev, vertsBytes, sizeof(ShVertex),
                                  nvrhi::ResourceStates::ShaderResource, "smokeStaticVerts", false, true);
    r.staticIndices = MakeStructBuf(dev, idxBytes, sizeof(uint32_t),
                                    nvrhi::ResourceStates::ShaderResource, "smokeStaticIndices", false, true);
    r.dynamicDummy = MakeStructBuf(dev, sizeof(ShVertex), sizeof(ShVertex),
                                   nvrhi::ResourceStates::ShaderResource, "smokeDynDummy");
    r.indexDummy = MakeStructBuf(dev, sizeof(uint32_t), sizeof(uint32_t),
                                 nvrhi::ResourceStates::ShaderResource, "smokeIdxDummy");
    r.geomInstances = MakeStructBuf(dev, sizeof(gi), sizeof(ShGeometryInstance),
                                    nvrhi::ResourceStates::ShaderResource, "smokeGeomInst");
    r.matchPrev = MakeStructBuf(dev, sizeof(int32_t) * 8u, sizeof(int32_t),
                                nvrhi::ResourceStates::ShaderResource, "smokeMatchPrev");

    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.keepInitialState = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    r.uniformBuf = dev->createBuffer(ud);

    ShGlobalUniform gu = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    gu.cameraPosition[0] = camPos[0];
    gu.cameraPosition[1] = camPos[1];
    gu.cameraPosition[2] = camPos[2];
    qray::Matrix::GetViewMatrix(gu.view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::Inverse(gu.invView, gu.view);
    qray::Matrix::MakeProjectionMatrix(gu.projection, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Inverse(gu.invProjection, gu.projection);
    gu.renderWidth = 64.0f;
    gu.renderHeight = 64.0f;
    gu.upscaledRenderWidth = 64.0f;
    gu.upscaledRenderHeight = 64.0f;
    gu.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    gu.worldUpVector[1] = 1.0f;
    gu.instanceGeomInfoOffset[0] = 0;
    gu.instanceGeomCount[0] = 1;
    gu.volumeCameraNear = 0.05f;
    gu.volumeCameraFar = 64.0f;
    float volProj[16] = {};
    qray::Matrix::MakeProjectionMatrix(volProj, 1.0f, 1.0f, 0.05f, 64.0f);
    qray::Matrix::Multiply(gu.volumeViewProj, gu.view, volProj);
    qray::Matrix::Inverse(gu.volumeViewProjInv, gu.volumeViewProj);
    gu.finalGatherParams[0] = 1u;
    gu.lightVolumeParams[0] = 1.0f;
    gu.transparencyFroxelParams[0] = 1u;
    gu.transparencyFroxelParams[1] = 16u;
    gu.transparencyFroxelParams[2] = 12u;
    gu.transparencyFroxelParams[3] = 8u;
    gu.transparencyFroxelBlendParams[0] = 1.0f;

    nvrhi::rt::GeometryDesc geomDesc;
    geomDesc.geometryType = nvrhi::rt::GeometryType::Triangles;
    geomDesc.flags = nvrhi::rt::GeometryFlags::Opaque;
    geomDesc.geometryData.triangles
        .setVertexBuffer(r.staticVerts)
        .setVertexOffset(0)
        .setVertexStride(sizeof(ShVertex))
        .setVertexCount(uint32_t(verts.size()))
        .setVertexFormat(nvrhi::Format::RGB32_FLOAT)
        .setIndexBuffer(r.staticIndices)
        .setIndexOffset(0)
        .setIndexCount(uint32_t(indices.size()))
        .setIndexFormat(nvrhi::Format::R32_UINT);

    nvrhi::rt::AccelStructDesc blasDesc;
    blasDesc.isTopLevel = false;
    blasDesc.bottomLevelGeometries = { geomDesc };
    r.blas = dev->createAccelStruct(blasDesc);
    Require(r.blas != nullptr, "create floor BLAS");

    nvrhi::rt::AccelStructDesc tlasDesc;
    tlasDesc.isTopLevel = true;
    tlasDesc.topLevelMaxInstances = 1;
    r.tlas = dev->createAccelStruct(tlasDesc);
    Require(r.tlas != nullptr, "create floor TLAS");

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(r.staticVerts, verts.data(), vertsBytes);
    cmd->writeBuffer(r.staticIndices, indices.data(), idxBytes);
    cmd->writeBuffer(r.geomInstances, &gi, sizeof(gi));
    cmd->writeBuffer(r.uniformBuf, &gu, sizeof(gu));
    cmd->buildBottomLevelAccelStruct(r.blas, &geomDesc, 1);

    nvrhi::rt::InstanceDesc instDesc;
    std::memcpy(instDesc.transform, nvrhi::rt::c_IdentityTransform, sizeof(instDesc.transform));
    instDesc.instanceID = 0u;
    instDesc.instanceMask = INSTANCE_MASK_WORLD_0;
    instDesc.flags = nvrhi::rt::InstanceFlags::None;
    instDesc.setBLAS(r.blas);
    cmd->buildTopLevelAccelStruct(r.tlas, &instDesc, 1);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
}

void ClearInitialSmokeTargets(nvrhi::IDevice *dev, const SmokeSceneResources &r,
                              const std::vector<float> &froxInit)
{
    auto initCmd = dev->createCommandList();
    initCmd->open();
    initCmd->clearBufferUInt(r.lightDummy, 0u);
    initCmd->clearBufferUInt(r.lightVolumeProbesDummy, 0u);
    initCmd->clearBufferUInt(r.lightVolumeLocalDummy, 0u);
    initCmd->clearBufferUInt(r.rayStatsDummy, 0u);
    initCmd->writeBuffer(r.transparencyFroxelsBuf, froxInit.data(), froxInit.size() * sizeof(float), 0);
    initCmd->clearTextureUInt(r.lightVolumeOctaColorDummy, nvrhi::AllSubresources, 0u);
    initCmd->clearTextureFloat(r.lightVolumeOctaVisDummy, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    initCmd->clearTextureFloat(r.pingSh, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    initCmd->clearTextureFloat(r.pingCocg, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    initCmd->close();
    dev->executeCommandList(initCmd);
    dev->waitForIdle();
}

void BuildSmokeTargetsAndBindings(nvrhi::IDevice *dev, SmokeSceneResources &r)
{
    nvrhi::BindingLayoutDesc ld;
    ld.visibility = nvrhi::ShaderType::AllRayTracing | nvrhi::ShaderType::Vertex |
                    nvrhi::ShaderType::Pixel | nvrhi::ShaderType::Compute;
    ld.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0).setUnorderedAccessViewOffset(0));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS));
    ld.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR));
    ld.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS));
    r.lightLayout = dev->createBindingLayout(ld);

    nvrhi::BindingLayoutDesc rsd;
    rsd.visibility = nvrhi::ShaderType::AllGraphics | nvrhi::ShaderType::AllRayTracing;
    rsd.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
    rsd.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));
    r.rayStatsLayout = dev->createBindingLayout(rsd);

    r.lightDummy = MakeStructBuf(dev, sizeof(ShLightEncoded) * 4u, sizeof(ShLightEncoded),
                                 nvrhi::ResourceStates::ShaderResource, "smokeLightDummy");
    r.lightVolumeProbesDummy = MakeStructBuf(dev, uint64_t(24576u) * 64u, 64u,
                                             nvrhi::ResourceStates::UnorderedAccess, "smokeLvProbes", true);
    r.transparencyFroxelsBuf = MakeStructBuf(dev, uint64_t(16u * 12u * 8u) * 48u, 48u,
                                             nvrhi::ResourceStates::UnorderedAccess, "smokeFroxels", true);
    r.lightVolumeLocalDummy = MakeStructBuf(dev, 16u, 16u,
                                            nvrhi::ResourceStates::ShaderResource, "smokeLvLocal");

    nvrhi::TextureDesc octaColDesc;
    octaColDesc.dimension = nvrhi::TextureDimension::Texture2D;
    octaColDesc.width = 10u;
    octaColDesc.height = 10u;
    octaColDesc.format = nvrhi::Format::R32_UINT;
    octaColDesc.isUAV = true;
    octaColDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    octaColDesc.keepInitialState = true;
    r.lightVolumeOctaColorDummy = dev->createTexture(octaColDesc);
    nvrhi::TextureDesc octaVisDesc = octaColDesc;
    octaVisDesc.format = nvrhi::Format::RG16_FLOAT;
    r.lightVolumeOctaVisDummy = dev->createTexture(octaVisDesc);

    r.rayStatsDummy = MakeStructBuf(dev, 1024u, 1024u,
                                    nvrhi::ResourceStates::UnorderedAccess, "smokeRayStats", true);

    nvrhi::BindingSetDesc lsd;
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_DTAL_MEMBERS, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS, r.lightDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, r.lightVolumeProbesDummy));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, r.transparencyFroxelsBuf));
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL, r.lightVolumeLocalDummy));
    lsd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, r.lightVolumeOctaColorDummy));
    lsd.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, r.lightVolumeOctaVisDummy));
    r.lightSet = dev->createBindingSet(lsd, r.lightLayout);

    nvrhi::BindingSetDesc rssd;
    rssd.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, r.rayStatsDummy));
    r.rayStatsSet = dev->createBindingSet(rssd, r.rayStatsLayout);

    auto makeTex = [&](nvrhi::Format fmt, bool isRt, bool isDepth, bool isUav)
    {
        nvrhi::TextureDesc td;
        td.width = 64u;
        td.height = 64u;
        td.format = fmt;
        td.isRenderTarget = isRt || isDepth;
        td.isUAV = isUav;
        td.isShaderResource = true;
        td.keepInitialState = true;
        td.initialState = isDepth ? nvrhi::ResourceStates::DepthWrite
                                  : (isUav ? nvrhi::ResourceStates::ShaderResource : nvrhi::ResourceStates::RenderTarget);
        return dev->createTexture(td);
    };
    r.color0 = makeTex(nvrhi::Format::RGBA16_FLOAT, true, false, false);
    r.color1 = makeTex(nvrhi::Format::RGBA16_FLOAT, true, false, false);
    r.depthTex = makeTex(nvrhi::Format::D32, false, true, false);
    r.depthWorld = makeTex(nvrhi::Format::R32_FLOAT, false, false, true);
    r.preFinal = makeTex(nvrhi::Format::RGBA16_FLOAT, false, false, true);
    r.pingSh = makeTex(nvrhi::Format::RGBA16_FLOAT, false, false, true);
    r.pingCocg = makeTex(nvrhi::Format::RGBA16_FLOAT, false, false, true);

    nvrhi::FramebufferDesc fbd;
    fbd.addColorAttachment(r.color0);
    fbd.addColorAttachment(r.color1);
    fbd.setDepthAttachment(r.depthTex);
    r.framebuffer = dev->createFramebuffer(fbd);
    Require(r.framebuffer != nullptr, "create particle smoke framebuffer");

    std::vector<float> froxInit(size_t(16u * 12u * 8u) * 12u, 0.0f);
    for (size_t i = 0; i < size_t(16u * 12u * 8u); i++)
    {
        froxInit[i * 12u + 0u] = 2.8f;
        froxInit[i * 12u + 1u] = 1.9f;
        froxInit[i * 12u + 2u] = 1.1f;
    }
    ClearInitialSmokeTargets(dev, r, froxInit);
}

uint32_t VerifySmokePoolAndColorReadback(nvrhi::IDevice *dev,
                                         qray::RhiGpuParticlePass &pass,
                                         const SmokeSceneResources &r)
{
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(pass.GetActiveSlotLimit()) * sizeof(qray::RhiGpuParticlePass::ShGpuParticle);
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stageDesc.debugName = "smokePoolReadback";
    nvrhi::BufferHandle poolStage = dev->createBuffer(stageDesc);
    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    nvrhi::StagingTextureHandle colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(poolStage, 0, pass.GetParticlePoolBuffer(), 0, stageDesc.byteSize);
    cmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *poolData = static_cast<const qray::RhiGpuParticlePass::ShGpuParticle *>(
        dev->mapBuffer(poolStage, nvrhi::CpuAccessMode::Read));
    Require(poolData != nullptr, "map particle pool readback");

    for (uint32_t i = 0; i < 8u; i++)
    {
        Require(poolData[i].posAndAge[1] >= -0.05f, "Retro square fell through floor plane!");
        Require((poolData[i].meta[0] & 0xFFu) == 2u, "Retro square mode tag lost");
        Require(poolData[i].meta[2] == 2u, "Retro square cluster was not updated from floor hit triangle");
    }

    for (uint32_t i = 40u; i < 48u; i++)
    {
        Require(poolData[i].posAndAge[1] >= -0.05f, "Nail 3D particle fell through floor plane!");
        Require((poolData[i].meta[0] & 0xFFu) == 5u, "Nail 3D mode tag lost");
        Require(poolData[i].meta[2] == 2u, "Nail 3D cluster was not updated from floor hit triangle");
    }

    for (uint32_t i = 48u; i < 56u; i++)
    {
        const float rCol = poolData[i].colorStart[0];
        const float gCol = poolData[i].colorStart[1];
        const float bCol = poolData[i].colorStart[2];
        Require(gCol > rCol * 2.5f && gCol > bCol * 2.5f,
                "Surface color sampling did not capture green floor albedo!");
        Require(((poolData[i].meta[0] >> 8u) & (1u << 8u)) == 0u,
                "Spawn-only surface sample bit leaked into simulated flags!");
        Require(poolData[i].posAndAge[1] >= -0.05f, "Surface-sampled chip fell through floor plane!");
    }

    bool movedPositiveX = false;
    for (uint32_t i = 32u; i < 40u; i++)
    {
        if (poolData[i].posAndAge[0] > 3.0f)
        {
            movedPositiveX = true;
        }
    }
    dev->unmapBuffer(poolStage);
    Require(movedPositiveX, "LUT_3D vector field did not accelerate particles along +X");

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map color0 readback");
    uint32_t litPixels = 0u;
    for (uint32_t y = 0; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0; x < 64u; x++)
        {
            const float sum = HalfToFloat(row[x * 4u + 0u]) +
                              HalfToFloat(row[x * 4u + 1u]) +
                              HalfToFloat(row[x * 4u + 2u]);
            if (sum > 0.01f)
            {
                litPixels++;
            }
        }
    }
    dev->unmapStagingTexture(colStage);
    Require(litPixels > 0u, "Rendered framebuffer has zero lit particle pixels");
    return litPixels;
}

qray::RhiGpuParticlePass::SpawnSubmission MakeModeBurst(QrGpuParticleRenderMode mode, float originX,
                                                        float originY, float velY, uint32_t flags)
{
    qray::RhiGpuParticlePass::SpawnSubmission sub = {};
    sub.burst.origin = { { originX, originY, 0.0f } };
    sub.burst.direction = { { 0.0f, velY >= 0.0f ? 1.0f : -1.0f, 0.0f } };
    sub.burst.coneHalfAngleRadians = 0.05f;
    sub.burst.count = 8u;
    sub.burst.speedMin = std::abs(velY);
    sub.burst.speedMax = std::abs(velY);
    sub.burst.sizeStartMin = 0.25f;
    sub.burst.sizeStartMax = 0.25f;
    sub.burst.sizeEndScale = 1.0f;
    sub.burst.velocityStretch = 0.03f;
    sub.burst.lifetimeMin = 5.0f;
    sub.burst.lifetimeMax = 5.0f;
    sub.burst.gravityScale = 1.0f;
    sub.burst.drag = 0.0f;
    sub.burst.restitution = 0.35f;
    sub.burst.friction = 0.7f;
    sub.burst.colorStart = { { 1.0f, 0.7f, 0.3f, 1.0f } };
    sub.burst.colorEnd = { { 1.0f, 0.5f, 0.2f, 1.0f } };
    sub.burst.emission = 5.0f;
    sub.burst.material = QR_NO_MATERIAL;
    sub.burst.renderMode = mode;
    sub.burst.flags = flags;
    return sub;
}

void RunSmokeSimulationLoop(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r,
    const qray::RhiGpuParticlePass::VolumeSubmission &vol,
    const std::vector<qray::RhiGpuParticlePass::SpawnSubmission> &spawns)
{
    float viewProj[16] = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    float view[16] = {}, proj[16] = {};
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 30; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);

        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = r.uniformBuf;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? spawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(spawns.size()) : 0u;
        si.pVolumes = &vol;
        si.volumeCount = 1u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate");

        if (step == 29)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pUniformBuffer = r.uniformBuf;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "RhiGpuParticlePass::Render");
        }
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();
}

void VerifyFroxelDebrisLighting(nvrhi::IDevice *dev,
                              qray::rhi::RhiFrameContext &frameCtx,
                              qray::rhi::RhiTextureTable &texTable,
                              const qray::RhiGpuParticlePass::CreateInfo &ci,
                              const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass froxelPass;
    Require(froxelPass.Create(ci), "RhiGpuParticlePass::Create non-self-lit");
    froxelPass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    auto debris = MakeModeBurst(QR_GPU_PARTICLE_RENDER_DEBRIS_3D, 0.0f, 1.0f, 0.0f, 0u);
    debris.burst.emission = 0.0f;
    debris.burst.sizeStartMin = 0.8f;
    debris.burst.sizeStartMax = 0.8f;
    debris.burst.colorStart = { { 1.0f, 0.9f, 0.8f, 1.0f } };
    debris.burst.colorEnd = { { 1.0f, 0.9f, 0.8f, 1.0f } };

    float view[16] = {}, proj[16] = {}, viewProj[16] = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    frameCtx.BeginSlot(0u);
    nvrhi::ICommandList *cmd = frameCtx.GetCommandList(0u);
    texTable.TrackPendingTextures(cmd);
    cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);

    qray::RhiGpuParticlePass::SimInputs si = {};
    si.frameIndex = 0u;
    si.pUniformBuffer = r.uniformBuf;
    si.pTopLevel = r.tlas;
    si.vertexData = vb;
    si.pSpawns = &debris;
    si.spawnCount = 1u;
    si.dt = 0.01f;
    si.worldUp[1] = 1.0f;
    Require(froxelPass.Simulate(cmd, si), "froxel debris Simulate");

    qray::RhiGpuParticlePass::RenderInputs ri = {};
    ri.frameIndex = 0u;
    ri.pFramebuffer = r.framebuffer;
    ri.pPingLfShTexture = r.pingSh;
    ri.pPingLfCocgTexture = r.pingCocg;
    ri.pUniformBuffer = r.uniformBuf;
    ri.pTopLevel = r.tlas;
    ri.pLightSet = r.lightSet;
    ri.pRayStatsSet = r.rayStatsSet;
    ri.pViewProj = viewProj;
    ri.width = 64u;
    ri.height = 64u;
    ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
    ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
    Require(froxelPass.Render(cmd, ri), "froxel debris Render");
    frameCtx.EndSlot(0u);
    dev->waitForIdle();

    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map froxel debris color0");
    uint32_t debrisLitPixels = 0u;
    for (uint32_t y = 0; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0; x < 64u; x++)
        {
            const float sum = HalfToFloat(row[x * 4u + 0u]) +
                              HalfToFloat(row[x * 4u + 1u]) +
                              HalfToFloat(row[x * 4u + 2u]);
            Require(std::isfinite(sum), "froxel debris pixel must be finite");
            if (sum > 0.05f)
            {
                debrisLitPixels++;
            }
        }
    }
    dev->unmapStagingTexture(colStage);
    Require(debrisLitPixels > 0u,
            "non-self-lit 3D debris must be lit by TransparencyFroxels with zero pingSh");
    froxelPass.ReleaseTargets();
}

struct SurfaceShadowTestResources
{
    nvrhi::TextureHandle depthWorldTex;
    nvrhi::TextureHandle pongHfTex;
    nvrhi::TextureHandle giDiffTex;
    nvrhi::TextureHandle ssdoTex;
    nvrhi::TextureHandle preFinalTex;
    nvrhi::BufferHandle shadowUniform;
    float viewProj[16] = {};
};

void PopulateSurfaceShadowBuffers(std::vector<float> &depthData,
                                std::vector<uint32_t> &pongHfData,
                                std::vector<uint32_t> &giData,
                                std::vector<uint16_t> &ssdoData)
{
    const float tanHalf = std::tan(0.5f);
    for (uint32_t cbY = 0u; cbY < 64u; cbY++)
    {
        for (uint32_t cbX = 0u; cbX < 64u; cbX++)
        {
            const uint32_t isOdd = cbX >= 32u ? 1u : 0u;
            const uint32_t regX = (cbX - isOdd * 32u) * 2u + ((isOdd + cbY) & 1u);
            const float u = (float(regX) + 0.5f) / 64.0f;
            const float v = (float(cbY) + 0.5f) / 64.0f;
            const float rx = (2.0f * u - 1.0f) * tanHalf;
            const float ry = -(2.0f * v - 1.0f) * tanHalf;
            const float rz = -1.0f;
            const float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
            const float dirY = ry / rLen;
            if (dirY < -1e-4f)
            {
                depthData[cbY * 64u + cbX] = -1.0f / dirY;
            }
            if (regX < 32u)
            {
                pongHfData[cbY * 64u + cbX] = PackRgbE32(128.0f, 128.0f, 128.0f);
            }
        }
    }

    const uint32_t litGi = PackE5B9G9R9(1.2f, 1.2f, 1.2f);
    const uint32_t darkGi = PackE5B9G9R9(0.04f, 0.04f, 0.04f);
    for (uint32_t y = 0u; y < 64u; y++)
    {
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const bool litHalf = (x < 32u);
            giData[y * 64u + x] = litHalf ? litGi : darkGi;
            const size_t base = (size_t(y) * 64u + x) * 4u;
            ssdoData[base + 1u] = FloatToHalf(1.0f);
            ssdoData[base + 3u] = FloatToHalf(litHalf ? 1.0f : 0.20f);
        }
    }
}

void CreateSurfaceShadowTestResources(nvrhi::IDevice *dev, SurfaceShadowTestResources &res)
{
    auto makeSrvTex = [&](nvrhi::Format fmt, const char *name)
    {
        nvrhi::TextureDesc td;
        td.width = 64u;
        td.height = 64u;
        td.format = fmt;
        td.isShaderResource = true;
        td.keepInitialState = true;
        td.initialState = nvrhi::ResourceStates::ShaderResource;
        td.debugName = name;
        return dev->createTexture(td);
    };
    res.depthWorldTex = makeSrvTex(nvrhi::Format::R32_FLOAT, "smokeShadowDepthWorld");
    res.pongHfTex = makeSrvTex(nvrhi::Format::R32_UINT, "smokeShadowPongHf");
    res.giDiffTex = makeSrvTex(nvrhi::Format::R32_UINT, "smokeShadowGiDiff");
    res.ssdoTex = makeSrvTex(nvrhi::Format::RGBA16_FLOAT, "smokeShadowSsdo");
    res.preFinalTex = makeSrvTex(nvrhi::Format::RGBA16_FLOAT, "smokeShadowPreFinal");

    std::vector<float> depthData(64u * 64u, 1000.0f);
    std::vector<uint32_t> pongHfData(64u * 64u, 0u);
    std::vector<uint32_t> giData(64u * 64u, 0u);
    std::vector<uint16_t> ssdoData(64u * 64u * 4u, 0u);
    std::vector<uint16_t> preFinalData(64u * 64u * 4u, 0u);
    PopulateSurfaceShadowBuffers(depthData, pongHfData, giData, ssdoData);

    ShGlobalUniform sgu = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    std::copy_n(camPos, 3, sgu.cameraPosition);
    qray::Matrix::GetViewMatrix(sgu.view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::Inverse(sgu.invView, sgu.view);
    qray::Matrix::MakeProjectionMatrix(sgu.projection, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Inverse(sgu.invProjection, sgu.projection);
    sgu.renderWidth = 64.0f;
    sgu.renderHeight = 64.0f;
    sgu.upscaledRenderWidth = 64.0f;
    sgu.upscaledRenderHeight = 64.0f;
    sgu.rayLength = 100.0f;
    sgu.rayCullMaskWorld = INSTANCE_MASK_WORLD_0;
    sgu.worldUpVector[1] = 1.0f;
    sgu.instanceGeomCount[0] = 1;
    sgu.finalGatherParams[0] = 1u;
    sgu.ssdoParams[0] = 1.0f;
    sgu.ssdoParams[1] = 1.0f;
    qray::Matrix::Multiply(res.viewProj, sgu.view, sgu.projection);

    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.keepInitialState = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    res.shadowUniform = dev->createBuffer(ud);

    auto upCmd = dev->createCommandList();
    upCmd->open();
    upCmd->writeBuffer(res.shadowUniform, &sgu, sizeof(sgu));
    upCmd->writeTexture(res.depthWorldTex, 0u, 0u, depthData.data(), 64u * sizeof(float));
    upCmd->writeTexture(res.pongHfTex, 0u, 0u, pongHfData.data(), 64u * sizeof(uint32_t));
    upCmd->writeTexture(res.giDiffTex, 0u, 0u, giData.data(), 64u * sizeof(uint32_t));
    upCmd->writeTexture(res.ssdoTex, 0u, 0u, ssdoData.data(), 64u * 4u * sizeof(uint16_t));
    upCmd->writeTexture(res.preFinalTex, 0u, 0u, preFinalData.data(), 64u * 4u * sizeof(uint16_t));
    upCmd->close();
    dev->executeCommandList(upCmd);
    dev->waitForIdle();
}

void ReadbackAndCheckSurfaceShadow(nvrhi::IDevice *dev, const SmokeSceneResources &r, const char *label)
{
    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, std::string("map shadow color0 ") + label);
    double leftSum = 0.0, rightSum = 0.0;
    uint32_t leftCnt = 0u, rightCnt = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float rC = HalfToFloat(row[x * 4u + 0u]);
            const float gC = HalfToFloat(row[x * 4u + 1u]);
            const float bC = HalfToFloat(row[x * 4u + 2u]);
            const float lum = rC * 0.2126f + gC * 0.7152f + bC * 0.0722f;
            Require(std::isfinite(lum), std::string("shadow blood pixel must be finite ") + label);
            if (lum <= 1e-4f)
            {
                continue;
            }
            if (x < 30u)
            {
                leftSum += double(lum);
                leftCnt++;
            }
            else if (x > 33u)
            {
                rightSum += double(lum);
                rightCnt++;
            }
        }
    }
    dev->unmapStagingTexture(colStage);
    Require(leftCnt > 0u && rightCnt > 0u, std::string("both lit and shadowed halves must draw ") + label);
    const double leftMean = leftSum / double(leftCnt);
    const double rightMean = rightSum / double(rightCnt);
    std::cout << "qray_gpu_particles_smoke [" << label << "]: leftCnt=" << leftCnt
              << " leftMean=" << leftMean << " rightCnt=" << rightCnt
              << " rightMean=" << rightMean << '\n';
    Require(rightMean < leftMean * 0.40,
            std::string("shadowed surface must darken resting ") + label);
}

void VerifySurfaceShadowCase(nvrhi::IDevice *dev,
                             qray::rhi::RhiFrameContext &frameCtx,
                             qray::rhi::RhiTextureTable &texTable,
                             const qray::RhiGpuParticlePass::CreateInfo &ci,
                             const SmokeSceneResources &r,
                             QrGpuParticleRenderMode mode,
                             const char *label)
{
    qray::RhiGpuParticlePass shadowPass;
    Require(shadowPass.Create(ci), std::string("Create shadow pass ") + label);
    shadowPass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);

    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;
    std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> bloodSpawns = {
        MakeModeBurst(mode, -1.2f, 0.30f, -2.5f, restFlags),
        MakeModeBurst(mode,  1.2f, 0.30f, -2.5f, restFlags),
    };
    for (auto &sub : bloodSpawns)
    {
        sub.burst.count = 16u;
        sub.burst.sizeStartMin = 0.35f;
        sub.burst.sizeStartMax = 0.35f;
        sub.burst.emission = 0.0f;
        sub.burst.colorStart = { { 0.85f, 0.06f, 0.06f, 1.0f } };
        sub.burst.colorEnd = { { 0.85f, 0.06f, 0.06f, 1.0f } };
    }

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 18; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }
        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = res.shadowUniform;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? bloodSpawns.data() : nullptr;
        si.spawnCount = step == 0 ? 2u : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(shadowPass.Simulate(cmd, si), std::string("shadow Simulate ") + label);

        if (step == 17)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = res.depthWorldTex;
            ri.pPreFinalTexture = res.preFinalTex;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pPongHfTexture = res.pongHfTex;
            ri.pGiDiffuseTexture = res.giDiffTex;
            ri.pSsdoTexture = res.ssdoTex;
            ri.pUniformBuffer = res.shadowUniform;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = res.viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(shadowPass.Render(cmd, ri), std::string("shadow Render ") + label);
        }
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();
    ReadbackAndCheckSurfaceShadow(dev, r, label);
    shadowPass.ReleaseTargets();
}

void UploadDarkRoomChipBuffers(nvrhi::IDevice *dev, const SurfaceShadowTestResources &res)
{
    std::vector<uint32_t> giData(64u * 64u, 0u);
    std::vector<uint16_t> ssdoData(64u * 64u * 4u, 0u);
    const uint32_t litGi = PackE5B9G9R9(1.2f, 1.2f, 1.2f);
    const uint32_t darkGi = PackE5B9G9R9(0.0005f, 0.0005f, 0.0005f);
    for (uint32_t y = 0u; y < 64u; y++)
    {
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const bool litHalf = (x < 32u);
            giData[y * 64u + x] = litHalf ? litGi : darkGi;
            const size_t base = (size_t(y) * 64u + x) * 4u;
            ssdoData[base + 1u] = FloatToHalf(1.0f);
            ssdoData[base + 3u] = FloatToHalf(litHalf ? 1.0f : 0.5f);
        }
    }
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeTexture(res.giDiffTex, 0u, 0u, giData.data(), 64u * sizeof(uint32_t));
    cmd->writeTexture(res.ssdoTex, 0u, 0u, ssdoData.data(), 64u * 4u * sizeof(uint16_t));
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
}

void ReadbackAndVerifyDarkRoomChips(nvrhi::IDevice *dev, const SmokeSceneResources &r)
{
    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map dark room chip color0");
    double litSum = 0.0, darkSum = 0.0;
    uint32_t litCnt = 0u, darkCnt = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float rC = HalfToFloat(row[x * 4u + 0u]);
            const float gC = HalfToFloat(row[x * 4u + 1u]);
            const float bC = HalfToFloat(row[x * 4u + 2u]);
            const float aC = HalfToFloat(row[x * 4u + 3u]);
            Require(std::isfinite(rC) && std::isfinite(gC) && std::isfinite(bC) && std::isfinite(aC) &&
                        rC >= 0.0f && gC >= 0.0f && bC >= 0.0f,
                    "dark room chip pixel must be finite non-negative");
            if (aC <= 0.5f)
            {
                continue;
            }
            const float lum = rC * 0.2126f + gC * 0.7152f + bC * 0.0722f;
            if (x < 30u)
            {
                litSum += double(lum);
                litCnt++;
            }
            else if (x > 33u)
            {
                darkSum += double(lum);
                darkCnt++;
            }
        }
    }
    dev->unmapStagingTexture(colStage);
    Require(litCnt > 0u && darkCnt > 0u, "both lit and pitch-dark halves must draw resting RETRO_SQUARE chips");
    const double litMean = litSum / double(litCnt);
    const double darkMean = darkSum / double(darkCnt);
    std::cout << "qray_gpu_particles_smoke [dark_room_chips]: litCnt=" << litCnt
              << " litMean=" << litMean << " darkCnt=" << darkCnt
              << " darkMean=" << darkMean << '\n';
    Require(darkMean < 0.0015, "pitch-dark resting RETRO_SQUARE chips must not glow with a 0.015 floor");
    Require(litMean > 0.15, "bright-floor resting RETRO_SQUARE chips must keep normal brightness");
}

void VerifyDarkRoomRestingChipParity(nvrhi::IDevice *dev,
                                     qray::rhi::RhiFrameContext &frameCtx,
                                     qray::rhi::RhiTextureTable &texTable,
                                     const qray::RhiGpuParticlePass::CreateInfo &ci,
                                     const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass pass;
    Require(pass.Create(ci), "Create dark room chip pass");
    pass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);
    UploadDarkRoomChipBuffers(dev, res);

    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                               QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT;
    std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> chipSpawns = {
        MakeModeBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, -1.2f, 0.30f, -2.5f, restFlags),
        MakeModeBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,  1.2f, 0.30f, -2.5f, restFlags),
    };
    for (auto &sub : chipSpawns)
    {
        sub.burst.count = 16u;
        sub.burst.sizeStartMin = 0.35f;
        sub.burst.sizeStartMax = 0.35f;
        sub.burst.emission = 0.0f;
        sub.burst.stain.kind = QR_SURFACE_STAIN_NONE;
        sub.burst.colorStart = { { 0.50f, 0.50f, 0.50f, 1.0f } };
        sub.burst.colorEnd = { { 0.50f, 0.50f, 0.50f, 1.0f } };
    }

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 18; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }
        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = res.shadowUniform;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? chipSpawns.data() : nullptr;
        si.spawnCount = step == 0 ? 2u : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "dark room chip Simulate");

        if (step == 17)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = res.depthWorldTex;
            ri.pPreFinalTexture = res.preFinalTex;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pPongHfTexture = res.pongHfTex;
            ri.pGiDiffuseTexture = res.giDiffTex;
            ri.pSsdoTexture = res.ssdoTex;
            ri.pUniformBuffer = res.shadowUniform;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = res.viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "dark room chip Render");
        }
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();
    ReadbackAndVerifyDarkRoomChips(dev, r);
    pass.ReleaseTargets();
}

void UploadRetroLiquidPreFinal(nvrhi::IDevice *dev, const SurfaceShadowTestResources &res)
{
    std::vector<uint16_t> preFinalData(64u * 64u * 4u, 0u);
    for (uint32_t y = 0u; y < 64u; y++)
    {
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const bool litHalf = (x < 32u);
            const size_t base = (size_t(y) * 64u + x) * 4u;
            preFinalData[base + 0u] = FloatToHalf(litHalf ? 0.32f : 0.004f);
            preFinalData[base + 1u] = FloatToHalf(litHalf ? 0.30f : 0.004f);
            preFinalData[base + 2u] = FloatToHalf(litHalf ? 0.28f : 0.004f);
            preFinalData[base + 3u] = FloatToHalf(1.0f);
        }
    }
    auto pfCmd = dev->createCommandList();
    pfCmd->open();
    pfCmd->writeTexture(res.preFinalTex, 0u, 0u, preFinalData.data(), 64u * 4u * sizeof(uint16_t));
    pfCmd->close();
    dev->executeCommandList(pfCmd);
    dev->waitForIdle();
}

void ReadbackAndVerifyRetroLiquidBlood(nvrhi::IDevice *dev, const SmokeSceneResources &r)
{
    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map retro liquid blood color0");

    double leftSumR = 0.0, leftSumG = 0.0, leftSumB = 0.0, leftSumLum = 0.0, rightSumLum = 0.0;
    uint32_t leftCnt = 0u, rightCnt = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float rC = HalfToFloat(row[x * 4u + 0u]);
            const float gC = HalfToFloat(row[x * 4u + 1u]);
            const float bC = HalfToFloat(row[x * 4u + 2u]);
            Require(std::isfinite(rC) && std::isfinite(gC) && std::isfinite(bC) &&
                        rC >= 0.0f && gC >= 0.0f && bC >= 0.0f,
                    "retro liquid blood pixel must be finite non-negative");
            const float maxC = std::max(rC, std::max(gC, bC));
            if (maxC <= 1e-5f)
            {
                continue;
            }
            const float lum = rC * 0.2126f + gC * 0.7152f + bC * 0.0722f;
            if (x < 30u)
            {
                leftSumR += double(rC);
                leftSumG += double(gC);
                leftSumB += double(bC);
                leftSumLum += double(lum);
                leftCnt++;
            }
            else if (x > 33u)
            {
                rightSumLum += double(lum);
                rightCnt++;
            }
        }
    }
    dev->unmapStagingTexture(colStage);

    Require(leftCnt > 0u && rightCnt > 0u,
            "both lit and shadowed halves must draw retro_liquid_blood");
    const double leftMeanR = leftSumR / double(leftCnt);
    const double leftMeanG = leftSumG / double(leftCnt);
    const double leftMeanB = leftSumB / double(leftCnt);
    const double leftMeanLum = leftSumLum / double(leftCnt);
    const double rightMeanLum = rightSumLum / double(rightCnt);
    std::cout << "qray_gpu_particles_smoke [retro_liquid_blood]: leftCnt=" << leftCnt
              << " leftMeanR=" << leftMeanR << " leftMeanLum=" << leftMeanLum
              << " rightCnt=" << rightCnt << " rightMeanLum=" << rightMeanLum << '\n';
    Require(leftMeanR > leftMeanG * 4.0 && leftMeanR > leftMeanB * 4.0,
            "lit retro liquid blood stays pure dark crimson");
    Require(leftMeanLum < 0.15,
            "lit retro liquid blood absorbs bright stone rather than glowing like confetti");
    Require(rightMeanLum < leftMeanLum * 0.15 && rightMeanLum < 0.005,
            "shadowed retro liquid blood stays genuinely dark on shadowed floor");
}

void VerifyRetroLiquidBloodMaterial(nvrhi::IDevice *dev,
                                    qray::rhi::RhiFrameContext &frameCtx,
                                    qray::rhi::RhiTextureTable &texTable,
                                    const qray::RhiGpuParticlePass::CreateInfo &ci,
                                    const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass pass;
    Require(pass.Create(ci), "Create retro liquid blood pass");
    pass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);
    UploadRetroLiquidPreFinal(dev, res);

    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                               QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT;
    std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> bloodSpawns = {
        MakeModeBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, -1.2f, 0.30f, -2.5f, restFlags),
        MakeModeBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,  1.2f, 0.30f, -2.5f, restFlags),
    };
    for (auto &sub : bloodSpawns)
    {
        sub.burst.count = 16u;
        sub.burst.sizeStartMin = 0.35f;
        sub.burst.sizeStartMax = 0.35f;
        sub.burst.emission = 0.0f;
        sub.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
        sub.burst.colorStart = { { 0.068f, 0.0f, 0.0f, 1.0f } };
        sub.burst.colorEnd = { { 0.022f, 0.0f, 0.0f, 1.0f } };
    }

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 18; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }
        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = res.shadowUniform;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? bloodSpawns.data() : nullptr;
        si.spawnCount = step == 0 ? 2u : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "retro liquid blood Simulate");

        if (step == 17)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = res.depthWorldTex;
            ri.pPreFinalTexture = res.preFinalTex;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pPongHfTexture = res.pongHfTex;
            ri.pGiDiffuseTexture = res.giDiffTex;
            ri.pSsdoTexture = res.ssdoTex;
            ri.pUniformBuffer = res.shadowUniform;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = res.viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "retro liquid blood Render");
        }
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();
    ReadbackAndVerifyRetroLiquidBlood(dev, r);
    pass.ReleaseTargets();
}

struct MediumTestSpec
{
    float x = 0.0f;
    float y = 0.0f;
    float velY = 0.0f;
    float gravityScale = 1.0f;
    float drag = 0.0f;
    float lifetime = 5.0f;
    float emission = 20.0f;
    uint32_t flags = 0u;
    QrParticleMediumResponse response = {};
};

qray::RhiGpuParticlePass::SpawnSubmission MakeMediumTestBurst(const MediumTestSpec &spec)
{
    qray::RhiGpuParticlePass::SpawnSubmission sub = {};
    sub.burst.origin = { { spec.x, spec.y, 0.0f } };
    sub.burst.direction = { { 0.0f, spec.velY >= 0.0f ? 1.0f : -1.0f, 0.0f } };
    sub.burst.coneHalfAngleRadians = 0.0f;
    sub.burst.count = 1u;
    sub.burst.speedMin = std::abs(spec.velY);
    sub.burst.speedMax = std::abs(spec.velY);
    sub.burst.sizeStartMin = 0.05f;
    sub.burst.sizeStartMax = 0.05f;
    sub.burst.sizeEndScale = 1.0f;
    sub.burst.lifetimeMin = spec.lifetime;
    sub.burst.lifetimeMax = spec.lifetime;
    sub.burst.gravityScale = spec.gravityScale;
    sub.burst.drag = spec.drag;
    sub.burst.restitution = 0.25f;
    sub.burst.friction = 0.5f;
    sub.burst.colorStart = { { 1.0f, 0.2f, 0.1f, 1.0f } };
    sub.burst.colorEnd = { { 1.0f, 0.1f, 0.05f, 0.0f } };
    sub.burst.emission = spec.emission;
    sub.burst.material = QR_NO_MATERIAL;
    sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    sub.burst.flags = spec.flags;
    sub.burst.mediumResponse = spec.response;
    return sub;
}

std::vector<qray::RhiGpuParticlePass::ShGpuParticle> ReadbackParticlePool(
    nvrhi::IDevice *dev, qray::RhiGpuParticlePass &pass)
{
    const uint32_t count = pass.GetActiveSlotLimit();
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(count) * sizeof(qray::RhiGpuParticlePass::ShGpuParticle);
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stageDesc.debugName = "mediumPoolReadback";
    nvrhi::BufferHandle poolStage = dev->createBuffer(stageDesc);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(poolStage, 0, pass.GetParticlePoolBuffer(), 0, stageDesc.byteSize);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *mapped = static_cast<const qray::RhiGpuParticlePass::ShGpuParticle *>(
        dev->mapBuffer(poolStage, nvrhi::CpuAccessMode::Read));
    Require(mapped != nullptr, "map medium particle pool readback");
    std::vector<qray::RhiGpuParticlePass::ShGpuParticle> out(mapped, mapped + count);
    dev->unmapBuffer(poolStage);
    return out;
}

void VerifyImpactStainKillAndClear(nvrhi::IDevice *dev,
                                   qray::rhi::RhiFrameContext &frameCtx,
                                   qray::rhi::RhiTextureTable &texTable,
                                   const qray::RhiGpuParticlePass::CreateInfo &ci,
                                   const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass pass;
    Require(pass.Create(ci), "Create impact kill pass");
    pass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);

    qray::RhiGpuParticlePass::SpawnSubmission impactBurst = MakeModeBurst(
        QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, -1.2f, 0.30f, -2.5f,
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT |
            QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT);
    impactBurst.burst.count = 16u;
    impactBurst.burst.sizeStartMin = 0.35f;
    impactBurst.burst.sizeStartMax = 0.35f;
    impactBurst.burst.emission = 0.0f;
    impactBurst.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    impactBurst.burst.colorStart = { { 0.068f, 0.0f, 0.0f, 1.0f } };
    impactBurst.burst.colorEnd = { { 0.022f, 0.0f, 0.0f, 1.0f } };

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 18; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }
        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = res.shadowUniform;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? &impactBurst : nullptr;
        si.spawnCount = step == 0 ? 1u : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "impact kill Simulate");

        if (step == 17)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = res.depthWorldTex;
            ri.pPreFinalTexture = res.preFinalTex;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pPongHfTexture = res.pongHfTex;
            ri.pGiDiffuseTexture = res.giDiffTex;
            ri.pSsdoTexture = res.ssdoTex;
            ri.pUniformBuffer = res.shadowUniform;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = res.viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "impact kill Render");
        }
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();

    const auto pool = ReadbackParticlePool(dev, pass);
    for (uint32_t i = 0u; i < pool.size(); i++)
    {
        Require(pool[i].velAndLife[3] == 0.0f && pool[i].posAndAge[3] == 0.0f,
                "Impact-killed blood particle must clear GPU pool slot on hit");
    }

    nvrhi::TextureDesc colStageDesc = r.color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), r.color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    size_t pitch = 0;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map impact kill color0");
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0u; x < 64u; x++)
        {
            Require(HalfToFloat(row[x * 4u + 3u]) == 0.0f,
                    "Impact-killed blood particle must draw zero alpha after collision");
        }
    }
    dev->unmapStagingTexture(colStage);
    pass.ReleaseTargets();
}

std::array<QrMediumVolume, 2> BuildSmokeTestMediumVolumes()
{
    QrMediumVolume water = {};
    water.kind = QR_PARTICLE_MEDIUM_WATER;
    water.worldFromLocal.matrix[0][0] = 2.0f;
    water.worldFromLocal.matrix[1][1] = 1.5f;
    water.worldFromLocal.matrix[2][2] = 4.0f;
    water.worldFromLocal.matrix[0][3] = -2.0f;
    water.worldFromLocal.matrix[1][3] = 1.5f;
    water.turbulenceStrength = -1.0f;

    QrMediumVolume lava = {};
    lava.kind = QR_PARTICLE_MEDIUM_LAVA;
    lava.worldFromLocal.matrix[0][0] = 2.0f;
    lava.worldFromLocal.matrix[1][1] = 1.0f;
    lava.worldFromLocal.matrix[2][2] = 4.0f;
    lava.worldFromLocal.matrix[0][3] = 6.0f;
    lava.worldFromLocal.matrix[1][3] = 1.0f;
    lava.turbulenceStrength = -1.0f;
    return { water, lava };
}

std::array<qray::RhiGpuParticlePass::SpawnSubmission, 12> BuildMediumTestSpawns()
{
    const uint32_t collideMedia =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT;
    const uint32_t bloodFlags = collideMedia | QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT;
    const QrParticleMediumResponse bloodResp = { 1.06f, 1.5f, 0.0f, 0.0f, 0.30f, 0.0f };
    const QrParticleMediumResponse floatingBloodResp = { 1.95f, 2.0f, 2.2f, 4.5f, 0.14f, 0.0f };
    const QrParticleMediumResponse entryResp = { 0.0f, -1.0f, 0.0f, 0.0f, 0.20f, 0.0f };
    const QrParticleMediumResponse fireResp = { 0.0f, 1.0f, 14.0f, 0.0f, 0.15f, 0.0f };
    const QrParticleMediumResponse debrisResp = { 0.2f, 0.5f, 0.0f, 0.0f, 0.50f, 0.0f };
    const QrParticleMediumResponse stoneResp = { 0.0f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f };
    const QrParticleMediumResponse bubbleResp = { 1.5f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f };

    return {
        MakeMediumTestBurst({ -2.0f, 2.5f, 0.0f, 1.0f, 0.0f, 5.0f, 0.0f,
                              QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT,
                              {} }),
        MakeMediumTestBurst({ -6.0f, 2.5f, 0.0f, 1.15f, 0.4f, 5.0f, 0.0f, bloodFlags, bloodResp }),
        MakeMediumTestBurst({ -2.0f, 2.5f, 0.0f, 1.15f, 0.4f, 5.0f, 0.0f, bloodFlags, bloodResp }),
        MakeMediumTestBurst({ -3.0f, 3.15f, -10.0f, 0.0f, 0.0f, 5.0f, 0.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT, entryResp }),
        MakeMediumTestBurst({ -1.0f, 2.85f, -10.0f, 0.0f, 0.0f, 5.0f, 0.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT, entryResp }),
        MakeMediumTestBurst({ -2.0f, 1.5f, 0.0f, 0.0f, 0.0f, 2.0f, 20.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                              QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT, fireResp }),
        MakeMediumTestBurst({ 6.0f, 1.0f, 0.0f, 0.0f, 0.0f, 2.0f, 20.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                              QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT, fireResp }),
        MakeMediumTestBurst({ 6.0f, 2.35f, -2.0f, 1.0f, 0.0f, 5.0f, 0.0f, collideMedia, debrisResp }),
        MakeMediumTestBurst({ 6.0f, 0.50f, -4.0f, 2.0f, 0.0f, 5.0f, 0.0f, collideMedia, stoneResp }),
        MakeMediumTestBurst({ -2.0f, 2.6f, 2.0f, 0.0f, 0.0f, 5.0f, 0.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                              QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT, bubbleResp }),
        MakeMediumTestBurst({ -2.0f, 2.6f, 2.0f, 0.0f, 0.0f, 5.0f, 0.0f,
                              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                              QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT, bubbleResp }),
        MakeMediumTestBurst({ -2.0f, 3.25f, -4.0f, 1.45f, 1.05f, 14.0f, 0.0f,
                              bloodFlags | QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT, floatingBloodResp }),
    };
}

void VerifyMediumShortStep(const std::vector<qray::RhiGpuParticlePass::ShGpuParticle> &pool)
{
    Require(pool.size() >= 12u, "Medium short-step pool count mismatch");
    Require(std::abs(pool[3].velAndLife[1] - (-2.0f)) < 0.15f,
            "Air-to-water entry brake did not damp velocity");
    Require(std::abs(pool[4].velAndLife[1] - (-10.0f)) < 0.15f,
            "Underwater spawn must not trigger false frame-0 surface entry brake");
}

void VerifyMediumLongStep(const std::vector<qray::RhiGpuParticlePass::ShGpuParticle> &pool)
{
    Require(pool.size() >= 12u, "Medium long-step pool count mismatch");
    Require(pool[0].posAndAge[1] < 0.25f, "Opt-in particle without AFFECTED_BY_MEDIA must ignore water");
    Require(pool[1].posAndAge[1] < 0.35f && pool[2].posAndAge[1] > 2.10f,
            "Blood in water must settle noticeably slower than in air");
    const uint32_t bloodWaterFlags = pool[2].meta[0] >> 8u;
    Require((bloodWaterFlags & (1u << 5)) == 0u,
            "NO_FLOOR_REST_IN_LIQUID particle unexpectedly entered resting state");
    Require(pool[5].posAndAge[3] >= pool[5].velAndLife[3] && pool[5].sizeAndStretch[3] < 2.0f,
            "Fire in water did not quench and cool emission");
    Require(pool[6].posAndAge[3] < pool[6].velAndLife[3] && pool[6].sizeAndStretch[3] > 19.0f,
            "Fire in lava should remain alive and emissive");
    Require(pool[7].posAndAge[1] < 1.85f && pool[7].posAndAge[1] >= 0.0f,
            "Particle above opaque lava surface bounced instead of plunging into lava");
    Require(pool[8].posAndAge[1] >= -0.05f && pool[8].posAndAge[1] <= 0.15f,
            "Particle inside lava failed to collide with solid pit floor");
    Require(pool[9].posAndAge[3] >= pool[9].velAndLife[3],
            "Bubble with POP_ON_LIQUID_EXIT did not pop on water exit");
    Require(pool[10].posAndAge[3] < pool[10].velAndLife[3] &&
                pool[10].posAndAge[1] >= 2.85f && pool[10].posAndAge[1] <= 3.05f,
            "Floater with FLOAT_ON_SURFACE did not stay clamped near water surface");
    Require(pool[11].posAndAge[3] > 2.0f &&
                pool[11].posAndAge[3] < pool[11].velAndLife[3] &&
                pool[11].posAndAge[1] >= 2.75f &&
                pool[11].posAndAge[1] <= 3.05f,
            "Air-dropped blood with FLOAT_ON_SURFACE must stay floating at water surface and slowly dissolve");
}

void RunMediumPhysicsTests(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    const auto media = BuildSmokeTestMediumVolumes();
    const auto spawns = BuildMediumTestSpawns();

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 30; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = r.uniformBuf;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? spawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(spawns.size()) : 0u;
        si.pMediumVolumes = media.data();
        si.mediumVolumeCount = uint32_t(media.size());
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate (medium test)");
        frameCtx.EndSlot(fi);

        if (step == 2)
        {
            dev->waitForIdle();
            VerifyMediumShortStep(ReadbackParticlePool(dev, pass));
        }
    }

    dev->waitForIdle();
    VerifyMediumLongStep(ReadbackParticlePool(dev, pass));
}

void VerifyDecalFloorBlocksPassThroughLiquid(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass)
{
    SmokeSceneResources floorRes;
    BuildSmokeFloorGeom(dev, floorRes, false, uint32_t(PORTAL_FLAG_RECEIVE_DECALS));

    nvrhi::BufferHandle stainCntBuf = MakeStructBuf(
        dev, 64u, sizeof(uint32_t), nvrhi::ResourceStates::UnorderedAccess, "decalTestStainCnt", true);
    nvrhi::BufferHandle stainEvtBuf = MakeStructBuf(
        dev, sizeof(qray::RhiSurfaceStainPass::ShSurfaceStainEvent) * 16u,
        sizeof(qray::RhiSurfaceStainPass::ShSurfaceStainEvent),
        nvrhi::ResourceStates::UnorderedAccess, "decalTestStainEvts", true);
    nvrhi::BufferDesc cntStageDesc;
    cntStageDesc.byteSize = 16u;
    cntStageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    cntStageDesc.debugName = "decalTestStainCntStage";
    nvrhi::BufferHandle stainCntStage = dev->createBuffer(cntStageDesc);

    QrMediumVolume subSlime = {};
    subSlime.kind = QR_PARTICLE_MEDIUM_SLIME;
    subSlime.worldFromLocal.matrix[0][0] = 4.0f;
    subSlime.worldFromLocal.matrix[1][1] = 0.98f;
    subSlime.worldFromLocal.matrix[2][2] = 4.0f;
    subSlime.worldFromLocal.matrix[1][3] = -1.0f;
    subSlime.flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;

    MediumTestSpec spec = {};
    spec.y = 0.20f;
    spec.velY = -5.0f;
    spec.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                 QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                 QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                 QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    qray::RhiGpuParticlePass::SpawnSubmission spawn = MakeMediumTestBurst(spec);
    spawn.burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
    spawn.burst.stain.radius = 0.25f;
    spawn.burst.stain.opacity = 0.7f;
    spawn.burst.stain.wetness = 0.85f;
    spawn.burst.stain.color = { { 0.068f, 0.0f, 0.0f } };

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = floorRes.staticVerts;
    vb.dynamicVertices = floorRes.dynamicDummy;
    vb.staticIndices = floorRes.staticIndices;
    vb.dynamicIndices = floorRes.indexDummy;
    vb.geometryInstances = floorRes.geomInstances;
    vb.geometryInstancesMatchPrev = floorRes.matchPrev;
    vb.previousDynamicVertices = floorRes.dynamicDummy;
    vb.previousDynamicIndices = floorRes.indexDummy;

    for (int step = 0; step < 6; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        if (step == 0)
        {
            cmd->clearBufferUInt(stainCntBuf, 0u);
        }

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = floorRes.uniformBuf;
        si.pTopLevel = floorRes.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? &spawn : nullptr;
        si.spawnCount = step == 0 ? 1u : 0u;
        si.pMediumVolumes = &subSlime;
        si.mediumVolumeCount = 1u;
        si.pStainCountersBuffer = stainCntBuf;
        si.pStainEventBuffer = stainEvtBuf;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate (decal floor vs sub-floor liquid)");
        frameCtx.EndSlot(fi);
    }

    auto readCmd = dev->createCommandList();
    readCmd->open();
    readCmd->copyBuffer(stainCntStage, 0u, stainCntBuf, 0u, 16u);
    readCmd->close();
    dev->executeCommandList(readCmd);
    dev->waitForIdle();

    const auto pool = ReadbackParticlePool(dev, pass);
    Require(pool[0].posAndAge[1] >= -0.05f,
            "Decal-receiving solid floor above pass-through liquid must block tunneling");
    const auto *cnt = static_cast<const uint32_t *>(dev->mapBuffer(stainCntStage, nvrhi::CpuAccessMode::Read));
    Require(cnt != nullptr && cnt[0] > 0u,
            "Particle hitting decal-receiving floor above pass-through liquid must emit a surface stain");
    dev->unmapBuffer(stainCntStage);
}

qray::RhiGpuParticlePass::SpawnSubmission MakeFluidTestBurst(
    float originX, float originY, float velY, QrFloat4D col, float emission)
{
    qray::RhiGpuParticlePass::SpawnSubmission sub = {};
    sub.burst.origin = { { originX, originY, 0.0f } };
    sub.burst.direction = { { 0.0f, 1.0f, 0.0f } };
    sub.burst.coneHalfAngleRadians = 0.25f;
    sub.burst.count = 8u;
    sub.burst.speedMin = velY;
    sub.burst.speedMax = velY;
    sub.burst.sizeStartMin = 0.25f;
    sub.burst.sizeStartMax = 0.25f;
    sub.burst.sizeEndScale = 1.0f;
    sub.burst.lifetimeMin = 2.0f;
    sub.burst.lifetimeMax = 2.0f;
    sub.burst.gravityScale = 0.2f;
    sub.burst.colorStart = col;
    sub.burst.colorEnd = col;
    sub.burst.emission = emission;
    sub.burst.material = QR_NO_MATERIAL;
    sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    sub.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT;
    return sub;
}

std::vector<qray::RhiGpuParticlePass::ShGpuParticle> ReadbackFullPool(
    nvrhi::IDevice *dev, qray::RhiGpuParticlePass &pass)
{
    const uint32_t count = pass.GetMaxParticles();
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(count) * sizeof(qray::RhiGpuParticlePass::ShGpuParticle);
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stageDesc.debugName = "shatterPoolReadback";
    nvrhi::BufferHandle poolStage = dev->createBuffer(stageDesc);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(poolStage, 0, pass.GetParticlePoolBuffer(), 0, stageDesc.byteSize);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *mapped = static_cast<const qray::RhiGpuParticlePass::ShGpuParticle *>(
        dev->mapBuffer(poolStage, nvrhi::CpuAccessMode::Read));
    Require(mapped != nullptr, "map shatter particle pool readback");
    std::vector<qray::RhiGpuParticlePass::ShGpuParticle> out(mapped, mapped + count);
    dev->unmapBuffer(poolStage);
    return out;
}

std::array<qray::RhiGpuParticlePass::SpawnSubmission, 6> BuildShatterAndMultiLiquidSpawns()
{
    qray::RhiGpuParticlePass::SpawnSubmission rain = {};
    rain.burst.origin = { { 0.0f, 0.25f, 0.0f } };
    rain.burst.direction = { { 0.0f, -1.0f, 0.0f } };
    rain.burst.spawnBoxHalfExtents = { { 0.8f, 0.0f, 0.8f } };
    rain.burst.count = 8u;
    rain.burst.speedMin = 4.0f;
    rain.burst.speedMax = 4.0f;
    rain.burst.sizeStartMin = 0.045f;
    rain.burst.sizeStartMax = 0.045f;
    rain.burst.sizeEndScale = 1.0f;
    rain.burst.lifetimeMin = 1.0f;
    rain.burst.lifetimeMax = 1.0f;
    rain.burst.gravityScale = 1.0f;
    rain.burst.colorStart = { { 0.45f, 0.57f, 0.68f, 0.25f } };
    rain.burst.colorEnd = { { 0.45f, 0.57f, 0.68f, 0.22f } };
    rain.burst.material = QR_NO_MATERIAL;
    rain.burst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    rain.burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                       QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT;

    qray::RhiGpuParticlePass::SpawnSubmission softSmoke = {};
    softSmoke.burst.origin = { { 0.0f, 0.7f, 0.0f } };
    softSmoke.burst.count = 6u;
    softSmoke.burst.sizeStartMin = 0.55f;
    softSmoke.burst.sizeStartMax = 0.55f;
    softSmoke.burst.sizeEndScale = 1.2f;
    softSmoke.burst.lifetimeMin = 2.0f;
    softSmoke.burst.lifetimeMax = 2.0f;
    softSmoke.burst.colorStart = { { 0.6f, 0.6f, 0.6f, 0.5f } };
    softSmoke.burst.colorEnd = { { 0.5f, 0.5f, 0.5f, 0.2f } };
    softSmoke.burst.material = QR_NO_MATERIAL;
    softSmoke.burst.renderMode = QR_GPU_PARTICLE_RENDER_BILLBOARD;
    softSmoke.burst.flags = QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE_BIT;

    return {
        rain,
        MakeFluidTestBurst(-1.2f, 0.8f, 0.3f, { { 0.45f, 0.57f, 0.68f, 0.24f } }, 0.0f),
        MakeFluidTestBurst(-0.4f, 0.8f, 0.3f, { { 0.229f, 0.314f, 0.0068f, 0.56f } }, 0.0f),
        MakeFluidTestBurst(0.4f,  0.8f, 0.3f, { { 1.0f, 0.38f, 0.04f, 1.0f } }, 30.0f),
        MakeFluidTestBurst(1.2f,  0.8f, 0.3f, { { 0.62f, 0.04f, 0.03f, 1.0f } }, 0.0f),
        softSmoke,
    };
}

void VerifyShatterAndBoxReadback(nvrhi::IDevice *dev, qray::RhiGpuParticlePass &pass)
{
    dev->waitForIdle();
    const auto pool = ReadbackFullPool(dev, pass);
    float minX = 1e9f, maxX = -1e9f;
    bool sawChildDroplets = false;
    for (uint32_t i = 0; i < 8u; i++)
    {
        minX = std::min(minX, pool[i].posAndAge[0]);
        maxX = std::max(maxX, pool[i].posAndAge[0]);
        const uint32_t cFlags = pool[i].meta[0] >> 8u;
        if ((cFlags & QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT) == 0u &&
            pool[i].sizeAndStretch[0] < 0.03f)
        {
            sawChildDroplets = true;
        }
    }
    Require(sawChildDroplets && (maxX - minX) > 0.25f,
            "Rain box spawn + 1->3 floor shatter verification failed");

    uint32_t activeSh = 0u;
    for (uint32_t i = pass.GetPrimaryPoolCapacity(); i < pass.GetMaxParticles(); i++)
    {
        if (pool[i].velAndLife[3] > 0.0f && pool[i].sizeAndStretch[0] < 0.03f &&
            pool[i].posAndAge[1] > 0.0f)
        {
            activeSh++;
        }
    }
    Require(activeSh >= 8u, "Expected 2 sibling shatter droplets per hit in secondary shatter pool");
}

struct StaticRebuildCtx
{
    nvrhi::IDevice *dev = nullptr;
    qray::rhi::RhiFrameContext *frameCtx = nullptr;
    qray::rhi::RhiTextureTable *texTable = nullptr;
    qray::RhiGpuParticlePass *pass = nullptr;
    uint32_t step = 0u;
};

qray::rhi::RhiAccelStructs::VertexDataBuffers MakeSmokeVertexData(const SmokeSceneResources &r)
{
    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;
    return vb;
}

qray::RhiGpuParticlePass::SpawnSubmission MakeStaticRebuildBurst(
    QrGpuParticleRenderMode mode,
    float x,
    float y,
    float speedDown,
    float sizeStart,
    uint32_t flags)
{
    qray::RhiGpuParticlePass::SpawnSubmission sub = {};
    sub.burst.origin = { { x, y, 0.0f } };
    sub.burst.direction = { { 0.0f, -1.0f, 0.0f } };
    sub.burst.coneHalfAngleRadians = 0.0f;
    sub.burst.count = 1u;
    sub.burst.speedMin = speedDown;
    sub.burst.speedMax = speedDown;
    sub.burst.sizeStartMin = sizeStart;
    sub.burst.sizeStartMax = sizeStart;
    sub.burst.sizeEndScale = 1.0f;
    sub.burst.velocityStretch = 0.03f;
    sub.burst.lifetimeMin = 8.0f;
    sub.burst.lifetimeMax = 8.0f;
    sub.burst.gravityScale = 1.0f;
    sub.burst.drag = 0.0f;
    sub.burst.restitution = 0.0f;
    sub.burst.friction = 1.0f;
    sub.burst.colorStart = { { 0.7f, 0.1f, 0.1f, 1.0f } };
    sub.burst.colorEnd = { { 0.5f, 0.05f, 0.05f, 1.0f } };
    sub.burst.emission = 1.0f;
    sub.burst.material = QR_NO_MATERIAL;
    sub.burst.renderMode = mode;
    sub.burst.flags = flags;
    return sub;
}

void StepStaticRebuildSim(
    StaticRebuildCtx &ctx,
    const SmokeSceneResources &scene,
    int numSteps,
    float dt,
    const qray::RhiGpuParticlePass::SpawnSubmission *pSpawns = nullptr,
    uint32_t spawnCount = 0u)
{
    const auto vb = MakeSmokeVertexData(scene);
    for (int i = 0; i < numSteps; i++)
    {
        const uint32_t fi = ctx.step % qray::MAX_FRAMES_IN_FLIGHT;
        ctx.frameCtx->BeginSlot(fi);
        nvrhi::ICommandList *cmd = ctx.frameCtx->GetCommandList(fi);
        ctx.texTable->TrackPendingTextures(cmd);

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = scene.uniformBuf;
        si.pTopLevel = scene.tlas;
        si.vertexData = vb;
        si.pSpawns = i == 0 ? pSpawns : nullptr;
        si.spawnCount = i == 0 ? spawnCount : 0u;
        si.dt = dt;
        si.time = float(ctx.step) * (1.0f / 60.0f);
        si.worldUp[0] = 0.0f;
        si.worldUp[1] = 1.0f;
        si.worldUp[2] = 0.0f;
        si.enableCollision = true;
        Require(ctx.pass->Simulate(cmd, si), "RhiGpuParticlePass::Simulate (static rebuild persistence test)");
        ctx.frameCtx->EndSlot(fi);
        ctx.step++;
    }
}

void VerifyStaticRebuildSurvival(
    StaticRebuildCtx &ctx,
    const SmokeSceneResources &shelfScene,
    float airborneYBefore)
{
    constexpr uint32_t kRestingBit = 1u << 5;
    constexpr float kDt = 1.0f / 60.0f;

    ctx.pass->NotifyStaticGeometryChanged();
    StepStaticRebuildSim(ctx, shelfScene, 2, kDt);
    ctx.dev->waitForIdle();

    Require(ctx.pass->GetActiveSlotLimit() == 4u, "NotifyStaticGeometryChanged wiped activeSlotLimit");
    const auto survivedPool = ReadbackParticlePool(ctx.dev, *ctx.pass);
    Require(survivedPool[3].posAndAge[3] < survivedPool[3].velAndLife[3] &&
                survivedPool[3].posAndAge[1] < airborneYBefore,
            "Airborne particle stopped or died after static scene change");
    Require(((survivedPool[0].meta[0] >> 8u) & kRestingBit) != 0u &&
                std::abs(survivedPool[0].posAndAge[1]) < 0.08f && survivedPool[0].velAndLife[1] > 0.9f,
            "Main floor resting liquid lost resting state or normal after static scene change");
    Require(((survivedPool[1].meta[0] >> 8u) & kRestingBit) != 0u &&
                std::abs(survivedPool[1].posAndAge[1] - 2.0f) < 0.08f && survivedPool[1].velAndLife[1] > 0.9f,
            "Shelf resting liquid lost resting state or normal after static scene change");
    Require(((survivedPool[2].meta[0] >> 8u) & kRestingBit) != 0u &&
                std::abs(survivedPool[2].posAndAge[1] - 2.0f) < 0.08f && survivedPool[2].velAndLife[1] > 0.9f,
            "Shelf resting 3D nail lost resting state or normal after static scene change");
}

void VerifyStaleMovableInvalidation(
    StaticRebuildCtx &ctx,
    const SmokeSceneResources &shelfScene,
    const qray::RhiGpuParticlePass::ShGpuParticle &baseSlot0)
{
    constexpr uint32_t kRestingBit = 1u << 5;
    constexpr uint32_t kRestingMovableBit = 1u << 6;
    constexpr uint32_t kRestingDynamicBit = 1u << 7;
    constexpr float kDt = 1.0f / 60.0f;

    qray::RhiGpuParticlePass::ShGpuParticle patchedSlot0 = baseSlot0;
    uint32_t patchedFlags = (patchedSlot0.meta[0] >> 8u) & ~kRestingDynamicBit;
    patchedFlags |= kRestingBit | kRestingMovableBit;
    patchedSlot0.meta[0] = (patchedSlot0.meta[0] & 0xFFu) | (patchedFlags << 8u);
    patchedSlot0.velAndLife[0] = 0.25f;
    patchedSlot0.velAndLife[1] = 0.25f;
    patchedSlot0.velAndLife[2] = 1.0f;
    patchedSlot0.spinData[2] = std::bit_cast<float>(99999u);
    patchedSlot0.spinData[3] = std::bit_cast<float>(99999u);
    {
        auto patchCmd = ctx.dev->createCommandList();
        patchCmd->open();
        patchCmd->writeBuffer(ctx.pass->GetParticlePoolBuffer(), &patchedSlot0, sizeof(patchedSlot0), 0u);
        patchCmd->close();
        ctx.dev->executeCommandList(patchCmd);
        ctx.dev->waitForIdle();
    }

    ctx.pass->NotifyStaticGeometryChanged();
    StepStaticRebuildSim(ctx, shelfScene, 1, 0.0f);
    ctx.dev->waitForIdle();

    const auto dtZeroPool = ReadbackParticlePool(ctx.dev, *ctx.pass);
    const uint32_t dtZeroFlags = dtZeroPool[0].meta[0] >> 8u;
    Require((dtZeroFlags & kRestingMovableBit) == 0u && (dtZeroFlags & kRestingDynamicBit) != 0u &&
                std::bit_cast<uint32_t>(dtZeroPool[0].spinData[2]) == 0u &&
                std::bit_cast<uint32_t>(dtZeroPool[0].spinData[3]) == 0u,
            "Stale RESTING_MOVABLE attachment was not invalidated on dt == 0 frame");

    StepStaticRebuildSim(ctx, shelfScene, 1, kDt);
    ctx.dev->waitForIdle();

    const auto reprobedPool = ReadbackParticlePool(ctx.dev, *ctx.pass);
    const uint32_t reprobedFlags = reprobedPool[0].meta[0] >> 8u;
    Require((reprobedFlags & kRestingBit) != 0u &&
                (reprobedFlags & (kRestingMovableBit | kRestingDynamicBit)) == 0u &&
                std::abs(reprobedPool[0].posAndAge[1]) < 0.08f && reprobedPool[0].velAndLife[1] > 0.9f,
            "Invalidated RESTING_MOVABLE liquid did not cleanly re-rest and restore normal on static floor");
}

void VerifyPropRemovalWakeup(StaticRebuildCtx &ctx, const SmokeSceneResources &floorOnlyScene)
{
    constexpr uint32_t kRestingBit = 1u << 5;
    constexpr float kDt = 1.0f / 60.0f;

    ctx.pass->NotifyStaticGeometryChanged();
    StepStaticRebuildSim(ctx, floorOnlyScene, 12, kDt);
    ctx.dev->waitForIdle();

    const auto postRemovePool = ReadbackParticlePool(ctx.dev, *ctx.pass);
    Require(((postRemovePool[0].meta[0] >> 8u) & kRestingBit) != 0u &&
                std::abs(postRemovePool[0].posAndAge[1]) < 0.08f,
            "Main floor particle moved unexpectedly when unrelated shelf was removed");
    Require(((postRemovePool[1].meta[0] >> 8u) & kRestingBit) == 0u && postRemovePool[1].posAndAge[1] < 1.85f,
            "Shelf liquid particle remained floating after static prop removal");
    Require(((postRemovePool[2].meta[0] >> 8u) & kRestingBit) == 0u && postRemovePool[2].posAndAge[1] < 1.85f,
            "Shelf 3D nail remained floating after static prop removal");
}

void VerifyExplicitParticleReset(StaticRebuildCtx &ctx, const SmokeSceneResources &floorOnlyScene)
{
    constexpr float kDt = 1.0f / 60.0f;

    ctx.pass->RequestReset();
    StepStaticRebuildSim(ctx, floorOnlyScene, 1, kDt);
    ctx.dev->waitForIdle();

    Require(ctx.pass->GetActiveSlotLimit() == 0u, "RequestReset did not clear activeSlotLimit");
    const auto clearedPool = ReadbackFullPool(ctx.dev, *ctx.pass);
    for (uint32_t i = 0u; i < 4u; i++)
    {
        Require(clearedPool[i].velAndLife[3] == 0.0f, "RequestReset did not clear GPU particle pool slot");
    }
}

void RunStaticRebuildPersistenceTests(
    StaticRebuildCtx &ctx,
    const SmokeSceneResources &shelfScene,
    const SmokeSceneResources &floorOnlyScene)
{
    constexpr uint32_t kRestingBit = 1u << 5;
    constexpr float kDt = 1.0f / 60.0f;
    const uint32_t colFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                              QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                              QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
    const std::array<qray::RhiGpuParticlePass::SpawnSubmission, 4> spawns = {
        MakeStaticRebuildBurst(QR_GPU_PARTICLE_RENDER_LIQUID, 0.0f, 0.35f, 2.0f, 0.08f, colFlags),
        MakeStaticRebuildBurst(QR_GPU_PARTICLE_RENDER_LIQUID, 6.0f, 2.35f, 2.0f, 0.08f, colFlags),
        MakeStaticRebuildBurst(QR_GPU_PARTICLE_RENDER_NAIL_3D, 6.2f, 2.35f, 2.0f, 0.12f, colFlags),
        MakeStaticRebuildBurst(QR_GPU_PARTICLE_RENDER_SPARK, -4.0f, 8.0f, 0.5f, 0.08f, colFlags),
    };

    StepStaticRebuildSim(ctx, shelfScene, 25, kDt, spawns.data(), uint32_t(spawns.size()));
    ctx.dev->waitForIdle();

    const auto settledPool = ReadbackParticlePool(ctx.dev, *ctx.pass);
    Require(settledPool.size() == 4u, "Static rebuild test expected 4 active particle slots");
    Require(((settledPool[0].meta[0] >> 8u) & kRestingBit) != 0u,
            "Floor liquid particle failed to settle before static rebuild");
    Require(((settledPool[1].meta[0] >> 8u) & kRestingBit) != 0u &&
                ((settledPool[2].meta[0] >> 8u) & kRestingBit) != 0u,
            "Shelf particles failed to settle before static rebuild");
    Require(((settledPool[3].meta[0] >> 8u) & kRestingBit) == 0u && settledPool[3].posAndAge[1] > 5.0f,
            "Airborne particle should remain airborne before static rebuild");

    VerifyStaticRebuildSurvival(ctx, shelfScene, settledPool[3].posAndAge[1]);
    VerifyStaleMovableInvalidation(ctx, shelfScene, settledPool[0]);
    VerifyPropRemovalWakeup(ctx, floorOnlyScene);
    VerifyExplicitParticleReset(ctx, floorOnlyScene);
}

void RunShatterBoxAndMultiLiquidTests(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    float viewProj[16] = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    float view[16] = {}, proj[16] = {};
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    const auto spawns = BuildShatterAndMultiLiquidSpawns();
    for (int step = 0; step < 12; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);

        if (step == 0)
        {
            cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
            cmd->clearTextureFloat(r.preFinal, nvrhi::AllSubresources, nvrhi::Color(0.25f));
            cmd->clearTextureFloat(r.depthWorld, nvrhi::AllSubresources, nvrhi::Color(25.0f));
            cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);
        }

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = r.uniformBuf;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? spawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(spawns.size()) : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate (shatter/fluid test)");

        if (step == 11)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = r.depthWorld;
            ri.pPreFinalTexture = r.preFinal;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pUniformBuffer = r.uniformBuf;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "RhiGpuParticlePass::Render (fluid + soft smoke)");
        }
        frameCtx.EndSlot(fi);

        if (step == 3)
        {
            VerifyShatterAndBoxReadback(dev, pass);
        }
    }
}

void RunScreenHitSubTest(
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r,
    const std::vector<qray::RhiGpuParticlePass::SpawnSubmission> &spawns,
    uint32_t &outBloodHits,
    uint32_t &outAcidHits)
{
    pass.RequestReset();
    uint32_t trashB = 0u, trashA = 0u;
    pass.ConsumeScreenHits(trashB, trashA);

    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    for (int step = 0; step < 12; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = r.uniformBuf;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? spawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(spawns.size()) : 0u;
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate (screen hit test)");
        frameCtx.EndSlot(fi);
    }
    pass.ConsumeScreenHits(outBloodHits, outAcidHits);
}

void RunScreenHitTests(
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    auto makeAimedBurst = [](uint32_t flags, float dirZ) {
        qray::RhiGpuParticlePass::SpawnSubmission sub = {};
        sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
        sub.burst.flags = flags | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
        sub.burst.count = 16u;
        sub.burst.origin = { { 0.0f, 1.0f, 3.0f } };
        sub.burst.direction = { { 0.0f, 0.0f, dirZ } };
        sub.burst.coneHalfAngleRadians = 0.04f;
        sub.burst.speedMin = 10.0f;
        sub.burst.speedMax = 10.0f;
        sub.burst.sizeStartMin = 0.05f;
        sub.burst.sizeStartMax = 0.05f;
        sub.burst.lifetimeMin = 2.0f;
        sub.burst.lifetimeMax = 2.0f;
        sub.burst.gravityScale = 0.0f;
        sub.burst.colorStart = { { 0.8f, 0.1f, 0.1f, 1.0f } };
        sub.burst.colorEnd = { { 0.4f, 0.05f, 0.05f, 0.0f } };
        return sub;
    };

    uint32_t bloodHits = 0u, acidHits = 0u;

    // 1. Unflagged toward camera + blood-flagged flying away from camera -> 0 hits.
    RunScreenHitSubTest(frameCtx, texTable, pass, r,
        { makeAimedBurst(0u, 1.0f), makeAimedBurst(QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT, -1.0f) },
        bloodHits, acidHits);
    Require(bloodHits == 0u && acidHits == 0u, "unflagged / away bursts must not trigger screen hits");

    // 2. Blood-flagged burst aimed into camera -> bloodHits > 0, acidHits == 0, consumed once.
    RunScreenHitSubTest(frameCtx, texTable, pass, r,
        { makeAimedBurst(QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT, 1.0f) },
        bloodHits, acidHits);
    Require(bloodHits > 0u && acidHits == 0u, "SCREEN_BLOOD burst hitting camera must report blood hits");
    uint32_t secondB = 99u, secondA = 99u;
    pass.ConsumeScreenHits(secondB, secondA);
    Require(secondB == 0u && secondA == 0u, "ConsumeScreenHits must reset pending counters atomically");

    // 3. Acid-flagged burst aimed into camera -> acidHits > 0, bloodHits == 0.
    RunScreenHitSubTest(frameCtx, texTable, pass, r,
        { makeAimedBurst(QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT, 1.0f) },
        bloodHits, acidHits);
    Require(acidHits > 0u && bloodHits == 0u, "SCREEN_ACID burst hitting camera must report acid hits");
}

void RunLiquidSplashApiSmokeTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    pass.RequestReset();
    const QrFloat3D worldUp = { { 0.0f, 1.0f, 0.0f } };

    QrLiquidSplashInfo water = {};
    water.medium = QR_PARTICLE_MEDIUM_WATER;
    water.origin = { { -1.0f, 0.5f, 0.0f } };
    water.normal = worldUp;
    water.velocity = { { 4.0f, -2.0f, 0.0f } };
    water.flags = QR_LIQUID_SPLASH_DISABLE_STAIN_BIT;

    QrLiquidSplashInfo slime = {};
    slime.medium = QR_PARTICLE_MEDIUM_SLIME;
    slime.origin = { { 0.0f, 0.5f, 0.0f } };
    slime.normal = worldUp;

    QrLiquidSplashInfo lava = {};
    lava.medium = QR_PARTICLE_MEDIUM_LAVA;
    lava.origin = { { 1.0f, 0.5f, 0.0f } };
    lava.normal = worldUp;

    std::vector<qray::RhiGpuParticlePass::SpawnSubmission> spawns;
    uint32_t waterDropCount = 0u;
    for (const QrLiquidSplashInfo &splash : { water, slime, lava })
    {
        QrParticleBurstInfo bursts[4] = {};
        const uint32_t n = std::min(qrBuildLiquidSplashBursts(&splash, &worldUp, 4u, bursts), 4u);
        const uint32_t expectedBursts = (splash.medium == QR_PARTICLE_MEDIUM_WATER) ? 2u : 3u;
        Require(n == expectedBursts, "RunLiquidSplashApiSmokeTest burst count mismatch");
        if (splash.medium == QR_PARTICLE_MEDIUM_WATER)
        {
            waterDropCount = bursts[0].count;
        }
        for (uint32_t i = 0; i < n; i++)
        {
            qray::RhiGpuParticlePass::SpawnSubmission sub = {};
            sub.burst = bursts[i];
            spawns.push_back(sub);
        }
    }

    const auto media = BuildSmokeTestMediumVolumes();
    const auto vb = MakeSmokeVertexData(r);

    float viewProj[16] = {};
    const float camPos[3] = { 0.0f, 1.2f, 4.5f };
    float view[16] = {}, proj[16] = {};
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    for (int step = 0; step < 6; step++)
    {
        const uint32_t fi = uint32_t(step % qray::MAX_FRAMES_IN_FLIGHT);
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = r.uniformBuf;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = step == 0 ? spawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(spawns.size()) : 0u;
        si.pMediumVolumes = media.data();
        si.mediumVolumeCount = uint32_t(media.size());
        si.dt = 0.02f;
        si.time = float(step) * 0.02f;
        si.worldUp[1] = 1.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "RhiGpuParticlePass::Simulate (liquid splash API smoke)");

        if (step == 5)
        {
            qray::RhiGpuParticlePass::RenderInputs ri = {};
            ri.frameIndex = fi;
            ri.pFramebuffer = r.framebuffer;
            ri.pDepthTexture = r.depthTex;
            ri.pDepthWorldTexture = r.depthWorld;
            ri.pPreFinalTexture = r.preFinal;
            ri.pPingLfShTexture = r.pingSh;
            ri.pPingLfCocgTexture = r.pingCocg;
            ri.pUniformBuffer = r.uniformBuf;
            ri.pTopLevel = r.tlas;
            ri.pLightSet = r.lightSet;
            ri.pRayStatsSet = r.rayStatsSet;
            ri.pViewProj = viewProj;
            ri.width = 64u;
            ri.height = 64u;
            ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
            ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
            Require(pass.Render(cmd, ri), "RhiGpuParticlePass::Render (liquid splash API smoke)");
        }
        frameCtx.EndSlot(fi);

        if (step == 0)
        {
            dev->waitForIdle();
            const auto pool = ReadbackParticlePool(dev, pass);
            Require(pool.size() >= waterDropCount && waterDropCount > 0u,
                    "Liquid splash smoke readback missing active water drops");
            const uint32_t packedKind =
                (std::bit_cast<uint32_t>(pool[0].stainConfig[2]) >> 16u) & 0xFFu;
            Require(packedKind == static_cast<uint32_t>(QR_SURFACE_STAIN_WATER),
                    "DISABLE_STAIN liquid splash dropped stain.kind needed by fluid resolve");
        }
    }
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        const std::string shaderDir = argc > 1 ? (std::string(argv[1]) + "/") : "Build/";
        RtSmokeContext ctx;
        if (!ctx.Init())
        {
            std::cout << "qray_gpu_particles_smoke: skipped (RayQuery / AccelerationStructure unavailable)\n";
            return 0;
        }

        nvrhi::IDevice *dev = ctx.nvrhi.GetDevice();
        qray::rhi::RhiFrameContext frameCtx;
        Require(frameCtx.Create(dev, qray::MAX_FRAMES_IN_FLIGHT), "RhiFrameContext::Create");
        qray::rhi::RhiTextureTable texTable;
        Require(texTable.Create(dev, 64u, &frameCtx), "RhiTextureTable::Create");

        SmokeSceneResources r;
        BuildSmokeFloorGeom(dev, r);
        BuildSmokeTargetsAndBindings(dev, r);

        qray::RhiGpuParticlePass pass;
        qray::RhiGpuParticlePass::CreateInfo ci = {};
        ci.pDevice = dev;
        ci.pFrameContext = &frameCtx;
        ci.pTextureTable = &texTable;
        ci.pShaderFolderPath = shaderDir.c_str();
        ci.maxParticles = 256u;
        Require(pass.Create(ci), "RhiGpuParticlePass::Create");
        pass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

        std::vector<float> lutVecs(2u * 2u * 2u * 3u, 0.0f);
        for (size_t i = 0; i < 8u; i++)
        {
            lutVecs[i * 3u + 0u] = 4.0f;
        }
        const QrVectorFieldCreateInfo vfi = { 2u, 2u, 2u, lutVecs.data() };
        std::vector<uint16_t> brick;
        qray::RhiGpuParticlePass::ResampleVectorFieldToBrick(vfi, qray::SpatialFrame(), brick);
        const uint32_t lutSlot = pass.AllocateVectorFieldSlot(brick);
        Require(lutSlot != UINT32_MAX, "AllocateVectorFieldSlot");

        qray::RhiGpuParticlePass::VolumeSubmission vol = {};
        vol.volume.kind = QR_VECTOR_FIELD_KIND_LUT_3D;
        vol.volume.worldFromLocal.matrix[0][0] = 8.0f;
        vol.volume.worldFromLocal.matrix[1][1] = 8.0f;
        vol.volume.worldFromLocal.matrix[2][2] = 8.0f;
        vol.volume.worldFromLocal.matrix[0][3] = 2.0f;
        vol.volume.intensity = 1.0f;
        vol.volume.maxSpeed = 6.0f;
        vol.volume.tightness = 0.9f;
        vol.volume.edgeFalloff = 0.0f;
        vol.atlasSlot = lutSlot;

        // Spawn floor-colliding retro square + sparks + billboard + debris + nail_3d,
        // one set inside the LUT vector field at x = 2.0, and one floor-color-sampled burst.
        const uint32_t colFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                                  QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
                                  QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
        qray::RhiGpuParticlePass::SpawnSubmission colorSampleBurst = MakeModeBurst(
            QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, 1.2f, 0.12f, 2.5f,
            colFlags | QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT);
        colorSampleBurst.burst.direction = { { 0.0f, 1.0f, 0.0f } };
        colorSampleBurst.burst.colorStart = { { 0.64f, 0.59f, 0.50f, 1.0f } };
        colorSampleBurst.burst.colorEnd = { { 0.42f, 0.39f, 0.34f, 0.55f } };

        const std::vector<qray::RhiGpuParticlePass::SpawnSubmission> spawns = {
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, -1.0f, 0.45f, -3.5f, colFlags),
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_SPARK,         0.0f, 0.6f,  -1.0f, colFlags),
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_BILLBOARD,    -0.5f, 0.8f,   0.0f, colFlags),
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_DEBRIS_3D,     0.5f, 0.8f,  -2.0f, colFlags),
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_BILLBOARD,     2.0f, 1.0f,   0.0f,
                          QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT),
            MakeModeBurst(QR_GPU_PARTICLE_RENDER_NAIL_3D,      -1.5f, 0.45f, -2.5f, colFlags),
            colorSampleBurst,
        };

        RunSmokeSimulationLoop(dev, frameCtx, texTable, pass, r, vol, spawns);
        const uint32_t litPixels = VerifySmokePoolAndColorReadback(dev, pass, r);

        VerifyFroxelDebrisLighting(dev, frameCtx, texTable, ci, r);
        VerifySurfaceShadowCase(dev, frameCtx, texTable, ci, r, QR_GPU_PARTICLE_RENDER_LIQUID, "liquid_blood");
        VerifySurfaceShadowCase(dev, frameCtx, texTable, ci, r, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, "retro_blood");
        VerifyDarkRoomRestingChipParity(dev, frameCtx, texTable, ci, r);
        VerifyRetroLiquidBloodMaterial(dev, frameCtx, texTable, ci, r);
        VerifyImpactStainKillAndClear(dev, frameCtx, texTable, ci, r);

        pass.RequestReset();
        SmokeSceneResources medRes;
        BuildSmokeFloorGeom(dev, medRes, true);
        RunMediumPhysicsTests(dev, frameCtx, texTable, pass, medRes);

        pass.RequestReset();
        VerifyDecalFloorBlocksPassThroughLiquid(dev, frameCtx, texTable, pass);

        pass.RequestReset();
        RunShatterBoxAndMultiLiquidTests(dev, frameCtx, texTable, pass, r);

        pass.RequestReset();
        StaticRebuildCtx rebuildCtx = { dev, &frameCtx, &texTable, &pass, 0u };
        RunStaticRebuildPersistenceTests(rebuildCtx, medRes, r);

        RunScreenHitTests(frameCtx, texTable, pass, r);
        RunLiquidSplashApiSmokeTest(dev, frameCtx, texTable, pass, r);

        pass.ReleaseTargets();
        frameCtx.WaitForIdle();
        Require(ctx.errors == 0u, "Vulkan validation errors during GPU particle smoke");
        std::cout << "qray_gpu_particles_smoke: passed (litPixels=" << litPixels << ")\n";
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::cerr << "qray_gpu_particles_smoke failed: " << ex.what() << '\n';
        return 1;
    }
}
