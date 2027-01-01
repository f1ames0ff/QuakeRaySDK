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

#include <nvrhi/nvrhi.h>

namespace qray::rhi
{

class RhiFrameContext;

class RhiSurfaceStainBinding
{
public:
    bool Create(nvrhi::IDevice *pDevice, RhiFrameContext *pFrames, nvrhi::ShaderType visibility);
    void EnsureFallbackInitialized(nvrhi::ICommandList *pCommandList);
    bool SetResources(nvrhi::IBuffer *pCounters,
                      nvrhi::IBuffer *pHashTable,
                      nvrhi::ITexture *pAlbedo,
                      nvrhi::ITexture *pSurface,
                      nvrhi::ISampler *pSampler,
                      nvrhi::IBuffer *pWaterWetVolumes = nullptr,
                      nvrhi::IBuffer *pTracedDecals = nullptr);

    nvrhi::IBindingLayout *GetLayout() const { return layout.Get(); }
    nvrhi::IBindingSet *GetSet() const { return set.Get(); }

private:
    nvrhi::IDevice *device = nullptr;
    RhiFrameContext *frames = nullptr;
    nvrhi::BindingLayoutHandle layout;
    nvrhi::BindingSetHandle set;

    nvrhi::BufferHandle fallbackCounters;
    nvrhi::BufferHandle fallbackHash;
    nvrhi::TextureHandle fallbackAlbedo;
    nvrhi::TextureHandle fallbackSurface;
    nvrhi::SamplerHandle fallbackSampler;
    nvrhi::BufferHandle fallbackWaterWetVolumes;
    nvrhi::BufferHandle fallbackTracedDecals;

    nvrhi::BufferHandle countersBuffer;
    nvrhi::BufferHandle hashTableBuffer;
    nvrhi::TextureHandle albedoTexture;
    nvrhi::TextureHandle surfaceTexture;
    nvrhi::SamplerHandle sampler;
    nvrhi::BufferHandle waterWetVolumesBuffer;
    nvrhi::BufferHandle tracedDecalsBuffer;
    bool fallbackInitialized = false;
};

} // namespace qray::rhi
