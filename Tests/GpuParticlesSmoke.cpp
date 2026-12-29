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
#include <qray/gpu_context.h>

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    #include <process.h>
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
    #include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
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
#include "VertexCollector.h"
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

        const char *reqExts[3] = {
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        };
        for (uint32_t i = 0; i < 3u; i++)
        {
            if (!HasExtension(exts, reqExts[i]))
            {
                return false;
            }
        }

        const qray::NvrhiRequirements reqs = qray::QueryNvrhiRequirements(physical);
        if (!reqs.IsCriticalSupported())
        {
            return false;
        }

        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR
        };
        VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        rayQuery.pNext = nullptr;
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
        di.enabledExtensionCount = 3u;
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
        v.posX = coords[i][0];
        v.posY = coords[i][1];
        v.posZ = coords[i][2];
        v.packedNormal = qray::PackOctNormalSnorm16(0.0f, 1.0f, 0.0f);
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
    ld.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel | nvrhi::ShaderType::Compute;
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
    rsd.visibility = nvrhi::ShaderType::AllGraphics;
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
            const uint32_t regX = cbX;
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

uint16_t FloatToHalfBits(float value)
{
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x7FFFFFu;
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

std::vector<std::array<float, 6>> ReadbackParticleAabbs(nvrhi::IDevice *dev,
                                                        nvrhi::IBuffer *aabbBuf,
                                                        uint32_t count)
{
    nvrhi::BufferDesc sd;
    sd.byteSize = uint64_t(count) * sizeof(float) * 6u;
    sd.cpuAccess = nvrhi::CpuAccessMode::Read;
    sd.debugName = "aabbReadbackStage";
    nvrhi::BufferHandle stage = dev->createBuffer(sd);

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyBuffer(stage, 0u, aabbBuf, 0u, sd.byteSize);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    const auto *mapped = static_cast<const std::array<float, 6> *>(
        dev->mapBuffer(stage, nvrhi::CpuAccessMode::Read));
    Require(mapped != nullptr, "map AABB readback buffer");
    std::vector<std::array<float, 6>> out(mapped, mapped + count);
    dev->unmapBuffer(stage);
    return out;
}

uint32_t CountColor0LitPixels(nvrhi::IDevice *dev, nvrhi::ITexture *color0)
{
    nvrhi::TextureDesc sd = color0->getDesc();
    sd.isRenderTarget = false;
    sd.keepInitialState = false;
    auto stage = dev->createStagingTexture(sd, nvrhi::CpuAccessMode::Read);
    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->copyTexture(stage, nvrhi::TextureSlice(), color0, nvrhi::TextureSlice());
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();

    size_t pitch = 0u;
    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(stage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &pitch));
    Require(px != nullptr, "map color0 for discard check");
    uint32_t lit = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const auto *row = reinterpret_cast<const uint16_t *>(px + y * pitch);
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float sum = HalfToFloat(row[x * 4u + 0u]) +
                              HalfToFloat(row[x * 4u + 1u]) +
                              HalfToFloat(row[x * 4u + 2u]);
            if (sum > 0.05f)
            {
                lit++;
            }
        }
    }
    dev->unmapStagingTexture(stage);
    return lit;
}

nvrhi::TextureHandle CreateSyntheticGlassFilterTex(nvrhi::IDevice *dev, float paneDepth, float maskAlpha)
{
    nvrhi::TextureDesc td;
    td.width = 64u;
    td.height = 64u;
    td.format = nvrhi::Format::RGBA16_FLOAT;
    td.isShaderResource = true;
    td.keepInitialState = true;
    td.initialState = nvrhi::ResourceStates::ShaderResource;
    td.debugName = "syntheticGlassFilterTex";
    nvrhi::TextureHandle tex = dev->createTexture(td);

    std::vector<uint16_t> pixels(size_t(64u) * 64u * 4u);
    const uint16_t hx = FloatToHalfBits(0.0f);
    const uint16_t hy = FloatToHalfBits(0.0f);
    const uint16_t hz = FloatToHalfBits(paneDepth);
    const uint16_t ha = FloatToHalfBits(maskAlpha);
    for (size_t i = 0; i < size_t(64u) * 64u; i++)
    {
        pixels[i * 4u + 0u] = hx;
        pixels[i * 4u + 1u] = hy;
        pixels[i * 4u + 2u] = hz;
        pixels[i * 4u + 3u] = ha;
    }

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeTexture(tex, 0u, 0u, pixels.data(), 64u * 8u);
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return tex;
}

nvrhi::BufferHandle CreateGlassTestUniform(nvrhi::IDevice *dev, uint32_t glassParticlesBits)
{
    nvrhi::BufferDesc ud;
    ud.byteSize = sizeof(ShGlobalUniform);
    ud.isConstantBuffer = true;
    ud.keepInitialState = true;
    ud.initialState = nvrhi::ResourceStates::ConstantBuffer;
    nvrhi::BufferHandle buf = dev->createBuffer(ud);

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
    gu.glassParticles = glassParticlesBits;

    auto cmd = dev->createCommandList();
    cmd->open();
    cmd->writeBuffer(buf, &gu, sizeof(gu));
    cmd->close();
    dev->executeCommandList(cmd);
    dev->waitForIdle();
    return buf;
}

void VerifyAabbAndGlassMaskDiscard(nvrhi::IDevice *dev,
                                   qray::rhi::RhiFrameContext &frameCtx,
                                   qray::rhi::RhiTextureTable &texTable,
                                   const qray::RhiGpuParticlePass::CreateInfo &ci,
                                   const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass pass;
    Require(pass.Create(ci), "Create AABB/discard test pass");
    pass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    nvrhi::TextureHandle glassTex = CreateSyntheticGlassFilterTex(dev, 3.0f, 4.5f);
    nvrhi::BufferHandle glassUniform = CreateGlassTestUniform(dev, 2u);
    const auto vb = MakeSmokeVertexData(r);

    float view[16] = {}, proj[16] = {}, viewProj[16] = {};
    const float camPos[3] = { 0.0f, 1.0f, 4.5f };
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 1.0f, 1.0f, 0.1f, 50.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    auto buildBurst = [](float zPos, float life)
    {
        qray::RhiGpuParticlePass::SpawnSubmission s = {};
        s.burst.origin = { { 0.0f, 1.0f, zPos } };
        s.burst.direction = { { 0.0f, 0.0f, 1.0f } };
        s.burst.count = 8u;
        s.burst.speedMin = 0.0f;
        s.burst.speedMax = 0.0f;
        s.burst.sizeStartMin = 0.9f;
        s.burst.sizeStartMax = 0.9f;
        s.burst.sizeEndScale = 1.0f;
        s.burst.lifetimeMin = life;
        s.burst.lifetimeMax = life;
        s.burst.colorStart = { { 1.0f, 0.1f, 0.1f, 1.0f } };
        s.burst.colorEnd = { { 1.0f, 0.1f, 0.1f, 1.0f } };
        s.burst.emission = 6.0f;
        s.burst.material = QR_NO_MATERIAL;
        s.burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
        s.burst.flags = QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
        return s;
    };

    auto stepRender = [&](uint32_t fi, const qray::RhiGpuParticlePass::SpawnSubmission *sp, uint32_t spCount,
                          float dt, nvrhi::ITexture *gTex)
    {
        frameCtx.BeginSlot(fi);
        nvrhi::ICommandList *cmd = frameCtx.GetCommandList(fi);
        texTable.TrackPendingTextures(cmd);
        cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);

        qray::RhiGpuParticlePass::SimInputs si = {};
        si.frameIndex = fi;
        si.pUniformBuffer = glassUniform;
        si.pTopLevel = r.tlas;
        si.vertexData = vb;
        si.pSpawns = sp;
        si.spawnCount = spCount;
        si.dt = dt;
        si.worldUp[1] = 1.0f;
        std::memcpy(si.cameraPos, camPos, sizeof(camPos));
        Require(pass.Simulate(cmd, si), "AABB/discard Simulate");

        qray::RhiGpuParticlePass::RenderInputs ri = {};
        ri.frameIndex = fi;
        ri.pFramebuffer = r.framebuffer;
        ri.pPingLfShTexture = r.pingSh;
        ri.pPingLfCocgTexture = r.pingCocg;
        ri.pQ2GlassFilterTexture = gTex;
        ri.pUniformBuffer = glassUniform;
        ri.pTopLevel = r.tlas;
        ri.pLightSet = r.lightSet;
        ri.pRayStatsSet = r.rayStatsSet;
        ri.pViewProj = viewProj;
        ri.width = 64u;
        ri.height = 64u;
        ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
        ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
        pass.Render(cmd, ri);
        frameCtx.EndSlot(fi);
        dev->waitForIdle();
    };

    const auto behindBurst = buildBurst(0.0f, 0.05f);
    stepRender(0u, &behindBurst, 1u, 0.01f, glassTex);
    Require(pass.GetLastSimulatedAabbCount() >= 8u, "Expected active AABB count >= 8");
    const auto pool = ReadbackParticlePool(dev, pass);
    const auto aabbs = ReadbackParticleAabbs(dev, pass.GetAabbBuffer(), 8u);
    for (uint32_t i = 0u; i < 8u; i++)
    {
        const auto &b = aabbs[i];
        const float px = pool[i].posAndAge[0];
        const float py = pool[i].posAndAge[1];
        const float pz = pool[i].posAndAge[2];
        Require(std::isfinite(b[0]) && std::isfinite(b[3]) && b[0] < b[3], "Active AABB invalid X");
        Require(b[0] <= px && px <= b[3] && b[1] <= py && py <= b[4] && b[2] <= pz && pz <= b[5],
                "Active AABB does not enclose particle position");
    }
    Require(CountColor0LitPixels(dev, r.color0) == 0u,
            "Behind-glass GPU particle was not discarded by glassMask");

    stepRender(1u, nullptr, 0u, 0.08f, glassTex);
    const uint32_t deadCount = pass.GetLastSimulatedAabbCount();
    if (deadCount >= 8u)
    {
        const auto deadAabbs = ReadbackParticleAabbs(dev, pass.GetAabbBuffer(), 8u);
        for (uint32_t i = 0u; i < 8u; i++)
        {
            Require(std::isnan(deadAabbs[i][0]), "Expired particle slot did not receive NaN AABB");
        }
    }

    pass.RequestReset();
    const auto frontBurst = buildBurst(2.5f, 5.0f);
    stepRender(0u, &frontBurst, 1u, 0.01f, glassTex);
    Require(CountColor0LitPixels(dev, r.color0) > 0u,
            "In-front-of-glass GPU particle was incorrectly discarded");
    pass.ReleaseTargets();
}

void E2eOpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *data = nullptr;
    *size = 0;
    *fileHandle = nullptr;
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
    auto *blob = new std::vector<uint8_t>(size_t(length));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(blob->data()), length);
    if (!file)
    {
        delete blob;
        return;
    }
    *data = blob->data();
    *size = uint32_t(blob->size());
    *fileHandle = blob;
}

void E2eCloseFile(void *fileHandle, void *)
{
    delete static_cast<std::vector<uint8_t> *>(fileHandle);
}

void CheckQrOk(QrResult result, const char *what)
{
    if (result != QR_SUCCESS)
    {
        throw std::runtime_error(std::string(what) + ": " + qrGetResultDescription(result));
    }
}

struct E2eTempConfig
{
    std::filesystem::path path;
    ~E2eTempConfig()
    {
        if (!path.empty())
        {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
    bool Create()
    {
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
        path = std::filesystem::temp_directory_path() /
               ("qray_gpu_particle_rr_" + std::to_string(pid) + ".cfg");
        std::ofstream out(path, std::ios::trunc);
        if (!out)
        {
            return false;
        }
        out << "vulkanvalidation\n";
        return static_cast<bool>(out);
    }
};

struct E2eWindow
{
    static constexpr uint32_t kW = 640u;
    static constexpr uint32_t kH = 360u;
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
        wc.lpszClassName = L"QuakeRayGpuParticleReflRefrTest";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay GPU particle refl/refr test",
                                 WS_OVERLAPPEDWINDOW, -32000, -32000, kW, kH,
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
        handle = XCreateWindow(display, DefaultRootWindow(display),
                               -32000, -32000, kW, kH, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect, &attrs);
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

struct E2eRoiStats
{
    float meanRgb[3] = {};
    float evenMeanR = 0.0f;
    float oddMeanR = 0.0f;
};

struct E2eNailSilhouetteStats
{
    uint32_t greenPx = 0u;
    uint32_t redPx = 0u;
    float majorSpan = 0.0f;
    float minorSpan = 0.0f;
    float fillRatio = 0.0f;
    float endWidthRatio = 1.0f;
};

struct E2eQuadSpec
{
    uint64_t uniqueID = 100ull;
    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    QrMaterial material = QR_NO_MATERIAL;
    std::array<std::array<float, 3>, 4> corners = {};
    std::array<float, 3> normal = { { 0.0f, 0.0f, 1.0f } };
    std::array<float, 4> color0 = { { 1.0f, 1.0f, 1.0f, 1.0f } };
    std::array<float, 4> color2 = { { 0.0f, 0.0f, 0.0f, 0.0f } };
    float roughness = 0.0f;
    float emission = 0.0f;
};

struct E2eViewSpec
{
    std::array<float, 3> camPos = { { 0.0f, 0.0f, 0.0f } };
    float pitchRad = 0.0f;
    float yawRad = 0.0f;
    std::array<float, 3> skyColor = { { 0.02f, 0.05f, 0.25f } };
    QrMediaType cameraMedia = QR_MEDIA_TYPE_VACUUM;
    float iorWater = 1.60f;
    std::array<float, 3> waterColor = { { 0.95f, 0.95f, 0.95f } };
    std::array<float, 3> acidColor = { { 0.0f, 0.66f, 0.55f } };
    float acidDensity = 10.0f;
    bool murkEnabled = false;
    float murkIntensity = 1.0f;
    float murkDensity = 1.0f;
    float fixedAlbedo = 0.0f;
    bool uploadClassicProxy = false;
    std::array<float, 3> classicPos = { { 0.0f, 0.0f, -6.0f } };
    float classicSize = 2.0f;
    uint32_t classicPackedColor = 0xFFFFFFFFu;
    bool parallelAsyncIllum = false;
    bool uploadSmokeOverlay = false;
    bool uploadCompactedSmokeBehindGlass = false;
    bool uploadPointLight = false;
    std::array<float, 3> pointLightPos = { { 0.0f, 1.5f, -5.0f } };
    float pointLightPower = 10.0f;
    bool uploadWaterlineDecal = false;
    QrMaterial waterlineDecalMat = QR_NO_MATERIAL;
    uint32_t captureAfterFrame = 5u;
    uint32_t maxPollFrames = 16u;
};

class GpuParticleE2eHarness
{
public:
    QrInstance instance = nullptr;
    QrMaterial whiteMat = QR_NO_MATERIAL;
    QrMaterial redMat = QR_NO_MATERIAL;
    QrMaterial darkMat = QR_NO_MATERIAL;
    QrMaterial waterMat = QR_NO_MATERIAL;
    std::atomic<uint32_t> validationErrors{ 0u };

    GpuParticleE2eHarness(const E2eWindow &win, std::string shaderDir,
                          std::string blueNoise, std::string cfgPath)
        : m_window(win)
        , m_shaderDir(std::move(shaderDir))
        , m_blueNoise(std::move(blueNoise))
        , m_cfgPath(std::move(cfgPath))
    {
    }

    ~GpuParticleE2eHarness()
    {
        if (instance != nullptr)
        {
            if (whiteMat != QR_NO_MATERIAL) qrDestroyMaterial(instance, whiteMat);
            if (redMat != QR_NO_MATERIAL) qrDestroyMaterial(instance, redMat);
            if (darkMat != QR_NO_MATERIAL) qrDestroyMaterial(instance, darkMat);
            if (waterMat != QR_NO_MATERIAL) qrDestroyMaterial(instance, waterMat);
            qrDestroyInstance(instance);
            instance = nullptr;
        }
        m_readbackBuf.clear();
    }

    void Init()
    {
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surf = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surf = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay GPU Particle ReflRefr Test";
        info.pAppGUID = "e7a2b510-7c1d-4d93-9b81-2a0e54f2d111";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surf;
#else
        info.pXlibSurfaceCreateInfo = &surf;
#endif
        info.pConfigPath = m_cfgPath.c_str();
        info.pfnPrint = &GpuParticleE2eHarness::OnPrint;
        info.pUserPrintData = this;
        info.pfnOpenFile = E2eOpenFile;
        info.pfnCloseFile = E2eCloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = m_blueNoise.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = QR_TRUE;
        info.allowGeometryWithSkyFlag = QR_TRUE;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = QR_TRUE;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 256;
        info.textureSamplerForceMinificationFilterLinear = QR_TRUE;
        info.textureSamplerForceNormalMapFilterLinear = QR_TRUE;
        info.originalAlbedoAlphaTextureIsSRGB = QR_TRUE;
        info.overridenAlbedoAlphaTextureIsSRGB = QR_TRUE;
        CheckQrOk(qrCreateInstance(&info, &instance), "create e2e instance");

        QrSpatialConvention conv = {};
        conv.size = sizeof(conv);
        conv.version = QR_SPATIAL_CONVENTION_VERSION;
        conv.sceneXAxis = QR_AXIS_POSITIVE_X;
        conv.sceneYAxis = QR_AXIS_POSITIVE_Y;
        conv.sceneZAxis = QR_AXIS_POSITIVE_Z;
        conv.hostIsRightHanded = QR_TRUE;
        CheckQrOk(qrSetSpatialConvention(instance, &conv), "set spatial convention");
        CheckQrOk(qrSetParticleProxyGate(instance, 0u, 1u), "set particle proxy gate");

        CreateTestMaterials();
    }

    void UploadStaticQuads(const std::vector<E2eQuadSpec> &quads)
    {
        CheckQrOk(qrBeginStaticGeometries(instance), "begin e2e static");
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
        QrTransform identity = {};
        identity.matrix[0][0] = 1.0f;
        identity.matrix[1][1] = 1.0f;
        identity.matrix[2][2] = 1.0f;

        for (const E2eQuadSpec &q : quads)
        {
            QrVertex verts[4] = {};
            const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
            for (int i = 0; i < 4; i++)
            {
                std::memcpy(verts[i].position, q.corners[i].data(), sizeof(float) * 3u);
                std::memcpy(verts[i].normal, q.normal.data(), sizeof(float) * 3u);
                verts[i].texCoord[0] = uvs[i][0];
                verts[i].texCoord[1] = uvs[i][1];
                verts[i].packedColor = 0xFFFFFFFFu;
            }
            QrGeometryUploadInfo geom = {};
            geom.uniqueID = q.uniqueID;
            geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
            geom.geomType = QR_GEOMETRY_TYPE_STATIC;
            geom.passThroughType = q.passThrough;
            geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
            geom.vertexCount = 4u;
            geom.pVertices = verts;
            geom.indexCount = 6u;
            geom.pIndices = indices;
            geom.layerColors[0] = { q.color0[0], q.color0[1], q.color0[2], q.color0[3] };
            geom.layerColors[1] = { 1.0f, 1.0f, 1.0f, 1.0f };
            geom.layerColors[2] = { q.color2[0], q.color2[1], q.color2[2], q.color2[3] };
            geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
            geom.geomMaterial.layerMaterials[0] = q.material;
            geom.defaultRoughness = q.roughness;
            geom.defaultEmission = q.emission;
            geom.transform = identity;
            CheckQrOk(qrUploadGeometry(instance, &geom), "upload e2e static quad");
        }
        CheckQrOk(qrSubmitStaticGeometries(instance), "submit e2e static");

        const uint8_t skyVisBit = 1u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1u;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        CheckQrOk(qrUploadClusterSkyVisibility(instance, &skyVis), "upload skyVis");
    }

    void ResetAndSpawnBursts(const std::vector<QrParticleBurstInfo> &bursts)
    {
        CheckQrOk(qrResetGpuParticles(instance), "reset gpu particles");
        m_pendingBursts = bursts;
    }

    void UploadE2ePointLight(const E2eViewSpec &vs)
    {
        QrSphericalLightUploadInfo li = {};
        li.uniqueID = 9001ull;
        li.color = { { vs.pointLightPower, vs.pointLightPower, vs.pointLightPower } };
        li.position = { { vs.pointLightPos[0], vs.pointLightPos[1], vs.pointLightPos[2] } };
        li.radius = 0.5f;
        CheckQrOk(qrUploadSphericalLight(instance, &li), "upload e2e spherical light");
    }

    void UploadE2eSmokeQuad(const E2eViewSpec &vs)
    {
        QrVertex verts[4] = {};
        const float coords[4][2] = { { -0.6f, -0.6f }, { 0.6f, -0.6f }, { 0.6f, 0.6f }, { -0.6f, 0.6f } };
        const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        for (int i = 0; i < 4; i++)
        {
            verts[i].position[0] = coords[i][0] + 0.9f;
            verts[i].position[1] = coords[i][1];
            verts[i].position[2] = -7.5f;
            verts[i].normal[0] = 0.25f;
            verts[i].normal[1] = 0.8f;
            verts[i].normal[2] = 0.0f;
            verts[i].texCoord[0] = uvs[i][0];
            verts[i].texCoord[1] = uvs[i][1];
            verts[i].texCoordLayer1[0] = 0.7f;
            verts[i].texCoordLayer1[1] = 1.0f;
            verts[i].packedColor = 0xFFFFFFFFu;
        }
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
        float view[16] = {}, proj[16] = {}, viewProj[16] = {};
        qray::Matrix::GetViewMatrix(view, vs.camPos.data(), vs.pitchRad, vs.yawRad, 0.0f);
        qray::Matrix::MakeProjectionMatrix(proj, float(m_rw) / float(std::max(1u, m_rh)),
                                           1.0471975512f, 0.1f, 100.0f);
        qray::Matrix::Multiply(viewProj, view, proj);

        QrRasterizedGeometryUploadInfo info = {};
        info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        info.vertexCount = 4u;
        info.pVertices = verts;
        info.indexCount = 6u;
        info.pIndices = indices;
        info.transform.matrix[0][0] = 1.0f;
        info.transform.matrix[1][1] = 1.0f;
        info.transform.matrix[2][2] = 1.0f;
        info.color = { { 0.8f, 0.8f, 0.8f, 0.7f } };
        info.texCoordScale[0] = 1.0f;
        info.texCoordScale[1] = 1.0f;
        info.material = whiteMat;
        info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE |
                             QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                             QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
        info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        info.smokeNoise = { { 0.35f, 0.35f, 0.35f, 0.4f } };
        info.smokeLook = { { 1.0f, 0.8f, 0.5f, 1.2f } };
        const QrViewport vp = { 0.0f, 0.0f, float(m_rw), float(m_rh), 0.0f, 1.0f };
        CheckQrOk(qrUploadRasterizedGeometry(instance, &info, viewProj, &vp), "upload e2e smoke quad");
    }

    void UploadE2eCompactedSmokeBatch()
    {
        std::vector<QrVertex> verts;
        auto appendPuff = [&](float x, float y, float z, float radius,
                              float age01, float seed, float alpha, float density,
                              uint32_t packedColor)
        {
            static constexpr float kCorners[6][2] = {
                { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f },
                { -1.0f, -1.0f }, { 1.0f, 1.0f },  { -1.0f, 1.0f },
            };
            for (int c = 0; c < 6; c++)
            {
                QrVertex v = {};
                v.position[0] = x;
                v.position[1] = y;
                v.position[2] = z;
                v.normal[0] = age01;
                v.normal[1] = radius;
                v.normal[2] = seed;
                v.texCoord[0] = kCorners[c][0];
                v.texCoord[1] = kCorners[c][1];
                v.texCoordLayer1[0] = alpha;
                v.texCoordLayer1[1] = density;
                v.packedColor = packedColor;
                v.cluster = 1u;
                verts.push_back(v);
            }
        };

        // Leading cluster of overlapping same-color puffs away from center: compaction merges
        // ~23 of them and shifts every subsequent puff's index relative to raw extraction order.
        for (uint32_t i = 0u; i < 24u; i++)
        {
            appendPuff(-8.0f + 0.004f * float(i), 0.0f, -6.5f, 0.8f,
                       0.12f + 0.002f * float(i), 1.0f + 0.37f * float(i),
                       0.8f, 2.0f, 0xFFE8E8E8u);
        }

        static constexpr float kTargets[4][3] = {
            {  0.0f,  0.0f, -6.5f },
            {  0.45f, 0.0f, -6.5f },
            { -0.45f, 0.0f, -6.5f },
            {  0.0f,  0.45f, -6.5f },
        };
        for (uint32_t k = 0u; k < 4u; k++)
        {
            appendPuff(kTargets[k][0], kTargets[k][1], kTargets[k][2], 1.2f,
                       0.15f, 100.0f + float(k), 0.95f, 3.5f, 0xFFFFFFFFu);
        }

        QrRasterizedGeometryUploadInfo info = {};
        info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        info.vertexCount = static_cast<uint32_t>(verts.size());
        info.pVertices = verts.data();
        info.transform.matrix[0][0] = 1.0f;
        info.transform.matrix[1][1] = 1.0f;
        info.transform.matrix[2][2] = 1.0f;
        info.color = { { 1.0f, 1.0f, 1.0f, 1.0f } };
        info.material = QR_NO_MATERIAL;
        info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE |
                             QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                             QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
        info.blendFuncSrc = QR_BLEND_FACTOR_ONE;
        info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        info.smokeNoise = { { 0.35f, 0.35f, 0.35f, 0.0f } };
        info.smokeLook = { { 0.35f, 0.25f, 1.2f, 1.4f } };
        CheckQrOk(qrUploadRasterizedGeometry(instance, &info, nullptr, nullptr),
                  "upload e2e compacted smoke batch");
    }

    void UploadE2eWaterlineDecal(QrMaterial waterlineDecalMat)
    {
        QrSphericalLightUploadInfo wlLight = {};
        wlLight.uniqueID = 9002ull;
        wlLight.color = { { 4.0f, 4.0f, 4.0f } };
        wlLight.position = { { -1.5f, 0.3f, -2.0f } };
        wlLight.radius = 0.5f;
        CheckQrOk(qrUploadSphericalLight(instance, &wlLight), "upload e2e waterline light");

        QrDecalUploadInfo dec = {};
        dec.transform.matrix[0][0] = 3.6f;
        dec.transform.matrix[1][1] = 5.6f;
        dec.transform.matrix[2][2] = 1.0f;
        dec.transform.matrix[2][3] = -6.0f;
        dec.material = waterlineDecalMat;
        dec.opacity = 1.0f;
        dec.emissiveHeat = 0.0f;
        CheckQrOk(qrUploadDecal(instance, &dec), "upload e2e waterline decal");
    }

    void UploadE2eClassicProxy(const E2eViewSpec &viewSpec)
    {
        QrParticlePoint pt = {};
        const float offset = 0.5f * viewSpec.classicSize;
        pt.position[0] = viewSpec.classicPos[0] - offset;
        pt.position[1] = viewSpec.classicPos[1] - offset;
        pt.position[2] = viewSpec.classicPos[2];
        pt.packedColor = viewSpec.classicPackedColor;
        pt.size = viewSpec.classicSize;
        pt.cluster = 0xFFFFFFFFu;

        QrParticleUploadInfo pi = {};
        pi.pPoints = &pt;
        pi.count = 1u;
        pi.material = redMat;
        pi.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                           QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                           QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                           QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
        pi.smokeLook = { { 0.0f, 1.0f, 2.0f, 1.0f } };
        pi.viewRight = { { 1.0f, 0.0f, 0.0f } };
        pi.viewUp = { { 0.0f, 1.0f, 0.0f } };
        CheckQrOk(qrUploadParticles(instance, &pi), "upload e2e classic proxy");
    }

    void UploadE2eViewExtras(const E2eViewSpec &viewSpec)
    {
        if (viewSpec.uploadPointLight)
        {
            UploadE2ePointLight(viewSpec);
        }
        if (viewSpec.uploadWaterlineDecal && viewSpec.waterlineDecalMat != QR_NO_MATERIAL)
        {
            UploadE2eWaterlineDecal(viewSpec.waterlineDecalMat);
        }
        if (viewSpec.uploadSmokeOverlay)
        {
            UploadE2eSmokeQuad(viewSpec);
        }
        if (viewSpec.uploadCompactedSmokeBehindGlass)
        {
            UploadE2eCompactedSmokeBatch();
        }
        if (viewSpec.uploadClassicProxy)
        {
            UploadE2eClassicProxy(viewSpec);
        }
    }

    void RunAndCapture(const E2eViewSpec &viewSpec)
    {
        uint64_t reqId = 0u;
        bool requested = false;
        bool done = false;

        for (uint32_t frame = 0u; frame < viewSpec.maxPollFrames && !done; frame++)
        {
            BeginFrameWithFallback();
            CheckQrOk(qrAcquireFrame(instance), "acquire e2e frame");
            EnsureReadbackBuf();

            if (frame == 0u)
            {
                for (const QrParticleBurstInfo &b : m_pendingBursts)
                {
                    CheckQrOk(qrSpawnParticleBurst(instance, &b), "spawn e2e burst");
                }
            }
            UploadE2eViewExtras(viewSpec);

            if (frame >= viewSpec.captureAfterFrame && !requested)
            {
                QrFrameReadbackInfo rb = {};
                rb.width = m_rw;
                rb.height = m_rh;
                rb.rowPitch = m_rowPitch;
                rb.bufferSize = m_bufSize;
                rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
                rb.includeUi = QR_TRUE;
                rb.pDst = m_readbackBuf.data();
                rb.frameId = QR_FRAME_ID_LATEST;
                const QrResult rres = qrRequestFrameReadback(instance, &rb, &reqId);
                if (rres == QR_SUCCESS)
                {
                    requested = true;
                }
                else if (rres != QR_READBACK_BUSY)
                {
                    CheckQrOk(rres, "request e2e readback");
                }
            }

            SubmitDrawFrame(viewSpec);
            if (requested)
            {
                QrBool32 ready = QR_FALSE;
                CheckQrOk(qrGetFrameReadbackStatus(instance, reqId, &ready), "poll e2e readback");
                done = (ready == QR_TRUE);
            }
        }
        Require(done, "e2e frame readback timed out");
    }

    E2eRoiStats AnalyzeRoi(uint32_t cx, uint32_t cy, uint32_t halfSize = 8u) const
    {
        const uint32_t x0 = cx > halfSize ? cx - halfSize : 0u;
        const uint32_t x1 = std::min(m_rw, cx + halfSize);
        const uint32_t y0 = cy > halfSize ? cy - halfSize : 0u;
        const uint32_t y1 = std::min(m_rh, cy + halfSize);
        double sum[3] = {};
        double evenR = 0.0, oddR = 0.0;
        uint64_t total = 0u, evenN = 0u, oddN = 0u;

        for (uint32_t y = y0; y < y1; y++)
        {
            const uint8_t *row = m_readbackBuf.data() + size_t(y) * m_rowPitch;
            for (uint32_t x = x0; x < x1; x++)
            {
                const uint8_t rVal = row[x * 4u + 0u];
                sum[0] += rVal;
                sum[1] += row[x * 4u + 1u];
                sum[2] += row[x * 4u + 2u];
                total++;
                if (((x + y) & 1u) == 0u)
                {
                    evenR += rVal;
                    evenN++;
                }
                else
                {
                    oddR += rVal;
                    oddN++;
                }
            }
        }
        E2eRoiStats st = {};
        const double inv = total > 0u ? (1.0 / double(total)) : 0.0;
        for (int c = 0; c < 3; c++)
        {
            st.meanRgb[c] = float(sum[c] * inv);
        }
        st.evenMeanR = evenN > 0u ? float(evenR / double(evenN)) : 0.0f;
        st.oddMeanR = oddN > 0u ? float(oddR / double(oddN)) : 0.0f;
        return st;
    }

    struct SilhouettePt
    {
        float x;
        float y;
    };

    static float ComputeSilhouetteEndWidthRatio(
        const std::vector<SilhouettePt> &pts,
        float mx,
        float my,
        float e1x,
        float e1y,
        float sMin,
        float sMax)
    {
        const float e2x = -e1y;
        const float e2y = e1x;
        const float sSpan = sMax - sMin;
        const float sLowCut = sMin + 0.25f * sSpan;
        const float sHighCut = sMax - 0.25f * sSpan;
        float tLowMin = 1e9f;
        float tLowMax = -1e9f;
        float tHighMin = 1e9f;
        float tHighMax = -1e9f;
        for (const SilhouettePt &p : pts)
        {
            const float dx = p.x - mx;
            const float dy = p.y - my;
            const float s = dx * e1x + dy * e1y;
            const float t = dx * e2x + dy * e2y;
            if (s <= sLowCut)
            {
                tLowMin = std::min(tLowMin, t);
                tLowMax = std::max(tLowMax, t);
            }
            if (s >= sHighCut)
            {
                tHighMin = std::min(tHighMin, t);
                tHighMax = std::max(tHighMax, t);
            }
        }
        const float lowW = tLowMax >= tLowMin ? (tLowMax - tLowMin + 1.0f) : 0.0f;
        const float highW = tHighMax >= tHighMin ? (tHighMax - tHighMin + 1.0f) : 0.0f;
        return std::min(lowW, highW) / std::max(std::max(lowW, highW), 1.0f);
    }

    uint32_t CountDarkPixels(uint32_t cx, uint32_t cy, uint32_t halfSize,
                             float maxLum, float &outMinGreen) const
    {
        const uint32_t x0 = cx > halfSize ? cx - halfSize : 0u;
        const uint32_t x1 = std::min(m_rw, cx + halfSize);
        const uint32_t y0 = cy > halfSize ? cy - halfSize : 0u;
        const uint32_t y1 = std::min(m_rh, cy + halfSize);
        uint32_t count = 0u;
        float minG = 255.0f;
        for (uint32_t y = y0; y < y1; y++)
        {
            const uint8_t *row = m_readbackBuf.data() + size_t(y) * m_rowPitch;
            for (uint32_t x = x0; x < x1; x++)
            {
                const float r = float(row[x * 4u + 0u]);
                const float g = float(row[x * 4u + 1u]);
                const float b = float(row[x * 4u + 2u]);
                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                minG = std::min(minG, g);
                if (lum < maxLum)
                {
                    count++;
                }
            }
        }
        outMinGreen = minG;
        return count;
    }

    void MeasureRoiGreenAndLum(uint32_t cx, uint32_t cy, uint32_t halfSize,
                               float &outMinGreen, float &outMeanLum, float &outMaxLum) const
    {
        const uint32_t x0 = cx > halfSize ? cx - halfSize : 0u;
        const uint32_t x1 = std::min(m_rw, cx + halfSize);
        const uint32_t y0 = cy > halfSize ? cy - halfSize : 0u;
        const uint32_t y1 = std::min(m_rh, cy + halfSize);
        float minG = 255.0f;
        float maxLum = 0.0f;
        double sumLum = 0.0;
        uint64_t count = 0u;
        for (uint32_t y = y0; y < y1; y++)
        {
            const uint8_t *row = m_readbackBuf.data() + size_t(y) * m_rowPitch;
            for (uint32_t x = x0; x < x1; x++)
            {
                const float r = float(row[x * 4u + 0u]);
                const float g = float(row[x * 4u + 1u]);
                const float b = float(row[x * 4u + 2u]);
                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                minG = std::min(minG, g);
                maxLum = std::max(maxLum, lum);
                sumLum += double(lum);
                count++;
            }
        }
        outMinGreen = minG;
        outMaxLum = maxLum;
        outMeanLum = count > 0u ? float(sumLum / double(count)) : 0.0f;
    }

    E2eNailSilhouetteStats AnalyzeNailSilhouette(uint32_t cx, uint32_t cy, uint32_t halfSize) const
    {
        E2eNailSilhouetteStats st = {};
        const uint32_t x0 = cx > halfSize ? cx - halfSize : 0u;
        const uint32_t x1 = std::min(m_rw, cx + halfSize);
        const uint32_t y0 = cy > halfSize ? cy - halfSize : 0u;
        const uint32_t y1 = std::min(m_rh, cy + halfSize);

        std::vector<SilhouettePt> pts;
        double sumX = 0.0;
        double sumY = 0.0;
        for (uint32_t y = y0; y < y1; y++)
        {
            const uint8_t *row = m_readbackBuf.data() + size_t(y) * m_rowPitch;
            for (uint32_t x = x0; x < x1; x++)
            {
                const uint32_t r = row[x * 4u + 0u];
                const uint32_t g = row[x * 4u + 1u];
                if (g > 60u && g > r * 2u)
                {
                    st.greenPx++;
                    pts.push_back({ float(x), float(y) });
                    sumX += double(x);
                    sumY += double(y);
                }
                else if (r > 60u && r > g * 2u)
                {
                    st.redPx++;
                }
            }
        }
        if (pts.empty())
        {
            return st;
        }

        const float mx = float(sumX / double(pts.size()));
        const float my = float(sumY / double(pts.size()));
        double cxx = 0.0;
        double cyy = 0.0;
        double cxy = 0.0;
        for (const SilhouettePt &p : pts)
        {
            const double dx = double(p.x - mx);
            const double dy = double(p.y - my);
            cxx += dx * dx;
            cyy += dy * dy;
            cxy += dx * dy;
        }
        const double theta = (cxx == cyy && cxy == 0.0) ? 0.0 : 0.5 * std::atan2(2.0 * cxy, cxx - cyy);
        const float e1x = float(std::cos(theta));
        const float e1y = float(std::sin(theta));
        const float e2x = -e1y;
        const float e2y = e1x;

        float sMin = 1e9f;
        float sMax = -1e9f;
        float tMin = 1e9f;
        float tMax = -1e9f;
        for (const SilhouettePt &p : pts)
        {
            const float dx = p.x - mx;
            const float dy = p.y - my;
            const float s = dx * e1x + dy * e1y;
            const float t = dx * e2x + dy * e2y;
            sMin = std::min(sMin, s);
            sMax = std::max(sMax, s);
            tMin = std::min(tMin, t);
            tMax = std::max(tMax, t);
        }
        st.majorSpan = (sMax - sMin) + 1.0f;
        st.minorSpan = (tMax - tMin) + 1.0f;
        st.fillRatio = float(st.greenPx) / std::max(st.majorSpan * st.minorSpan, 1.0f);
        st.endWidthRatio = ComputeSilhouetteEndWidthRatio(pts, mx, my, e1x, e1y, sMin, sMax);
        return st;
    }

    uint32_t Width() const { return m_rw; }
    uint32_t Height() const { return m_rh; }

private:
    const E2eWindow &m_window;
    std::string m_shaderDir;
    std::string m_blueNoise;
    std::string m_cfgPath;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;
    uint32_t m_rw = E2eWindow::kW;
    uint32_t m_rh = E2eWindow::kH;
    uint32_t m_rowPitch = 0u;
    uint64_t m_bufSize = 0u;
    bool m_sized = false;
    std::vector<uint8_t> m_readbackBuf;
    std::vector<QrParticleBurstInfo> m_pendingBursts;
    double m_time = 1.0;

    static void OnPrint(const char *msg, void *userData)
    {
        if (msg == nullptr)
        {
            return;
        }
        auto *self = static_cast<GpuParticleE2eHarness *>(userData);
        if (self != nullptr &&
            (std::strstr(msg, "Vulkan::ERROR::") != nullptr ||
             std::strstr(msg, "Validation Error") != nullptr ||
             std::strstr(msg, "VUID-") != nullptr))
        {
            self->validationErrors.fetch_add(1u, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", msg);
    }

    QrMaterial CreateSolidMat(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const uint8_t px[16] = {
            r, g, b, a,   r, g, b, a,
            r, g, b, a,   r, g, b, a,
        };
        QrMaterialCreateInfo info = {};
        info.textures.pDataAlbedoAlpha = px;
        info.size = { 2u, 2u };
        info.filter = QR_SAMPLER_FILTER_NEAREST;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        QrMaterial mat = QR_NO_MATERIAL;
        CheckQrOk(qrCreateMaterial(instance, &info, &mat), "create e2e solid material");
        return mat;
    }

    void CreateTestMaterials()
    {
        whiteMat = CreateSolidMat(255u, 255u, 255u, 255u);
        redMat = CreateSolidMat(255u, 16u, 16u, 255u);
        darkMat = CreateSolidMat(12u, 12u, 12u, 255u);
        waterMat = CreateSolidMat(220u, 235u, 255u, 255u);
    }

    void BeginFrameWithFallback()
    {
        QrStartFrameInfo start = {};
        start.presentMode = m_presentMode;
        start.maxFrameLatency = 1u;
        start.hasFocus = QR_TRUE;
        QrResult res = qrStartFrame(instance, &start);
        if (res == QR_FEATURE_UNAVAILABLE && m_presentMode == QR_PRESENT_MODE_IMMEDIATE)
        {
            m_presentMode = QR_PRESENT_MODE_VSYNC;
            start.presentMode = m_presentMode;
            res = qrStartFrame(instance, &start);
        }
        CheckQrOk(res, "start e2e frame");
    }

    void EnsureReadbackBuf()
    {
        if (m_sized)
        {
            return;
        }
        CheckQrOk(qrGetFrameReadbackRequirements(
                      instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
                      &m_rw, &m_rh, &m_rowPitch, &m_bufSize),
                  "e2e readback requirements");
        m_readbackBuf.resize(size_t(m_bufSize));
        m_sized = true;
    }

    void SubmitDrawFrame(const E2eViewSpec &vs)
    {
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { m_rw, m_rh };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { vs.skyColor[0], vs.skyColor[1], vs.skyColor[2] };
        sky.skyColorMultiplier = 1.0f;
        sky.skyColorSaturation = 1.0f;
        sky.skyLightMultiplier = 1.0f;

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 20.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 0.8f;
        tm.exposureHighPercentile = 100.0f;
        tm.minAdaptedLuminance = 0.18f;
        tm.maxAdaptedLuminance = 0.18f;
        tm.tonemapType = QR_TONEMAP_MODE_AGX;

        QrDrawFrameBloomParams bloom = {};
        bloom.inputThreshold = 1.0f;

        QrDrawFrameTexturesParams tex = {};
        tex.normalMapStrength = 1.0f;
        tex.emissionMapBoost = 1.0f;
        tex.emissionMaxScreenColor = 4.0f;
        tex.emissionSharpMask = 1.0f;
        tex.minRoughness = 0.02f;
        tex.emissionBlendStrength = 1.0f;
        std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.lightGridEnabled = 1u;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 0.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_FALSE;
        illum.q2DepthGradMode = 1u;
        illum.fixedAlbedo = vs.fixedAlbedo;
        if (vs.parallelAsyncIllum)
        {
            illum.lightVolumeEnabled = 1u;
            illum.lightVolumeWeight = 0.25f;
            illum.lightVolumeRays = 16u;
            illum.radianceCacheEnabled = 1u;
            illum.radianceCacheSplitEnabled = 1u;
            illum.transparencyFroxelEnabled = 1u;
            illum.transparencyFroxelQuality = 1u;
            illum.transparencyFroxelBlend = 1.0f;
            illum.finalGatherEnabled = 1u;
            illum.ssdoEnabled = 1u;
            illum.ssdoStrength = 1.0f;
            illum.ssdoRadius = 0.45f;
            illum.asyncComputeEnabled = 1u;
            illum.denoiserEnabled = QR_TRUE;
        }

        QrDrawFrameReflectRefractParams rr = {};
        rr.maxReflectRefractDepth = 2u;
        rr.typeOfMediaAroundCamera = vs.cameraMedia;
        rr.indexOfRefractionGlass = 1.52f;
        rr.indexOfRefractionWater = vs.iorWater;
        rr.waterColor = { vs.waterColor[0], vs.waterColor[1], vs.waterColor[2] };
        rr.acidColor = { vs.acidColor[0], vs.acidColor[1], vs.acidColor[2] };
        rr.acidDensity = vs.acidDensity;
        rr.waterTextureAreaScale = 1.0f;
        rr.glassParticles = QR_TRUE;

        QrPostEffectsBloomParams fxBloom = {};
        fxBloom.isActive = QR_FALSE;
        QrPostEffectsUnderwaterParams fxUnderwater = {};
        QrDrawFramePostEffectsParams postFx = {};
        if (vs.murkEnabled)
        {
            bloom.bloomIntensity = 0.0f;
            fxUnderwater.isActive = QR_TRUE;
            fxUnderwater.murkIntensity = vs.murkIntensity;
            fxUnderwater.murkDensity = vs.murkDensity;
            fxUnderwater.murkSoftnessConfigured = QR_TRUE;
            fxUnderwater.murkSoftness = 1.0f;
            postFx.pBloom = &fxBloom;
            postFx.pUnderwater = &fxUnderwater;
        }

        QrDrawFrameInfo draw = {};
        qray::Matrix::GetViewMatrix(draw.view, vs.camPos.data(), vs.pitchRad, vs.yawRad, 0.0f);
        draw.worldUpVector = { { 0.0f, 1.0f, 0.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = m_time;
        m_time += 0.016;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.forceAntiFirefly = QR_TRUE;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pTexturesParams = &tex;
        draw.pIlluminationParams = &illum;
        draw.pReflectRefractParams = &rr;
        if (vs.murkEnabled)
        {
            draw.postEffectParams = postFx;
        }
        CheckQrOk(qrDrawFrame(instance, &draw), "draw e2e frame");
    }
};

QrParticleBurstInfo MakeE2eBurst(float x, float y, float z, float size,
                                 std::array<float, 3> rgb, uint32_t mode, uint32_t flags)
{
    QrParticleBurstInfo b = {};
    b.origin = { { x, y, z } };
    b.direction = { { 0.0f, 1.0f, 0.0f } };
    b.count = 1u;
    b.sizeStartMin = size;
    b.sizeStartMax = size;
    b.sizeEndScale = 1.0f;
    b.lifetimeMin = 20.0f;
    b.lifetimeMax = 20.0f;
    b.colorStart = { { rgb[0], rgb[1], rgb[2], 1.0f } };
    b.colorEnd = { { rgb[0], rgb[1], rgb[2], 1.0f } };
    b.emission = (flags & QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT) != 0u ? 2.0f : 0.0f;
    b.coreColorPreserve = 1.0f;
    b.material = QR_NO_MATERIAL;
    b.renderMode = static_cast<QrGpuParticleRenderMode>(mode);
    b.flags = flags;
    return b;
}

E2eQuadSpec MakeTiltedWaterQuad(QrMaterial mat)
{
    const float cos40 = std::cos(40.0f * 3.14159265f / 180.0f);
    const float sin40 = std::sin(40.0f * 3.14159265f / 180.0f);
    const std::array<float, 3> c = { { 0.0f, 0.0f, -4.0f } };
    const float hw = 10.0f;
    const float hh = 10.0f;
    E2eQuadSpec q = {};
    q.uniqueID = 200ull;
    q.passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    q.material = mat;
    q.normal = { { -sin40, 0.0f, cos40 } };
    q.corners[0] = { { c[0] - hw * cos40, c[1] - hh, c[2] - hw * sin40 } };
    q.corners[1] = { { c[0] + hw * cos40, c[1] - hh, c[2] + hw * sin40 } };
    q.corners[2] = { { c[0] + hw * cos40, c[1] + hh, c[2] + hw * sin40 } };
    q.corners[3] = { { c[0] - hw * cos40, c[1] + hh, c[2] - hw * sin40 } };
    return q;
}

E2eQuadSpec MakeVerticalQuad(uint64_t id, QrGeometryPassThroughType pt, QrMaterial mat,
                             float z, float halfSize)
{
    E2eQuadSpec q = {};
    q.uniqueID = id;
    q.passThrough = pt;
    q.material = mat;
    q.normal = { { 0.0f, 0.0f, 1.0f } };
    q.corners[0] = { { -halfSize, -halfSize, z } };
    q.corners[1] = { {  halfSize, -halfSize, z } };
    q.corners[2] = { {  halfSize,  halfSize, z } };
    q.corners[3] = { { -halfSize,  halfSize, z } };
    if (pt == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT)
    {
        q.color2 = { { 1.52f, 0.0f, 0.0f, 0.0f } };
    }
    return q;
}

std::string FormatRgb(const E2eRoiStats &s)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f)", s.meanRgb[0], s.meanRgb[1], s.meanRgb[2]);
    return std::string(buf);
}

void VerifyTiltedWaterRefractionAndParity(GpuParticleE2eHarness &h)
{
    h.UploadStaticQuads({ MakeTiltedWaterQuad(h.waterMat) });
    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;

    // Refracted point along Snell direction (0.280882, 0, -0.959742) at 10 m past (0,0,-4).
    const float qx = 2.80882f;
    const float qz = -13.59742f;
    const float tanHalfX = std::tan(0.5f * 1.0471975512f) * (float(h.Width()) / float(h.Height()));
    const float ndcDirectX = qx / (-qz * tanHalfX);
    const uint32_t xDirect = uint32_t(std::lround((ndcDirectX * 0.5f + 0.5f) * float(h.Width())));

    E2eViewSpec baseView = {};
    baseView.iorWater = 1.60f;
    baseView.waterColor = { { 0.95f, 0.95f, 0.95f } };
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(baseView);
    const E2eRoiStats baseDirect = h.AnalyzeRoi(xDirect, cy);

    const auto redBurst = MakeE2eBurst(qx, 0.0f, qz, 1.1f, { { 1.0f, 0.02f, 0.02f } },
                                       QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    h.ResetAndSpawnBursts({ redBurst });
    h.RunAndCapture(baseView);
    const E2eRoiStats clearRefr = h.AnalyzeRoi(cx, cy);
    const E2eRoiStats clearDirect = h.AnalyzeRoi(xDirect, cy);

    std::cout << "qray_gpu_particles_smoke [e2e_tilted_water]: clearRefr=" << FormatRgb(clearRefr)
              << " evenR=" << clearRefr.evenMeanR << " oddR=" << clearRefr.oddMeanR
              << " baseDirect=" << FormatRgb(baseDirect) << " clearDirect=" << FormatRgb(clearDirect) << '\n';

    Require(clearRefr.meanRgb[0] > clearRefr.meanRgb[1] + 40.0f &&
                clearRefr.meanRgb[0] > clearRefr.meanRgb[2] + 40.0f,
            "Tilted water refracted ROI did not capture red GPU particle rgb=" + FormatRgb(clearRefr));
    Require(clearDirect.meanRgb[0] < baseDirect.meanRgb[0] + 15.0f,
            "Unrefracted direct projection of underwater particle was not discarded base=" +
                FormatRgb(baseDirect) + " direct=" + FormatRgb(clearDirect));

    const float minFieldR = std::min(clearRefr.evenMeanR, clearRefr.oddMeanR);
    const float maxFieldR = std::max(clearRefr.evenMeanR, clearRefr.oddMeanR);
    Require(maxFieldR > 1.0f && minFieldR >= 0.75f * maxFieldR,
            "Checkerboard field imbalance detected on refracted GPU particle evenR=" +
                std::to_string(clearRefr.evenMeanR) + " oddR=" + std::to_string(clearRefr.oddMeanR));

    E2eViewSpec absorbView = baseView;
    absorbView.waterColor = { { 0.72f, 0.95f, 0.95f } };
    h.ResetAndSpawnBursts({ redBurst });
    h.RunAndCapture(absorbView);
    const E2eRoiStats absorbRefr = h.AnalyzeRoi(cx, cy);
    std::cout << "qray_gpu_particles_smoke [e2e_water_absorb]: absorbRefr=" << FormatRgb(absorbRefr) << '\n';
    Require(absorbRefr.meanRgb[0] < clearRefr.meanRgb[0] * 0.45f,
            "Water color absorption did not attenuate underwater GPU particle clear=" +
                FormatRgb(clearRefr) + " absorb=" + FormatRgb(absorbRefr));
}

void VerifyParticleInFrontOfWater(GpuParticleE2eHarness &h)
{
    const auto frontBurst = MakeE2eBurst(0.0f, 0.0f, -2.0f, 0.55f, { { 0.02f, 1.0f, 0.02f } },
                                         QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec vs = {};
    h.ResetAndSpawnBursts({ frontBurst });
    h.RunAndCapture(vs);
    const E2eRoiStats center = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    const E2eRoiStats side = h.AnalyzeRoi(h.Width() / 8u, h.Height() / 2u);
    std::cout << "qray_gpu_particles_smoke [e2e_in_front]: center=" << FormatRgb(center)
              << " side=" << FormatRgb(side) << '\n';
    Require(center.meanRgb[1] > center.meanRgb[0] + 40.0f &&
                center.meanRgb[1] > center.meanRgb[2] + 40.0f,
            "In-front GPU particle failed direct rasterization center=" + FormatRgb(center));
    Require(side.meanRgb[1] < center.meanRgb[1] * 0.5f,
            "In-front GPU particle unexpectedly leaked off-center center=" + FormatRgb(center) +
                " side=" + FormatRgb(side));
}

void VerifyMirrorReflection(GpuParticleE2eHarness &h)
{
    h.UploadStaticQuads({ MakeVerticalQuad(210ull, QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR, h.whiteMat, -6.0f, 12.0f) });
    const auto behindCamBurst = MakeE2eBurst(0.0f, 0.0f, 2.0f, 1.8f, { { 0.02f, 1.0f, 0.02f } },
                                             QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec vs = {};
    h.ResetAndSpawnBursts({ behindCamBurst });
    h.RunAndCapture(vs);
    const E2eRoiStats center = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    std::cout << "qray_gpu_particles_smoke [e2e_mirror]: center=" << FormatRgb(center) << '\n';
    Require(center.meanRgb[1] > center.meanRgb[0] + 40.0f &&
                center.meanRgb[1] > center.meanRgb[2] + 40.0f,
            "Mirror surface failed to reflect GPU particle behind camera center=" + FormatRgb(center));
}

void VerifyUnderwaterLookingUpAndTir(GpuParticleE2eHarness &h)
{
    E2eQuadSpec ceiling = {};
    ceiling.uniqueID = 220ull;
    ceiling.passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    ceiling.material = h.waterMat;
    ceiling.normal = { { 0.0f, -1.0f, 0.0f } };
    ceiling.corners[0] = { { -30.0f, 0.0f, -30.0f } };
    ceiling.corners[1] = { {  30.0f, 0.0f, -30.0f } };
    ceiling.corners[2] = { {  30.0f, 0.0f,  30.0f } };
    ceiling.corners[3] = { { -30.0f, 0.0f,  30.0f } };
    h.UploadStaticQuads({ ceiling });

    // Near-vertical look up (pitch +80 deg): refracts from water (1.33) into air above ceiling.
    const float degToRad = 3.14159265f / 180.0f;
    const float inc10 = 10.0f * degToRad;
    const float hitZ10 = -2.0f * std::tan(inc10);
    const float sinAir10 = 1.33f * std::sin(inc10);
    const float cosAir10 = std::sqrt(1.0f - sinAir10 * sinAir10);
    const auto upRed = MakeE2eBurst(0.0f, 4.0f * cosAir10, hitZ10 - 4.0f * sinAir10, 1.4f,
                                    { { 1.0f, 0.02f, 0.02f } },
                                    QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec upView = {};
    upView.camPos = { { 0.0f, -2.0f, 0.0f } };
    upView.pitchRad = 80.0f * degToRad;
    upView.cameraMedia = QR_MEDIA_TYPE_WATER;
    upView.iorWater = 1.33f;
    h.ResetAndSpawnBursts({ upRed });
    h.RunAndCapture(upView);
    const E2eRoiStats upStats = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    std::cout << "qray_gpu_particles_smoke [e2e_underwater_up]: upStats=" << FormatRgb(upStats) << '\n';
    Require(upStats.meanRgb[0] > upStats.meanRgb[1] + 35.0f &&
                upStats.meanRgb[0] > upStats.meanRgb[2] + 35.0f,
            "Underwater look-up failed to refract above-water GPU particle rgb=" + FormatRgb(upStats));

    // Grazing look up (pitch +20 deg => 70 deg incidence > 48.75 deg critical angle): TIR!
    const float pitch20 = 20.0f * degToRad;
    const float zHit = -2.0f / std::tan(pitch20);
    const auto tirGreen = MakeE2eBurst(0.0f, -2.0f, zHit * 2.0f, 2.0f,
                                       { { 0.02f, 1.0f, 0.02f } },
                                       QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    const auto leakRed = MakeE2eBurst(0.0f, +2.0f, zHit * 2.0f, 2.0f,
                                      { { 1.0f, 0.02f, 0.02f } },
                                      QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec tirView = upView;
    tirView.pitchRad = pitch20;
    h.ResetAndSpawnBursts({ tirGreen, leakRed });
    h.RunAndCapture(tirView);
    const E2eRoiStats tirStats = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    std::cout << "qray_gpu_particles_smoke [e2e_underwater_tir]: tirStats=" << FormatRgb(tirStats) << '\n';
    Require(tirStats.meanRgb[1] > tirStats.meanRgb[0] + 25.0f,
            "Underwater grazing TIR did not reflect underwater GPU particle rgb=" + FormatRgb(tirStats));
}

void VerifyDarkRoomBehindGlass(GpuParticleE2eHarness &h)
{
    h.UploadStaticQuads({
        MakeVerticalQuad(230ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, h.whiteMat, -4.0f, 10.0f),
        MakeVerticalQuad(231ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.darkMat, -12.0f, 15.0f),
    });

    const auto darkParticle = MakeE2eBurst(0.0f, 0.0f, -7.0f, 1.8f, { { 0.9f, 0.9f, 0.9f } },
                                           QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, 0u);
    E2eViewSpec vs = {};
    vs.skyColor = { { 0.0f, 0.0f, 0.0f } };
    h.ResetAndSpawnBursts({ darkParticle });
    h.RunAndCapture(vs);
    const E2eRoiStats center = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    const float maxChan = std::max({ center.meanRgb[0], center.meanRgb[1], center.meanRgb[2] });
    std::cout << "qray_gpu_particles_smoke [e2e_dark_room]: center=" << FormatRgb(center) << '\n';
    Require(maxChan < 15.0f, "Unlit GPU particle behind glass glowed in dark room rgb=" + FormatRgb(center));
}

void VerifyMixedProxyDepthAndAdditiveSpark(GpuParticleE2eHarness &h)
{
    h.UploadStaticQuads({
        MakeVerticalQuad(240ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, h.whiteMat, -4.0f, 10.0f),
    });
    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;

    // 6a: Near green GPU DEBRIS_3D occludes far red classic QrParticle.
    const auto nearDebris = MakeE2eBurst(0.0f, 0.0f, -6.0f, 2.0f, { { 0.02f, 1.0f, 0.02f } },
                                         QR_GPU_PARTICLE_RENDER_DEBRIS_3D, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec viewA = {};
    viewA.skyColor = { { 0.0f, 0.0f, 0.0f } };
    viewA.uploadClassicProxy = true;
    viewA.classicPos = { { 0.0f, 0.0f, -9.0f } };
    viewA.classicSize = 3.0f;
    h.ResetAndSpawnBursts({ nearDebris });
    h.RunAndCapture(viewA);
    const E2eRoiStats statsA = h.AnalyzeRoi(cx, cy);
    std::cout << "qray_gpu_particles_smoke [e2e_mixed_a]: statsA=" << FormatRgb(statsA) << '\n';
    Require(statsA.meanRgb[1] > statsA.meanRgb[0] + 25.0f,
            "Near GPU debris failed to occlude far CPU proxy behind glass rgb=" + FormatRgb(statsA));

    // 6b: Near red classic QrParticle occludes far green GPU DEBRIS_3D.
    const auto farDebris = MakeE2eBurst(0.0f, 0.0f, -9.0f, 2.2f, { { 0.02f, 1.0f, 0.02f } },
                                        QR_GPU_PARTICLE_RENDER_DEBRIS_3D, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec viewB = viewA;
    viewB.classicPos = { { 0.0f, 0.0f, -6.0f } };
    viewB.classicSize = 2.6f;
    h.ResetAndSpawnBursts({ farDebris });
    h.RunAndCapture(viewB);
    const E2eRoiStats statsB = h.AnalyzeRoi(cx, cy);
    std::cout << "qray_gpu_particles_smoke [e2e_mixed_b]: statsB=" << FormatRgb(statsB) << '\n';
    Require(statsB.meanRgb[0] > statsB.meanRgb[1] + 25.0f,
            "Near CPU proxy failed to occlude far GPU debris behind glass rgb=" + FormatRgb(statsB));

    // 6c: Near additive blue SPARK does not occlude far opaque green RETRO_SQUARE.
    const auto nearSpark = MakeE2eBurst(0.0f, 0.0f, -5.5f, 1.4f, { { 0.02f, 0.02f, 1.0f } },
                                        QR_GPU_PARTICLE_RENDER_SPARK,
                                        QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
    const auto farGreen = MakeE2eBurst(0.0f, 0.0f, -7.5f, 1.8f, { { 0.02f, 1.0f, 0.02f } },
                                       QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
    E2eViewSpec viewC = viewA;
    viewC.uploadClassicProxy = false;
    h.ResetAndSpawnBursts({ nearSpark, farGreen });
    h.RunAndCapture(viewC);
    const E2eRoiStats statsC = h.AnalyzeRoi(cx, cy);
    std::cout << "qray_gpu_particles_smoke [e2e_mixed_c]: statsC=" << FormatRgb(statsC) << '\n';
    Require(statsC.meanRgb[1] > 40.0f && statsC.meanRgb[2] > 40.0f,
            "Additive spark occluded or lost far opaque GPU particle behind glass rgb=" + FormatRgb(statsC));
}

void VerifyParallelAsyncDenseParticlesBehindGlassAndWater(GpuParticleE2eHarness &h)
{
    h.UploadStaticQuads({
        MakeVerticalQuad(250ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, h.whiteMat, -3.0f, 10.0f),
        MakeVerticalQuad(251ull, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, h.waterMat, -4.5f, 10.0f),
        MakeVerticalQuad(252ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.darkMat, -12.0f, 15.0f),
    });

    auto makeDenseBurst = [](uint32_t mode, uint32_t flags, std::array<float, 3> rgb, uint32_t count)
    {
        QrParticleBurstInfo b = MakeE2eBurst(0.0f, 0.0f, -6.5f, 1.4f, rgb, mode, flags);
        b.count = count;
        b.originJitterRadius = 0.25f;
        return b;
    };

    const std::vector<QrParticleBurstInfo> bursts = {
        makeDenseBurst(QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT,
                       { { 0.02f, 1.0f, 0.02f } }, 96u),
        makeDenseBurst(QR_GPU_PARTICLE_RENDER_SPARK,
                       QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT,
                       { { 0.02f, 0.9f, 0.25f } }, 96u),
        makeDenseBurst(QR_GPU_PARTICLE_RENDER_LIQUID, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT,
                       { { 0.02f, 1.0f, 0.02f } }, 96u),
        makeDenseBurst(QR_GPU_PARTICLE_RENDER_DEBRIS_3D, 0u,
                       { { 0.1f, 0.9f, 0.1f } }, 32u),
    };

    E2eViewSpec vs = {};
    vs.skyColor = { { 0.0f, 0.0f, 0.0f } };
    vs.uploadClassicProxy = true;
    vs.classicPos = { { -0.9f, 0.0f, -6.5f } };
    vs.classicSize = 1.6f;
    vs.parallelAsyncIllum = true;
    vs.uploadSmokeOverlay = true;
    vs.uploadPointLight = true;
    vs.captureAfterFrame = 10u;
    vs.maxPollFrames = 24u;

    h.ResetAndSpawnBursts(bursts);
    h.RunAndCapture(vs);
    const E2eRoiStats center = h.AnalyzeRoi(h.Width() / 2u, h.Height() / 2u);
    std::cout << "qray_gpu_particles_smoke [e2e_parallel_dense]: center=" << FormatRgb(center) << '\n';
    Require(center.meanRgb[1] > center.meanRgb[0] + 15.0f && center.meanRgb[1] > 25.0f,
            "Parallel async dense GPU particles missing through glass+water rgb=" + FormatRgb(center));
}

void VerifyCompactedVolumetricSmokeBehindGlass(GpuParticleE2eHarness &h)
{
    CheckQrOk(qrSetSmokeRenderMode(h.instance, QR_SMOKE_RENDER_MODE_VOLUMETRIC),
              "enable volumetric smoke for e2e test");
    h.UploadStaticQuads({
        MakeVerticalQuad(260ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, h.whiteMat, -3.0f, 10.0f),
        MakeVerticalQuad(261ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.darkMat, -12.0f, 15.0f),
    });

    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;

    E2eViewSpec baseView = {};
    baseView.skyColor = { { 0.0f, 0.0f, 0.0f } };
    baseView.uploadPointLight = true;
    baseView.parallelAsyncIllum = true;
    baseView.captureAfterFrame = 8u;
    baseView.maxPollFrames = 24u;

    h.ResetAndSpawnBursts({});
    h.RunAndCapture(baseView);
    const E2eRoiStats baseStats = h.AnalyzeRoi(cx, cy);

    E2eViewSpec smokeView = baseView;
    smokeView.uploadCompactedSmokeBehindGlass = true;
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(smokeView);
    const E2eRoiStats smokeStats = h.AnalyzeRoi(cx, cy);

    const float baseLum = (baseStats.meanRgb[0] + baseStats.meanRgb[1] + baseStats.meanRgb[2]) / 3.0f;
    const float smokeLum = (smokeStats.meanRgb[0] + smokeStats.meanRgb[1] + smokeStats.meanRgb[2]) / 3.0f;
    std::cout << "qray_gpu_particles_smoke [e2e_compacted_smoke]: base=" << FormatRgb(baseStats)
              << " smoke=" << FormatRgb(smokeStats);
    Require(smokeLum > baseLum + 10.0f,
            "Compacted volumetric smoke missing behind glass base=" + FormatRgb(baseStats) +
                " smoke=" + FormatRgb(smokeStats));

    QrParticleBurstInfo sparks = MakeE2eBurst(
        0.0f, 0.0f, -6.5f, 1.3f, { { 0.02f, 1.0f, 0.02f } },
        QR_GPU_PARTICLE_RENDER_SPARK,
        QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
    sparks.count = 64u;
    sparks.originJitterRadius = 0.2f;
    h.ResetAndSpawnBursts({ sparks });
    h.RunAndCapture(smokeView);
    const E2eRoiStats combStats = h.AnalyzeRoi(cx, cy);
    std::cout << " combined=" << FormatRgb(combStats) << '\n';
    Require(combStats.meanRgb[1] > baseStats.meanRgb[1] + 20.0f &&
                combStats.meanRgb[0] > baseStats.meanRgb[0] + 10.0f,
            "Compacted smoke + sparks missing behind glass base=" + FormatRgb(baseStats) +
                " combined=" + FormatRgb(combStats));
}

void VerifyWaterlineDecalAndWaterContactWetness(GpuParticleE2eHarness &h)
{
    E2eQuadSpec backWall = {};
    backWall.uniqueID = 270ull;
    backWall.passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    backWall.material = h.whiteMat;
    backWall.color0 = { { 0.85f, 0.85f, 0.85f, 1.0f } };
    backWall.roughness = 0.85f;
    backWall.normal = { { 0.0f, 0.0f, 1.0f } };
    backWall.corners[0] = { { -15.0f, -10.0f, -6.0f } };
    backWall.corners[1] = { {  15.0f, -10.0f, -6.0f } };
    backWall.corners[2] = { {  15.0f,  10.0f, -6.0f } };
    backWall.corners[3] = { { -15.0f,  10.0f, -6.0f } };

    E2eQuadSpec waterPlane = {};
    waterPlane.uniqueID = 271ull;
    waterPlane.passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    waterPlane.material = h.waterMat;
    waterPlane.normal = { { 0.0f, 1.0f, 0.0f } };
    waterPlane.corners[0] = { { -15.0f, 0.0f,  4.0f } };
    waterPlane.corners[1] = { {  15.0f, 0.0f,  4.0f } };
    waterPlane.corners[2] = { {  15.0f, 0.0f, -6.0f } };
    waterPlane.corners[3] = { { -15.0f, 0.0f, -6.0f } };
    h.UploadStaticQuads({ backWall, waterPlane });

    QrMediumVolume waterVol = {};
    waterVol.worldFromLocal.matrix[0][0] = 15.0f;
    waterVol.worldFromLocal.matrix[1][1] = 5.0f;
    waterVol.worldFromLocal.matrix[2][2] = 5.1f;
    waterVol.worldFromLocal.matrix[1][3] = -5.0f;
    waterVol.worldFromLocal.matrix[2][3] = -1.1f;
    waterVol.kind = QR_PARTICLE_MEDIUM_WATER;
    waterVol.flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;
    const float degToRad = 3.14159265f / 180.0f;
    E2eViewSpec vs = {};
    vs.camPos = { { 0.0f, 3.0f, 0.0f } };
    vs.pitchRad = -35.0f * degToRad;
    vs.skyColor = { { 0.25f, 0.25f, 0.25f } };
    vs.iorWater = 1.33f;
    vs.waterColor = { { 0.96f, 0.96f, 0.96f } };
    vs.parallelAsyncIllum = true;
    vs.uploadWaterlineDecal = true;
    vs.waterlineDecalMat = h.darkMat;

    const uint32_t xDecal = h.Width() / 2u;
    const uint32_t xBare = uint32_t(float(h.Width()) * 0.24f);
    const uint32_t yAbove = uint32_t(float(h.Height()) * 0.22f);
    const uint32_t yBelow = uint32_t(float(h.Height()) * 0.48f);

    // Capture A: dry control with water medium volume cleared.
    CheckQrOk(qrSetMediumVolumes(h.instance, 0u, nullptr), "clear e2e water volume control");
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(vs);
    const E2eRoiStats dryBareNoVol = h.AnalyzeRoi(xBare, yAbove, 6u);
    const E2eRoiStats wetBareNoVol = h.AnalyzeRoi(xBare, yBelow, 6u);

    // Capture B: active water medium volume with cached water-contact wetness.
    CheckQrOk(qrSetMediumVolumes(h.instance, 1u, &waterVol), "set e2e water volume");
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(vs);
    CheckQrOk(qrSetMediumVolumes(h.instance, 0u, nullptr), "clear e2e water volume");

    const E2eRoiStats dryBare = h.AnalyzeRoi(xBare, yAbove, 6u);
    const E2eRoiStats dryDecal = h.AnalyzeRoi(xDecal, yAbove, 6u);
    const E2eRoiStats wetBare = h.AnalyzeRoi(xBare, yBelow, 6u);
    const E2eRoiStats wetDecal = h.AnalyzeRoi(xDecal, yBelow, 6u);

    auto lumOf = [](const E2eRoiStats &s) { return (s.meanRgb[0] + s.meanRgb[1] + s.meanRgb[2]) / 3.0f; };
    std::cout << "qray_gpu_particles_smoke [e2e_waterline_decal]: dryBareNoVol=" << FormatRgb(dryBareNoVol)
              << " wetBareNoVol=" << FormatRgb(wetBareNoVol)
              << " dryBare=" << FormatRgb(dryBare)
              << " dryDecal=" << FormatRgb(dryDecal)
              << " wetBare=" << FormatRgb(wetBare)
              << " wetDecal=" << FormatRgb(wetDecal) << '\n';

    Require(lumOf(dryDecal) < lumOf(dryBare) * 0.45f,
            "Above-water decal failed to darken bare wall");
    Require(std::abs(lumOf(dryBare) - lumOf(dryBareNoVol)) < 5.0f,
            "Water volume unexpectedly bled wetness onto dry upper wall");
    Require(lumOf(wetBare) < lumOf(wetBareNoVol) * 0.88f &&
                (lumOf(wetBareNoVol) - lumOf(wetBare)) > 15.0f && lumOf(wetBare) > 20.0f,
            "Submerged wall failed to darken from cached water-contact wetness");
    Require(lumOf(wetDecal) < lumOf(wetBare) * 0.50f,
            "Underwater decal clipped or missing through refracted water surface");
}

void VerifyNail3DConeShapeAndSkinUvThroughWater(GpuParticleE2eHarness &h)
{
    std::vector<uint8_t> skinPx(16u * 16u * 4u, 0u);
    for (uint32_t y = 0u; y < 16u; y++)
    {
        const float v = (float(y) + 0.5f) / 16.0f;
        for (uint32_t x = 0u; x < 16u; x++)
        {
            const float u = (float(x) + 0.5f) / 16.0f;
            const bool inNailSkin =
                ((u >= 0.12f && u <= 0.40f) || (u >= 0.62f && u <= 0.90f)) &&
                v >= 0.10f && v <= 0.95f;
            const size_t idx = (size_t(y) * 16u + size_t(x)) * 4u;
            skinPx[idx + 0u] = inNailSkin ? 32u : 255u;
            skinPx[idx + 1u] = inNailSkin ? 235u : 16u;
            skinPx[idx + 2u] = inNailSkin ? 32u : 16u;
            skinPx[idx + 3u] = 255u;
        }
    }

    QrMaterialCreateInfo mci = {};
    mci.textures.pDataAlbedoAlpha = skinPx.data();
    mci.size = { 16u, 16u };
    mci.filter = QR_SAMPLER_FILTER_NEAREST;
    mci.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    mci.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    QrMaterial nailSkinMat = QR_NO_MATERIAL;
    CheckQrOk(qrCreateMaterial(h.instance, &mci, &nailSkinMat), "create diagnostic nail skin material");

    try
    {
        h.UploadStaticQuads({
            MakeVerticalQuad(280ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.darkMat, -8.0f, 12.0f),
            MakeVerticalQuad(281ull, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, h.waterMat, -2.5f, 10.0f),
        });

        QrParticleBurstInfo nailBurst = {};
        nailBurst.origin = { { 0.0f, 0.0f, -4.0f } };
        nailBurst.direction = { { 1.0f, 0.0f, 0.0f } };
        nailBurst.count = 1u;
        nailBurst.speedMin = 0.002f;
        nailBurst.speedMax = 0.002f;
        nailBurst.sizeStartMin = 1.8f;
        nailBurst.sizeStartMax = 1.8f;
        nailBurst.sizeEndScale = 1.0f;
        nailBurst.lifetimeMin = 20.0f;
        nailBurst.lifetimeMax = 20.0f;
        nailBurst.gravityScale = 0.0f;
        nailBurst.spinSpeed = 0.0f;
        nailBurst.colorStart = { { 1.0f, 1.0f, 1.0f, 1.0f } };
        nailBurst.colorEnd = { { 1.0f, 1.0f, 1.0f, 1.0f } };
        nailBurst.emission = 2.0f;
        nailBurst.coreColorPreserve = 1.0f;
        nailBurst.material = nailSkinMat;
        nailBurst.renderMode = QR_GPU_PARTICLE_RENDER_NAIL_3D;
        nailBurst.flags = QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;

        E2eViewSpec vs = {};
        vs.skyColor = { { 0.02f, 0.02f, 0.02f } };
        vs.iorWater = 1.33f;
        vs.waterColor = { { 0.96f, 0.96f, 0.96f } };
        h.ResetAndSpawnBursts({ nailBurst });
        h.RunAndCapture(vs);
        qrDestroyMaterial(h.instance, nailSkinMat);
        nailSkinMat = QR_NO_MATERIAL;

        const E2eNailSilhouetteStats sil = h.AnalyzeNailSilhouette(h.Width() / 2u, h.Height() / 2u, 110u);
        std::cout << "qray_gpu_particles_smoke [e2e_nail3d_cone_uv]: greenPx=" << sil.greenPx
                  << " redPx=" << sil.redPx << " major=" << sil.majorSpan << " minor=" << sil.minorSpan
                  << " fill=" << sil.fillRatio << " endRatio=" << sil.endWidthRatio << '\n';

        Require(sil.greenPx >= 80u,
                "Underwater NAIL_3D proxy produced too few textured pixels: greenPx=" +
                    std::to_string(sil.greenPx));
        Require(sil.redPx == 0u,
                "Underwater NAIL_3D proxy sampled out-of-skin texels: redPx=" +
                    std::to_string(sil.redPx));
        Require(sil.fillRatio < 0.72f,
                "Underwater NAIL_3D proxy rendered box-like fill instead of tapered cone: fill=" +
                    std::to_string(sil.fillRatio));
        if (sil.majorSpan >= sil.minorSpan * 1.8f)
        {
            Require(sil.endWidthRatio < 0.65f,
                    "Underwater NAIL_3D proxy ends are not tapered like a cone: endRatio=" +
                        std::to_string(sil.endWidthRatio));
        }
    }
    catch (...)
    {
        if (nailSkinMat != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(h.instance, nailSkinMat);
        }
        throw;
    }
}

using E2eFloat4 = std::array<float, 4>;

E2eQuadSpec MakeHorizontalQuad(uint64_t id,
                               QrGeometryPassThroughType pt,
                               QrMaterial mat,
                               float y,
                               E2eFloat4 xzBounds,
                               E2eFloat4 color0 = { { 1.0f, 1.0f, 1.0f, 1.0f } },
                               float emission = 0.0f)
{
    const float x0 = xzBounds[0];
    const float x1 = xzBounds[1];
    const float z0 = xzBounds[2];
    const float z1 = xzBounds[3];
    E2eQuadSpec q = {};
    q.uniqueID = id;
    q.passThrough = pt;
    q.material = mat;
    q.normal = { { 0.0f, 1.0f, 0.0f } };
    q.corners[0] = { { x0, y, z1 } };
    q.corners[1] = { { x1, y, z1 } };
    q.corners[2] = { { x1, y, z0 } };
    q.corners[3] = { { x0, y, z0 } };
    q.color0 = color0;
    q.roughness = 0.75f;
    q.emission = emission;
    return q;
}

E2eViewSpec MakeMurkyPoolView(bool isAcid, float fixedAlbedo = 0.0f)
{
    const float degToRad = 3.14159265f / 180.0f;
    E2eViewSpec vs = {};
    vs.camPos = { { -1.8f, 1.55f, 1.8f } };
    vs.pitchRad = -38.0f * degToRad;
    vs.yawRad = -22.0f * degToRad;
    vs.skyColor = { { 0.04f, 0.07f, 0.04f } };
    vs.iorWater = 1.33f;
    vs.waterColor = { { 0.671f, 0.757f, 0.824f } };
    vs.acidColor = isAcid
        ? std::array<float, 3>{ { 0.478f, 0.561f, 0.082f } }
        : std::array<float, 3>{ { 0.671f, 0.757f, 0.824f } };
    vs.acidDensity = 0.0f;
    vs.murkEnabled = true;
    vs.murkIntensity = 1.0f;
    vs.murkDensity = 1.0f;
    vs.fixedAlbedo = fixedAlbedo;
    vs.parallelAsyncIllum = true;
    vs.uploadPointLight = true;
    vs.pointLightPos = { { -0.71f, 1.8f, -0.89f } };
    vs.pointLightPower = 16.0f;
    vs.captureAfterFrame = 12u;
    vs.maxPollFrames = 24u;
    return vs;
}

std::vector<E2eQuadSpec> BuildMurkyPoolQuads(
    const GpuParticleE2eHarness &h,
    QrGeometryPassThroughType liquidType,
    bool addDarkRef,
    bool addEmissiveRef)
{
    std::vector<E2eQuadSpec> quads = {
        MakeHorizontalQuad(310ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.whiteMat,
                           -1.25f, { { -8.0f, 8.0f, -8.0f, 2.0f } },
                           { { 0.45f, 0.45f, 0.45f, 1.0f } }),
        MakeHorizontalQuad(311ull, liquidType, h.waterMat,
                           0.0f, { { -8.0f, 8.0f, -8.0f, 0.9f } }),
        MakeHorizontalQuad(312ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.whiteMat,
                           0.05f, { { -8.0f, 8.0f, 0.9f, 5.0f } },
                           { { 0.45f, 0.45f, 0.45f, 1.0f } }),
    };
    if (addDarkRef)
    {
        quads.push_back(MakeHorizontalQuad(
            313ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.darkMat,
            -1.22f, { { -1.06f, -0.36f, -1.24f, -0.54f } }));
    }
    if (addEmissiveRef)
    {
        quads.push_back(MakeHorizontalQuad(
            314ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, h.whiteMat,
            -1.22f, { { -0.96f, -0.46f, -1.14f, -0.64f } },
            { { 0.9f, 1.0f, 0.45f, 1.0f } }, 18.0f));
    }
    return quads;
}

QrParticleBurstInfo MakeRestingFloorBurst(
    std::array<float, 3> pos,
    float size,
    std::array<float, 3> rgb,
    uint32_t mode,
    uint32_t flags,
    float emission = 0.0f)
{
    QrParticleBurstInfo b = MakeE2eBurst(pos[0], pos[1], pos[2], size, rgb, mode, flags);
    b.direction = { { 1.0f, 0.0f, 0.0f } };
    b.speedMin = 0.001f;
    b.speedMax = 0.001f;
    b.gravityScale = 1.0f;
    b.restitution = 0.0f;
    b.friction = 1.0f;
    b.count = 3u;
    b.emission = emission;
    return b;
}

void VerifyMurkyPoolGreyMode(
    GpuParticleE2eHarness &h,
    const E2eViewSpec &vs,
    const char *label,
    float baseLum,
    float refMinG)
{
    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;
    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;
    const std::array<float, 3> floorPos = { { -0.7124f, -1.20f, -0.8918f } };
    const float darkFloor = std::max(0.0f, refMinG * 0.85f - 4.0f);
    const QrGeometryPassThroughType liquidType =
        std::strcmp(label, "acid") == 0
            ? QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT
            : QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;

    E2eViewSpec greyVs = vs;
    greyVs.fixedAlbedo = 2.0f;
    float greyRefMinG = 0.0f;
    float greyRefMeanLum = 0.0f;
    float greyRefMaxLum = 0.0f;
    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, true, false));
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(greyVs);
    h.MeasureRoiGreenAndLum(cx, cy, 24u, greyRefMinG, greyRefMeanLum, greyRefMaxLum);

    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, false, false));
    float greyMinG = 0.0f;
    float greyMeanLum = 0.0f;
    float greyMaxLum = 0.0f;
    h.ResetAndSpawnBursts({ MakeRestingFloorBurst(floorPos, 0.55f, { { 0.04f, 0.04f, 0.04f } },
                                                  QR_GPU_PARTICLE_RENDER_NAIL_3D, restFlags) });
    h.RunAndCapture(greyVs);
    h.MeasureRoiGreenAndLum(cx, cy, 24u, greyMinG, greyMeanLum, greyMaxLum);
    std::cout << "qray_gpu_particles_smoke [e2e_murky_" << label << "_grey_nail]: greyMinG="
              << greyMinG << " greyMeanLum=" << greyMeanLum << " greyMaxLum=" << greyMaxLum
              << " greyRefMinG=" << greyRefMinG << " greyRefMaxLum=" << greyRefMaxLum
              << " refMinG=" << refMinG << '\n';
    Require(greyMinG >= darkFloor,
            std::string("Grey-mode submerged nail punched below murk floor in ") + label);
    Require(greyMaxLum <= std::max(baseLum, greyRefMaxLum) * 1.18f + 8.0f,
            std::string("Grey-mode submerged nail exceeded 3D reference brightness in ") + label);
}

void VerifyMurkyPoolSubmergedParticles(
    GpuParticleE2eHarness &h,
    const E2eViewSpec &vs,
    const char *label,
    float baseLum,
    float refMinG,
    float refMaxLum)
{
    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;
    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;
    const std::array<float, 3> floorPos = { { -0.7124f, -1.20f, -0.8918f } };

    auto checkParticle = [&](const char *tag,
                             const std::vector<QrParticleBurstInfo> &bursts,
                             const E2eViewSpec &view,
                             float allowedDarkFloor,
                             float allowedBrightCeil) {
        float minG = 0.0f;
        float meanLum = 0.0f;
        float maxLum = 0.0f;
        h.ResetAndSpawnBursts(bursts);
        h.RunAndCapture(view);
        h.MeasureRoiGreenAndLum(cx, cy, 24u, minG, meanLum, maxLum);
        std::cout << "qray_gpu_particles_smoke [e2e_murky_" << label << "_" << tag << "]: minG="
                  << minG << " meanLum=" << meanLum << " maxLum=" << maxLum
                  << " refMinG=" << refMinG << " refMaxLum=" << refMaxLum << '\n';
        Require(minG >= allowedDarkFloor,
                std::string("Submerged ") + tag + " punched dark hole through murky " + label);
        Require(maxLum <= allowedBrightCeil,
                std::string("Submerged ") + tag + " exceeded murky " + label + " brightness cap");
    };

    const float darkFloor = std::max(0.0f, refMinG * 0.85f - 4.0f);
    const float brightCeil = std::max(baseLum, refMaxLum) * 1.18f + 8.0f;

    checkParticle("nail", { MakeRestingFloorBurst(floorPos, 0.55f, { { 0.04f, 0.04f, 0.04f } },
                                                  QR_GPU_PARTICLE_RENDER_NAIL_3D, restFlags) },
                  vs, darkFloor, brightCeil);
    checkParticle("blood", { MakeRestingFloorBurst(floorPos, 0.45f, { { 0.068f, 0.0f, 0.0f } },
                                                   QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, restFlags) },
                  vs, darkFloor, brightCeil);
    checkParticle("chip", { MakeRestingFloorBurst(floorPos, 0.45f, { { 0.64f, 0.59f, 0.50f } },
                                                  QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, restFlags) },
                  vs, darkFloor, brightCeil);

    E2eViewSpec classicVs = vs;
    classicVs.uploadClassicProxy = true;
    classicVs.classicPos = floorPos;
    classicVs.classicSize = 0.55f;
    classicVs.classicPackedColor = 0xFF0A0A20u;
    checkParticle("classic", {}, classicVs, darkFloor, brightCeil);

    // Emissive particle should still glow visibly through the murk, matching the 3D emissive LED.
    float emisMinG = 0.0f;
    float emisMeanLum = 0.0f;
    float emisMaxLum = 0.0f;
    h.ResetAndSpawnBursts({ MakeRestingFloorBurst(
        floorPos, 0.60f, { { 0.9f, 1.0f, 0.45f } },
        QR_GPU_PARTICLE_RENDER_RETRO_SQUARE, restFlags | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT, 24.0f) });
    h.RunAndCapture(vs);
    h.MeasureRoiGreenAndLum(cx, cy, 24u, emisMinG, emisMeanLum, emisMaxLum);
    std::cout << "qray_gpu_particles_smoke [e2e_murky_" << label << "_emis_part]: maxLum="
              << emisMaxLum << " baseLum=" << baseLum << '\n';
    Require(emisMaxLum > baseLum + 20.0f,
            std::string("Emissive underwater particle must glow through murky ") + label);

    // Dynamic camera pan and flat/grey albedo mode must preserve parity with the 3D reference.
    E2eViewSpec panVs = vs;
    panVs.camPos[0] += 0.35f;
    panVs.yawRad += 0.06f;
    checkParticle("pan_nail", { MakeRestingFloorBurst(floorPos, 0.55f, { { 0.04f, 0.04f, 0.04f } },
                                                      QR_GPU_PARTICLE_RENDER_NAIL_3D, restFlags) },
                  panVs, darkFloor, brightCeil);

    VerifyMurkyPoolGreyMode(h, vs, label, baseLum, refMinG);
}

void VerifySubmergedMurkyLiquidNailCase(
    GpuParticleE2eHarness &h,
    QrGeometryPassThroughType liquidType,
    const char *label)
{
    const bool isAcid = (liquidType == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT);
    const E2eViewSpec vs = MakeMurkyPoolView(isAcid);
    const uint32_t cx = h.Width() / 2u;
    const uint32_t cy = h.Height() / 2u;

    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, false, false));
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(vs);
    const E2eRoiStats baseRoi = h.AnalyzeRoi(cx, cy, 18u);
    const float baseLum = 0.2126f * baseRoi.meanRgb[0] +
                          0.7152f * baseRoi.meanRgb[1] +
                          0.0722f * baseRoi.meanRgb[2];

    float refMinG = 0.0f;
    float refMeanLum = 0.0f;
    float refMaxLum = 0.0f;
    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, true, false));
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(vs);
    h.MeasureRoiGreenAndLum(cx, cy, 24u, refMinG, refMeanLum, refMaxLum);

    float emisRefMinG = 0.0f;
    float emisRefMeanLum = 0.0f;
    float emisRefMaxLum = 0.0f;
    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, false, true));
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(vs);
    h.MeasureRoiGreenAndLum(cx, cy, 24u, emisRefMinG, emisRefMeanLum, emisRefMaxLum);

    std::cout << "qray_gpu_particles_smoke [e2e_murky_" << label << "_refs]: baseRgb=("
              << baseRoi.meanRgb[0] << "," << baseRoi.meanRgb[1] << "," << baseRoi.meanRgb[2]
              << ") refMinG=" << refMinG << " refMaxLum=" << refMaxLum
              << " emisRefMaxLum=" << emisRefMaxLum << '\n';
    Require(baseRoi.meanRgb[1] > 15.0f,
            std::string("Murky ") + label + " baseline pool floor must be visibly lit");
    Require(emisRefMaxLum > baseLum + 20.0f,
            std::string("Emissive 3D reference must glow through murky ") + label);

    h.UploadStaticQuads(BuildMurkyPoolQuads(h, liquidType, false, false));
    VerifyMurkyPoolSubmergedParticles(h, vs, label, baseLum, refMinG, refMaxLum);

    // Dry ledge dark nail must remain crisp above water.
    const float degToRad = 3.14159265f / 180.0f;
    E2eViewSpec ledgeVs = vs;
    ledgeVs.camPos = { { -1.2f, 1.55f, 2.5f } };
    ledgeVs.pitchRad = -45.0f * degToRad;
    ledgeVs.yawRad = -18.0f * degToRad;
    float ledgeBaseMinG = 0.0f;
    float ledgeBaseLum = 0.0f;
    float ledgeBaseMaxLum = 0.0f;
    h.ResetAndSpawnBursts({});
    h.RunAndCapture(ledgeVs);
    h.MeasureRoiGreenAndLum(cx, cy, 18u, ledgeBaseMinG, ledgeBaseLum, ledgeBaseMaxLum);

    const uint32_t restFlags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                               QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;
    h.ResetAndSpawnBursts({ MakeRestingFloorBurst(
        { { -0.72f, 0.14f, 1.03f } }, 0.55f, { { 0.04f, 0.04f, 0.04f } },
        QR_GPU_PARTICLE_RENDER_NAIL_3D, restFlags) });
    h.RunAndCapture(ledgeVs);
    float aboveMinG = 0.0f;
    const uint32_t aboveDarkPx = h.CountDarkPixels(cx, cy, 24u, ledgeBaseLum * 0.50f, aboveMinG);
    std::cout << "qray_gpu_particles_smoke [e2e_murky_" << label << "_ledge]: ledgeBaseLum="
              << ledgeBaseLum << " aboveDarkPx=" << aboveDarkPx << " aboveMinG=" << aboveMinG << '\n';
    Require(aboveDarkPx >= 10u && aboveMinG < ledgeBaseLum * 0.55f,
            std::string("Above-water dark nail on dry ledge must stay crisp for ") + label);
}

void VerifySubmergedMurkyLiquidNailOcclusion(GpuParticleE2eHarness &h)
{
    VerifySubmergedMurkyLiquidNailCase(
        h, QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT, "acid");
    VerifySubmergedMurkyLiquidNailCase(
        h, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, "water");
}

void RunGpuParticleReflRefrEndToEndTests(const std::string &shaderDir, const char *assetsArg)
{
    std::string blueNoisePath;
    if (assetsArg != nullptr && assetsArg[0] != '\0')
    {
        blueNoisePath = (std::filesystem::path(assetsArg) / "BlueNoise_LDR_RGBA_128.png").string();
    }
    else
    {
        std::filesystem::path probe = std::filesystem::weakly_canonical(std::filesystem::path(shaderDir));
        for (int depth = 0; depth < 5 && blueNoisePath.empty(); depth++)
        {
            const std::filesystem::path candidate = probe / "Assets/textures/BlueNoise_LDR_RGBA_128.png";
            if (std::filesystem::exists(candidate))
            {
                blueNoisePath = candidate.string();
                break;
            }
            if (!probe.has_parent_path() || probe.parent_path() == probe)
            {
                break;
            }
            probe = probe.parent_path();
        }
        if (blueNoisePath.empty())
        {
            blueNoisePath = "Assets/textures/BlueNoise_LDR_RGBA_128.png";
        }
    }
    Require(std::filesystem::exists(blueNoisePath), "BlueNoise texture missing: " + blueNoisePath);

    E2eTempConfig cfg;
    Require(cfg.Create(), "Create temporary validation config");
    E2eWindow win;
    Require(win.Create(), "Create E2E X11/Win32 test window");

    GpuParticleE2eHarness harness(win, shaderDir, blueNoisePath, cfg.path.string());
    harness.Init();

    VerifyTiltedWaterRefractionAndParity(harness);
    VerifyParticleInFrontOfWater(harness);
    VerifyMirrorReflection(harness);
    VerifyUnderwaterLookingUpAndTir(harness);
    VerifyDarkRoomBehindGlass(harness);
    VerifyMixedProxyDepthAndAdditiveSpark(harness);
    VerifyParallelAsyncDenseParticlesBehindGlassAndWater(harness);
    VerifyCompactedVolumetricSmokeBehindGlass(harness);
    VerifyWaterlineDecalAndWaterContactWetness(harness);
    VerifyNail3DConeShapeAndSkinUvThroughWater(harness);
    VerifySubmergedMurkyLiquidNailOcclusion(harness);

    Require(harness.validationErrors.load(std::memory_order_relaxed) == 0u,
            "Vulkan validation errors during E2E GPU particle reflect/refract suite");
}

std::vector<uint16_t> ReadColor0PixelsHalf(nvrhi::IDevice *dev, nvrhi::ITexture *color0, size_t &outPitch)
{
    nvrhi::TextureDesc colStageDesc = color0->getDesc();
    colStageDesc.isRenderTarget = false;
    colStageDesc.keepInitialState = false;
    auto colStage = dev->createStagingTexture(colStageDesc, nvrhi::CpuAccessMode::Read);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyTexture(colStage, nvrhi::TextureSlice(), color0, nvrhi::TextureSlice());
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    const auto *px = static_cast<const uint8_t *>(
        dev->mapStagingTexture(colStage, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &outPitch));
    Require(px != nullptr, "map color0 readback");
    std::vector<uint16_t> out(outPitch / sizeof(uint16_t) * colStageDesc.height);
    std::memcpy(out.data(), px, out.size() * sizeof(uint16_t));
    dev->unmapStagingTexture(colStage);
    return out;
}

struct SingleStepRenderContext
{
    nvrhi::IDevice *dev = nullptr;
    qray::rhi::RhiFrameContext *frameCtx = nullptr;
    qray::rhi::RhiTextureTable *texTable = nullptr;
    qray::RhiGpuParticlePass *pass = nullptr;
    const SmokeSceneResources *r = nullptr;
    const SurfaceShadowTestResources *res = nullptr;
    nvrhi::IBindingSet *lightSet = nullptr;
};

void RunSingleStepSimAndRender(
    const SingleStepRenderContext &ctx,
    const qray::RhiGpuParticlePass::SpawnSubmission *pSpawns,
    uint32_t spawnCount)
{
    const SmokeSceneResources &r = *ctx.r;
    const SurfaceShadowTestResources &res = *ctx.res;
    qray::rhi::RhiAccelStructs::VertexDataBuffers vb = {};
    vb.staticVertices = r.staticVerts;
    vb.dynamicVertices = r.dynamicDummy;
    vb.staticIndices = r.staticIndices;
    vb.dynamicIndices = r.indexDummy;
    vb.geometryInstances = r.geomInstances;
    vb.geometryInstancesMatchPrev = r.matchPrev;
    vb.previousDynamicVertices = r.dynamicDummy;
    vb.previousDynamicIndices = r.indexDummy;

    ctx.frameCtx->BeginSlot(0u);
    nvrhi::ICommandList *cmd = ctx.frameCtx->GetCommandList(0u);
    ctx.texTable->TrackPendingTextures(cmd);
    cmd->clearTextureFloat(r.color0, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    cmd->clearTextureFloat(r.color1, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    cmd->clearDepthStencilTexture(r.depthTex, nvrhi::AllSubresources, true, 1.0f, false, 0u);

    qray::RhiGpuParticlePass::SimInputs si = {};
    si.frameIndex = 0u;
    si.pUniformBuffer = res.shadowUniform;
    si.pTopLevel = r.tlas;
    si.vertexData = vb;
    si.pSpawns = pSpawns;
    si.spawnCount = spawnCount;
    si.dt = 0.01f;
    si.time = 0.01f;
    si.worldUp[0] = 0.0f;
    si.worldUp[1] = 1.0f;
    si.worldUp[2] = 0.0f;
    Require(ctx.pass->Simulate(cmd, si), "single-step Simulate");

    qray::RhiGpuParticlePass::RenderInputs ri = {};
    ri.frameIndex = 0u;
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
    ri.pLightSet = ctx.lightSet;
    ri.pRayStatsSet = r.rayStatsSet;
    ri.pViewProj = res.viewProj;
    ri.width = 64u;
    ri.height = 64u;
    ri.color0Format = nvrhi::Format::RGBA16_FLOAT;
    ri.color1Format = nvrhi::Format::RGBA16_FLOAT;
    Require(ctx.pass->Render(cmd, ri), "single-step Render");
    ctx.frameCtx->EndSlot(0u);
    ctx.dev->waitForIdle();
}

void UploadStripedPreFinal(nvrhi::IDevice *dev, const SurfaceShadowTestResources &res, std::vector<float> &stripeLum)
{
    std::vector<uint16_t> stripePreFinal(64u * 64u * 4u, 0u);
    stripeLum.assign(64u * 64u, 0.0f);
    for (uint32_t y = 0u; y < 64u; y++)
    {
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float val = ((x / 4u) & 1u) == 0u ? 0.85f : 0.08f;
            stripeLum[size_t(y) * 64u + x] = val;
            const size_t base = (size_t(y) * 64u + x) * 4u;
            stripePreFinal[base + 0u] = FloatToHalf(val);
            stripePreFinal[base + 1u] = FloatToHalf(val);
            stripePreFinal[base + 2u] = FloatToHalf(val);
            stripePreFinal[base + 3u] = FloatToHalf(1.0f);
        }
    }
    const std::vector<float> farDepth(64u * 64u, 30.0f);
    auto upCmd = dev->createCommandList();
    upCmd->open();
    upCmd->writeTexture(res.preFinalTex, 0u, 0u, stripePreFinal.data(), 64u * 4u * sizeof(uint16_t));
    upCmd->writeTexture(res.depthWorldTex, 0u, 0u, farDepth.data(), 64u * sizeof(float));
    upCmd->close();
    dev->executeCommandList(upCmd);
    dev->waitForIdle();
}

void RunBubbleRefractionGpuTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    const qray::RhiGpuParticlePass::CreateInfo &ci,
    const SmokeSceneResources &r)
{
    qray::RhiGpuParticlePass bubblePass;
    Require(bubblePass.Create(ci), "Create bubble refraction pass");
    bubblePass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);
    std::vector<float> stripeLum;
    UploadStripedPreFinal(dev, res, stripeLum);

    qray::RhiGpuParticlePass::SpawnSubmission bubble = {};
    bubble.burst.origin = { { 0.0f, 1.0f, 1.5f } };
    bubble.burst.direction = { { 0.0f, 1.0f, 0.0f } };
    bubble.burst.count = 1u;
    bubble.burst.sizeStartMin = 1.6f;
    bubble.burst.sizeStartMax = 1.6f;
    bubble.burst.sizeEndScale = 1.0f;
    bubble.burst.lifetimeMin = 3.0f;
    bubble.burst.lifetimeMax = 3.0f;
    bubble.burst.colorStart = { { 0.85f, 0.94f, 1.0f, 0.95f } };
    bubble.burst.colorEnd = { { 0.85f, 0.94f, 1.0f, 0.95f } };
    bubble.burst.renderMode = QR_GPU_PARTICLE_RENDER_BUBBLE;

    const SingleStepRenderContext sctx = { dev, &frameCtx, &texTable, &bubblePass, &r, &res, r.lightSet };
    RunSingleStepSimAndRender(sctx, &bubble, 1u);

    size_t pitch = 0;
    const auto halfPx = ReadColor0PixelsHalf(dev, r.color0, pitch);
    const size_t strideHalf = pitch / sizeof(uint16_t);
    uint32_t insideCount = 0u, clearOutsideCount = 0u, distortedCount = 0u;
    uint32_t darkCenter = 0u, brightCenter = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const uint16_t *row = halfPx.data() + size_t(y) * strideHalf;
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float aC = HalfToFloat(row[x * 4u + 3u]);
            if (aC <= 1e-3f)
            {
                clearOutsideCount++;
                continue;
            }
            insideCount++;
            const float lum = HalfToFloat(row[x * 4u + 0u]) * 0.2126f +
                              HalfToFloat(row[x * 4u + 1u]) * 0.7152f +
                              HalfToFloat(row[x * 4u + 2u]) * 0.0722f;
            if (std::fabs(lum - stripeLum[size_t(y) * 64u + x]) > 0.12f)
            {
                distortedCount++;
            }
            if (x >= 26u && x <= 38u && y >= 26u && y <= 38u)
            {
                darkCenter += (lum < 0.35f) ? 1u : 0u;
                brightCenter += (lum > 0.55f) ? 1u : 0u;
            }
        }
    }
    Require(insideCount > 40u && clearOutsideCount > 100u,
            "Bubble must render a bounded circular mask inside quad");
    Require(distortedCount >= 4u && darkCenter > 0u && brightCenter > 0u,
            "Underwater bubble must refract striped background while staying translucent inside");
    bubblePass.ReleaseTargets();
}

void RunBubblePopGpuTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    pass.RequestReset();
    std::vector<qray::RhiGpuParticlePass::LiquidWaterEvent> trashEv;
    pass.ConsumeLiquidWaterEvents(trashEv);

    const auto media = BuildSmokeTestMediumVolumes();
    const auto vb = MakeSmokeVertexData(r);

    qray::RhiGpuParticlePass::SpawnSubmission riseBubble = {};
    riseBubble.burst.origin = { { -2.0f, 2.75f, 0.0f } };
    riseBubble.burst.direction = { { 0.0f, 1.0f, 0.0f } };
    riseBubble.burst.count = 1u;
    riseBubble.burst.speedMin = 2.2f;
    riseBubble.burst.speedMax = 2.2f;
    riseBubble.burst.sizeStartMin = 0.03f;
    riseBubble.burst.sizeStartMax = 0.03f;
    riseBubble.burst.sizeEndScale = 1.0f;
    riseBubble.burst.lifetimeMin = 5.0f;
    riseBubble.burst.lifetimeMax = 5.0f;
    riseBubble.burst.gravityScale = -0.2f;
    riseBubble.burst.mediumResponse.buoyancy = 1.5f;
    riseBubble.burst.colorStart = { { 0.85f, 0.94f, 1.0f, 0.85f } };
    riseBubble.burst.colorEnd = { { 0.85f, 0.94f, 1.0f, 0.50f } };
    riseBubble.burst.renderMode = QR_GPU_PARTICLE_RENDER_BUBBLE;
    riseBubble.burst.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                             QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT |
                             QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT;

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
        si.pSpawns = step == 0 ? &riseBubble : nullptr;
        si.spawnCount = step == 0 ? 1u : 0u;
        si.pMediumVolumes = media.data();
        si.mediumVolumeCount = uint32_t(media.size());
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[0] = 0.0f;
        si.worldUp[1] = 1.0f;
        si.worldUp[2] = 0.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "bubble pop Simulate");
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();

    const uint32_t totalPool = pass.GetMaxParticles();
    const uint32_t primaryCap = pass.GetPrimaryPoolCapacity();
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(totalPool) * sizeof(qray::RhiGpuParticlePass::ShGpuParticle);
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto poolStage = dev->createBuffer(stageDesc);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyBuffer(poolStage, 0, pass.GetParticlePoolBuffer(), 0, stageDesc.byteSize);
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();

    const auto *fullPool = static_cast<const qray::RhiGpuParticlePass::ShGpuParticle *>(
        dev->mapBuffer(poolStage, nvrhi::CpuAccessMode::Read));
    Require(fullPool != nullptr, "map bubble pop full pool");
    Require(fullPool[0].velAndLife[3] == 0.0f && fullPool[0].posAndAge[3] == 0.0f,
            "Popped bubble must clear primary pool slot on water exit");

    std::vector<qray::RhiGpuParticlePass::ShGpuParticle> popDrops;
    for (uint32_t s = primaryCap; s < totalPool; s++)
    {
        if (fullPool[s].velAndLife[3] > 0.0f && fullPool[s].posAndAge[3] < fullPool[s].velAndLife[3])
        {
            popDrops.push_back(fullPool[s]);
        }
    }
    dev->unmapBuffer(poolStage);

    Require(popDrops.size() == 2u, "Bubble surface pop must spawn exactly 2 splash droplets");
    Require((popDrops[0].meta[0] & 0xFFu) == QR_GPU_PARTICLE_RENDER_LIQUID &&
                (popDrops[1].meta[0] & 0xFFu) == QR_GPU_PARTICLE_RENDER_LIQUID &&
                popDrops[0].posAndAge[1] > 2.95f && popDrops[1].posAndAge[1] > 2.95f,
            "Bubble pop droplets must use LIQUID mode and spawn at/above water surface");
    const float horizDot = popDrops[0].velAndLife[0] * popDrops[1].velAndLife[0] +
                           popDrops[0].velAndLife[2] * popDrops[1].velAndLife[2];
    Require(horizDot < 0.0f, "Bubble pop 2 droplets must scatter in opposite horizontal directions");
}

std::array<qray::RhiGpuParticlePass::SpawnSubmission, 4> BuildWaterCloudDropSpawns()
{
    std::array<qray::RhiGpuParticlePass::SpawnSubmission, 4> dropSpawns = {};
    dropSpawns[0].burst.origin = { { -2.0f, 3.12f, 0.0f } };
    dropSpawns[0].burst.direction = { { 0.0f, -1.0f, 0.0f } };
    dropSpawns[0].burst.count = 1u;
    dropSpawns[0].burst.speedMin = 8.0f;
    dropSpawns[0].burst.speedMax = 8.0f;
    dropSpawns[0].burst.sizeStartMin = 0.04f;
    dropSpawns[0].burst.sizeStartMax = 0.04f;
    dropSpawns[0].burst.sizeEndScale = 1.0f;
    dropSpawns[0].burst.lifetimeMin = 6.0f;
    dropSpawns[0].burst.lifetimeMax = 6.0f;
    dropSpawns[0].burst.gravityScale = 1.0f;
    dropSpawns[0].burst.colorStart = { { 0.25f, 0.0f, 0.0f, 1.0f } };
    dropSpawns[0].burst.colorEnd = { { 0.25f, 0.0f, 0.0f, 1.0f } };
    dropSpawns[0].burst.renderMode = QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
    dropSpawns[0].burst.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT;
    dropSpawns[0].burst.stain.kind = QR_SURFACE_STAIN_BLOOD;

    dropSpawns[1] = dropSpawns[0];
    dropSpawns[1].burst.origin = { { -1.2f, 3.12f, 0.0f } };
    dropSpawns[1].burst.colorStart = { { 0.22f, 0.32f, 0.01f, 0.6f } };
    dropSpawns[1].burst.colorEnd = { { 0.20f, 0.28f, 0.01f, 0.5f } };
    dropSpawns[1].burst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    dropSpawns[1].burst.stain.kind = QR_SURFACE_STAIN_ACID;

    // Exact vkquake-rt new_blood=2 signature: FLOAT_ON_SURFACE + SHATTER_ON_COLLISION must still
    // trigger underwater liquid cloud events, dissolve rapidly, not shatter, and stay submerged.
    dropSpawns[2] = dropSpawns[0];
    dropSpawns[2].burst.origin = { { -2.6f, 3.12f, 0.5f } };
    dropSpawns[2].burst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    dropSpawns[2].burst.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
                                QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT |
                                QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT |
                                QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT;
    dropSpawns[2].burst.mediumResponse.buoyancy = 1.95f;
    dropSpawns[2].burst.mediumResponse.dragScale = 2.0f;

    dropSpawns[3] = dropSpawns[2];
    dropSpawns[3].burst.origin = { { -2.6f, 2.0f, -0.5f } };
    dropSpawns[3].burst.direction = { { 0.0f, 0.2f, 0.0f } };
    dropSpawns[3].burst.speedMin = 1.0f;
    dropSpawns[3].burst.speedMax = 1.0f;
    return dropSpawns;
}

void RunWaterCloudEventsAndDissolveGpuTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    pass.RequestReset();
    std::vector<qray::RhiGpuParticlePass::LiquidWaterEvent> trashEv;
    pass.ConsumeLiquidWaterEvents(trashEv);

    const auto media = BuildSmokeTestMediumVolumes();
    const auto vb = MakeSmokeVertexData(r);
    const auto dropSpawns = BuildWaterCloudDropSpawns();

    uint32_t bloodEventCount = 0u;
    bool sawAcidEv = false;
    for (int step = 0; step < 8; step++)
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
        si.pSpawns = step == 0 ? dropSpawns.data() : nullptr;
        si.spawnCount = step == 0 ? uint32_t(dropSpawns.size()) : 0u;
        si.pMediumVolumes = media.data();
        si.mediumVolumeCount = uint32_t(media.size());
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[0] = 0.0f;
        si.worldUp[1] = 1.0f;
        si.worldUp[2] = 0.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "liquid water event Simulate");
        frameCtx.EndSlot(fi);

        std::vector<qray::RhiGpuParticlePass::LiquidWaterEvent> evs;
        pass.ConsumeLiquidWaterEvents(evs);
        for (const auto &ev : evs)
        {
            if (ev.kind == 1u)
            {
                bloodEventCount++;
            }
            sawAcidEv |= (ev.kind == 2u);
        }
    }
    dev->waitForIdle();
    const uint32_t totalPool = pass.GetMaxParticles();
    const uint32_t primaryCap = pass.GetPrimaryPoolCapacity();
    nvrhi::BufferDesc stageDesc;
    stageDesc.byteSize = uint64_t(totalPool) * sizeof(qray::RhiGpuParticlePass::ShGpuParticle);
    stageDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    auto poolStage = dev->createBuffer(stageDesc);
    auto copyCmd = dev->createCommandList();
    copyCmd->open();
    copyCmd->copyBuffer(poolStage, 0, pass.GetParticlePoolBuffer(), 0, stageDesc.byteSize);
    copyCmd->close();
    dev->executeCommandList(copyCmd);
    dev->waitForIdle();
    const auto *fullPool = static_cast<const qray::RhiGpuParticlePass::ShGpuParticle *>(
        dev->mapBuffer(poolStage, nvrhi::CpuAccessMode::Read));
    Require(fullPool != nullptr, "map dissolve full pool");
    uint32_t activeShatterCount = 0u;
    for (uint32_t s = primaryCap; s < totalPool; s++)
    {
        if (fullPool[s].velAndLife[3] > 0.0f && fullPool[s].posAndAge[3] < fullPool[s].velAndLife[3])
        {
            activeShatterCount++;
        }
    }
    Require(bloodEventCount >= 2u && sawAcidEv,
            "Blood (including FLOAT_ON_SURFACE) and Acid entries into water must emit LiquidWaterEvents");
    Require(activeShatterCount == 0u,
            "Blood with FLOAT_ON_SURFACE + SHATTER_ON_COLLISION entering water must dissolve instead of shattering");
    Require(fullPool[0].velAndLife[3] <= 0.65f &&
                fullPool[1].velAndLife[3] <= 0.65f &&
                fullPool[2].velAndLife[3] <= 0.65f &&
                fullPool[3].velAndLife[3] <= 0.65f &&
                fullPool[3].posAndAge[1] < 2.95f,
            "Submerged blood (including FLOAT_ON_SURFACE) and acid must rapidly dissolve while staying submerged");
    dev->unmapBuffer(poolStage);
}

nvrhi::BindingSetHandle SetupFluidTestSunResources(
    nvrhi::IDevice *dev,
    const SmokeSceneResources &r,
    const SurfaceShadowTestResources &res,
    nvrhi::BufferHandle &outSunLightBuf)
{
    outSunLightBuf = MakeStructBuf(dev, sizeof(qray::ShLightEncoded) * 4u, sizeof(qray::ShLightEncoded),
                                   nvrhi::ResourceStates::ShaderResource, "sunFluidTestBuf");
    nvrhi::BindingSetDesc lsd;
    lsd.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LIGHT_SOURCES, outSunLightBuf));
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
    nvrhi::BindingSetHandle sunLightSet = dev->createBindingSet(lsd, r.lightLayout);

    std::vector<uint16_t> splitPreFinal(64u * 64u * 4u, 0u);
    for (uint32_t y = 0u; y < 64u; y++)
    {
        for (uint32_t x = 0u; x < 64u; x++)
        {
            const float val = (x < 32u) ? 0.02f : 0.85f;
            const size_t base = (size_t(y) * 64u + x) * 4u;
            splitPreFinal[base + 0u] = FloatToHalf(val);
            splitPreFinal[base + 1u] = FloatToHalf(val);
            splitPreFinal[base + 2u] = FloatToHalf(val);
            splitPreFinal[base + 3u] = FloatToHalf(1.0f);
        }
    }
    const std::vector<float> farDepth(64u * 64u, 30.0f);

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
    sgu.skyColorDefault[0] = 1.5f;
    sgu.skyColorDefault[1] = 1.5f;
    sgu.skyColorDefault[2] = 1.5f;
    sgu.skyColorMultiplier = 1.0f;
    sgu.directionalLightExists = 1u;
    sgu.finalGatherParams[0] = 1u;

    qray::ShLightEncoded sun{};
    sun.lightType = LIGHT_TYPE_DIRECTIONAL;
    sun.color[0] = 40.0f;
    sun.color[1] = 38.0f;
    sun.color[2] = 35.0f;
    sun.data_0[0] = 0.0f;
    sun.data_0[1] = -0.8f;
    sun.data_0[2] = -0.6f;

    auto upCmd = dev->createCommandList();
    upCmd->open();
    upCmd->writeTexture(res.preFinalTex, 0u, 0u, splitPreFinal.data(), 64u * 4u * sizeof(uint16_t));
    upCmd->writeTexture(res.depthWorldTex, 0u, 0u, farDepth.data(), 64u * sizeof(float));
    upCmd->writeBuffer(res.shadowUniform, &sgu, sizeof(sgu));
    upCmd->clearBufferUInt(outSunLightBuf, 0u);
    upCmd->writeBuffer(outSunLightBuf, &sun, sizeof(sun), LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET * sizeof(sun));
    upCmd->close();
    dev->executeCommandList(upCmd);
    dev->waitForIdle();
    return sunLightSet;
}

void VerifyWaterOrAcidCase(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    const qray::RhiGpuParticlePass::CreateInfo &ci,
    const SmokeSceneResources &r,
    QrSurfaceStainKind kind,
    const float rgba[4])
{
    qray::RhiGpuParticlePass fluidPass;
    Require(fluidPass.Create(ci), "Create fluid translucency pass");
    fluidPass.SetBorrowedLayouts(r.lightLayout, r.rayStatsLayout);

    SurfaceShadowTestResources res;
    CreateSurfaceShadowTestResources(dev, res);
    nvrhi::BufferHandle sunLightBuf;
    const nvrhi::BindingSetHandle sunLightSet = SetupFluidTestSunResources(dev, r, res, sunLightBuf);

    std::array<qray::RhiGpuParticlePass::SpawnSubmission, 2> drops = {};
    for (int s = 0; s < 2; s++)
    {
        drops[s].burst.origin = { { s == 0 ? -0.9f : 0.9f, 1.0f, 1.5f } };
        drops[s].burst.direction = { { 0.0f, 1.0f, 0.0f } };
        drops[s].burst.count = 1u;
        drops[s].burst.sizeStartMin = 0.9f;
        drops[s].burst.sizeStartMax = 0.9f;
        drops[s].burst.sizeEndScale = 1.0f;
        drops[s].burst.lifetimeMin = 2.0f;
        drops[s].burst.lifetimeMax = 2.0f;
        std::memcpy(drops[s].burst.colorStart.data, rgba, sizeof(float) * 4u);
        std::memcpy(drops[s].burst.colorEnd.data, rgba, sizeof(float) * 4u);
        drops[s].burst.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
        drops[s].burst.stain.kind = kind;
    }

    const SingleStepRenderContext sctx = { dev, &frameCtx, &texTable, &fluidPass, &r, &res, sunLightSet.Get() };
    RunSingleStepSimAndRender(sctx, drops.data(), 2u);

    size_t pitch = 0;
    const auto halfPx = ReadColor0PixelsHalf(dev, r.color0, pitch);
    const size_t strideHalf = pitch / sizeof(uint16_t);
    double leftSumLum = 0.0, rightSumLum = 0.0, leftSumG = 0.0, leftSumR = 0.0, leftSumB = 0.0;
    uint32_t leftCnt = 0u, rightCnt = 0u;
    for (uint32_t y = 0u; y < 64u; y++)
    {
        const uint16_t *row = halfPx.data() + size_t(y) * strideHalf;
        for (uint32_t x = 0u; x < 64u; x++)
        {
            if (HalfToFloat(row[x * 4u + 3u]) < 0.7f)
            {
                continue;
            }
            const float rC = HalfToFloat(row[x * 4u + 0u]);
            const float gC = HalfToFloat(row[x * 4u + 1u]);
            const float bC = HalfToFloat(row[x * 4u + 2u]);
            const float lum = rC * 0.2126f + gC * 0.7152f + bC * 0.0722f;
            if (x < 30u)
            {
                leftSumLum += lum;
                leftSumR += rC;
                leftSumG += gC;
                leftSumB += bC;
                leftCnt++;
            }
            else if (x > 33u)
            {
                rightSumLum += lum;
                rightCnt++;
            }
        }
    }
    Require(leftCnt > 8u && rightCnt > 8u, "Both dark-bg and bright-bg airborne droplets must draw");
    const double leftMean = leftSumLum / double(leftCnt);
    const double rightMean = rightSumLum / double(rightCnt);
    const double maxDarkLum = (kind == QR_SURFACE_STAIN_ACID) ? 0.22 : 0.16;
    Require(leftMean < maxDarkLum, "Airborne water/acid under intense sun+sky must stay translucent on dark bg");
    Require((rightMean - leftMean) > 0.45, "Airborne water/acid must preserve high background contrast");
    if (kind == QR_SURFACE_STAIN_ACID)
    {
        Require((leftSumG / double(leftCnt)) > (leftSumR / double(leftCnt)),
                "Acid droplet must keep green hue");
    }
    else
    {
        Require((leftSumR / double(leftCnt)) <= (leftSumB / double(leftCnt)) * 1.25,
                "Water droplet (including unmarked blue splash) must not misclassify as red blood");
    }
    fluidPass.ReleaseTargets();
}

void RunWaterAcidSplashTranslucencyTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    const qray::RhiGpuParticlePass::CreateInfo &ci,
    const SmokeSceneResources &r)
{
    const float waterRgba[4] = { 0.45f, 0.57f, 0.68f, 0.24f };
    const float blueWaterCrownRgba[4] = { 0.42f, 0.64f, 0.82f, 0.92f };
    const float acidRgba[4] = { 0.23f, 0.31f, 0.007f, 0.56f };
    VerifyWaterOrAcidCase(dev, frameCtx, texTable, ci, r, QR_SURFACE_STAIN_WATER, waterRgba);
    VerifyWaterOrAcidCase(dev, frameCtx, texTable, ci, r, QR_SURFACE_STAIN_NONE, blueWaterCrownRgba);
    VerifyWaterOrAcidCase(dev, frameCtx, texTable, ci, r, QR_SURFACE_STAIN_ACID, acidRgba);
}

} // namespace

void RunUnderwaterSmokeBillboardMorphGpuTest(
    nvrhi::IDevice *dev,
    qray::rhi::RhiFrameContext &frameCtx,
    qray::rhi::RhiTextureTable &texTable,
    qray::RhiGpuParticlePass &pass,
    const SmokeSceneResources &r)
{
    pass.RequestReset();
    std::vector<qray::RhiGpuParticlePass::LiquidWaterEvent> trashEv;
    pass.ConsumeLiquidWaterEvents(trashEv);

    const auto media = BuildSmokeTestMediumVolumes();
    const auto vb = MakeSmokeVertexData(r);

    auto makeSmokeSub = [](float x, float y, float velY, uint32_t flags)
    {
        qray::RhiGpuParticlePass::SpawnSubmission sub = {};
        sub.burst.origin = { { x, y, 0.0f } };
        sub.burst.direction = { { 0.0f, velY >= 0.0f ? 1.0f : -1.0f, 0.0f } };
        sub.burst.coneHalfAngleRadians = 0.0f;
        sub.burst.count = 1u;
        sub.burst.speedMin = std::abs(velY);
        sub.burst.speedMax = std::abs(velY);
        sub.burst.sizeStartMin = 0.40f;
        sub.burst.sizeStartMax = 0.40f;
        sub.burst.sizeEndScale = 1.0f;
        sub.burst.lifetimeMin = 4.0f;
        sub.burst.lifetimeMax = 4.0f;
        sub.burst.colorStart = { { 0.55f, 0.55f, 0.55f, 0.45f } };
        sub.burst.colorEnd = { { 0.45f, 0.45f, 0.45f, 0.0f } };
        sub.burst.emission = 0.0f;
        sub.burst.renderMode = QR_GPU_PARTICLE_RENDER_BILLBOARD;
        sub.burst.flags = flags;
        sub.textureIndex = 7u;
        return sub;
    };

    const std::vector<qray::RhiGpuParticlePass::SpawnSubmission> spawns = {
        makeSmokeSub(-2.0f, 1.20f, 0.0f, 0u),
        makeSmokeSub(-2.0f, 3.10f, -4.0f,
                     QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY_BIT),
        makeSmokeSub(-2.0f, 1.20f, 0.0f, QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT),
        makeSmokeSub(2.0f, 1.20f, 0.0f, 0u),
    };

    for (int step = 0; step < 8; step++)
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
        si.spawnCount = step == 0 ? static_cast<uint32_t>(spawns.size()) : 0u;
        si.pMediumVolumes = media.data();
        si.mediumVolumeCount = uint32_t(media.size());
        si.dt = 0.03f;
        si.time = float(step) * 0.03f;
        si.worldUp[0] = 0.0f;
        si.worldUp[1] = 1.0f;
        si.worldUp[2] = 0.0f;
        si.enableCollision = true;
        Require(pass.Simulate(cmd, si), "underwater smoke morph Simulate");
        frameCtx.EndSlot(fi);
    }
    dev->waitForIdle();

    const auto pool = ReadbackParticlePool(dev, pass);
    Require(pool.size() >= 4u, "Underwater smoke morph readback count");
    for (uint32_t idx : { 0u, 1u })
    {
        const auto &pt = pool[idx];
        const uint32_t pMode = pt.meta[0] & 0xFFu;
        const uint32_t pFlags = pt.meta[0] >> 8u;
        Require(pt.velAndLife[3] > 0.0f && pt.posAndAge[3] < pt.velAndLife[3],
                "Morphed underwater smoke bubble must remain alive inside water");
        Require(pMode == QR_GPU_PARTICLE_RENDER_BUBBLE,
                "Underwater billboard smoke must morph to QR_GPU_PARTICLE_RENDER_BUBBLE");
        Require((pFlags & QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT) != 0u &&
                    (pFlags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT) != 0u,
                "Morphed bubble must receive media physics and surface-pop flags");
        Require(pt.meta[1] == 0u && pt.sizeAndStretch[0] <= 0.06f,
                "Morphed bubble must reset textureIndex to procedural bubble size");
    }
    Require(pool[0].velAndLife[1] > 0.0f,
            "Morphed underwater smoke bubble must gain upward buoyancy velocity");
    Require((pool[2].meta[0] & 0xFFu) == QR_GPU_PARTICLE_RENDER_BILLBOARD,
            "Additive flash billboard underwater must not morph to bubble");
    Require((pool[3].meta[0] & 0xFFu) == QR_GPU_PARTICLE_RENDER_BILLBOARD,
            "Smoke billboard in air must stay BILLBOARD");
}

int main(int argc, char **argv)
{
    try
    {
        const std::string shaderDir = argc > 1 ? (std::string(argv[1]) + "/") : "Build/";
        uint32_t litPixels = 0u;
        {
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
            litPixels = VerifySmokePoolAndColorReadback(dev, pass, r);

            VerifyFroxelDebrisLighting(dev, frameCtx, texTable, ci, r);
            VerifyAabbAndGlassMaskDiscard(dev, frameCtx, texTable, ci, r);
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
            RunBubbleRefractionGpuTest(dev, frameCtx, texTable, ci, r);
            RunBubblePopGpuTest(dev, frameCtx, texTable, pass, r);
            RunWaterCloudEventsAndDissolveGpuTest(dev, frameCtx, texTable, pass, r);
            RunWaterAcidSplashTranslucencyTest(dev, frameCtx, texTable, ci, r);
            RunUnderwaterSmokeBillboardMorphGpuTest(dev, frameCtx, texTable, pass, r);

            pass.ReleaseTargets();
            frameCtx.WaitForIdle();
            Require(ctx.errors == 0u, "Vulkan validation errors during GPU particle smoke");
        }

        RunGpuParticleReflRefrEndToEndTests(shaderDir, argc > 2 ? argv[2] : nullptr);
        std::cout << "qray_gpu_particles_smoke: passed (litPixels=" << litPixels << ", e2eReflRefr=10)\n";
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::cerr << "qray_gpu_particles_smoke failed: " << ex.what() << '\n';
        return 1;
    }
}
