/*
* Copyright (c) 2026 Sultim Tsyrendashiev
*
* Permission is hereby granted, free of charge, to any person obtaining a copy
* of this software and associated documentation files (the "Software"), to deal
* in the Software without restriction, including without limitation the rights
* to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
* copies of the Software, and to permit persons to whom the Software is
* furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in all
* copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
* AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
* OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
* SOFTWARE.
*/

#include "RhiShadowMapPass.h"

#include "RhiPipeline.h"
#include "RhiResources.h"

#include "../Generated/ShaderCommonC.h"
#include "../VertexCollector.h"

#include <algorithm>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>

using namespace qray;

namespace
{

// The engine blob, by the name ShaderManager knows it: "ShadowMap" is ShadowMap.vert.spv
// (ShaderManager.cpp:57) - the only stage the legacy shadow map pipeline has (ShadowMap.cpp:313-409).
const char *const VERTEX_SHADER_FILE_NAME = "ShadowMap.vert.spv";

// The legacy push-constant range is 32 floats (ShadowMap.cpp:296-305): the view-projection at offset
// 0, written once per Render, and the model matrix at offset 64, written per draw. The HLSL push
// block declares the same two float4x4 members at the same offsets (measured: ShadowMap.vert.hlsl
// members 0/1 at offsets 0/64 with MatrixStride 16, RowMajor), so the bytes below are the block the
// shader reads.
struct ShadowMapPushConstants
{
    float viewProjection[16];
    float model[16];
};

static_assert(offsetof(ShadowMapPushConstants, viewProjection) == 0);
static_assert(offsetof(ShadowMapPushConstants, model) == 64);
static_assert(sizeof(ShadowMapPushConstants) == 128);

// The numbers the input layout is built from, taken from the two structs the geometry actually uses:
// the legacy pipeline binds QrVertex (ShadowMap.cpp:325, :332) while the collector stores the
// byte-identical ShVertex (VertexCollector.cpp:296 sets vertexStride = sizeof(ShVertex), and
// ShaderCommonC.h:203-216 declares it). Asserting both shapes keeps the RHI pipeline and the data
// from drifting: position first, 80-byte stride.
static_assert(offsetof(QrVertex, position) == 0);
static_assert(sizeof(QrVertex) == 80);
static_assert(offsetof(ShVertex, position) == 0);
static_assert(sizeof(ShVertex) == sizeof(QrVertex));

// The legacy depth image: VK_FORMAT_D32_SFLOAT, 4096x4096, one mip, one layer, one sample
// (ShadowMap.cpp:161-203). NVRHI calls the format D32 (vulkan-constants.cpp:93) and the legacy
// clear value is 1.0 (ShadowMap.cpp:590-591).
constexpr nvrhi::Format DEPTH_FORMAT = nvrhi::Format::D32;
constexpr float DEPTH_CLEAR_VALUE = 1.0f;

constexpr uint32_t PUSH_CONSTANT_SIZE = uint32_t(sizeof(ShadowMapPushConstants));

void LogMessage(const RhiShadowMapPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

// The vector helpers of the legacy helper (qray::Utils::Normalize, Utils.cpp:216-231, and
// qray::Utils::Cross, Utils.cpp:248-253), reimplemented here so that this translation unit does not
// pull in Utils.h and its Vulkan declarations. The arithmetic is the same, including the 0.01 length
// threshold and the "a degenerate direction becomes zero" fallback of the legacy Normalize.
float Dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float Length3(const float v[3])
{
    return std::sqrt(Dot3(v, v));
}

void Normalize3(float inout[3])
{
    const float len = Length3(inout);

    if (len > 0.01f)
    {
        inout[0] /= len;
        inout[1] /= len;
        inout[2] /= len;
    }
    else
    {
        assert(0);
        inout[0] = inout[1] = inout[2] = 0.0f;
    }
}

void Cross3(const float a[3], const float b[3], float r[3])
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

// The 4x4 product of the engine's Matrix::Multiply (Matrix.cpp:210-223), reimplemented with the same
// index arithmetic and the same summation order. For the column-major storage both matrices use,
// `result[i * 4 + j] = sum_k a[i * 4 + k] * b[k * 4 + j]` computes result = b * a, which is why the
// legacy calls Multiply(out, viewMatrix, projectionMatrix) to get Proj * View (ShadowMap.cpp:
// 131-136).
void Multiply4x4(float *result, const float *a, const float *b)
{
    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            result[i * 4 + j] =
                a[i * 4 + 0] * b[0 * 4 + j] +
                a[i * 4 + 1] * b[1 * 4 + j] +
                a[i * 4 + 2] * b[2 * 4 + j] +
                a[i * 4 + 3] * b[3 * 4 + j];
        }
    }
}

// The faithful reimplementation of the legacy file-local ComputeViewProjection (ShadowMap.cpp:
// 36-139). Every step is the same: the world-up basis with the z-axis special case, the
// from-sun look direction used as-is (the legacy comment at ShadowMap.cpp:48-54 explains why the
// direction must NOT be negated - the camera looks FROM the sun), the view matrix whose rows are
// left/up/look, the world AABB fitted into view space, the squared XY footprint, the [0,1]
// orthographic projection, the `Proj * View` product and the returned depth extent.
//
// 'sunDirection' is the from-sun direction the host's shadowLightDir carries (VulkanDevice.cpp:
// 945-951). 'aabbMin'/'aabbMax' are the world bounds (VulkanDevice.cpp:953-956). Both outputs are
// always written, exactly like the legacy helper, which Render calls before it checks whether there
// is anything to draw.
void ComputeViewProjection(const float sunDirection[3],
                           const float aabbMin[3], const float aabbMax[3],
                           float outViewProjection[16], float *outDepthScale)
{
    float upDir[3] = {0, 0, 1};
    // handle both sun straight up (z=+1) and straight down / zenith (z=-1);
    // in both cases lookDir is parallel to world up and the cross product would be zero
    if (std::fabs(sunDirection[2]) >= 0.99f)
    {
        upDir[0] = 1.0f; upDir[1] = 0.0f; upDir[2] = 0.0f;
    }

    // The caller passes the FROM-sun light direction, so the shadow camera looks from the sun down
    // at the scene; see the reference above.
    float lookDir[3] = {sunDirection[0], sunDirection[1], sunDirection[2]};
    Normalize3(lookDir);

    float leftDir[3];
    Cross3(upDir, lookDir, leftDir);
    Normalize3(leftDir);

    Cross3(lookDir, leftDir, upDir);
    Normalize3(upDir);

    // view matrix (column-major); rows are left/up/look
    float viewMatrix[16] = {
        leftDir[0], upDir[0], lookDir[0], 0.0f,
        leftDir[1], upDir[1], lookDir[1], 0.0f,
        leftDir[2], upDir[2], lookDir[2], 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    // fit world AABB into view space
    float viewMin[3] = {FLT_MAX, FLT_MAX, FLT_MAX};
    float viewMax[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};

    for (int i = 0; i < 8; i++)
    {
        const float corner[4] = {
            (i & 1) ? aabbMax[0] : aabbMin[0],
            (i & 2) ? aabbMax[1] : aabbMin[1],
            (i & 4) ? aabbMax[2] : aabbMin[2],
            1.0f,
        };

        for (int k = 0; k < 4; k++)
        {
            const float v =
                viewMatrix[0 * 4 + k] * corner[0] +
                viewMatrix[1 * 4 + k] * corner[1] +
                viewMatrix[2 * 4 + k] * corner[2] +
                viewMatrix[3 * 4 + k] * corner[3];

            if (k < 3)
            {
                viewMin[k] = std::min(viewMin[k], v);
                viewMax[k] = std::max(viewMax[k], v);
            }
        }
    }

    float diagonal[3];
    for (int k = 0; k < 3; k++)
    {
        diagonal[k] = viewMax[k] - viewMin[k];
    }

    const float maxXY = std::max(diagonal[0], diagonal[1]);

    // make the XY footprint square
    viewMin[0] -= (maxXY - diagonal[0]) * 0.5f;
    viewMin[1] -= (maxXY - diagonal[1]) * 0.5f;
    viewMax[0] += (maxXY - diagonal[0]) * 0.5f;
    viewMax[1] += (maxXY - diagonal[1]) * 0.5f;

    // orthographic projection (column-major)
    const float width  = viewMax[0] - viewMin[0];
    const float height = viewMax[1] - viewMin[1];
    const float depth  = viewMax[2] - viewMin[2];

    float projectionMatrix[16] = {
        2.0f / width, 0.0f, 0.0f, 0.0f,
        0.0f, 2.0f / height, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f / depth, 0.0f,
        -(viewMax[0] + viewMin[0]) / width,
        -(viewMax[1] + viewMin[1]) / height,
        -viewMin[2] / depth,
        1.0f,
    };

    // Proj * View = world -> view -> clip, the convention every other engine matrix uses; see the
    // Multiply4x4 comment for the operand order.
    Multiply4x4(outViewProjection, viewMatrix, projectionMatrix);

    *outDepthScale = depth;
}

}

// Static depth cache + DrawItem layout check: Memcmp compares cached instanced draws cleanly.
void RhiShadowMapPass::AppendDrawInfos(const std::vector<VertexCollector::GeometryDrawInfo> &infos,
                                       std::vector<DrawItem> &outItems)
{
    static_assert(sizeof(DrawItem) == 80, "DrawItem must have no padding");
    outItems.reserve(outItems.size() + infos.size());

    for (const VertexCollector::GeometryDrawInfo &info : infos)
    {
        DrawItem item = {};
        memcpy(item.model, info.model, sizeof(item.model));
        item.baseVertex = info.baseVertex;
        item.firstIndex = info.firstIndex;
        item.indexCount = info.indexCount;
        item.vertexCount = info.vertexCount;
        outItems.push_back(item);
    }
}

RhiShadowMapPass::RhiShadowMapPass() = default;

RhiShadowMapPass::~RhiShadowMapPass()
{
    if (device != nullptr)
    {
        // The pipeline, the framebuffer and the two textures reference the device and the shader
        // module; the host destroys the pass while it can still idle the device (VulkanDevice does
        // that before the skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    // The pipeline references its shader and layout, so it goes first.
    pipeline = nullptr;
    staticFramebuffer = nullptr;
    staticDepthTexture = nullptr;
    framebuffer = nullptr;
    shadowSampler = nullptr;
    depthTexture = nullptr;
    pushConstantLayout = nullptr;
    inputLayout = nullptr;
    vertexShader = nullptr;
}

bool RhiShadowMapPass::Create(nvrhi::IDevice *pDevice,
                              const char *pShaderFolderPath,
                              PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the shadow map pass needs an RHI device");
        return false;
    }

    if (!LoadShader(VERTEX_SHADER_FILE_NAME, vertexShader))
    {
        return false;
    }

    // The vertex input of the legacy pipeline (ShadowMap.cpp:323-339): one binding at slot 0 with the
    // QrVertex stride and one attribute, the position at offset 0 as RGB32_FLOAT (the shader's
    // location 0 reads .xyz of the vec4 input, the same as the legacy). The stride assertion above
    // pins the value to the collector's ShVertex.
    const uint32_t vertexStride = uint32_t(sizeof(QrVertex));

    const nvrhi::VertexAttributeDesc vertexAttributes[] =
    {
        nvrhi::VertexAttributeDesc()
            .setName("POSITION")
            .setFormat(nvrhi::Format::RGB32_FLOAT)
            .setBufferIndex(0)
            .setOffset(offsetof(QrVertex, position))
            .setElementStride(vertexStride),
    };

    // The vertex shader argument is ignored by the Vulkan backend (vulkan-shader.cpp:136-138) and
    // passed for the D3D backends NVRHI supports.
    inputLayout = device->createInputLayout(vertexAttributes, uint32_t(std::size(vertexAttributes)), vertexShader);
    if (inputLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map input layout");
        return false;
    }

    // The pipeline's only layout: the 128-byte push-constant block of the legacy pipeline
    // (ShadowMap.cpp:296-311). It declares no descriptors, so the pass creates and binds no binding
    // set. The helper gives the layout ShaderType::All visibility, which is a superset of the
    // legacy's VK_SHADER_STAGE_VERTEX_BIT and is what every RHI pass in this layer uses
    // (RhiPipeline.h documents the helper).
    const nvrhi::BindingLayoutItem layoutItems[] =
    {
        nvrhi::BindingLayoutItem::PushConstants(0, PUSH_CONSTANT_SIZE),
    };

    pushConstantLayout = rhi::createBindingLayout(device, layoutItems, "RhiShadowMap push constants");
    if (pushConstantLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map push-constant layout");
        return false;
    }

    // The depth image (ShadowMap.cpp:161-203): 4096x4096, D32, one mip, one layer, one sample, both
    // sampled and an attachment. keepInitialState = DepthWrite makes the attachment state the state
    // every command list starts from and returns to (the class comment has the contract); the clear
    // of each Render makes the contents of the previous frame irrelevant, exactly like the legacy
    // render pass's VK_ATTACHMENT_LOAD_OP_CLEAR over an UNDEFINED-sourced transition.
    nvrhi::TextureDesc depthDesc;
    depthDesc.width = SHADOW_MAP_SIZE;
    depthDesc.height = SHADOW_MAP_SIZE;
    depthDesc.format = DEPTH_FORMAT;
    depthDesc.dimension = nvrhi::TextureDimension::Texture2D;
    depthDesc.mipLevels = 1;
    depthDesc.arraySize = 1;
    depthDesc.sampleCount = 1;
    depthDesc.isShaderResource = true;
    depthDesc.isRenderTarget = true;
    depthDesc.isUAV = false;
    depthDesc.initialState = nvrhi::ResourceStates::DepthWrite;
    depthDesc.keepInitialState = true;

    depthTexture = rhi::createTexture(device, depthDesc, "RhiShadowMap 4096x4096 (D32)");
    if (depthTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map depth image");
        return false;
    }

    // The sampler of ShadowMap.cpp:210-228 as an nvrhi::SamplerDesc: linear minification and
    // magnification (minFilter/magFilter = true mean vk::Filter::eLinear), nearest mip mode
    // (mipFilter = false), clamp-to-border on all three axes, the opaque-white border
    // (VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; NVRHI's pickSamplerBorderColor maps exactly the three
    // special colors - transparent black, opaque black and opaque white, vulkan-texture.cpp:824-849
    // - and opaque white is the legacy's) and reduction MIN (VK_SAMPLER_REDUCTION_MODE_MIN; NVRHI
    // attaches the VkSamplerReductionModeCreateInfoEXT itself, vulkan-texture.cpp:874-882). The
    // god-rays shader samples with SampleLevel(..., 0), so the mip mode is a shape detail, but it is
    // the legacy's and is kept.
    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToBorder)
        .setBorderColor(nvrhi::Color(1.0f, 1.0f, 1.0f, 1.0f))
        .setReductionType(nvrhi::SamplerReductionType::Minimum);

    shadowSampler = rhi::createSampler(device, samplerDesc, "RhiShadowMap sampler (MIN, clamp-to-border)");
    if (shadowSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map sampler");
        return false;
    }

    // The framebuffer of the legacy pass (ShadowMap.cpp:277-289): the depth image as the only
    // attachment, no colour attachments.
    nvrhi::FramebufferDesc framebufferDesc;
    framebufferDesc.setDepthAttachment(depthTexture);

    framebuffer = device->createFramebuffer(framebufferDesc);
    if (framebuffer == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map framebuffer");
        return false;
    }

    // The depth-only pipeline: the vertex shader alone (no fragment stage, like the legacy pipeline
    // that sets no VkPipelineShaderStageCreateInfo for one), triangle list, front-face culling with
    // the clockwise front face, fill solid with depth clipping on, LESS with depth test and write
    // on, stencil off, no blend targets (ShadowMap.cpp:341-400). The raster/viewport/scissor states
    // are dynamic (the backend always makes viewport and scissor dynamic,
    // vulkan-graphics.cpp:390-393), so only the viewport and scissor are set per Render.
    nvrhi::GraphicsPipelineDesc pipelineDesc;
    pipelineDesc.setVertexShader(vertexShader);
    pipelineDesc.inputLayout = inputLayout;
    pipelineDesc.primType = nvrhi::PrimitiveType::TriangleList;
    pipelineDesc.renderState.rasterState.setFillSolid();
    pipelineDesc.renderState.rasterState.setCullMode(nvrhi::RasterCullMode::Front);
    pipelineDesc.renderState.rasterState.setFrontCounterClockwise(false);
    pipelineDesc.renderState.rasterState.setDepthClipEnable(true);
    pipelineDesc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Less);
    pipelineDesc.renderState.depthStencilState.setDepthTestEnable(true);
    pipelineDesc.renderState.depthStencilState.setDepthWriteEnable(true);
    pipelineDesc.renderState.depthStencilState.setStencilEnable(false);
    pipelineDesc.addBindingLayout(pushConstantLayout);

    nvrhi::FramebufferInfo framebufferInfo;
    framebufferInfo.setDepthFormat(DEPTH_FORMAT);
    framebufferInfo.setSampleCount(1);

    pipeline = rhi::createGraphicsPipeline(device, pipelineDesc, framebufferInfo, "RhiShadowMap pipeline");
    if (pipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map pipeline");
        return false;
    }

    created = true;
    return true;
}

bool RhiShadowMapPass::EnsureStaticCacheResources()
{
    if (staticDepthTexture != nullptr && staticFramebuffer != nullptr)
    {
        return true;
    }

    if (device == nullptr)
    {
        return false;
    }

    nvrhi::TextureDesc staticDesc;
    staticDesc.width = SHADOW_MAP_SIZE;
    staticDesc.height = SHADOW_MAP_SIZE;
    staticDesc.format = DEPTH_FORMAT;
    staticDesc.dimension = nvrhi::TextureDimension::Texture2D;
    staticDesc.mipLevels = 1;
    staticDesc.arraySize = 1;
    staticDesc.sampleCount = 1;
    staticDesc.isShaderResource = false;
    staticDesc.isRenderTarget = true;
    staticDesc.isUAV = false;
    staticDesc.initialState = nvrhi::ResourceStates::CopySource;
    staticDesc.keepInitialState = true;

    staticDepthTexture = rhi::createTexture(device, staticDesc, "RhiShadowMap static cache 4096x4096 (D32)");
    if (staticDepthTexture == nullptr)
    {
        return false;
    }

    nvrhi::FramebufferDesc fbDesc;
    fbDesc.setDepthAttachment(staticDepthTexture);
    staticFramebuffer = device->createFramebuffer(fbDesc);
    if (staticFramebuffer == nullptr)
    {
        staticDepthTexture = nullptr;
        return false;
    }

    staticDepthValid = false;
    return true;
}

void RhiShadowMapPass::UpdateDrawLists(
    const VertexCollector *pStaticCollector,
    const VertexCollector *pDynamicCollector,
    const std::vector<VertexCollector::GeometryDrawInfo> *pInstancedDraws)
{
    const uint64_t currentGen =
        (pStaticCollector != nullptr) ? pStaticCollector->GetNonMovableGeneration() : UINT64_MAX;
    if ((pStaticCollector != cachedStaticCollector) || (currentGen != cachedNonMovableGen))
    {
        nonMovableDraws.clear();
        if (pStaticCollector != nullptr)
        {
            pStaticCollector->GetDrawInfosByFilterMask(
                static_cast<VertexCollectorFilterTypeFlags>(
                    VertexCollectorFilterTypeFlagBits::CF_STATIC_NON_MOVABLE),
                scratchDrawInfos);
            AppendDrawInfos(scratchDrawInfos, nonMovableDraws);
        }
        cachedStaticCollector = pStaticCollector;
        cachedNonMovableGen = currentGen;
        staticDepthValid = false;
    }

    movableStaticDraws.clear();
    if (pStaticCollector != nullptr)
    {
        pStaticCollector->GetDrawInfosByFilterMask(
            static_cast<VertexCollectorFilterTypeFlags>(
                VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE),
            scratchDrawInfos);
        AppendDrawInfos(scratchDrawInfos, movableStaticDraws);
    }

    instancedDraws.clear();
    if (pInstancedDraws != nullptr)
    {
        AppendDrawInfos(*pInstancedDraws, instancedDraws);
    }

    dynamicDraws.clear();
    if (pDynamicCollector != nullptr)
    {
        pDynamicCollector->GetDrawInfosByFilterMask(
            ~static_cast<VertexCollectorFilterTypeFlags>(0), scratchDrawInfos);
        AppendDrawInfos(scratchDrawInfos, dynamicDraws);
    }
}

static void WarnIfMissingShadowBufferFlags(const RhiShadowMapPass::PrintFunction &print,
                                            bool &warnedBufferFlags,
                                            const RhiShadowMapPass::GeometryBuffers &geometryBuffers)
{
    if (warnedBufferFlags)
    {
        return;
    }

    const auto lacksFlag = [](nvrhi::IBuffer *pBuffer, bool isVertex)
    {
        if (pBuffer == nullptr)
        {
            return false;
        }
        const nvrhi::BufferDesc &desc = pBuffer->getDesc();
        return isVertex ? !desc.isVertexBuffer : !desc.isIndexBuffer;
    };
    if (lacksFlag(geometryBuffers.staticVertices, true) ||
        lacksFlag(geometryBuffers.staticIndices, false) ||
        lacksFlag(geometryBuffers.dynamicVertices, true) ||
        lacksFlag(geometryBuffers.dynamicIndices, false))
    {
        warnedBufferFlags = true;
        LogMessage(print, "Warning: RHI: a shadow map geometry buffer lacks the "
                          "isVertexBuffer/isIndexBuffer flag (and the VkBuffer behind it the "
                          "vertex/index usage bits), so the bind breaks the usage VUIDs");
    }
}

bool RhiShadowMapPass::ValidateGeometryBuffers(const GeometryBuffers &geometryBuffers, bool anyStaticDraws)
{
    const bool staticReady = !anyStaticDraws ||
        (geometryBuffers.staticVertices != nullptr && geometryBuffers.staticIndices != nullptr);
    const bool dynamicReady = dynamicDraws.empty() ||
        (geometryBuffers.dynamicVertices != nullptr && geometryBuffers.dynamicIndices != nullptr);

    if (!staticReady || !dynamicReady)
    {
        if (!warnedMissingGeometryBuffers)
        {
            warnedMissingGeometryBuffers = true;
            const char *which = (!staticReady && !dynamicReady) ? "the static and the dynamic"
                              : !staticReady                    ? "the static"
                                                                : "the dynamic";
            LogMessage(print, std::string("Warning: RHI: the shadow map got no geometry buffers for ") +
                               which + " draw list, the shadow map is skipped");
        }
        return false;
    }

    WarnIfMissingShadowBufferFlags(print, warnedBufferFlags, geometryBuffers);
    return true;
}

void RhiShadowMapPass::RenderDirectUncached(nvrhi::ICommandList *pCommandList,
                                            const GeometryBuffers &geometryBuffers)
{
    pCommandList->clearDepthStencilTexture(depthTexture, nvrhi::AllSubresources,
                                           true, DEPTH_CLEAR_VALUE, false, 0);
    RecordDrawList(pCommandList, framebuffer, nonMovableDraws,
                   geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordDrawList(pCommandList, framebuffer, instancedDraws,
                   geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordDrawList(pCommandList, framebuffer, movableStaticDraws,
                   geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordDrawList(pCommandList, framebuffer, dynamicDraws,
                   geometryBuffers.dynamicVertices, geometryBuffers.dynamicIndices);
    depthMatchesStaticOnly = false;
}

static bool AreFloatMatricesEqual(const float a[16], const float b[16])
{
    for (int i = 0; i < 16; ++i)
    {
        if (a[i] != b[i])
        {
            return false;
        }
    }
    return true;
}

template <typename DrawItemT>
static bool AreShadowDrawListsEqual(const std::vector<DrawItemT> &a, const std::vector<DrawItemT> &b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i)
    {
        const bool indicesMatch =
            a[i].baseVertex == b[i].baseVertex &&
            a[i].firstIndex == b[i].firstIndex &&
            a[i].indexCount == b[i].indexCount &&
            a[i].vertexCount == b[i].vertexCount;
        if (!indicesMatch || !AreFloatMatricesEqual(a[i].model, b[i].model))
        {
            return false;
        }
    }
    return true;
}

void RhiShadowMapPass::RenderUsingStaticCache(nvrhi::ICommandList *pCommandList,
                                              const GeometryBuffers &geometryBuffers,
                                              const float viewProjection[16])
{
    const bool instancedSame = AreShadowDrawListsEqual(instancedDraws, cachedInstancedDraws);
    const bool staticCacheHit =
        staticDepthValid &&
        AreFloatMatricesEqual(cachedStaticVP, viewProjection) &&
        cachedStaticVertices == geometryBuffers.staticVertices &&
        cachedStaticIndices == geometryBuffers.staticIndices &&
        instancedSame;

    if (!staticCacheHit)
    {
        pCommandList->clearDepthStencilTexture(staticDepthTexture, nvrhi::AllSubresources,
                                               true, DEPTH_CLEAR_VALUE, false, 0);
        RecordDrawList(pCommandList, staticFramebuffer, nonMovableDraws,
                       geometryBuffers.staticVertices, geometryBuffers.staticIndices);
        RecordDrawList(pCommandList, staticFramebuffer, instancedDraws,
                       geometryBuffers.staticVertices, geometryBuffers.staticIndices);
        pCommandList->setTextureState(staticDepthTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::CopySource);
        pCommandList->commitBarriers();

        memcpy(cachedStaticVP, viewProjection, sizeof(cachedStaticVP));
        cachedStaticVertices = geometryBuffers.staticVertices;
        cachedStaticIndices = geometryBuffers.staticIndices;
        cachedInstancedDraws = instancedDraws;
        staticDepthValid = true;
        depthMatchesStaticOnly = false;
    }

    if (movableStaticDraws.empty() && dynamicDraws.empty())
    {
        if (!depthMatchesStaticOnly)
        {
            pCommandList->copyTexture(depthTexture, nvrhi::TextureSlice(),
                                      staticDepthTexture, nvrhi::TextureSlice());
            depthMatchesStaticOnly = true;
        }
        return;
    }

    pCommandList->copyTexture(depthTexture, nvrhi::TextureSlice(),
                              staticDepthTexture, nvrhi::TextureSlice());
    RecordDrawList(pCommandList, framebuffer, movableStaticDraws,
                   geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordDrawList(pCommandList, framebuffer, dynamicDraws,
                   geometryBuffers.dynamicVertices, geometryBuffers.dynamicIndices);
    depthMatchesStaticOnly = false;
}

bool RhiShadowMapPass::Render(nvrhi::ICommandList *pCommandList,
                              const float sunDirection[3],
                              const float aabbMin[3], const float aabbMax[3],
                              const VertexCollector *pStaticCollector,
                              const VertexCollector *pDynamicCollector,
                              const GeometryBuffers &geometryBuffers,
                              float outViewProjection[16], float *outDepthScale,
                              const std::vector<VertexCollector::GeometryDrawInfo> *pInstancedDraws)
{
    if (sunDirection == nullptr || aabbMin == nullptr || aabbMax == nullptr ||
        outViewProjection == nullptr || outDepthScale == nullptr)
    {
        assert(0);
        return false;
    }

    ComputeViewProjection(sunDirection, aabbMin, aabbMax, outViewProjection, outDepthScale);
    memcpy(lastViewProjection, outViewProjection, sizeof(lastViewProjection));
    lastDepthScale = *outDepthScale;

    UpdateDrawLists(pStaticCollector, pDynamicCollector, pInstancedDraws);

    const bool anyStaticDraws =
        !nonMovableDraws.empty() || !movableStaticDraws.empty() || !instancedDraws.empty();
    if (!anyStaticDraws && dynamicDraws.empty())
    {
        return false;
    }

    if (!created || pCommandList == nullptr)
    {
        LogMessage(print, "Warning: RHI: the shadow map pass is not created, the shadow map is skipped");
        return false;
    }

    if (!ValidateGeometryBuffers(geometryBuffers, anyStaticDraws))
    {
        return false;
    }

    const bool hasCacheableStatic = !nonMovableDraws.empty() || !instancedDraws.empty();
    if (!hasCacheableStatic || !EnsureStaticCacheResources())
    {
        RenderDirectUncached(pCommandList, geometryBuffers);
    }
    else
    {
        RenderUsingStaticCache(pCommandList, geometryBuffers, outViewProjection);
    }

    pCommandList->setTextureState(depthTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource | nvrhi::ResourceStates::DepthRead);
    renderedOnce = true;

    return true;
}

void RhiShadowMapPass::ComputeShadowViewProjection(const float sunDirection[3],
                                                   const float aabbMin[3],
                                                   const float aabbMax[3],
                                                   float outViewProjection[16],
                                                   float *outDepthScale)
{
    if (sunDirection == nullptr || aabbMin == nullptr || aabbMax == nullptr ||
        outViewProjection == nullptr || outDepthScale == nullptr)
    {
        return;
    }

    ComputeViewProjection(sunDirection, aabbMin, aabbMax, outViewProjection, outDepthScale);
}

nvrhi::ITexture *RhiShadowMapPass::GetTexture() const
{
    return depthTexture.Get();
}

nvrhi::ISampler *RhiShadowMapPass::GetSampler() const
{
    return shadowSampler.Get();
}

void RhiShadowMapPass::RecordDrawList(nvrhi::ICommandList *pCommandList,
                                      nvrhi::IFramebuffer *pFramebuffer,
                                      const std::vector<DrawItem> &draws,
                                      nvrhi::IBuffer *pVertexBuffer,
                                      nvrhi::IBuffer *pIndexBuffer)
{
    if (draws.empty())
    {
        return;
    }

    const float mapSize = float(SHADOW_MAP_SIZE);
    const nvrhi::Viewport viewport(0.0f, mapSize, mapSize, 0.0f, 0.0f, 1.0f);
    const nvrhi::Rect scissor(0, int(SHADOW_MAP_SIZE), 0, int(SHADOW_MAP_SIZE));

    nvrhi::GraphicsState state;
    state.pipeline = pipeline;
    state.framebuffer = pFramebuffer;
    state.viewport.addViewport(viewport);
    state.viewport.addScissorRect(scissor);
    // The draws bind the list's buffers at offset 0, the legacy's binding offsets
    // (ShadowMap.cpp:671-676): all of a list's GeometryDrawInfos address that list's own buffers,
    // and their baseVertex/firstIndex are absolute into them.
    state.addVertexBuffer(nvrhi::VertexBufferBinding().setBuffer(pVertexBuffer).setSlot(0).setOffset(0));
    state.setIndexBuffer(nvrhi::IndexBufferBinding()
                             .setBuffer(pIndexBuffer)
                             .setFormat(nvrhi::Format::R32_UINT)
                             .setOffset(0));

    pCommandList->setGraphicsState(state);

    ShadowMapPushConstants push = {};
    memcpy(push.viewProjection, lastViewProjection, sizeof(push.viewProjection));

    for (const DrawItem &draw : draws)
    {
        memcpy(push.model, draw.model, sizeof(push.model));
        pCommandList->setPushConstants(&push, sizeof(push));

        nvrhi::DrawArguments args;
        if (draw.indexCount > 0)
        {
            // NVRHI carries the index count in 'vertexCount' for an indexed draw and maps the count,
            // the first index and the base vertex onto vkCmdDrawIndexed's indexCount, firstIndex and
            // vertexOffset (vulkan-graphics.cpp:689-700), which is the legacy call
            // (ShadowMap.cpp:677).
            args.vertexCount = draw.indexCount;
            args.startIndexLocation = draw.firstIndex;
            args.startVertexLocation = draw.baseVertex;
            pCommandList->drawIndexed(args);
        }
        else
        {
            // The legacy's non-indexed branch (ShadowMap.cpp:681), which draws the geometry's vertex
            // count (indexCount is zero there) starting at its base vertex.
            args.vertexCount = draw.vertexCount;
            args.startVertexLocation = draw.baseVertex;
            pCommandList->draw(args);
        }
    }
}

bool RhiShadowMapPass::LoadShader(const char *pFileName, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, nvrhi::ShaderType::Vertex, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the shadow map shader \"" + path + "\"");
        return false;
    }

    return true;
}
