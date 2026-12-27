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

#pragma once

#include "qray/qray.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(_M_X64) || defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define QR_GEOMETRY_BOUNDS_SSE2
#endif

namespace qray
{

inline void AccumulateGeometryBoundsScalar(const QrGeometryUploadInfo &info, bool &initialized,
                                          float minimum[3], float maximum[3])
{
    for (uint32_t i = 0; i < info.vertexCount; ++i)
    {
        const float *source = info.pVertices[i].position;
        float point[3];
        for (int axis = 0; axis < 3; ++axis)
        {
            point[axis] = info.transform.matrix[axis][0] * source[0] +
                          info.transform.matrix[axis][1] * source[1] +
                          info.transform.matrix[axis][2] * source[2] +
                          info.transform.matrix[axis][3];
        }
        if (!std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2]) ||
            std::abs(point[0]) > 2.5e5f || std::abs(point[1]) > 2.5e5f || std::abs(point[2]) > 2.5e5f)
        {
            continue;
        }
        if (!initialized)
        {
            initialized = true;
            std::copy(point, point + 3, minimum);
            std::copy(point, point + 3, maximum);
        }
        else
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                minimum[axis] = std::min(minimum[axis], point[axis]);
                maximum[axis] = std::max(maximum[axis], point[axis]);
            }
        }
    }
}

inline void AccumulateGeometryBounds(const QrGeometryUploadInfo &info, bool &initialized,
                                    float minimum[3], float maximum[3])
{
#if defined(QR_GEOMETRY_BOUNDS_SSE2)
    if (info.vertexCount == 0)
    {
        return;
    }

    const auto &matrix = info.transform.matrix;
    const __m128 column0 = _mm_setr_ps(matrix[0][0], matrix[1][0], matrix[2][0], matrix[0][0]);
    const __m128 column1 = _mm_setr_ps(matrix[0][1], matrix[1][1], matrix[2][1], matrix[0][1]);
    const __m128 column2 = _mm_setr_ps(matrix[0][2], matrix[1][2], matrix[2][2], matrix[0][2]);
    const __m128 translation = _mm_setr_ps(matrix[0][3], matrix[1][3], matrix[2][3], matrix[0][3]);
    const __m128 limit = _mm_set1_ps(2.5e5f);
    const __m128 sign = _mm_set1_ps(-0.0f);
    const __m128i exponentMask = _mm_set1_epi32(0x7f800000);
    __m128 lower = initialized ? _mm_setr_ps(minimum[0], minimum[1], minimum[2], 0.0f) : _mm_setzero_ps();
    __m128 upper = initialized ? _mm_setr_ps(maximum[0], maximum[1], maximum[2], 0.0f) : _mm_setzero_ps();

    for (uint32_t i = 0; i < info.vertexCount; ++i)
    {
        const float *source = info.pVertices[i].position;
        const __m128 point = _mm_add_ps(
            _mm_add_ps(_mm_add_ps(_mm_mul_ps(column0, _mm_set1_ps(source[0])),
                                  _mm_mul_ps(column1, _mm_set1_ps(source[1]))),
                       _mm_mul_ps(column2, _mm_set1_ps(source[2]))),
            translation);
        const __m128i exponent = _mm_and_si128(_mm_castps_si128(point), exponentMask);
        if ((_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(exponent, exponentMask))) & 7) != 0)
        {
            continue;
        }
        if ((_mm_movemask_ps(_mm_cmple_ps(_mm_andnot_ps(sign, point), limit)) & 7) != 7)
        {
            continue;
        }
        if (!initialized)
        {
            initialized = true;
            lower = upper = point;
        }
        else
        {
            const __m128 lowerMask = _mm_cmplt_ps(point, lower);
            const __m128 upperMask = _mm_cmpgt_ps(point, upper);
            lower = _mm_or_ps(_mm_and_ps(lowerMask, point), _mm_andnot_ps(lowerMask, lower));
            upper = _mm_or_ps(_mm_and_ps(upperMask, point), _mm_andnot_ps(upperMask, upper));
        }
    }

    if (initialized)
    {
        minimum[0] = _mm_cvtss_f32(lower);
        minimum[1] = _mm_cvtss_f32(_mm_shuffle_ps(lower, lower, _MM_SHUFFLE(1, 1, 1, 1)));
        minimum[2] = _mm_cvtss_f32(_mm_shuffle_ps(lower, lower, _MM_SHUFFLE(2, 2, 2, 2)));
        maximum[0] = _mm_cvtss_f32(upper);
        maximum[1] = _mm_cvtss_f32(_mm_shuffle_ps(upper, upper, _MM_SHUFFLE(1, 1, 1, 1)));
        maximum[2] = _mm_cvtss_f32(_mm_shuffle_ps(upper, upper, _MM_SHUFFLE(2, 2, 2, 2)));
    }
#else
    AccumulateGeometryBoundsScalar(info, initialized, minimum, maximum);
#endif
}

struct DynamicGeometryBounds
{
    bool  localInitialized = false;
    bool  worldBoundsValid = false;
    float rawMin[3] = {};
    float rawMax[3] = {};
    float centroid[3] = {};
    float worldMin[3] = {};
    float worldMax[3] = {};
};

inline bool TransformLocalAabbCornersToWorld(const QrTransform &transform,
                                             const float rawMin[3],
                                             const float rawMax[3],
                                             float worldMin[3],
                                             float worldMax[3])
{
    constexpr float kLimit = 2.5e5f;
    const auto &m = transform.matrix;
    bool init = false;
    for (uint32_t corner = 0u; corner < 8u; ++corner)
    {
        const float lx = (corner & 1u) ? rawMax[0] : rawMin[0];
        const float ly = (corner & 2u) ? rawMax[1] : rawMin[1];
        const float lz = (corner & 4u) ? rawMax[2] : rawMin[2];
        const float wx = m[0][0] * lx + m[0][1] * ly + m[0][2] * lz + m[0][3];
        const float wy = m[1][0] * lx + m[1][1] * ly + m[1][2] * lz + m[1][3];
        const float wz = m[2][0] * lx + m[2][1] * ly + m[2][2] * lz + m[2][3];
        if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz) ||
            std::abs(wx) > kLimit || std::abs(wy) > kLimit || std::abs(wz) > kLimit)
        {
            return false;
        }
        if (!init)
        {
            init = true;
            worldMin[0] = worldMax[0] = wx;
            worldMin[1] = worldMax[1] = wy;
            worldMin[2] = worldMax[2] = wz;
        }
        else
        {
            worldMin[0] = std::min(worldMin[0], wx);
            worldMin[1] = std::min(worldMin[1], wy);
            worldMin[2] = std::min(worldMin[2], wz);
            worldMax[0] = std::max(worldMax[0], wx);
            worldMax[1] = std::max(worldMax[1], wy);
            worldMax[2] = std::max(worldMax[2], wz);
        }
    }
    return init;
}

inline void FinalizeDynamicGeometryBounds(const QrGeometryUploadInfo &info,
                                          DynamicGeometryBounds &out,
                                          const double sampleSum[3],
                                          uint32_t acceptedSamples)
{
    if (!out.localInitialized)
    {
        return;
    }
    if (acceptedSamples > 0u)
    {
        const double inv = 1.0 / static_cast<double>(acceptedSamples);
        out.centroid[0] = static_cast<float>(sampleSum[0] * inv);
        out.centroid[1] = static_cast<float>(sampleSum[1] * inv);
        out.centroid[2] = static_cast<float>(sampleSum[2] * inv);
    }
    else
    {
        out.centroid[0] = 0.5f * (out.rawMin[0] + out.rawMax[0]);
        out.centroid[1] = 0.5f * (out.rawMin[1] + out.rawMax[1]);
        out.centroid[2] = 0.5f * (out.rawMin[2] + out.rawMax[2]);
    }
    if (TransformLocalAabbCornersToWorld(info.transform, out.rawMin, out.rawMax,
                                         out.worldMin, out.worldMax))
    {
        out.worldBoundsValid = true;
    }
    else
    {
        AccumulateGeometryBounds(info, out.worldBoundsValid, out.worldMin, out.worldMax);
    }
}

inline DynamicGeometryBounds ComputeDynamicGeometryBoundsScalar(const QrGeometryUploadInfo &info)
{
    DynamicGeometryBounds out = {};
    if (info.pVertices == nullptr || info.vertexCount == 0u)
    {
        return out;
    }

    constexpr uint32_t kSampleBudget = 256u;
    const uint32_t step = std::max(1u, (info.vertexCount + kSampleBudget - 1u) / kSampleBudget);
    const uint32_t lastIdx = info.vertexCount - 1u;
    uint64_t nextSample = 0u;
    double sampleSum[3] = { 0.0, 0.0, 0.0 };
    uint32_t acceptedSamples = 0u;

    for (uint32_t i = 0u; i < info.vertexCount; ++i)
    {
        const bool takeSample = (static_cast<uint64_t>(i) == nextSample) || (i == lastIdx);
        if (static_cast<uint64_t>(i) == nextSample)
        {
            nextSample += step;
        }
        const float *p = info.pVertices[i].position;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
        {
            continue;
        }
        if (!out.localInitialized)
        {
            out.localInitialized = true;
            std::copy(p, p + 3, out.rawMin);
            std::copy(p, p + 3, out.rawMax);
        }
        else
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                out.rawMin[axis] = std::min(out.rawMin[axis], p[axis]);
                out.rawMax[axis] = std::max(out.rawMax[axis], p[axis]);
            }
        }
        if (takeSample)
        {
            sampleSum[0] += static_cast<double>(p[0]);
            sampleSum[1] += static_cast<double>(p[1]);
            sampleSum[2] += static_cast<double>(p[2]);
            ++acceptedSamples;
        }
    }

    FinalizeDynamicGeometryBounds(info, out, sampleSum, acceptedSamples);
    return out;
}

inline DynamicGeometryBounds ComputeDynamicGeometryBounds(const QrGeometryUploadInfo &info)
{
#if defined(QR_GEOMETRY_BOUNDS_SSE2)
    DynamicGeometryBounds out = {};
    if (info.pVertices == nullptr || info.vertexCount == 0u)
    {
        return out;
    }

    constexpr uint32_t kSampleBudget = 256u;
    const uint32_t step = std::max(1u, (info.vertexCount + kSampleBudget - 1u) / kSampleBudget);
    const uint32_t lastIdx = info.vertexCount - 1u;
    uint64_t nextSample = 0u;
    double sampleSum[3] = { 0.0, 0.0, 0.0 };
    uint32_t acceptedSamples = 0u;

    const __m128i exponentMask = _mm_set1_epi32(0x7f800000);
    __m128 lower = _mm_setzero_ps();
    __m128 upper = _mm_setzero_ps();

    for (uint32_t i = 0u; i < info.vertexCount; ++i)
    {
        const bool takeSample = (static_cast<uint64_t>(i) == nextSample) || (i == lastIdx);
        if (static_cast<uint64_t>(i) == nextSample)
        {
            nextSample += step;
        }
        const float *p = info.pVertices[i].position;
        const __m128 point = _mm_setr_ps(p[0], p[1], p[2], 0.0f);
        const __m128i exponent = _mm_and_si128(_mm_castps_si128(point), exponentMask);
        if ((_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(exponent, exponentMask))) & 7) != 0)
        {
            continue;
        }
        if (!out.localInitialized)
        {
            out.localInitialized = true;
            lower = upper = point;
        }
        else
        {
            lower = _mm_min_ps(lower, point);
            upper = _mm_max_ps(upper, point);
        }
        if (takeSample)
        {
            sampleSum[0] += static_cast<double>(p[0]);
            sampleSum[1] += static_cast<double>(p[1]);
            sampleSum[2] += static_cast<double>(p[2]);
            ++acceptedSamples;
        }
    }

    if (out.localInitialized)
    {
        out.rawMin[0] = _mm_cvtss_f32(lower);
        out.rawMin[1] = _mm_cvtss_f32(_mm_shuffle_ps(lower, lower, _MM_SHUFFLE(1, 1, 1, 1)));
        out.rawMin[2] = _mm_cvtss_f32(_mm_shuffle_ps(lower, lower, _MM_SHUFFLE(2, 2, 2, 2)));
        out.rawMax[0] = _mm_cvtss_f32(upper);
        out.rawMax[1] = _mm_cvtss_f32(_mm_shuffle_ps(upper, upper, _MM_SHUFFLE(1, 1, 1, 1)));
        out.rawMax[2] = _mm_cvtss_f32(_mm_shuffle_ps(upper, upper, _MM_SHUFFLE(2, 2, 2, 2)));
    }
    FinalizeDynamicGeometryBounds(info, out, sampleSum, acceptedSamples);
    return out;
#else
    return ComputeDynamicGeometryBoundsScalar(info);
#endif
}

}

#if defined(QR_GEOMETRY_BOUNDS_SSE2)
#undef QR_GEOMETRY_BOUNDS_SSE2
#endif
