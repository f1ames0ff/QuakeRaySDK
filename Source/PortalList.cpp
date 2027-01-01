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

#include "PortalList.h"

#include "QrException.h"

#include "Generated/ShaderCommonC.h"

static_assert(sizeof(qray::ShPortalInstance) % 16 == 0);
static_assert(qray::detail::PORTAL_LIST_BITCOUNT == PORTAL_MAX_COUNT);

qray::PortalList::PortalList(VkDevice _device, std::shared_ptr<MemoryAllocator> _allocator)
{
    (void)_device;
    buffer = std::make_shared<AutoBuffer>(std::move(_allocator));
    buffer->Create(
        PORTAL_MAX_COUNT * sizeof(ShPortalInstance),
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        "Portals buffer");
}

qray::PortalList::~PortalList()
{
}

void qray::PortalList::Upload(uint32_t frameIndex, const QrPortalUploadInfo &info)
{
    if (info.portalIndex >= PORTAL_MAX_COUNT)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Portal index must be in [0, 62]");
    }

    if (uploadedIndices.test(info.portalIndex))
    {
        throw QrException(QR_WRONG_ARGUMENT, "Portal with such index was already uploaded in this frame");
    }

    ShPortalInstance instance = {};

    memcpy(instance.inPosition, info.inPosition.data, 3 * sizeof(float));
    memcpy(instance.outPosition, info.outPosition.data, 3 * sizeof(float));
    memcpy(instance.outDirection, info.outDirection.data, 3 * sizeof(float));
    memcpy(instance.outUp, info.outUp.data, 3 * sizeof(float));

    auto *frameInstances = static_cast<ShPortalInstance *>(buffer->GetMapped(frameIndex));
    memcpy(&frameInstances[info.portalIndex], &instance, sizeof(ShPortalInstance));
}

VkBuffer qray::PortalList::GetStagingBuffer(uint32_t frameIndex)
{
    return buffer->GetStaging(frameIndex);
}

VkBuffer qray::PortalList::GetDeviceLocalBuffer() const
{
    return buffer->GetDeviceLocal();
}

VkDeviceSize qray::PortalList::GetBufferSize() const
{
    return buffer->GetSize();
}

void qray::PortalList::ResetUploads()
{
    uploadedIndices.reset();
}

