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
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "DeferredLightUploads.h"
#include "FlatUidTable.h"
#include "Generated/ShaderCommonC.h"
#include "GeomInfoManager.h"
#include "Matrix.h"
#include "RHI/DynamicDirtyAabb.h"
// Source/RHI/RhiCommandRecorder.cpp is not listed for qray_multithreading_upload_tests in CMakeLists.txt.
#include "RHI/RhiCommandRecorder.cpp"
#include "VertexCollector.h"
#include "VertexCollectorFilterType.h"

namespace
{

using namespace qray;

#define QR_REQUIRE(cond)                                                                      \
    do                                                                                        \
    {                                                                                         \
        if (!(cond))                                                                          \
        {                                                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

class StartGate
{
public:
    explicit StartGate(uint32_t count) : remaining(count) {}

    void ArriveAndWait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (--remaining == 0u)
        {
            ready = true;
            cv.notify_all();
        }
        else
        {
            cv.wait(lock, [this]() { return ready; });
        }
    }

private:
    std::mutex mutex;
    std::condition_variable cv;
    uint32_t remaining = 0;
    bool ready = false;
};

void TestFlatUidTable()
{
    FlatUidTable<1024> table;
    QR_REQUIRE(table.Size() == 0u);
    QR_REQUIRE(table.Generation() == 1u);

    for (uint32_t i = 0; i < 400u; ++i)
    {
        const uint64_t key = 0x100000ull + static_cast<uint64_t>(i) * 17ull;
        bool insertedNew = false;
        QR_REQUIRE(table.TryInsertOrAssign(key, i * 3u, &insertedNew));
        QR_REQUIRE(insertedNew);
    }
    QR_REQUIRE(table.Size() == 400u);

    for (uint32_t i = 0; i < 400u; ++i)
    {
        const uint64_t key = 0x100000ull + static_cast<uint64_t>(i) * 17ull;
        uint32_t value = 0;
        QR_REQUIRE(table.Contains(key));
        QR_REQUIRE(table.Find(key, &value));
        QR_REQUIRE(value == i * 3u);
    }

    bool insertedNew = true;
    QR_REQUIRE(table.TryInsertOrAssign(0x100000ull, 99999u, &insertedNew));
    QR_REQUIRE(!insertedNew);
    uint32_t updatedValue = 0;
    QR_REQUIRE(table.Find(0x100000ull, &updatedValue));
    QR_REQUIRE(updatedValue == 99999u);
    QR_REQUIRE(table.Size() == 400u);

    table.ResetForNextGeneration();
    QR_REQUIRE(table.Size() == 0u);
    QR_REQUIRE(table.Generation() == 2u);
    QR_REQUIRE(!table.Contains(0x100000ull));

    table.ForceGenerationForTest(UINT32_MAX);
    QR_REQUIRE(table.Generation() == UINT32_MAX);
    QR_REQUIRE(table.TryInsertOrAssign(0xDEADBEEFull, 42u, &insertedNew));
    QR_REQUIRE(insertedNew);
    uint32_t rolloverVal = 0;
    QR_REQUIRE(table.Find(0xDEADBEEFull, &rolloverVal));
    QR_REQUIRE(rolloverVal == 42u);

    table.ResetForNextGeneration();
    QR_REQUIRE(table.Generation() == 1u);
    QR_REQUIRE(table.Size() == 0u);
    QR_REQUIRE(!table.Contains(0xDEADBEEFull));
    QR_REQUIRE(!table.Contains(0x100000ull));
    QR_REQUIRE(table.TryInsertOrAssign(0xDEADBEEFull, 77u, &insertedNew));
    QR_REQUIRE(insertedNew);
    QR_REQUIRE(table.Find(0xDEADBEEFull, &rolloverVal));
    QR_REQUIRE(rolloverVal == 77u);
}

void AssertSlotOutOfRangeThrows(DeferredLightUploadQueue &queue, uint32_t badSlot)
{
    bool threw = false;
    try
    {
        queue.BeginSlot(badSlot);
    }
    catch (const QrException &ex)
    {
        threw = (ex.GetErrorCode() == QR_WRONG_ARGUMENT);
    }
    QR_REQUIRE(threw);
}

void DeferSlotLights(DeferredLightUploadQueue &queue, uint32_t slot, uint32_t countPerSlot)
{
    queue.BeginSlot(slot);
    for (uint32_t seq = 0; seq < countPerSlot; ++seq)
    {
        if ((seq & 1u) == 0u)
        {
            QrSphericalLightUploadInfo sph = {};
            sph.uniqueID = (static_cast<uint64_t>(slot) << 32u) | seq;
            sph.color = { { static_cast<float>(slot), static_cast<float>(seq), 1.0f } };
            sph.position = { { 1.0f, 2.0f, static_cast<float>(seq) } };
            sph.radius = 0.5f;
            QR_REQUIRE(queue.TryDefer(slot & 1u, DeferredLightKind::Spherical, &sph, sizeof(sph), 0u));
        }
        else
        {
            QrSpotLightUploadInfo spot = {};
            spot.uniqueID = (static_cast<uint64_t>(slot) << 32u) | seq;
            spot.color = { { static_cast<float>(slot), static_cast<float>(seq), 2.0f } };
            spot.position = { { 3.0f, 4.0f, static_cast<float>(seq) } };
            spot.direction = { { 0.0f, 0.0f, 1.0f } };
            spot.radius = 0.25f;
            spot.angleOuter = 0.5f;
            spot.angleInner = 0.25f;
            QR_REQUIRE(queue.TryDefer(slot & 1u, DeferredLightKind::Spot, &spot, sizeof(spot), 0u));
        }
    }
    queue.EndSlot();
}

void VerifyFlushedDeferredLights(DeferredLightUploadQueue &queue, uint32_t countPerSlot)
{
    int32_t lastSlot = -1;
    std::array<uint32_t, DeferredLightUploadQueue::kSlotCount> nextSeq{};
    uint32_t totalReplayed = 0u;

    queue.Flush([&](const DeferredLightEntry &entry) {
        const uint64_t uid = (entry.kind == DeferredLightKind::Spherical)
            ? entry.payload.sph.uniqueID
            : entry.payload.spot.uniqueID;
        const uint32_t slot = static_cast<uint32_t>(uid >> 32u);
        const uint32_t seq = static_cast<uint32_t>(uid & 0xFFFFFFFFull);
        QR_REQUIRE(slot < DeferredLightUploadQueue::kSlotCount);
        QR_REQUIRE(static_cast<int32_t>(slot) >= lastSlot);
        lastSlot = static_cast<int32_t>(slot);
        QR_REQUIRE(seq == nextSeq[slot]);
        nextSeq[slot]++;
        QR_REQUIRE(entry.frameIndex == (slot & 1u));
        if (entry.kind == DeferredLightKind::Spherical)
        {
            QR_REQUIRE(entry.payload.sph.color.data[0] == static_cast<float>(slot));
            QR_REQUIRE(entry.payload.sph.color.data[1] == static_cast<float>(seq));
        }
        else
        {
            QR_REQUIRE(entry.kind == DeferredLightKind::Spot);
            QR_REQUIRE(entry.payload.spot.color.data[0] == static_cast<float>(slot));
            QR_REQUIRE(entry.payload.spot.color.data[1] == static_cast<float>(seq));
        }
        ++totalReplayed;
    });

    QR_REQUIRE(totalReplayed == DeferredLightUploadQueue::kSlotCount * countPerSlot);
    for (uint32_t slot = 0; slot < DeferredLightUploadQueue::kSlotCount; ++slot)
    {
        QR_REQUIRE(nextSeq[slot] == countPerSlot);
    }
}

void TestDeferredLightUploadQueue()
{
    DeferredLightUploadQueue queue;
    AssertSlotOutOfRangeThrows(queue, QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS);
    AssertSlotOutOfRangeThrows(queue, UINT32_MAX);

    QrSphericalLightUploadInfo dummy = {};
    QR_REQUIRE(!queue.TryDefer(0u, DeferredLightKind::Spherical, &dummy, sizeof(dummy), 0u));

    constexpr uint32_t kThreads = 32u;
    constexpr uint32_t kCountPerSlot = 12u;
    StartGate gate(kThreads);
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (uint32_t t = 0; t < kThreads; ++t)
    {
        workers.emplace_back([&, t]() {
            gate.ArriveAndWait();
            DeferSlotLights(queue, t, kCountPerSlot);
            DeferSlotLights(queue, t + 32u, kCountPerSlot);
        });
    }
    for (auto &w : workers)
    {
        w.join();
    }

    QR_REQUIRE(queue.GetDroppedCount() == 0u);
    VerifyFlushedDeferredLights(queue, kCountPerSlot);

    uint32_t extraFlushed = 0u;
    queue.Flush([&](const DeferredLightEntry &) { ++extraFlushed; });
    QR_REQUIRE(extraFlushed == 0u);

    constexpr uint32_t kOverflowPerSlot = 50u;
    StartGate overflowGate(4u);
    std::vector<std::thread> overflowWorkers;
    for (uint32_t t = 0; t < 4u; ++t)
    {
        overflowWorkers.emplace_back([&, t]() {
            overflowGate.ArriveAndWait();
            DeferSlotLights(queue, t, DeferredLightUploadQueue::kSlotCapacity + kOverflowPerSlot);
        });
    }
    for (auto &w : overflowWorkers)
    {
        w.join();
    }
    QR_REQUIRE(queue.GetDroppedCount() == 4u * kOverflowPerSlot);
    queue.ClearAll();
    QR_REQUIRE(queue.GetDroppedCount() == 0u);
}

struct DynamicEntityPayload
{
    uint64_t uniqueID = 0;
    bool present = false;
    bool useIndices = false;
    bool useUvTransform = false;
    bool isWater = false;
    bool isFirstPerson = false;
    bool isOpaque = true;
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
    QrTransform transform = {};
    std::array<MaterialTextures, 3> materials = {};
    QrGeometryUploadInfo info = {};
    rhi::DynamicDirtyLocalBounds dirtyBounds = {};
};

struct DynamicEntityCheck
{
    bool active = false;
    uint32_t baseVertexIndex = UINT32_MAX;
    uint32_t baseIndexIndex = UINT32_MAX;
    uint32_t vertexCount = 0;
    uint32_t indexCount = UINT32_MAX;
    uint32_t globalGeomIndex = UINT32_MAX;
    float model[16] = {};
};

struct InstancedEntityPayload
{
    uint64_t uniqueID = 0;
    bool present = false;
    ShGeometryInstance instance = {};
};

struct InstancedEntityCheck
{
    bool active = false;
    uint32_t baseVertex = 0;
    uint32_t baseIndex = UINT32_MAX;
    uint32_t vertexCount = 0;
    uint32_t indexCount = UINT32_MAX;
    uint32_t globalGeomIndex = UINT32_MAX;
    float model[16] = {};
};

QrTransform MakeEntityTransform(uint32_t idx, uint32_t frame)
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    t.matrix[0][3] = static_cast<float>(idx) * 0.5f + static_cast<float>(frame) * 1.25f;
    t.matrix[1][3] = static_cast<float>(idx & 7u) * 0.25f - static_cast<float>(frame) * 0.5f;
    t.matrix[2][3] = static_cast<float>(frame) * 0.125f;
    return t;
}

std::array<MaterialTextures, 3> MakeEntityMaterials(uint32_t idx)
{
    std::array<MaterialTextures, 3> mats = {};
    mats[0].indices[0] = 10u + (idx % 200u);
    mats[0].indices[1] = 210u + (idx % 100u);
    mats[0].indices[2] = 310u + (idx % 100u);
    mats[1].indices[0] = 410u + (idx % 50u);
    mats[1].indices[1] = EMPTY_TEXTURE_INDEX;
    mats[2].indices[0] = 510u + (idx % 50u);
    mats[2].indices[1] = EMPTY_TEXTURE_INDEX;
    return mats;
}

void PopulateDynamicPayloadGeometry(
    DynamicEntityPayload &payload,
    uint32_t idx,
    uint32_t frame,
    uint32_t vertCount)
{
    payload.vertices.resize(vertCount);
    for (uint32_t v = 0; v < vertCount; ++v)
    {
        QrVertex &vert = payload.vertices[v];
        vert.position[0] = static_cast<float>(idx) * 0.1f + static_cast<float>(v);
        vert.position[1] = static_cast<float>(v % 3u) + static_cast<float>(frame) * 0.05f;
        vert.position[2] = (v & 1u) ? 0.5f : -0.5f;
        vert.normal[2] = 1.0f;
        vert.texCoord[0] = 0.1f * static_cast<float>(v + 1u);
        vert.texCoord[1] = 0.2f * static_cast<float>(idx % 9u + 1u);
        vert.packedColor = 0xFF000000u | ((idx & 0xFFu) << 8u) | (v & 0xFFu);
    }

    if (payload.useIndices)
    {
        payload.indices.resize(vertCount);
        for (uint32_t i = 0; i < vertCount; ++i)
        {
            payload.indices[i] = vertCount - 1u - i;
        }
    }
}

DynamicEntityPayload BuildDynamicEntityPayload(uint32_t idx, uint32_t frame)
{
    DynamicEntityPayload payload;
    payload.uniqueID = 1000ull + idx;
    const bool evenFrame = (frame % 2u) == 0u;
    if (idx >= 400u && idx < 450u && !evenFrame)
    {
        payload.present = false;
        return payload;
    }

    payload.present = true;
    payload.useIndices = (idx % 2u) == 0u;
    payload.useUvTransform = (idx % 3u) == 0u;
    payload.isWater = (idx % 7u) == 0u;
    payload.isFirstPerson = (idx % 11u) == 0u;
    payload.isOpaque = (idx % 5u) != 0u;

    const uint32_t triCount = (idx >= 450u && !evenFrame) ? 4u : 2u;
    const uint32_t vertCount = triCount * 3u;
    PopulateDynamicPayloadGeometry(payload, idx, frame, vertCount);

    payload.transform = MakeEntityTransform(idx, frame);
    payload.materials = MakeEntityMaterials(idx);

    QrGeometryUploadInfo &info = payload.info;
    info.uniqueID = payload.uniqueID;
    info.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    info.passThroughType = payload.isWater
        ? QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT
        : (payload.isOpaque ? QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE : QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED);
    info.visibilityType = payload.isFirstPerson
        ? QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON
        : QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    info.vertexCount = vertCount;
    info.pVertices = payload.vertices.data();
    info.indexCount = payload.useIndices ? vertCount : 0u;
    info.pIndices = payload.useIndices ? payload.indices.data() : nullptr;
    if (payload.useUvTransform)
    {
        info.flags |= QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT;
        info.texCoordScale[0] = 2.0f;
        info.texCoordScale[1] = -0.5f;
        info.texCoordOffset[0] = 0.25f;
        info.texCoordOffset[1] = 0.75f;
    }
    info.defaultRoughness = 0.4f;
    info.defaultMetallicity = 0.2f;
    info.transform = payload.transform;

    const VertexCollectorFilterTypeFlags flags = VertexCollectorFilterTypeFlags_GetForGeometry(info);
    if (VertexCollector::ShouldTrackLocalBounds(flags))
    {
        payload.dirtyBounds = rhi::ComputeDynamicDirtyLocalBounds(info.pVertices, info.vertexCount);
    }
    return payload;
}

InstancedEntityPayload BuildInstancedEntityPayload(uint32_t idx, uint32_t frame)
{
    InstancedEntityPayload payload;
    payload.uniqueID = 100000ull + idx;
    const bool evenFrame = (frame % 2u) == 0u;
    if (idx >= 400u && idx < 450u && !evenFrame)
    {
        payload.present = false;
        return payload;
    }

    payload.present = true;
    const uint32_t meshVariant = (idx >= 450u && !evenFrame) ? (idx + 17u) : idx;
    ShGeometryInstance &src = payload.instance;
    src.baseVertexIndex = ((meshVariant % 64u) + 1u) * 9u;
    src.baseIndexIndex = (idx % 2u == 0u) ? ((meshVariant % 64u) + 1u) * 12u : UINT32_MAX;
    src.vertexCount = ((meshVariant % 5u) + 1u) * 3u;
    src.indexCount = (src.baseIndexIndex != UINT32_MAX) ? src.vertexCount : UINT32_MAX;
    src.defaultRoughness = 0.5f;
    src.materials0A = 700u + (idx % 30u);
    Matrix::ToMat4Transposed(src.model, MakeEntityTransform(idx + 500u, frame));
    return payload;
}

bool FloatNear(float a, float b)
{
    return std::fabs(a - b) <= 1.0e-5f;
}

bool FloatArrayNear(const float *a, const float *b, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        if (!FloatNear(a[i], b[i]))
        {
            return false;
        }
    }
    return true;
}

bool VkTransformNear(const VkTransformMatrixKHR &actual, const QrTransform &expected)
{
    for (uint32_t r = 0; r < 3u; ++r)
    {
        for (uint32_t c = 0; c < 4u; ++c)
        {
            if (!FloatNear(actual.matrix[r][c], expected.matrix[r][c]))
            {
                return false;
            }
        }
    }
    return true;
}

struct FrameVerifyInfo
{
    uint32_t frameIndex = 0;
    uint32_t frame = 0;
};

void VerifyDynamicEntityVertices(
    const ShVertex *verts,
    const DynamicEntityPayload &p,
    const DynamicGeometryReservation &r)
{
    for (uint32_t v = 0; v < p.info.vertexCount; ++v)
    {
        const ShVertex &actual = verts[r.baseVertexIndex + v];
        const QrVertex &expected = p.vertices[v];
        QR_REQUIRE(FloatNear(actual.posX, expected.position[0]));
        QR_REQUIRE(FloatNear(actual.posY, expected.position[1]));
        QR_REQUIRE(FloatNear(actual.posZ, expected.position[2]));
        QR_REQUIRE(actual.packedColor == expected.packedColor);
        float unpackedN[3] = {};
        UnpackOctNormalSnorm16(actual.packedNormal, unpackedN);
        const float nLen = std::sqrt(expected.normal[0] * expected.normal[0] +
                                     expected.normal[1] * expected.normal[1] +
                                     expected.normal[2] * expected.normal[2]);
        if (nLen > 1.0e-6f)
        {
            const float dot = (unpackedN[0] * expected.normal[0] +
                               unpackedN[1] * expected.normal[1] +
                               unpackedN[2] * expected.normal[2]) / nLen;
            QR_REQUIRE(dot > 0.9999f);
        }
        const float expU = p.useUvTransform
            ? expected.texCoord[0] * p.info.texCoordScale[0] + p.info.texCoordOffset[0]
            : expected.texCoord[0];
        const float expV = p.useUvTransform
            ? expected.texCoord[1] * p.info.texCoordScale[1] + p.info.texCoordOffset[1]
            : expected.texCoord[1];
        QR_REQUIRE(FloatNear(actual.texCoordU, expU));
        QR_REQUIRE(FloatNear(actual.texCoordV, expV));
    }
}

void VerifyDynamicFrameResults(
    const VertexCollector &collector,
    const GeomInfoManager &geomInfoMgr,
    const FrameVerifyInfo &verify,
    const std::vector<DynamicEntityPayload> &payloads,
    const std::vector<DynamicGeometryReservation> &reservations,
    const std::vector<DynamicEntityCheck> &prevChecks,
    std::vector<DynamicEntityCheck> &curChecks)
{
    const ShVertex *verts = collector.GetStagingVertexData();
    const VkTransformMatrixKHR *transforms = collector.GetTransformsStaging();
    const ShGeometryInstance *stagingGeoms =
        const_cast<GeomInfoManager &>(geomInfoMgr).GetStagingData(verify.frameIndex);
    const int32_t *matchPrev = geomInfoMgr.GetMatchPrevData();

    std::vector<std::pair<uint32_t, uint32_t>> vertRanges;
    for (uint32_t idx = 0; idx < payloads.size(); ++idx)
    {
        if (!payloads[idx].present)
        {
            if (verify.frame > 0u && prevChecks[idx].active)
            {
                QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == -1);
            }
            curChecks[idx] = {};
            continue;
        }

        const DynamicEntityPayload &p = payloads[idx];
        const DynamicGeometryReservation &r = reservations[idx];
        vertRanges.emplace_back(r.baseVertexIndex, r.baseVertexIndex + r.vertexCount);

        VerifyDynamicEntityVertices(verts, p, r);
        QR_REQUIRE(VkTransformNear(transforms[r.transformIndex], p.transform));

        const rhi::DynamicDirtyLocalBounds *foundBounds =
            collector.FindLocalBounds(r.baseVertexIndex, r.vertexCount);
        if (p.isFirstPerson)
        {
            QR_REQUIRE(foundBounds == nullptr);
        }
        else
        {
            QR_REQUIRE(foundBounds != nullptr && foundBounds->valid);
            QR_REQUIRE(FloatNear(foundBounds->min[0], p.dirtyBounds.min[0]));
            QR_REQUIRE(FloatNear(foundBounds->max[2], p.dirtyBounds.max[2]));
        }

        const ShGeometryInstance &gi = stagingGeoms[r.globalGeomIndex];
        QR_REQUIRE(gi.baseVertexIndex == r.baseVertexIndex);
        QR_REQUIRE(gi.baseIndexIndex == r.baseIndexIndex);
        QR_REQUIRE(gi.vertexCount == r.vertexCount);
        QR_REQUIRE(gi.materials0A == p.materials[0].indices[0]);

        float expectedModel[16] = {};
        Matrix::ToMat4Transposed(expectedModel, p.transform);
        QR_REQUIRE(FloatArrayNear(gi.model, expectedModel, 16));

        if (verify.frame > 0u && prevChecks[idx].active &&
            prevChecks[idx].vertexCount == r.vertexCount &&
            prevChecks[idx].indexCount == r.indexCount)
        {
            QR_REQUIRE(gi.prevBaseVertexIndex == prevChecks[idx].baseVertexIndex);
            QR_REQUIRE(gi.prevBaseIndexIndex == prevChecks[idx].baseIndexIndex);
            QR_REQUIRE(FloatArrayNear(gi.prevModel, prevChecks[idx].model, 16));
            QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == static_cast<int32_t>(r.globalGeomIndex));
        }
        else
        {
            QR_REQUIRE(gi.prevBaseVertexIndex == UINT32_MAX);
            if (verify.frame > 0u && prevChecks[idx].active)
            {
                QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == -1);
            }
        }

        curChecks[idx].active = true;
        curChecks[idx].baseVertexIndex = r.baseVertexIndex;
        curChecks[idx].baseIndexIndex = r.baseIndexIndex;
        curChecks[idx].vertexCount = r.vertexCount;
        curChecks[idx].indexCount = r.indexCount;
        curChecks[idx].globalGeomIndex = r.globalGeomIndex;
        std::memcpy(curChecks[idx].model, expectedModel, sizeof(expectedModel));
    }

    std::sort(vertRanges.begin(), vertRanges.end());
    for (size_t i = 1; i < vertRanges.size(); ++i)
    {
        QR_REQUIRE(vertRanges[i - 1u].second <= vertRanges[i].first);
    }
}

void VerifyInstancedFrameResults(
    const GeomInfoManager &geomInfoMgr,
    const FrameVerifyInfo &verify,
    const std::vector<InstancedEntityPayload> &payloads,
    const std::vector<uint32_t> &slotIndices,
    const std::vector<InstancedEntityCheck> &prevChecks,
    std::vector<InstancedEntityCheck> &curChecks)
{
    const ShGeometryInstance *stagingGeoms =
        const_cast<GeomInfoManager &>(geomInfoMgr).GetStagingData(verify.frameIndex);
    const int32_t *matchPrev = geomInfoMgr.GetMatchPrevData();

    for (uint32_t idx = 0; idx < payloads.size(); ++idx)
    {
        if (!payloads[idx].present)
        {
            if (verify.frame > 0u && prevChecks[idx].active)
            {
                QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == -1);
            }
            curChecks[idx] = {};
            continue;
        }

        const uint32_t globalIdx = INSTANCED_GEOM_OFFSET + slotIndices[idx];
        const ShGeometryInstance &gi = stagingGeoms[globalIdx];
        const ShGeometryInstance &exp = payloads[idx].instance;
        QR_REQUIRE(gi.baseVertexIndex == exp.baseVertexIndex);
        QR_REQUIRE(gi.baseIndexIndex == exp.baseIndexIndex);
        QR_REQUIRE(gi.materials0A == exp.materials0A);

        if (verify.frame > 0u && prevChecks[idx].active &&
            prevChecks[idx].baseVertex == exp.baseVertexIndex &&
            prevChecks[idx].baseIndex == exp.baseIndexIndex &&
            prevChecks[idx].vertexCount == exp.vertexCount &&
            prevChecks[idx].indexCount == exp.indexCount)
        {
            QR_REQUIRE(gi.prevBaseVertexIndex == prevChecks[idx].baseVertex);
            QR_REQUIRE(FloatArrayNear(gi.prevModel, prevChecks[idx].model, 16));
            QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == static_cast<int32_t>(globalIdx));
        }
        else
        {
            QR_REQUIRE(gi.prevBaseVertexIndex == UINT32_MAX);
            if (verify.frame > 0u && prevChecks[idx].active)
            {
                QR_REQUIRE(matchPrev[prevChecks[idx].globalGeomIndex] == -1);
            }
        }

        curChecks[idx].active = true;
        curChecks[idx].baseVertex = exp.baseVertexIndex;
        curChecks[idx].baseIndex = exp.baseIndexIndex;
        curChecks[idx].vertexCount = exp.vertexCount;
        curChecks[idx].indexCount = exp.indexCount;
        curChecks[idx].globalGeomIndex = globalIdx;
        std::memcpy(curChecks[idx].model, exp.model, sizeof(exp.model));
    }
}

struct StressReserveState
{
    uint32_t frameIndex = 0;
    std::mutex mutex;
    FlatUidTable<32768> frameUidTable;
    uint32_t nextInstancedSlot = 0;
};

void ProcessDynamicStressJob(
    VertexCollector &collector,
    StressReserveState &reserveState,
    const DynamicEntityPayload &payload,
    DynamicGeometryReservation &outReservation)
{
    if (!payload.present)
    {
        return;
    }

    DynamicGeometryReservation res = {};
    {
        std::lock_guard<std::mutex> lock(reserveState.mutex);
        QR_REQUIRE(!reserveState.frameUidTable.Contains(payload.uniqueID));
        const rhi::DynamicDirtyLocalBounds *pBounds =
            payload.dirtyBounds.valid ? &payload.dirtyBounds : nullptr;
        QR_REQUIRE(collector.TryReserveDynamicGeometry(
            reserveState.frameIndex, payload.info, pBounds, res));
        bool insertedNew = false;
        QR_REQUIRE(reserveState.frameUidTable.TryInsertOrAssign(
            payload.uniqueID, res.simpleIndex, &insertedNew));
        QR_REQUIRE(insertedNew);
    }

    outReservation = res;
    collector.PopulateDynamicGeometry(
        reserveState.frameIndex, payload.info, payload.materials, res, false);
}

void ProcessInstancedStressJob(
    GeomInfoManager &geomInfoMgr,
    StressReserveState &reserveState,
    const InstancedEntityPayload &payload,
    uint32_t &outSlot)
{
    if (!payload.present)
    {
        return;
    }

    uint32_t slot = UINT32_MAX;
    {
        std::lock_guard<std::mutex> lock(reserveState.mutex);
        QR_REQUIRE(!reserveState.frameUidTable.Contains(payload.uniqueID));
        slot = reserveState.nextInstancedSlot++;
        QR_REQUIRE(geomInfoMgr.TryReserveInstancedGeomInfo(
            reserveState.frameIndex, payload.uniqueID, slot));
        bool insertedNew = false;
        QR_REQUIRE(reserveState.frameUidTable.TryInsertOrAssign(
            payload.uniqueID, UINT32_MAX, &insertedNew));
        QR_REQUIRE(insertedNew);
    }

    outSlot = slot;
    ShGeometryInstance copy = payload.instance;
    geomInfoMgr.PopulateInstancedGeomInfo(reserveState.frameIndex, payload.uniqueID, slot, copy);
}

void RunPingPongUploadStress(uint32_t numThreads)
{
    constexpr uint32_t kDynamicCount = 512u;
    constexpr uint32_t kInstancedCount = 512u;
    constexpr uint32_t kFrameCount = 6u;

    auto geomInfoMgr = std::make_shared<GeomInfoManager>(HostMemoryTestTag{});
    const VertexCollectorFilterTypeFlags dynFlags =
        VertexCollectorFilterTypeFlagBits::CF_DYNAMIC |
        VertexCollectorFilterTypeFlagBits::MASK_PASS_THROUGH_GROUP |
        VertexCollectorFilterTypeFlagBits::MASK_PRIMARY_VISIBILITY_GROUP;

    std::array<std::unique_ptr<VertexCollector>, MAX_FRAMES_IN_FLIGHT> collectors = {
        std::make_unique<VertexCollector>(HostMemoryTestTag{}, dynFlags, geomInfoMgr, 131072u, 131072u),
        std::make_unique<VertexCollector>(HostMemoryTestTag{}, dynFlags, geomInfoMgr, 131072u, 131072u)
    };
    StressReserveState reserveState;

    std::vector<DynamicEntityCheck> prevDynChecks(kDynamicCount), curDynChecks(kDynamicCount);
    std::vector<InstancedEntityCheck> prevInstChecks(kInstancedCount), curInstChecks(kInstancedCount);

    for (uint32_t frame = 0; frame < kFrameCount; ++frame)
    {
        const uint32_t frameIndex = frame & 1u;
        reserveState.frameIndex = frameIndex;
        reserveState.nextInstancedSlot = 0u;
        reserveState.frameUidTable.ResetForNextGeneration();
        geomInfoMgr->PrepareForFrame(frameIndex);
        collectors[frameIndex]->Reset();
        collectors[frameIndex]->BeginCollecting(false);

        std::vector<DynamicEntityPayload> dynPayloads(kDynamicCount);
        std::vector<DynamicGeometryReservation> dynReservations(kDynamicCount);
        std::vector<InstancedEntityPayload> instPayloads(kInstancedCount);
        std::vector<uint32_t> instSlots(kInstancedCount, UINT32_MAX);

        for (uint32_t i = 0; i < kDynamicCount; ++i)
        {
            dynPayloads[i] = BuildDynamicEntityPayload(i, frame);
        }
        for (uint32_t i = 0; i < kInstancedCount; ++i)
        {
            instPayloads[i] = BuildInstancedEntityPayload(i, frame);
        }

        std::atomic<uint32_t> cursor{ 0u };
        const uint32_t totalJobs = kDynamicCount + kInstancedCount;

        StartGate gate(numThreads);
        std::vector<std::thread> workers;
        workers.reserve(numThreads);
        for (uint32_t t = 0; t < numThreads; ++t)
        {
            workers.emplace_back([&]() {
                gate.ArriveAndWait();
                while (true)
                {
                    const uint32_t job = cursor.fetch_add(1u, std::memory_order_relaxed);
                    if (job >= totalJobs)
                    {
                        break;
                    }
                    if (job < kDynamicCount)
                    {
                        ProcessDynamicStressJob(
                            *collectors[frameIndex], reserveState, dynPayloads[job], dynReservations[job]);
                    }
                    else
                    {
                        const uint32_t instIdx = job - kDynamicCount;
                        ProcessInstancedStressJob(
                            *geomInfoMgr, reserveState, instPayloads[instIdx], instSlots[instIdx]);
                    }
                }
            });
        }

        for (auto &w : workers)
        {
            w.join();
        }

        const FrameVerifyInfo verify{ frameIndex, frame };
        VerifyDynamicFrameResults(
            *collectors[frameIndex], *geomInfoMgr, verify,
            dynPayloads, dynReservations, prevDynChecks, curDynChecks);
        VerifyInstancedFrameResults(
            *geomInfoMgr, verify,
            instPayloads, instSlots, prevInstChecks, curInstChecks);

        prevDynChecks.swap(curDynChecks);
        prevInstChecks.swap(curInstChecks);
    }
}

void TestMultithreadedDynamicAndInstancedUploads()
{
    VertexCollectorFilterTypeFlags_Init();
    for (uint32_t threads : { 1u, 4u, 16u, 32u })
    {
        RunPingPongUploadStress(threads);
    }
}

void TestShadowFilterMaskExcludesRefractAndFirstPerson()
{
    VertexCollectorFilterTypeFlags_Init();

    const auto makeFilter = [](QrGeometryPassThroughType passThrough, QrGeometryPrimaryVisibilityType vis) {
        QrGeometryUploadInfo info = {};
        info.geomType = QR_GEOMETRY_TYPE_STATIC;
        info.passThroughType = passThrough;
        info.visibilityType = vis;
        return VertexCollectorFilterTypeFlags_GetForGeometry(info);
    };

    // Opaque walls, lava (OPAQUE), cutouts, WORLD_1, and viewer-shadow first-person meshes cast sun shadows.
    QR_REQUIRE(VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0)));
    QR_REQUIRE(VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0)));
    QR_REQUIRE(VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_1)));
    QR_REQUIRE(VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER)));

    // Water, acid/slime, glass, WORLD_2 (sky), and first-person weapons must not occlude underwater sun rays.
    QR_REQUIRE(!VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0)));
    QR_REQUIRE(!VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0)));
    QR_REQUIRE(!VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0)));
    QR_REQUIRE(!VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2)));
    QR_REQUIRE(!VertexCollector::ShouldCastSunShadow(
        makeFilter(QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON)));
}

void TestRayOnlyEmissionFlagStripping()
{
    VertexCollectorFilterTypeFlags_Init();

    const auto buildWith = [](float defaultEmission, bool matHasEmissive) -> uint32_t {
        QrGeometryUploadInfo info = {};
        info.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
        info.geomType = QR_GEOMETRY_TYPE_STATIC;
        info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        info.defaultEmission = defaultEmission;
        const VertexCollectorFilterTypeFlags filter = VertexCollectorFilterTypeFlags_GetForGeometry(info);
        std::array<MaterialTextures, 3> mats = {};
        mats[0].indices[0] = 1u;
        mats[0].indices[1] = 2u;
        mats[0].indices[2] = EMPTY_TEXTURE_INDEX;
        mats[0].hasEmissive = matHasEmissive;
        const ShGeometryInstance inst =
            VertexCollector::BuildGeometryInstance(info, filter, mats, 0u, 0u, 3u, 3u);
        return inst.flags;
    };

    const uint32_t bit = uint32_t(GEOM_INST_FLAG_EMISSION_RAY_ONLY);
    QR_REQUIRE((buildWith(0.0f, false) & bit) == 0u);
    QR_REQUIRE((buildWith(1.0f, false) & bit) != 0u);
    QR_REQUIRE((buildWith(0.0f, true) & bit) != 0u);
    QR_REQUIRE((buildWith(2.5f, true) & bit) != 0u);
}

void VerifyReentrantDispatchLane(rhi::RhiCommandRecorder &recorder,
                                 std::array<std::atomic<uint32_t>, 64> &hits,
                                 std::atomic<bool> &ranInline,
                                 std::atomic<uint64_t> &sumOut)
{
    const std::thread::id outerTid = std::this_thread::get_id();
    uint64_t localSum = 0u;
    recorder.ParallelFor(64u, 4u, [&](uint32_t begin, uint32_t end) {
        if (std::this_thread::get_id() != outerTid)
        {
            ranInline.store(false, std::memory_order_relaxed);
        }
        for (uint32_t i = begin; i < end; ++i)
        {
            hits[i].fetch_add(1u, std::memory_order_relaxed);
            localSum += i;
        }
    });
    sumOut.store(localSum, std::memory_order_relaxed);
}

void TestCommandRecorderReentrantParallelFor()
{
    rhi::RhiCommandRecorder recorder(4u);
    recorder.SetEnabled(true);
    QR_REQUIRE(recorder.GetWorkerCount() >= 1u);

    uint32_t emptyCalls = 0u;
    recorder.ParallelFor(0u, 1u, [&](uint32_t, uint32_t) { ++emptyCalls; });
    QR_REQUIRE(emptyCalls == 0u);

    uint32_t singleCalls = 0u;
    recorder.ParallelFor(1u, 1u, [&](uint32_t b, uint32_t e) {
        QR_REQUIRE(b == 0u && e == 1u);
        ++singleCalls;
    });
    QR_REQUIRE(singleCalls == 1u);

    constexpr uint32_t kLanes = 4u;
    std::array<std::array<std::atomic<uint32_t>, 64>, kLanes> laneHits = {};
    std::array<std::atomic<uint64_t>, kLanes> laneSums = {};
    std::atomic<bool> allInline{ true };

    auto runLane0 = [&]() { VerifyReentrantDispatchLane(recorder, laneHits[0], allInline, laneSums[0]); };
    auto runLane1 = [&]() { VerifyReentrantDispatchLane(recorder, laneHits[1], allInline, laneSums[1]); };
    auto runLane2 = [&]() { VerifyReentrantDispatchLane(recorder, laneHits[2], allInline, laneSums[2]); };
    auto runLane3 = [&]() { VerifyReentrantDispatchLane(recorder, laneHits[3], allInline, laneSums[3]); };
    const std::array<rhi::RhiCommandRecorder::Task, kLanes> tasks = {
        rhi::RhiCommandRecorder::MakeTask(runLane0),
        rhi::RhiCommandRecorder::MakeTask(runLane1),
        rhi::RhiCommandRecorder::MakeTask(runLane2),
        rhi::RhiCommandRecorder::MakeTask(runLane3),
    };
    recorder.Dispatch(tasks.data(), kLanes);

    QR_REQUIRE(allInline.load(std::memory_order_relaxed));
    constexpr uint64_t kExpectedLaneSum = 63u * 64u / 2u;
    for (uint32_t lane = 0u; lane < kLanes; ++lane)
    {
        QR_REQUIRE(laneSums[lane].load(std::memory_order_relaxed) == kExpectedLaneSum);
        for (uint32_t i = 0u; i < 64u; ++i)
        {
            QR_REQUIRE(laneHits[lane][i].load(std::memory_order_relaxed) == 1u);
        }
    }

    constexpr uint32_t kOuter = 32u;
    constexpr uint32_t kInner = 16u;
    std::array<std::atomic<uint32_t>, kOuter * kInner> gridHits{};
    std::atomic<uint64_t> nestedSum{ 0u };
    recorder.ParallelFor(kOuter, 1u, [&](uint32_t ob, uint32_t oe) {
        const std::thread::id outerTid = std::this_thread::get_id();
        for (uint32_t o = ob; o < oe; ++o)
        {
            recorder.ParallelFor(kInner, 1u, [&](uint32_t ib, uint32_t ie) {
                if (std::this_thread::get_id() != outerTid)
                {
                    allInline.store(false, std::memory_order_relaxed);
                }
                for (uint32_t i = ib; i < ie; ++i)
                {
                    gridHits[o * kInner + i].fetch_add(1u, std::memory_order_relaxed);
                    nestedSum.fetch_add(o * kInner + i, std::memory_order_relaxed);
                }
            });
        }
    });
    QR_REQUIRE(allInline.load(std::memory_order_relaxed));
    constexpr uint64_t kTotalCells = kOuter * kInner;
    QR_REQUIRE(nestedSum.load(std::memory_order_relaxed) == kTotalCells * (kTotalCells - 1u) / 2u);
    for (uint32_t c = 0u; c < kTotalCells; ++c)
    {
        QR_REQUIRE(gridHits[c].load(std::memory_order_relaxed) == 1u);
    }

    // Confirm subsequent wave executes normally after nested dispatch releases guard.
    std::atomic<uint64_t> followUpSum{ 0u };
    recorder.ParallelFor(128u, 1u, [&](uint32_t b, uint32_t e) {
        uint64_t local = 0u;
        for (uint32_t i = b; i < e; ++i)
        {
            local += i;
        }
        followUpSum.fetch_add(local, std::memory_order_relaxed);
    });
    QR_REQUIRE(followUpSum.load(std::memory_order_relaxed) == 127u * 128u / 2u);
}

struct DynamicGeomWorkerCtx
{
    GeomInfoManager &geomInfoMgr;
    uint32_t frameIndex = 0u;
    std::mutex &reserveMutex;
    std::atomic<uint32_t> &cursor;
    std::vector<DynamicGeometryReservation> &reservations;
    uint32_t count = 0u;
    VertexCollectorFilterTypeFlags flags = 0u;
};

void RunDynamicGeomInfoWorker(DynamicGeomWorkerCtx &ctx)
{
    while (true)
    {
        const uint32_t idx = ctx.cursor.fetch_add(1u, std::memory_order_relaxed);
        if (idx >= ctx.count)
        {
            break;
        }
        const uint64_t uid = 0x500000ull + idx;
        DynamicGeometryReservation res = {};
        {
            std::lock_guard<std::mutex> lock(ctx.reserveMutex);
            QR_REQUIRE(ctx.geomInfoMgr.TryReserveDynamicGeomInfo(
                ctx.frameIndex, uid, idx, ctx.flags, res));
        }
        ctx.reservations[idx] = res;

        ShGeometryInstance src = {};
        src.baseVertexIndex = (idx + 1u) * 3u;
        src.baseIndexIndex = (idx + 1u) * 6u;
        src.vertexCount = 3u;
        src.indexCount = 3u;
        src.materials0A = 100u + idx;
        src.model[0] = 1.0f;
        src.model[5] = 1.0f;
        src.model[10] = 1.0f;
        src.model[12] = static_cast<float>(idx) + static_cast<float>(ctx.frameIndex) * 10.0f;
        src.model[15] = 1.0f;
        ctx.geomInfoMgr.PopulateDynamicGeomInfo(ctx.frameIndex, uid, res, src);
    }
}

void VerifyDynamicGeomInfoDisjoint(GeomInfoManager &geomInfoMgr,
                                   uint32_t frameIndex,
                                   const std::vector<DynamicGeometryReservation> &reservations,
                                   const std::vector<uint32_t> &prevGlobals)
{
    const ShGeometryInstance *staging = geomInfoMgr.GetStagingData(frameIndex);
    const int32_t *matchPrev = geomInfoMgr.GetMatchPrevData();
    const uint32_t count = static_cast<uint32_t>(reservations.size());

    std::vector<uint32_t> simpleIds;
    std::vector<uint32_t> globalIds;
    std::vector<uint32_t> frameSlots;
    simpleIds.reserve(count);
    globalIds.reserve(count);
    frameSlots.reserve(count);

    for (uint32_t i = 0u; i < count; ++i)
    {
        const DynamicGeometryReservation &r = reservations[i];
        simpleIds.push_back(r.simpleIndex);
        globalIds.push_back(r.globalGeomIndex);
        frameSlots.push_back(r.frameInfoSlot);

        const ShGeometryInstance &gi = staging[r.globalGeomIndex];
        QR_REQUIRE(gi.baseVertexIndex == (i + 1u) * 3u);
        QR_REQUIRE(gi.baseIndexIndex == (i + 1u) * 6u);
        QR_REQUIRE(gi.materials0A == 100u + i);
        QR_REQUIRE(FloatNear(gi.model[12], static_cast<float>(i) + static_cast<float>(frameIndex) * 10.0f));
        if (frameIndex == 1u)
        {
            QR_REQUIRE(gi.prevBaseVertexIndex == (i + 1u) * 3u);
            QR_REQUIRE(FloatNear(gi.prevModel[12], static_cast<float>(i)));
            QR_REQUIRE(matchPrev[prevGlobals[i]] == static_cast<int32_t>(r.globalGeomIndex));
        }
    }

    std::sort(simpleIds.begin(), simpleIds.end());
    std::sort(globalIds.begin(), globalIds.end());
    std::sort(frameSlots.begin(), frameSlots.end());
    for (uint32_t i = 1u; i < count; ++i)
    {
        QR_REQUIRE(simpleIds[i - 1u] < simpleIds[i]);
        QR_REQUIRE(globalIds[i - 1u] < globalIds[i]);
        QR_REQUIRE(frameSlots[i - 1u] < frameSlots[i]);
    }
}

void TestConcurrentDynamicGeomInfoReserveAndPopulate()
{
    VertexCollectorFilterTypeFlags_Init();
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kCount = 512u;

    GeomInfoManager geomInfoMgr(HostMemoryTestTag{});
    QR_REQUIRE(!geomInfoMgr.CanReserveDynamicGeomInfo(MAX_FRAMES_IN_FLIGHT));

    const VertexCollectorFilterTypeFlags dynFlags =
        VertexCollectorFilterTypeFlagBits::CF_DYNAMIC |
        VertexCollectorFilterTypeFlagBits::PT_OPAQUE |
        VertexCollectorFilterTypeFlagBits::PV_WORLD_0;
    const VertexCollectorFilterTypeFlags staticFlags =
        VertexCollectorFilterTypeFlagBits::CF_STATIC_NON_MOVABLE |
        VertexCollectorFilterTypeFlagBits::PT_OPAQUE |
        VertexCollectorFilterTypeFlagBits::PV_WORLD_0;

    DynamicGeometryReservation rejected = {};
    QR_REQUIRE(!geomInfoMgr.TryReserveDynamicGeomInfo(0u, 999999ull, 0u, staticFlags, rejected));

    std::vector<uint32_t> prevGlobals(kCount, UINT32_MAX);
    for (uint32_t frameIndex = 0u; frameIndex < MAX_FRAMES_IN_FLIGHT; ++frameIndex)
    {
        geomInfoMgr.PrepareForFrame(frameIndex);
        std::vector<DynamicGeometryReservation> reservations(kCount);
        std::mutex reserveMutex;
        std::atomic<uint32_t> cursor{ 0u };
        StartGate gate(kThreads);
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        DynamicGeomWorkerCtx workerCtx{
            geomInfoMgr, frameIndex, reserveMutex, cursor, reservations, kCount, dynFlags,
        };
        for (uint32_t t = 0u; t < kThreads; ++t)
        {
            workers.emplace_back([&]() {
                gate.ArriveAndWait();
                RunDynamicGeomInfoWorker(workerCtx);
            });
        }
        for (std::thread &w : workers)
        {
            w.join();
        }
        QR_REQUIRE(geomInfoMgr.GetDynamicCount() == kCount);
        VerifyDynamicGeomInfoDisjoint(geomInfoMgr, frameIndex, reservations, prevGlobals);
        for (uint32_t i = 0u; i < kCount; ++i)
        {
            prevGlobals[i] = reservations[i].globalGeomIndex;
        }
    }
}

} // namespace

int main()
{
    TestFlatUidTable();
    TestDeferredLightUploadQueue();
    TestCommandRecorderReentrantParallelFor();
    TestConcurrentDynamicGeomInfoReserveAndPopulate();
    TestMultithreadedDynamicAndInstancedUploads();
    TestShadowFilterMaskExcludesRefractAndFirstPerson();
    TestRayOnlyEmissionFlagStripping();
    std::printf("MultithreadingUploadTests PASSED\n");
    return 0;
}
