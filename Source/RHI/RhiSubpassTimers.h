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

#include <atomic>
#include <cstdint>
#include <nvrhi/nvrhi.h>

namespace qray::rhi
{

enum IdTech8SubpassTimer : uint32_t
{
    IDTECH8_TIMER_LIGHT_GRID = 0,
    IDTECH8_TIMER_LV_TRACE,
    IDTECH8_TIMER_LV_SHADE,
    IDTECH8_TIMER_LV_INTEGRATE,
    IDTECH8_TIMER_WRC_WARMUP,
    IDTECH8_TIMER_FINAL_GATHER,
    IDTECH8_TIMER_GI_DENOISE,
    IDTECH8_TIMER_GI_UPSCALE,
    IDTECH8_TIMER_INDSPEC_HIZ,
    IDTECH8_TIMER_INDSPEC_TRACE,
    IDTECH8_TIMER_INDSPEC_UPSCALE,
    IDTECH8_TIMER_SSDO_TRACE,
    IDTECH8_TIMER_SSDO_DENOISE,
    IDTECH8_TIMER_FROXELS,
    IDTECH8_TIMER_COMPOSE_TEMPORAL,
    IDTECH8_TIMER_COMPOSE_ATROUS,
    IDTECH8_TIMER_COMPOSE_OVERLAY,
    IDTECH8_TIMER_COMPOSE_OPTICAL,
    IDTECH8_TIMER_POST_FINISH,
    IDTECH8_TIMER_POST_COPY,
    IDTECH8_TIMER_WATER_CAUSTICS,
    IDTECH8_TIMER_WATER_MURK,
    IDTECH8_TIMER_LIQUID_WAVES,
    IDTECH8_TIMER_COUNT
};

static_assert(IDTECH8_TIMER_COUNT <= 32u, "SubpassTimerSink recordedMask is uint32_t");

struct SubpassTimerSink
{
    const nvrhi::TimerQueryHandle *queries = nullptr;
    std::atomic<uint32_t> *recordedMask = nullptr;
    bool enabled = false;

    void Begin(nvrhi::ICommandList *cmd, IdTech8SubpassTimer pass) const
    {
        if (enabled && cmd != nullptr && queries != nullptr && pass < IDTECH8_TIMER_COUNT &&
            queries[pass] != nullptr)
        {
            cmd->beginTimerQuery(queries[pass].Get());
        }
    }

    void End(nvrhi::ICommandList *cmd, IdTech8SubpassTimer pass) const
    {
        if (enabled && cmd != nullptr && queries != nullptr && recordedMask != nullptr &&
            pass < IDTECH8_TIMER_COUNT && queries[pass] != nullptr)
        {
            cmd->endTimerQuery(queries[pass].Get());
            recordedMask->fetch_or(1u << pass, std::memory_order_relaxed);
        }
    }
};

} // namespace qray::rhi
