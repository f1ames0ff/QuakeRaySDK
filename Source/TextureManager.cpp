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

#include "TextureManager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <numeric>

#include "Const.h"
#include "Utils.h"
#include "TextureOverrides.h"
#include "Generated/ShaderCommonC.h"
#include "QrException.h"
#include "RHI/RhiTextureTable.h"


using namespace qray;


namespace
{
    static_assert(TEXTURES_PER_MATERIAL_COUNT == sizeof(QrTextureSet) / sizeof(const void *), "TEXTURES_PER_MATERIAL_COUNT must be same as in QrTextureSet");

    constexpr MaterialTextures EmptyMaterialTextures = {
        { EMPTY_TEXTURE_INDEX, EMPTY_TEXTURE_INDEX, EMPTY_TEXTURE_INDEX },
        false,
    };

    constexpr QrSamplerFilter DefaultDynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;

    template <typename T>
    constexpr const T *DefaultIfNull(const T *pData, const T *pDefault)
    {
        return pData != nullptr ? pData : pDefault;
    }

    TextureOverrides::Loader GetLoader(const std::shared_ptr<ImageLoader> &defaultLoader, const std::shared_ptr<ImageLoaderDev> devLoader)
    {
        return devLoader ? TextureOverrides::Loader(devLoader.get()) : TextureOverrides::Loader(defaultLoader.get());
    }

    bool IsTextureSetEmpty(const QrTextureSet &textures)
    {
        return textures.pDataAlbedoAlpha == nullptr &&
               textures.pDataRoughnessMetallicEmission == nullptr &&
               textures.pDataNormal == nullptr;
    }

    constexpr uint32_t TalCdfGridMaxSize = TAL_CDF_GRID_MAX_SIZE;

    bool GetTalCdfPixelLayout(VkFormat format, uint32_t *pBytesPerPixel, uint32_t *pEmissiveOffset)
    {
        switch (format)
        {
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
            case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
            case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
                *pBytesPerPixel = 4;
                *pEmissiveOffset = 2;
                return true;

            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
                *pBytesPerPixel = 4;
                *pEmissiveOffset = 0;
                return true;

            case VK_FORMAT_R8G8B8_UNORM:
            case VK_FORMAT_R8G8B8_SRGB:
                *pBytesPerPixel = 3;
                *pEmissiveOffset = 2;
                return true;

            case VK_FORMAT_B8G8R8_UNORM:
            case VK_FORMAT_B8G8R8_SRGB:
                *pBytesPerPixel = 3;
                *pEmissiveOffset = 0;
                return true;

            default:
                return false;
        }
    }

    uint32_t BuildTalCdfEntries(const uint8_t *pPixels, uint32_t width, uint32_t height, uint32_t bytesPerPixel, uint32_t emissiveOffset,
                                uint32_t *pEntries, uint32_t maxEntries)
    {
        if (pPixels == nullptr || width == 0 || height == 0 || maxEntries == 0)
        {
            return 0;
        }

        const uint32_t gridWidth = std::min(width, TalCdfGridMaxSize);
        const uint32_t gridHeight = std::min(height, TalCdfGridMaxSize);

        std::vector<uint32_t> grid(static_cast<size_t>(gridWidth) * gridHeight, 0);

        for (uint32_t gy = 0; gy < gridHeight; gy++)
        {
            const uint32_t rowBegin = gy * height / gridHeight;
            const uint32_t rowEnd = std::max((gy + 1) * height / gridHeight, rowBegin + 1);

            for (uint32_t gx = 0; gx < gridWidth; gx++)
            {
                const uint32_t columnBegin = gx * width / gridWidth;
                const uint32_t columnEnd = std::max((gx + 1) * width / gridWidth, columnBegin + 1);

                uint32_t cellSum = 0;

                for (uint32_t y = rowBegin; y < rowEnd; y++)
                {
                    const uint8_t *pRow = pPixels + uint64_t(y) * width * bytesPerPixel;

                    for (uint32_t x = columnBegin; x < columnEnd; x++)
                    {
                        cellSum += pRow[x * bytesPerPixel + emissiveOffset];
                    }
                }

                grid[static_cast<size_t>(gy) * gridWidth + gx] = cellSum;
            }
        }

        uint64_t totalSum = 0;

        for (const uint32_t cellSum : grid)
        {
            totalSum += cellSum;
        }

        if (totalSum == 0)
        {
            return 0;
        }

        uint32_t cellIndex = 0;
        uint64_t cumulativeSum = 0;

        for (uint32_t entryIndex = 0; entryIndex < maxEntries; entryIndex++)
        {
            const uint64_t target = totalSum * (2 * uint64_t(entryIndex) + 1) / (2 * uint64_t(maxEntries));

            while (cumulativeSum < target && cellIndex < grid.size())
            {
                cumulativeSum += grid[cellIndex];
                cellIndex++;
            }

            const uint32_t cell = cellIndex > 0 ? cellIndex - 1 : 0;

            const uint32_t s = uint32_t((float(cell % gridWidth) + 0.5f) / float(gridWidth) * 65535.0f);
            const uint32_t t = uint32_t((float(cell / gridWidth) + 0.5f) / float(gridHeight) * 65535.0f);

            pEntries[entryIndex] = s | (t << 16);
        }

        return maxEntries;
    }

    uint32_t GetUploadedMipLevelCount(const ImageLoader::ResultInfo &imageInfo, bool useMipmaps)
    {
        if (!useMipmaps)
        {
            return 1;
        }

        if (imageInfo.isPregenerated)
        {
            return std::min(imageInfo.levelCount, MAX_PREGENERATED_MIPMAP_LEVELS);
        }

        if (imageInfo.format != VK_FORMAT_R8G8B8A8_SRGB && imageInfo.format != VK_FORMAT_R8G8B8A8_UNORM)
        {
            return 1;
        }

        const auto widthLevelCount = static_cast<uint32_t>(std::log2(imageInfo.baseSize.width));
        const auto heightLevelCount = static_cast<uint32_t>(std::log2(imageInfo.baseSize.height));

        return std::min(widthLevelCount, heightLevelCount) + 1;
    }
}


TextureManager::TextureManager( VkDevice                                       _device,
                                std::shared_ptr< MemoryAllocator >             _memAllocator,
                                std::shared_ptr< SamplerManager >              _samplerMgr,
                                const std::shared_ptr< CommandBufferManager >& _cmdManager,
                                std::shared_ptr< UserFileLoad >                _userFileLoad,
                                const QrInstanceCreateInfo&                    _info,
                                const LibraryConfig::Config&                   _config )
    : device( _device )
    , pbrSwizzling( _info.pbrTextureSwizzling )
    , samplerMgr( std::move( _samplerMgr ) )
    , waterNormalTextureIndex( 0 )
    , currentDynamicSamplerFilter( DefaultDynamicSamplerFilter )
    , defaultTexturesPath(
        DefaultIfNull(_info.pOverridenTexturesFolderPath, DEFAULT_TEXTURES_PATH)
        )
    , postfixes
        {
            DefaultIfNull(_info.pOverridenAlbedoAlphaTexturePostfix, DEFAULT_TEXTURE_POSTFIX_ALBEDO_ALPHA),
            DefaultIfNull(_info.pOverridenRoughnessMetallicEmissionTexturePostfix, DEFAULT_TEXTURE_POSTFIX_ROUGNESS_METALLIC_EMISSION),
            DefaultIfNull(_info.pOverridenNormalTexturePostfix, DEFAULT_TEXTURE_POSTFIX_NORMAL),
        }
    , overridenIsSRGB
        {
            !!_info.overridenAlbedoAlphaTextureIsSRGB,
            !!_info.overridenRoughnessMetallicEmissionTextureIsSRGB,
            !!_info.overridenNormalTextureIsSRGB,
        }
    , originalIsSRGB
        {
            !!_info.originalAlbedoAlphaTextureIsSRGB,
            !!_info.originalRoughnessMetallicEmissionTextureIsSRGB,
            !!_info.originalNormalTextureIsSRGB,
        }
    , forceNormalMapFilterLinear( !!_info.textureSamplerForceNormalMapFilterLinear )
{
    const uint32_t maxTextureCount =
        std::clamp( _info.maxTextureCount, TEXTURE_COUNT_MIN, TEXTURE_COUNT_MAX );

    talCdfSources.resize( maxTextureCount );

    talCdfBuffer = std::make_shared< AutoBuffer >( device, _memAllocator );
    talCdfBuffer->Create( VkDeviceSize( maxTextureCount ) * TAL_CDF_LUT_ENTRIES * sizeof( uint32_t ),
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          "TAL cdf" );

    imageLoader = std::make_shared< ImageLoader >( std::move( _userFileLoad ) );

    if( _config.developerMode )
    {
        imageLoaderDev = std::make_shared< ImageLoaderDev >( imageLoader );
        observer       = std::make_shared< TextureObserver >();

        if( _info.pOverridenTexturesFolderPathDeveloper != nullptr )
        {
            defaultTexturesPath = _info.pOverridenTexturesFolderPathDeveloper;
        }
    }


    textureDesc = std::make_shared< TextureDescriptors >(
        device, samplerMgr, maxTextureCount, BINDING_TEXTURES, BINDING_TEXTURES_SAMPLER );
    textureUploader = std::make_shared< TextureUploader >( device, std::move( _memAllocator ) );

    textures.resize( maxTextureCount );
    slotPendingDestroy.assign( maxTextureCount, 0 );

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        texturesToUpdateDescMarked[i].assign(maxTextureCount, 0);
    }

    MarkAllDescDirty();

    VkCommandBuffer cmd = _cmdManager->StartGraphicsCmd();

    uint32_t *pTalCdfDefault = static_cast< uint32_t * >( talCdfBuffer->GetMapped( 0 ) );

    std::fill_n( pTalCdfDefault, size_t( maxTextureCount ) * TAL_CDF_LUT_ENTRIES, TAL_CDF_EMPTY_ENTRY );

    talCdfBuffer->CopyFromStaging( cmd, 0, talCdfBuffer->GetSize(), 0 );

    CreateEmptyTexture( cmd, 0 );
    CreateWaterNormalTexture( cmd, 0, _info.pWaterNormalTexturePath );
    _cmdManager->Submit( cmd );
    _cmdManager->WaitGraphicsIdle();

    if( this->waterNormalTextureIndex == EMPTY_TEXTURE_INDEX )
    {
        throw QrException( QR_WRONG_ARGUMENT,
                           "Couldn't create water normal texture with path: " +
                               std::string( _info.pWaterNormalTexturePath ) );
    }
}

void TextureManager::CreateEmptyTexture(VkCommandBuffer cmd, uint32_t frameIndex)
{
    assert(textures[EMPTY_TEXTURE_INDEX].image == VK_NULL_HANDLE && textures[EMPTY_TEXTURE_INDEX].view == VK_NULL_HANDLE);

    const uint32_t data[] = { 0xFFFFFFFF };
    const QrExtent2D size = { 1, 1 };

    ImageLoader::ResultInfo info = {};
    info.pData = reinterpret_cast<const uint8_t*>(data);
    info.dataSize = sizeof(data);
    info.baseSize = size;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.levelCount = 1;
    info.isPregenerated = false;
    info.levelSizes[0] = sizeof(data);

    const SamplerManager::Handle samplerHandle(QR_SAMPLER_FILTER_NEAREST, QR_SAMPLER_ADDRESS_MODE_REPEAT, QR_SAMPLER_ADDRESS_MODE_REPEAT, 0);

    const uint32_t textureIndex = PrepareTexture(cmd, frameIndex, info, samplerHandle, false, "Empty texture", false, std::nullopt);

    assert(textureIndex == EMPTY_TEXTURE_INDEX);

    const VkImage emptyImage = textures[textureIndex].image;
    const VkImageView emptyView = textures[textureIndex].view;

    assert(emptyImage != VK_NULL_HANDLE && emptyView != VK_NULL_HANDLE);

    if (textureDesc != nullptr)
    {
        textureDesc->SetEmptyTextureInfo(emptyView);
    }
}

void qray::TextureManager::CreateWaterNormalTexture(VkCommandBuffer cmd, uint32_t frameIndex, const char *pFilePath)
{
    const SamplerManager::Handle samplerHandle(QR_SAMPLER_FILTER_LINEAR, QR_SAMPLER_ADDRESS_MODE_REPEAT, QR_SAMPLER_ADDRESS_MODE_REPEAT, 0);

    TextureOverrides::OverrideInfo parseInfo = {};
    parseInfo.commonFolderPath = "";

    for (uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++)
    {
        parseInfo.postfixes[i] = "";
        parseInfo.originalIsSRGB[i] = false;
        parseInfo.overridenIsSRGB[i] = false;
    }

    constexpr uint32_t defaultData[] = { 0x7F7FFFFF };
    constexpr QrExtent2D defaultSize = { 1, 1 };

    TextureOverrides ovrd(pFilePath, QrTextureSet{ .pDataAlbedoAlpha = defaultData }, defaultSize, parseInfo, imageLoader.get());

    this->waterNormalTextureIndex = PrepareTexture( cmd,
                                                    frameIndex,
                                                    ovrd.GetResult( 0 ),
                                                    samplerHandle,
                                                    true,
                                                    "Water normal",
                                                    false,
                                                    std::nullopt );
}

TextureManager::~TextureManager()
{
    for (const PendingTextureDestroy &entry : pendingTextureDestroys)
    {
        if (entry.slot < textures.size())
        {
            textures[entry.slot].image = VK_NULL_HANDLE;
            textures[entry.slot].view = VK_NULL_HANDLE;
            slotPendingDestroy[entry.slot] = 0;
        }
        if (entry.texture.image != VK_NULL_HANDLE)
        {
            DestroyTexture(entry.texture);
        }
    }
    pendingTextureDestroys.clear();

    for (auto &texture : textures)
    {
        assert((texture.image == VK_NULL_HANDLE && texture.view == VK_NULL_HANDLE) ||
               (texture.image != VK_NULL_HANDLE && texture.view != VK_NULL_HANDLE));

        if (texture.image != VK_NULL_HANDLE)
        {
            DestroyTexture(texture);
        }
    }
}

void TextureManager::UnbindPendingTexture(const PendingTextureDestroy &entry)
{
    if (entry.slot >= textures.size())
    {
        return;
    }

    // Overwrite the bindless descriptor with the fallback texture while keeping the underlying
    // VkImage/VkImageView alive and the slot reserved until all frames that could still sample
    // the previous table contents have completed.
    if (rhiTextureTable != nullptr)
    {
        rhiTextureTable->ResetSlot(entry.slot, false);
    }

    Texture &slotTex = textures[entry.slot];
    slotTex.image = VK_NULL_HANDLE;
    slotTex.view = VK_NULL_HANDLE;
    slotTex.samplerHandle = SamplerManager::Handle();
    slotTex.swizzling = std::nullopt;

    if (textureDesc != nullptr)
    {
        MarkDescDirty(entry.slot);
    }
}

void TextureManager::RetirePendingTexture(const PendingTextureDestroy &entry)
{
    if (entry.texture.image != VK_NULL_HANDLE)
    {
        DestroyTexture(entry.texture);
    }

    if (entry.slot < textures.size())
    {
        slotPendingDestroy[entry.slot] = 0;
        freeTextureSearchCursor = std::min(freeTextureSearchCursor, entry.slot);
    }
}

void TextureManager::PrepareForFrame(uint32_t frameIndex)
{
    size_t writeIdx = 0;
    for (size_t i = 0; i < pendingTextureDestroys.size(); i++)
    {
        PendingTextureDestroy &entry = pendingTextureDestroys[i];
        if (entry.framesRemaining > 0)
        {
            entry.framesRemaining--;
        }
        if (entry.framesRemaining > 0)
        {
            pendingTextureDestroys[writeIdx++] = entry;
            continue;
        }

        if (entry.phase == PendingTexturePhase::WaitUnbind)
        {
            UnbindPendingTexture(entry);
            entry.phase = PendingTexturePhase::WaitDestroy;
            entry.framesRemaining = MAX_FRAMES_IN_FLIGHT;
            pendingTextureDestroys[writeIdx++] = entry;
            continue;
        }

        RetirePendingTexture(entry);
    }
    pendingTextureDestroys.resize(writeIdx);

    textureUploader->ClearStaging(frameIndex);
}

void TextureManager::MarkDescDirty(uint32_t textureIndex)
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (texturesToUpdateDescMarked[i][textureIndex] == 0)
        {
            texturesToUpdateDescMarked[i][textureIndex] = 1;
            texturesToUpdateDesc[i].push_back(textureIndex);
        }
    }
}

void TextureManager::MarkAllDescDirty()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        auto &dirty = texturesToUpdateDesc[i];

        dirty.resize(textures.size());
        std::iota(dirty.begin(), dirty.end(), 0u);

        std::fill(texturesToUpdateDescMarked[i].begin(), texturesToUpdateDescMarked[i].end(), 1);
    }
}

namespace
{

void ApplyDescriptorSlotUpdate(uint32_t frameIndex,
                               const rhi::RhiTextureTable::SlotDesc &slotDesc,
                               VkImageView view,
                               SamplerManager::Handle samplerHandle,
                               TextureDescriptors *textureDesc,
                               rhi::RhiTextureTable *rhiTextureTable)
{
    if (slotDesc.image != VK_NULL_HANDLE)
    {
        if (textureDesc != nullptr)
        {
            textureDesc->UpdateTextureDesc(frameIndex, slotDesc.slot, view, samplerHandle);
        }
        if (rhiTextureTable != nullptr)
        {
            rhiTextureTable->SetSlot(slotDesc);
        }
        return;
    }

    if (textureDesc != nullptr)
    {
        textureDesc->ResetTextureDesc(frameIndex, slotDesc.slot);
    }
    if (rhiTextureTable != nullptr)
    {
        rhiTextureTable->ResetSlot(slotDesc.slot);
    }
}

} // namespace

void TextureManager::SubmitDescriptors(uint32_t frameIndex,
                                       const QrDrawFrameTexturesParams *pTexturesParams,
                                       bool forceUpdateAllDescriptors)
{
    const QrSamplerFilter newDynamicSamplerFilter = pTexturesParams != nullptr ?
        pTexturesParams->dynamicSamplerFilter : DefaultDynamicSamplerFilter;

    if (currentDynamicSamplerFilter != newDynamicSamplerFilter)
    {
        currentDynamicSamplerFilter = newDynamicSamplerFilter;
        forceUpdateAllDescriptors = true;
    }

    if (forceUpdateAllDescriptors)
    {
        if (textureDesc != nullptr)
        {
            textureDesc->ResetAllCache(frameIndex);
        }

        MarkAllDescDirty();
    }

    auto &dirty = texturesToUpdateDesc[frameIndex];

    const bool hasDescWrites = !dirty.empty();

    for (uint32_t i : dirty)
    {
        if (i < slotPendingDestroy.size() && slotPendingDestroy[i] != 0)
        {
            if (textures[i].image == VK_NULL_HANDLE && textureDesc != nullptr)
            {
                textureDesc->ResetTextureDesc(frameIndex, i);
            }
            texturesToUpdateDescMarked[frameIndex][i] = 0;
            continue;
        }

        Texture &texture = textures[i];

        texture.samplerHandle.SetIfHasDynamicSamplerFilter(newDynamicSamplerFilter);

        const rhi::RhiTextureTable::SlotDesc slotDesc{
            .slot = i,
            .image = texture.image,
            .format = texture.format,
            .width = texture.baseSize.width,
            .height = texture.baseSize.height,
            .mipLevels = texture.mipLevels,
            .samplerIndex = texture.samplerHandle.GetIndex(),
            .swizzling = texture.swizzling,
        };
        ApplyDescriptorSlotUpdate(frameIndex, slotDesc, texture.view, texture.samplerHandle,
                                  textureDesc.get(), rhiTextureTable);

        texturesToUpdateDescMarked[frameIndex][i] = 0;
    }

    dirty.clear();

    if (hasDescWrites && textureDesc != nullptr)
    {
        textureDesc->FlushDescWrites();
    }
}

void TextureManager::UploadMaterialTexturesFromOverrides(VkCommandBuffer cmd,
                                                         uint32_t frameIndex,
                                                         const QrMaterialCreateInfo &createInfo,
                                                         TextureOverrides &ovrd,
                                                         MaterialTextures &outTextures,
                                                         bool &outIsUpdateable)
{
    const auto samplerHandle = SamplerManager::Handle(
        createInfo.filter, createInfo.addressModeU, createInfo.addressModeV, createInfo.flags );

    const auto normalMapSamplerHandle = SamplerManager::Handle(
        forceNormalMapFilterLinear ? QR_SAMPLER_FILTER_LINEAR : createInfo.filter,
        createInfo.addressModeU,
        createInfo.addressModeV,
        createInfo.flags & ( ~QR_MATERIAL_CREATE_DYNAMIC_SAMPLER_FILTER_BIT ) );

    outIsUpdateable = ( createInfo.flags & QR_MATERIAL_CREATE_UPDATEABLE_BIT ) != 0;
    if( observer )
    {
        outIsUpdateable = true;
    }

    outTextures = EmptyMaterialTextures;
    try
    {
        for( uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++ )
        {
            const auto& texSampler =
                i != MATERIAL_NORMAL_INDEX ? samplerHandle : normalMapSamplerHandle;

            outTextures.indices[ i ] = PrepareTexture(
                cmd,
                frameIndex,
                ovrd.GetResult( i ),
                texSampler,
                !( createInfo.flags & QR_MATERIAL_CREATE_DONT_GENERATE_MIPMAPS_BIT ),
                ovrd.GetDebugName(),
                outIsUpdateable,
                i == MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX ? std::optional( pbrSwizzling )
                                                                : std::nullopt );
        }
    }
    catch( ... )
    {
        std::unique_lock<std::shared_mutex> lock(materialsMutex);
        DestroyMaterialTextures(frameIndex, Material{ .textures = outTextures, .isUpdateable = 0u });
        throw;
    }

    const uint32_t rmeIndex = outTextures.indices[ MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX ];
    if( rmeIndex != EMPTY_TEXTURE_INDEX )
    {
        const auto& rmeInfo = ovrd.GetResult( MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX );
        const bool rmeHasEmissive = rmeInfo.has_value()
            ? RebuildTalCdf( cmd, frameIndex, rmeIndex, rmeInfo->pData + rmeInfo->levelOffsets[ 0 ] )
            : true;
        outTextures.hasEmissive = outIsUpdateable || rmeHasEmissive;
    }
}

void TextureManager::RegisterMaterialObserverPaths(uint32_t materialIndex, TextureOverrides &ovrd)
{
    if( !observer )
    {
        return;
    }
    for( uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++ )
    {
        observer->RegisterPath(
            materialIndex, ovrd.GetPathAndRemove( i ), ovrd.GetResult( i ), i );
    }
}

void TextureManager::NotifyMaterialSubscribers(uint32_t materialIndex, const MaterialTextures &newTextures)
{
    for( auto &weakSubscriber : subscribers )
    {
        if( auto subscriber = weakSubscriber.lock() )
        {
            subscriber->OnMaterialChange( materialIndex, newTextures );
        }
    }
}

uint32_t TextureManager::CreateMaterial( VkCommandBuffer             cmd,
                                         uint32_t                    frameIndex,
                                         const QrMaterialCreateInfo& createInfo )
{
    if( createInfo.pRelativePath == nullptr && IsTextureSetEmpty( createInfo.textures ) )
    {
        throw QrException(
            QR_WRONG_MATERIAL_PARAMETER,
            R"(At least one of 'pRelativePath' or 'textures' members must be not null)" );
    }

    TextureOverrides::OverrideInfo parseInfo = {};
    parseInfo.commonFolderPath = defaultTexturesPath.c_str();
    parseInfo.postfixes[0] = postfixes[0].c_str();
    parseInfo.postfixes[1] = postfixes[1].c_str();
    parseInfo.postfixes[2] = postfixes[2].c_str();
    parseInfo.overridenIsSRGB[0] = overridenIsSRGB[0];
    parseInfo.overridenIsSRGB[1] = overridenIsSRGB[1];
    parseInfo.overridenIsSRGB[2] = overridenIsSRGB[2];
    parseInfo.originalIsSRGB[0] = originalIsSRGB[0];
    parseInfo.originalIsSRGB[1] = originalIsSRGB[1];
    parseInfo.originalIsSRGB[2] = originalIsSRGB[2];

    TextureOverrides ovrd( createInfo.pRelativePath,
                           createInfo.textures,
                           createInfo.size,
                           parseInfo,
                           GetLoader( imageLoader, imageLoaderDev ) );

    MaterialTextures mtextures = {};
    bool isUpdateable = false;
    UploadMaterialTexturesFromOverrides( cmd, frameIndex, createInfo, ovrd, mtextures, isUpdateable );

    const uint32_t materialIndex = InsertMaterial( mtextures, isUpdateable );
    RegisterMaterialObserverPaths( materialIndex, ovrd );
    return materialIndex;
}

void TextureManager::ReplaceMaterialContents( VkCommandBuffer             cmd,
                                              uint32_t                    frameIndex,
                                              uint32_t                    materialIndex,
                                              const QrMaterialCreateInfo& createInfo )
{
    if( createInfo.pRelativePath == nullptr && IsTextureSetEmpty( createInfo.textures ) )
    {
        throw QrException(
            QR_WRONG_MATERIAL_PARAMETER,
            R"(At least one of 'pRelativePath' or 'textures' members must be not null)" );
    }

    if( materialIndex == QR_NO_MATERIAL )
    {
        throw QrException( QR_CANT_UPDATE_MATERIAL, "Cannot replace QR_NO_MATERIAL" );
    }

    {
        std::shared_lock<std::shared_mutex> lock( materialsMutex );
        if( animatedMaterials.find( materialIndex ) != animatedMaterials.end() )
        {
            throw QrException( QR_CANT_UPDATE_MATERIAL,
                               "Material with ID=" + std::to_string( materialIndex ) + " is animated" );
        }
        if( materials.find( materialIndex ) == materials.end() )
        {
            throw QrException( QR_CANT_UPDATE_MATERIAL,
                               "Material with ID=" + std::to_string( materialIndex ) + " was not created" );
        }
    }

    TextureOverrides::OverrideInfo parseInfo = {};
    parseInfo.commonFolderPath = defaultTexturesPath.c_str();
    parseInfo.postfixes[0] = postfixes[0].c_str();
    parseInfo.postfixes[1] = postfixes[1].c_str();
    parseInfo.postfixes[2] = postfixes[2].c_str();
    parseInfo.overridenIsSRGB[0] = overridenIsSRGB[0];
    parseInfo.overridenIsSRGB[1] = overridenIsSRGB[1];
    parseInfo.overridenIsSRGB[2] = overridenIsSRGB[2];
    parseInfo.originalIsSRGB[0] = originalIsSRGB[0];
    parseInfo.originalIsSRGB[1] = originalIsSRGB[1];
    parseInfo.originalIsSRGB[2] = originalIsSRGB[2];

    TextureOverrides ovrd( createInfo.pRelativePath,
                           createInfo.textures,
                           createInfo.size,
                           parseInfo,
                           GetLoader( imageLoader, imageLoaderDev ) );

    MaterialTextures newTextures = {};
    bool newIsUpdateable = false;
    UploadMaterialTexturesFromOverrides( cmd, frameIndex, createInfo, ovrd, newTextures, newIsUpdateable );

    const bool isEmpty = std::none_of(
        newTextures.indices, newTextures.indices + TEXTURES_PER_MATERIAL_COUNT,
        []( uint32_t textureIndex ) { return textureIndex != EMPTY_TEXTURE_INDEX; } );
    if( isEmpty )
    {
        throw QrException( QR_WRONG_MATERIAL_PARAMETER, "Replacement material produced no valid textures" );
    }

    {
        std::unique_lock<std::shared_mutex> lock( materialsMutex );
        const auto it = materials.find( materialIndex );
        if( it == materials.end() )
        {
            DestroyMaterialTextures( frameIndex, Material{ .textures = newTextures, .isUpdateable = newIsUpdateable ? 1u : 0u } );
            throw QrException( QR_CANT_UPDATE_MATERIAL,
                               "Material with ID=" + std::to_string( materialIndex ) + " no longer exists" );
        }

        const Material oldMaterial = it->second;
        it->second = Material{ .textures = newTextures, .isUpdateable = newIsUpdateable ? 1u : 0u };
        DestroyMaterialTextures( frameIndex, oldMaterial );
    }

    if( observer )
    {
        observer->Remove( materialIndex );
        RegisterMaterialObserverPaths( materialIndex, ovrd );
    }

    NotifyMaterialSubscribers( materialIndex, newTextures );
}

bool TextureManager::CanUpdateMaterialContents(uint32_t materialIndex, QrExtent2D size) const
{
    std::shared_lock<std::shared_mutex> lock(materialsMutex);
    const auto it = materials.find(materialIndex);

    if (it == materials.end() || !it->second.isUpdateable)
    {
        return false;
    }

    if (size.width == 0 || size.height == 0)
    {
        return false;
    }

    bool anyTexture = false;

    for (uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++)
    {
        const uint32_t textureIndex = it->second.textures.indices[i];

        if (textureIndex == EMPTY_TEXTURE_INDEX)
        {
            continue;
        }

        const Texture &texture = textures[textureIndex];

        if (texture.image == VK_NULL_HANDLE)
        {
            continue;
        }

        if (texture.format != VK_FORMAT_R8G8B8A8_UNORM && texture.format != VK_FORMAT_R8G8B8A8_SRGB)
        {
            return false;
        }

        if (texture.baseSize.width != size.width || texture.baseSize.height != size.height)
        {
            return false;
        }

        if (!textureUploader->CanUpdateImageFromHostData(texture.image))
        {
            return false;
        }

        anyTexture = true;
    }

    return anyTexture;
}

bool TextureManager::UpdateMaterial(VkCommandBuffer cmd, uint32_t frameIndex, const QrMaterialUpdateInfo &updateInfo)
{
    std::array<uint32_t, TEXTURES_PER_MATERIAL_COUNT> textureIndices = {};
    std::array<VkImage, TEXTURES_PER_MATERIAL_COUNT> images = {};
    {
        std::shared_lock<std::shared_mutex> lock(materialsMutex);
        const auto materialIt = materials.find(updateInfo.target);

        if (materialIt == materials.end())
        {
            throw QrException(QR_CANT_UPDATE_MATERIAL,
                "Material with ID=" + std::to_string(updateInfo.target) + " was not created");
        }

        if (!materialIt->second.isUpdateable)
        {
            throw QrException(QR_CANT_UPDATE_MATERIAL,
                "Material with ID=" + std::to_string(updateInfo.target) + " was not marked as updateable");
        }

        static_assert(sizeof(materialIt->second.textures.indices) / sizeof(materialIt->second.textures.indices[0]) == TEXTURES_PER_MATERIAL_COUNT);
        for (uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++)
        {
            const uint32_t textureIndex = materialIt->second.textures.indices[i];
            textureIndices[i] = textureIndex;
            images[i] = (textureIndex != EMPTY_TEXTURE_INDEX) ? textures[textureIndex].image : VK_NULL_HANDLE;
        }
    }

    const void *updateData[TEXTURES_PER_MATERIAL_COUNT] =
    {
        updateInfo.textures.pDataAlbedoAlpha,
        updateInfo.textures.pDataRoughnessMetallicEmission,
        updateInfo.textures.pDataNormal,
    };

    bool wasUpdated = false;

    for (uint32_t i = 0; i < TEXTURES_PER_MATERIAL_COUNT; i++)
    {
        const uint32_t textureIndex = textureIndices[i];

        if (textureIndex == EMPTY_TEXTURE_INDEX)
        {
            continue;
        }

        const VkImage image = images[i];

        if (image == VK_NULL_HANDLE || updateData[i] == nullptr)
        {
            continue;
        }

        textureUploader->UpdateImage(cmd, frameIndex, image, updateData[i]);

        if (i == MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX)
        {
            RebuildTalCdf(cmd, frameIndex, textureIndex, static_cast<const uint8_t *>(updateData[i]));
        }

        wasUpdated = true;
    }

    return wasUpdated;
}

uint32_t TextureManager::PrepareTexture(
    VkCommandBuffer                                 cmd,
    uint32_t                                        frameIndex,
    const std::optional< ImageLoader::ResultInfo >& optImageInfo,
    SamplerManager::Handle                          samplerHandle,
    bool                                            useMipmaps,
    const char*                                     debugName,
    bool                                            isUpdateable,
    std::optional< QrTextureSwizzling >             swizzling )
{
    if( !optImageInfo.has_value() )
    {
        return EMPTY_TEXTURE_INDEX;
    }

    const auto& imageInfo = optImageInfo.value();

    if( imageInfo.baseSize.width == 0 || imageInfo.baseSize.height == 0 )
    {
        using namespace std::string_literals;

        throw QrException( QR_WRONG_MATERIAL_PARAMETER,
                           "Incorrect size (" + std::to_string( imageInfo.baseSize.width ) + ", " +
                               std::to_string( imageInfo.baseSize.height ) +
                               ") of one of images in a material" +
                               ( debugName != nullptr ? " with name: "s + debugName : ""s ) );
    }

    assert( imageInfo.dataSize > 0 );
    assert( imageInfo.levelCount > 0 && imageInfo.levelSizes[ 0 ] > 0 );

    TextureUploader::UploadInfo info = {};
    info.cmd                    = cmd;
    info.frameIndex             = frameIndex;
    info.pData                  = imageInfo.pData;
    info.dataSize               = imageInfo.dataSize;
    info.baseSize               = imageInfo.baseSize;
    info.format                 = imageInfo.format;
    info.useMipmaps             = useMipmaps;
    info.pregeneratedLevelCount = imageInfo.isPregenerated ? imageInfo.levelCount : 0;
    info.pLevelDataOffsets      = imageInfo.levelOffsets;
    info.pLevelDataSizes        = imageInfo.levelSizes;
    info.isUpdateable           = isUpdateable;
    info.pDebugName             = debugName;
    info.isCubemap              = false;
    info.swizzling              = swizzling;

    auto [ wasUploaded, image, view ] = textureUploader->UploadImage( info );

    if( !wasUploaded )
    {
        return EMPTY_TEXTURE_INDEX;
    }

    const uint32_t mipLevels = GetUploadedMipLevelCount( imageInfo, useMipmaps );

    const uint32_t textureIndex = InsertTexture( frameIndex,
                                                 image,
                                                 view,
                                                 samplerHandle,
                                                 TextureImageSpec{
                                                     .format = imageInfo.format,
                                                     .baseSize = VkExtent2D{ imageInfo.baseSize.width, imageInfo.baseSize.height },
                                                     .mipLevels = mipLevels,
                                                 },
                                                 swizzling );

    talCdfSources[ textureIndex ] = TalCdfSource{ .baseSize = imageInfo.baseSize,
                                                  .format = imageInfo.format,
                                                  .level0Size = imageInfo.levelSizes[ 0 ] };

    return textureIndex;
}

bool TextureManager::RebuildTalCdf(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t textureIndex, const uint8_t *pData)
{
    if (textureIndex >= talCdfSources.size() || pData == nullptr)
    {
        return true;
    }

    const TalCdfSource &source = talCdfSources[textureIndex];

    const bool isEmissiveChannelBlue = pbrSwizzling == QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE ||
                                       pbrSwizzling == QR_TEXTURE_SWIZZLING_METALLIC_ROUGHNESS_EMISSIVE;

    uint32_t bytesPerPixel = 0;
    uint32_t emissiveOffset = 0;

    const bool layoutMatches = isEmissiveChannelBlue &&
                               GetTalCdfPixelLayout(source.format, &bytesPerPixel, &emissiveOffset) &&
                               uint64_t(source.baseSize.width) * source.baseSize.height * bytesPerPixel == source.level0Size;

    talCdfScratch.assign(TAL_CDF_LUT_ENTRIES, TAL_CDF_EMPTY_ENTRY);

    bool hasEmissive = isEmissiveChannelBlue;
    if (layoutMatches)
    {
        const uint32_t entries = BuildTalCdfEntries(pData,
                                                    source.baseSize.width,
                                                    source.baseSize.height,
                                                    bytesPerPixel,
                                                    emissiveOffset,
                                                    talCdfScratch.data(),
                                                    uint32_t(TAL_CDF_LUT_ENTRIES));
        hasEmissive = (entries > 0u);
    }

    const VkDeviceSize lutSize = VkDeviceSize(TAL_CDF_LUT_ENTRIES) * sizeof(uint32_t);
    const VkDeviceSize offset = VkDeviceSize(textureIndex) * lutSize;

    uint32_t *pStaging = static_cast<uint32_t *>(talCdfBuffer->GetMapped(frameIndex)) +
                         static_cast<size_t>(textureIndex) * TAL_CDF_LUT_ENTRIES;

    std::memcpy(pStaging, talCdfScratch.data(), size_t(lutSize));

    talCdfBuffer->CopyFromStaging(cmd, frameIndex, lutSize, offset);
    VkBufferMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.buffer = talCdfBuffer->GetDeviceLocal();
    barrier.offset = offset;
    barrier.size = lutSize;
    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0,
        0, nullptr,
        1, &barrier,
        0, nullptr);
    return hasEmissive;
}

uint32_t TextureManager::CreateAnimatedMaterial(VkCommandBuffer cmd, uint32_t frameIndex, const QrAnimatedMaterialCreateInfo &createInfo)
{
    if (createInfo.frameCount == 0)
    {
        return QR_NO_MATERIAL;
    }

    std::vector<uint32_t> materialIndices;
    materialIndices.reserve(createInfo.frameCount);

    for (uint32_t i = 0; i < createInfo.frameCount; i++)
    {
        materialIndices.push_back(CreateMaterial(cmd, frameIndex, createInfo.pFrames[i]));
    }

    return InsertAnimatedMaterial(materialIndices);
}

bool TextureManager::ChangeAnimatedMaterialFrame(uint32_t animMaterial, uint32_t materialFrame)
{
    MaterialTextures frameTextures = EmptyMaterialTextures;
    bool hasFrameTextures = false;
    {
        std::unique_lock<std::shared_mutex> lock(materialsMutex);
        const auto animIt = animatedMaterials.find(animMaterial);

        if (animIt == animatedMaterials.end())
        {
            throw QrException(QR_CANT_UPDATE_ANIMATED_MATERIAL, "Material with ID=" + std::to_string(animMaterial) + " is not animated");
        }

        AnimatedMaterial &anim = animIt->second;

        {
            const auto maxFrameCount = static_cast<uint32_t>(anim.materialIndices.size());

            if (materialFrame >= maxFrameCount)
            {
                throw QrException(QR_CANT_UPDATE_ANIMATED_MATERIAL,
                    "Animated material with ID=" + std::to_string(animMaterial) + " has only " +
                    std::to_string(maxFrameCount) + " frames, but frame with index "
                    + std::to_string(materialFrame) + " was requested");
            }
        }

        anim.currentFrame = materialFrame;

        const uint32_t frameMatIndex = anim.materialIndices[anim.currentFrame];
        const auto materialIt = materials.find(frameMatIndex);
        if (materialIt != materials.end())
        {
            frameTextures = materialIt->second.textures;
            hasFrameTextures = true;
        }
    }

    if (hasFrameTextures)
    {
        for (auto &weakSubscriber : subscribers)
        {
            if (auto subscriber = weakSubscriber.lock())
            {
                subscriber->OnMaterialChange(animMaterial, frameTextures);
            }
        }
    }

    return true;
}

uint32_t TextureManager::GenerateMaterialIndex()
{
    uint32_t materialIndex = nextMaterialId++;

    while (materialIndex == QR_NO_MATERIAL || materials.count(materialIndex) != 0 || animatedMaterials.count(materialIndex) != 0)
    {
        materialIndex = nextMaterialId++;
    }

    return materialIndex;
}

uint32_t TextureManager::InsertMaterial(const MaterialTextures &materialTextures, bool isUpdateable)
{
    const bool isEmpty = std::none_of(materialTextures.indices, materialTextures.indices + TEXTURES_PER_MATERIAL_COUNT,
                                      [] (uint32_t textureIndex) { return textureIndex != EMPTY_TEXTURE_INDEX; });

    if (isEmpty)
    {
        return QR_NO_MATERIAL;
    }

    std::unique_lock<std::shared_mutex> lock(materialsMutex);
    const uint32_t materialIndex = GenerateMaterialIndex();

    materials[materialIndex] = Material
    {
        .textures = materialTextures,
        .isUpdateable = isUpdateable,
    };

    return materialIndex;
}

uint32_t TextureManager::InsertAnimatedMaterial(std::vector<uint32_t> &materialIndices)
{
    const bool isEmpty = std::none_of(materialIndices.begin(), materialIndices.end(),
                                      [] (uint32_t materialIndex) { return materialIndex != QR_NO_MATERIAL; });

    if (isEmpty)
    {
        return QR_NO_MATERIAL;
    }

    std::unique_lock<std::shared_mutex> lock(materialsMutex);
    const uint32_t animMaterialIndex = GenerateMaterialIndex();
    bool anyEmissive = false;
    for (uint32_t frameMatIndex : materialIndices)
    {
        const auto it = materials.find(frameMatIndex);
        if (it != materials.end() && it->second.textures.hasEmissive)
        {
            anyEmissive = true;
            break;
        }
    }

    animatedMaterials[animMaterialIndex] = AnimatedMaterial
    {
        .materialIndices = std::move(materialIndices),
        .currentFrame = 0,
        .anyFrameHasEmissive = anyEmissive,
    };

    return animMaterialIndex;
}

void TextureManager::DestroyMaterialTextures(uint32_t frameIndex, uint32_t materialIndex)
{
    const auto materialIt = materials.find(materialIndex);

    if (materialIt != materials.end())
    {
        DestroyMaterialTextures(frameIndex, materialIt->second);
    }
}

void TextureManager::DestroyMaterialTextures(uint32_t frameIndex, const Material &material)
{
    (void)frameIndex;

    for (uint32_t textureIndex : material.textures.indices)
    {
        if (textureIndex == EMPTY_TEXTURE_INDEX || textureIndex >= textures.size())
        {
            continue;
        }

        if (slotPendingDestroy[textureIndex] != 0 || textures[textureIndex].image == VK_NULL_HANDLE)
        {
            continue;
        }

        // Defer bindless descriptor reset, slot reuse, and VkImage destruction until all in-flight
        // frames that might sample this slot have finished; resetting or overwriting the shared
        // bindless table immediately races with GPU texture reads on earlier frames.
        slotPendingDestroy[textureIndex] = 1;
        pendingTextureDestroys.push_back(PendingTextureDestroy{
            .slot = textureIndex,
            .texture = textures[textureIndex],
            .framesRemaining = MAX_FRAMES_IN_FLIGHT + 1u,
            .phase = PendingTexturePhase::WaitUnbind,
        });
    }
}

void TextureManager::DestroyMaterial(uint32_t currentFrameIndex, uint32_t materialIndex)
{
    if (materialIndex == QR_NO_MATERIAL)
    {
        return;
    }

    {
        std::unique_lock<std::shared_mutex> lock(materialsMutex);
        const auto animIt = animatedMaterials.find(materialIndex);

        if (animIt != animatedMaterials.end())
        {
            AnimatedMaterial &anim = animIt->second;

            for (auto &material : anim.materialIndices)
            {
                DestroyMaterialTextures(currentFrameIndex, material);
                materials.erase(material);
            }

            animatedMaterials.erase(animIt);
        }
        else
        {
            const auto materialIt = materials.find(materialIndex);

            if (materialIt != materials.end())
            {
                DestroyMaterialTextures(currentFrameIndex, materialIt->second);
                materials.erase(materialIt);
            }
        }
    }

    if (observer)
    {
        observer->Remove(materialIndex);
    }

    for (auto &weakSubscriber : subscribers)
    {
        if (auto subscriber = weakSubscriber.lock())
        {
            subscriber->OnMaterialChange(materialIndex, EmptyMaterialTextures);
        }
    }
}

void TextureManager::CheckForHotReload(const std::function<VkCommandBuffer()> &getCmd, uint32_t frameIndex)
{
    if (observer && imageLoaderDev)
    {
        observer->CheckPathsAndReupload(getCmd, frameIndex, *this, imageLoaderDev.get());
    }
}

uint32_t TextureManager::InsertTexture(uint32_t frameIndex, VkImage image, VkImageView view,
                                       SamplerManager::Handle samplerHandle, const TextureImageSpec &spec,
                                       std::optional<QrTextureSwizzling> swizzling)
{
    (void)frameIndex;

    const uint32_t totalSlots = static_cast<uint32_t>(textures.size());
    uint32_t freeSlot = totalSlots;

    if (totalSlots > 0)
    {
        const uint32_t start = freeTextureSearchCursor < totalSlots ? freeTextureSearchCursor : 0u;
        for (uint32_t idx = start; idx < totalSlots; idx++)
        {
            if (textures[idx].image == VK_NULL_HANDLE && textures[idx].view == VK_NULL_HANDLE &&
                slotPendingDestroy[idx] == 0)
            {
                freeSlot = idx;
                break;
            }
        }
        if (freeSlot == totalSlots)
        {
            for (uint32_t idx = 0; idx < start; idx++)
            {
                if (textures[idx].image == VK_NULL_HANDLE && textures[idx].view == VK_NULL_HANDLE &&
                    slotPendingDestroy[idx] == 0)
                {
                    freeSlot = idx;
                    break;
                }
            }
        }
    }

    if (freeSlot == totalSlots)
    {
        Texture pending = {};
        pending.image = image;
        pending.view = view;
        pendingTextureDestroys.push_back(PendingTextureDestroy{
            .slot = UINT32_MAX,
            .texture = pending,
            .framesRemaining = MAX_FRAMES_IN_FLIGHT + 1u,
            .phase = PendingTexturePhase::WaitDestroy,
        });

        assert(false && "Too many textures");

        return EMPTY_TEXTURE_INDEX;
    }

    textures[freeSlot] = Texture
    {
        .image = image,
        .view = view,
        .samplerHandle = samplerHandle,
        .format = spec.format,
        .baseSize = spec.baseSize,
        .mipLevels = spec.mipLevels,
        .swizzling = swizzling,
    };

    freeTextureSearchCursor = (freeSlot + 1u < totalSlots) ? (freeSlot + 1u) : 0u;

    MarkDescDirty(freeSlot);

    return freeSlot;
}

void TextureManager::DestroyTexture(const Texture &texture)
{
    assert(texture.image != VK_NULL_HANDLE && texture.view != VK_NULL_HANDLE);
    textureUploader->DestroyImage(texture.image, texture.view);
}

MaterialTextures TextureManager::GetMaterialTexturesUnlocked(uint32_t materialIndex) const
{
    if (materialIndex == QR_NO_MATERIAL)
    {
        return EmptyMaterialTextures;
    }

    const auto animIt = animatedMaterials.find(materialIndex);

    if (animIt != animatedMaterials.end())
    {
        const AnimatedMaterial &anim = animIt->second;
        MaterialTextures result = GetMaterialTexturesUnlocked(anim.materialIndices[anim.currentFrame]);
        result.hasEmissive = result.hasEmissive || anim.anyFrameHasEmissive;
        return result;
    }

    const auto materialIt = materials.find(materialIndex);

    if (materialIt == materials.end())
    {
        return EmptyMaterialTextures;
    }

    return materialIt->second.textures;
}

MaterialTextures TextureManager::GetMaterialTextures(uint32_t materialIndex) const
{
    if (materialIndex == QR_NO_MATERIAL)
    {
        return EmptyMaterialTextures;
    }

    std::shared_lock<std::shared_mutex> lock(materialsMutex);
    return GetMaterialTexturesUnlocked(materialIndex);
}

std::array<MaterialTextures, 3> TextureManager::GetLayeredMaterialTextures(
    const QrLayeredMaterial &layered) const
{
    std::array<MaterialTextures, 3> result = {
        EmptyMaterialTextures,
        EmptyMaterialTextures,
        EmptyMaterialTextures,
    };
    const std::array<uint32_t, 3> ids = {
        layered.layerMaterials[0],
        layered.layerMaterials[1],
        layered.layerMaterials[2],
    };
    if (ids[0] == QR_NO_MATERIAL && ids[1] == QR_NO_MATERIAL && ids[2] == QR_NO_MATERIAL)
    {
        return result;
    }

    std::shared_lock<std::shared_mutex> lock(materialsMutex);
    for (size_t i = 0; i < ids.size(); ++i)
    {
        if (ids[i] == QR_NO_MATERIAL)
        {
            continue;
        }
        size_t match = i;
        for (size_t prev = 0; prev < i; ++prev)
        {
            if (ids[prev] == ids[i])
            {
                match = prev;
                break;
            }
        }
        result[i] = (match < i) ? result[match] : GetMaterialTexturesUnlocked(ids[i]);
    }
    return result;
}

VkBuffer TextureManager::GetTalCdfBuffer() const
{
    if (!talCdfBuffer)
    {
        return VK_NULL_HANDLE;
    }

    return talCdfBuffer->GetDeviceLocal();
}

VkDescriptorSet TextureManager::GetDescSet(uint32_t frameIndex) const
{
    return textureDesc != nullptr ? textureDesc->GetDescSet(frameIndex) : VK_NULL_HANDLE;
}

VkDescriptorSetLayout TextureManager::GetDescSetLayout() const
{
    return textureDesc != nullptr ? textureDesc->GetDescSetLayout() : VK_NULL_HANDLE;
}

void TextureManager::Subscribe(std::shared_ptr<IMaterialDependency> subscriber)
{
    subscribers.push_back(subscriber);
}

void TextureManager::Unsubscribe(const IMaterialDependency *subscriber)
{
    subscribers.remove_if([subscriber] (const std::weak_ptr<IMaterialDependency> &weakSubscriber)
    {
        if (const auto lockedSubscriber = weakSubscriber.lock())
        {
            return lockedSubscriber.get() == subscriber;
        }

        return true;
    });
}

uint32_t TextureManager::GetWaterNormalTextureIndex() const
{
    return waterNormalTextureIndex;
}

void TextureManager::SetRhiTextureTable(rhi::RhiTextureTable *pTable)
{
    if (rhiTextureTable == pTable)
    {
        return;
    }

    rhiTextureTable = pTable;

    if (rhiTextureTable != nullptr)
    {
        textureDesc.reset();
        MarkAllDescDirty();
    }
}
