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

#include "GlobalUniform.h"

#include <cstddef>

#include "Generated/ShaderCommonC.h"

static_assert(offsetof(qray::ShGlobalUniform, lightVolumeParams) == 3392,
              "ShGlobalUniform::lightVolumeParams must stay 16-byte aligned with HLSL cbuffer");
static_assert(offsetof(qray::ShGlobalUniform, transparencyFroxelParams) == 3584,
              "ShGlobalUniform::transparencyFroxelParams must match HLSL cbuffer offset");
static_assert(offsetof(qray::ShGlobalUniform, finalGatherParams) == 3616 &&
              offsetof(qray::ShGlobalUniform, ssdoParams) == 3632 &&
              offsetof(qray::ShGlobalUniform, lightVolumeAtlasParams) == 3648,
              "ShGlobalUniform Wave 2 fields must match HLSL cbuffer offsets");
static_assert(offsetof(qray::ShGlobalUniform, proceduralSkySunDirRadius) == 3664 &&
              offsetof(qray::ShGlobalUniform, proceduralPlanetMeta) == 4096,
              "ShGlobalUniform procedural sky fields must match HLSL cbuffer offsets");
static_assert(offsetof(qray::ShGlobalUniform, sceneFeatureParams) == 4160,
              "ShGlobalUniform::sceneFeatureParams must match HLSL cbuffer offset");
static_assert(sizeof(qray::ShGlobalUniform) == 4176 && (sizeof(qray::ShGlobalUniform) % 16) == 0,
              "ShGlobalUniform size must match HLSL cbuffer layout");

using namespace qray;

GlobalUniform::GlobalUniform(VkDevice _device, std::shared_ptr<MemoryAllocator> &_allocator)
    : uniformData(std::make_shared<ShGlobalUniform>())
    , uniformBuffer(std::make_shared<AutoBuffer>(_device, _allocator))
{
    uniformBuffer->Create(sizeof(ShGlobalUniform),
                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          "Uniform buffer");
}

GlobalUniform::~GlobalUniform()
{
}

ShGlobalUniform *GlobalUniform::GetData()
{
    return uniformData.get();
}

const ShGlobalUniform *GlobalUniform::GetData() const
{
    return uniformData.get();
}

VkBuffer GlobalUniform::GetBuffer() const
{
    return uniformBuffer->GetDeviceLocal();
}
