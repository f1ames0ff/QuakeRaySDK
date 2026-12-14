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

#include "Framebuffers.h"
#include "UserFunction.h"
#include "FfxProviderSelection.h"

#include <memory>
#include <string>
#include <vector>

using ffxContext = void*;

namespace qray
{
    class RenderResolutionHelper;

    namespace FidelityFX
    {
        struct FfxApiFunctions;

        struct FsrReactiveMask
        {
            VkImage image = VK_NULL_HANDLE;
            VkFormat format = VK_FORMAT_UNDEFINED;
            uint32_t width = 0;
            uint32_t height = 0;
        };

        struct FsrApplyParams
        {
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            uint32_t frameIndex = 0;
            const Framebuffers *pFramebuffers = nullptr;
            const RenderResolutionHelper *pRenderResolution = nullptr;
            QrFloat2D jitterOffset = {};
            float timeDelta = 0.0f;
            float nearPlane = 0.0f;
            float farPlane = 0.0f;
            float fovVerticalRad = 0.0f;
            bool resetAccumulation = false;
            const FsrReactiveMask *pReactiveMask = nullptr;
        };

        // What identifies a live upscale context. Any difference - above all a different provider
        // (FSR 4.x ML <-> FSR 3.x analytical) - means the context has to be destroyed and created
        // again: providers keep their own history, resources and jitter sequence, and an ML context
        // must never be fed a frame recorded for the analytical one or vice versa.
        struct FsrContextKey
        {
            const FfxApiFunctions *api = nullptr;
            uint64_t versionId = 0;
            uint32_t renderWidth = 0;
            uint32_t renderHeight = 0;
            uint32_t displayWidth = 0;
            uint32_t displayHeight = 0;
            bool     hdr = false;

            bool operator==(const FsrContextKey &o) const
            {
                return api == o.api && versionId == o.versionId && renderWidth == o.renderWidth &&
                       renderHeight == o.renderHeight && displayWidth == o.displayWidth &&
                       displayHeight == o.displayHeight && hdr == o.hdr;
            }
            bool operator!=(const FsrContextKey &o) const { return !(*this == o); }
        };

        class FSR : public IFramebuffersDependency
        {
        public:
            FSR(VkDevice device, VkPhysicalDevice physDevice, UserPrint* pUserPrint);
            ~FSR() override;

            FSR(const FSR& other) = delete;
            FSR(FSR&& other) noexcept = delete;
            FSR& operator=(const FSR& other) = delete;
            FSR& operator=(FSR&& other) noexcept = delete;

            // QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4 (ML 4.x+ only) or _AMD_FSR3 (3.x only);
            // any other technique destroys the context. A change of the resolved provider recreates
            // the context (after a device idle) and resets the accumulation on the next dispatch.
            void SetUpscaleVersion(QrRenderUpscaleTechnique technique);
            void SetHdrDisplayActive(bool active);
            void OnFramebuffersSizeChange(const ResolutionState& resolutionState) override;

            FramebufferImageIndex Apply(const FsrApplyParams& params);

            FramebufferImageIndex Apply(
                VkCommandBuffer cmd,
                uint32_t frameIndex,
                const std::shared_ptr<Framebuffers>& framebuffers,
                const RenderResolutionHelper& renderResolution,
                QrFloat2D jitterOffset,
                float timeDelta,
                float nearPlane,
                float farPlane,
                float fovVerticalRad,
                bool resetAccumulation);

            static QrFloat2D GetJitter(const ResolutionState& resolutionState, uint32_t frameId);

            bool IsUpscaleVersionAvailable(QrRenderUpscaleTechnique technique) const;

            // The provider of the live context ("4.1.2", "3.1.6"), empty when there is none.
            const std::string &GetActiveProviderName() const { return m_activeProviderName; }
            FfxProviderFamily GetActiveProviderFamily() const { return GetFfxProviderFamily(m_activeProviderName); }

            // Incremented whenever a context is (re)created. Frame generation compares it to reset
            // its own interpolation history on the frame the upscaler changed.
            uint64_t GetContextGeneration() const { return m_contextGeneration; }

            static bool IsFsrTechnique(QrRenderUpscaleTechnique technique);

        private:
            void EnsureContext();
            void RecreateContext(const FsrContextKey &key, const FfxProviderVersion &selected);
            bool TryCreateContext(const FfxApiFunctions *ffx, uint64_t versionId);
            void DestroyContext(bool waitIdle);
            std::vector<FfxProviderVersion> QueryVersions() const;
            int SelectVersionIndex(const std::vector<FfxProviderVersion> &versions) const;
            void Log(const char *message) const;

            VkDevice m_device;
            VkPhysicalDevice m_physDevice;
            UserPrint* m_pUserPrint;
            ffxContext m_context;
            const FfxApiFunctions *m_activeFfx;
            QrRenderUpscaleTechnique m_requestedTechnique;
            uint32_t m_renderWidth;
            uint32_t m_renderHeight;
            uint32_t m_displayWidth;
            uint32_t m_displayHeight;
            bool m_hasSize;
            bool m_loggedFirstDispatch;
            bool m_hdrDisplayActive;
            bool m_historyResetPending;
            uint64_t m_contextGeneration;
            FsrContextKey m_activeKey;
            FsrContextKey m_failedKey;
            std::string m_activeProviderName;
            mutable std::vector<FfxProviderVersion> m_versionCache;
            mutable bool m_versionsQueried = false;
            // FFX descriptor storage that must outlive the context (FSR.cpp); kept opaque so this
            // header does not pull the FFX headers into every renderer translation unit.
            struct FfxState;
            std::unique_ptr<FfxState> m_ffx;
            static inline ffxContext s_contextForJitter = nullptr;
            static inline const FfxApiFunctions *s_ffxForJitter = nullptr;
        };
    }
}
