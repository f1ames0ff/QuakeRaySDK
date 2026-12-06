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

#include "RHI/RhiLightSetAccess.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace
{

using qray::rhi::LightSetAccess;
using qray::rhi::LightSetBindingBit;
using qray::rhi::LightSetBindingIsTexture;
using qray::rhi::LightSetBindingIsUav;
using qray::rhi::LightSetIsAsyncComputeProfile;
using qray::rhi::LightSetUavCount;
using qray::rhi::LightSetWriteMask;

int gFailures = 0;
int gChecks = 0;

void Check(bool cond, const char *pExpr, const std::string &detail = {})
{
    gChecks++;
    if (!cond)
    {
        gFailures++;
        if (detail.empty())
        {
            std::fprintf(stderr, "FAIL: %s\n", pExpr);
        }
        else
        {
            std::fprintf(stderr, "FAIL: %s (%s)\n", pExpr, detail.c_str());
        }
    }
}

void TestProfileMasksAndCounts()
{
    Check(LightSetUavCount(LightSetAccess::ReadOnly) == 0u, "ReadOnly exposes 0 UAVs");
    Check(LightSetWriteMask(LightSetAccess::ReadOnly) == 0u, "ReadOnly mask is 0");
    Check(LightSetUavCount(LightSetAccess::DirectRestir) == 2u, "DirectRestir exposes 2 UAVs");
    Check(LightSetUavCount(LightSetAccess::IndirectWrc) == 3u, "IndirectWrc exposes 3 UAVs");
    Check(LightSetUavCount(LightSetAccess::FinalGatherClaim) == 1u, "FinalGatherClaim exposes 1 UAV");
    Check(LightSetUavCount(LightSetAccess::WrcWarmup) == 1u, "WrcWarmup exposes 1 UAV");
    Check(LightSetUavCount(LightSetAccess::FroxelFill) == 1u, "FroxelFill exposes 1 UAV");
    Check(LightSetUavCount(LightSetAccess::LightVolumeWriter) == 8u, "LightVolumeWriter exposes 8 UAVs");

    // Only the light-volume writer uses storage images for the octa atlases; every graphics-queue
    // consumer reads them as sampled Texture2D SRVs.
    for (uint32_t i = 0u; i < qray::rhi::LIGHT_SET_ACCESS_COUNT; i++)
    {
        const auto access = static_cast<LightSetAccess>(i);
        const bool expectOctaUav = (access == LightSetAccess::LightVolumeWriter);
        Check(LightSetBindingIsUav(access, BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR) == expectOctaUav,
              "octa color UAV only in LightVolumeWriter");
        Check(LightSetBindingIsUav(access, BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS) == expectOctaUav,
              "octa vis UAV only in LightVolumeWriter");
        Check(LightSetIsAsyncComputeProfile(access) == expectOctaUav,
              "only LightVolumeWriter omits Pixel for async compute");
    }

    // LightVolumeWriter never writes lightStats (6), ReSTIR reservoirs (17), or froxels (20).
    Check(!LightSetBindingIsUav(LightSetAccess::LightVolumeWriter, BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS),
          "LightVolumeWriter binds lightStats as SRV");
    Check(!LightSetBindingIsUav(LightSetAccess::LightVolumeWriter, BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS),
          "LightVolumeWriter binds restirReservoirs as SRV");
    Check(!LightSetBindingIsUav(LightSetAccess::LightVolumeWriter, BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS),
          "LightVolumeWriter binds transparencyFroxels as SRV");

    // All read-only consumers map to ReadOnly (0 UAVs).
    namespace C = qray::rhi::LightSetConsumer;
    Check(C::GiUpscale == LightSetAccess::ReadOnly, "GiUpscale is ReadOnly");
    Check(C::IndirectSpecular == LightSetAccess::ReadOnly, "IndirectSpecular is ReadOnly");
    Check(C::ReflRefr == LightSetAccess::ReadOnly, "ReflRefr is ReadOnly");
    Check(C::RasterOverlay == LightSetAccess::ReadOnly, "RasterOverlay is ReadOnly");
    Check(C::VolumetricSmoke == LightSetAccess::ReadOnly, "VolumetricSmoke is ReadOnly");
    Check(C::GpuParticles == LightSetAccess::ReadOnly, "GpuParticles is ReadOnly");
    Check(C::DirectTrace == LightSetAccess::DirectRestir, "DirectTrace is DirectRestir");
    Check(C::IndirectTrace == LightSetAccess::IndirectWrc, "IndirectTrace is IndirectWrc");
    Check(C::FinalGather == LightSetAccess::FinalGatherClaim, "FinalGather is FinalGatherClaim");
    Check(C::WrcWarmupShade == LightSetAccess::WrcWarmup, "WrcWarmupShade is WrcWarmup");
    Check(C::LightShaftVolume == LightSetAccess::FroxelFill, "LightShaftVolume is FroxelFill");
    Check(C::LightVolume == LightSetAccess::LightVolumeWriter, "LightVolume is LightVolumeWriter");

    uint32_t seenMask = 0u;
    uint32_t textureCount = 0u;
    for (uint32_t b : qray::rhi::LIGHT_SET_WRITABLE_BINDINGS)
    {
        const uint32_t bit = LightSetBindingBit(b);
        Check(bit != 0u && (seenMask & bit) == 0u, "writable bindings are unique and < 32");
        seenMask |= bit;
        textureCount += LightSetBindingIsTexture(b) ? 1u : 0u;
    }
    Check(textureCount == 2u, "exactly two writable bindings are textures (octa color & vis)");
}

struct ReflectedDescriptor
{
    std::string kind;
    std::string storageClass;
};

bool ParseLightSetDescriptors(const std::string &path, uint32_t lightSetIndex,
                              std::map<uint32_t, ReflectedDescriptor> &outDescriptors)
{
    std::ifstream in(path);
    if (!in.is_open())
    {
        return false;
    }

    const std::string setPrefix = "=== descriptor set " + std::to_string(lightSetIndex) + " binding ";
    std::string line;
    while (std::getline(in, line))
    {
        if (line.rfind(setPrefix, 0) != 0)
        {
            continue;
        }
        const std::string tail = line.substr(setPrefix.size());
        const size_t colonPos = tail.find(':');
        const uint32_t binding = static_cast<uint32_t>(std::strtoul(tail.c_str(), nullptr, 10));

        std::string value;
        if (!std::getline(in, value))
        {
            break;
        }
        if (colonPos == std::string::npos)
        {
            outDescriptors[binding].kind = value;
        }
        else if (tail.find("storage class", colonPos) != std::string::npos)
        {
            outDescriptors[binding].storageClass = value;
        }
    }
    return true;
}

bool IsSampledImageKind(const std::string &kind)
{
    return kind.rfind("image:2D:0:0:0:1:", 0) == 0;
}

bool IsStorageImageKind(const std::string &kind)
{
    return kind.rfind("image:2D:0:0:0:2:", 0) == 0;
}

struct ShaderProfileExpectation
{
    const char *pReflectionFile;
    uint32_t lightSetIndex;
    LightSetAccess profile;
};

void VerifyShaderReflection(const std::string &reflectionDir, const ShaderProfileExpectation &spec)
{
    std::map<uint32_t, ReflectedDescriptor> descriptors;
    const std::string fullPath = reflectionDir + "/" + spec.pReflectionFile;
    Check(ParseLightSetDescriptors(fullPath, spec.lightSetIndex, descriptors),
          "open shader reflection", fullPath);

    for (uint32_t binding : qray::rhi::LIGHT_SET_WRITABLE_BINDINGS)
    {
        const auto it = descriptors.find(binding);
        if (it == descriptors.end())
        {
            continue;
        }
        const bool allowedUav = LightSetBindingIsUav(spec.profile, binding);
        const std::string tag = std::string(spec.pReflectionFile) + " b" + std::to_string(binding) +
                                " kind=" + it->second.kind;

        if (LightSetBindingIsTexture(binding))
        {
            if (allowedUav)
            {
                Check(IsStorageImageKind(it->second.kind),
                      "writer octa atlas must be storage image (RWTexture2D)", tag);
            }
            else
            {
                Check(IsSampledImageKind(it->second.kind),
                      "reader octa atlas must be sampled image (Texture2D)", tag);
            }
            continue;
        }

        // Binding 6 (q2LightStats) is declared via Q2LightLists.hlsli in CmLightVolumeShade and
        // CmWrcWarmupShade (which only read it via q2SampleClusterLights); read-only consumers and
        // FinalGather/FroxelFill must not reference it at all.
        if (binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS && !allowedUav)
        {
            const bool allowLegacyReadOnlyStats =
                spec.profile == LightSetAccess::LightVolumeWriter ||
                spec.profile == LightSetAccess::WrcWarmup;
            Check(allowLegacyReadOnlyStats,
                  "non-Q2LightLists consumer must not reference q2LightStats", tag);
            continue;
        }

        if (!allowedUav)
        {
            Check(it->second.kind == "struct nonwritable",
                  "read-only binding must be NonWritable StructuredBuffer in SPIR-V", tag);
        }
    }
}

void TestReflectionParity(const std::string &reflectionDir)
{
    namespace C = qray::rhi::LightSetConsumer;
    const ShaderProfileExpectation kSpecs[] =
    {
        { "CmGiUpscaleTemporal.comp.txt",      2u, C::GiUpscale },
        { "CmIndirectSpecularSsrRt.comp.txt",  6u, C::IndirectSpecular },
        { "RtQ2ReflectRefract.rgen.txt",       6u, C::ReflRefr },
        { "RsGpuFluidResolve.frag.txt",        2u, C::GpuParticles },
        { "RsGpuParticle.frag.txt",            5u, C::GpuParticles },
        { "RsGpuParticle.vert.txt",            5u, C::GpuParticles },
        { "RsSmoke.vert.txt",                  6u, C::RasterOverlay },
        { "RsSmoke.frag.txt",                  6u, C::RasterOverlay },
        { "RsParticle.vert.txt",               6u, C::RasterOverlay },
        { "RsParticle.frag.txt",               6u, C::RasterOverlay },
        { "RsParticlePoints.vert.txt",         6u, C::RasterOverlay },
        { "CmSmokeLight.comp.txt",             3u, C::VolumetricSmoke },
        { "RtRaygenDirect.rgen.txt",           6u, C::DirectTrace },
        { "RtRaygenDirectInitial.rgen.txt",    6u, C::DirectTrace },
        { "RtQ2Indirect.rgen.txt",             6u, C::IndirectTrace },
        { "CmFinalGather.comp.txt",            6u, C::FinalGather },
        { "CmWrcWarmupShade.comp.txt",         6u, C::WrcWarmupShade },
        { "CmLightShaftVolume.comp.txt",       5u, C::LightShaftVolume },
        { "CmLightVolumeTrace.comp.txt",       6u, C::LightVolume },
        { "CmPrepareWrcIndirect.comp.txt",     6u, C::LightVolume },
        { "CmLightVolumeShade.comp.txt",       6u, C::LightVolume },
        { "CmLightVolumeIntegrate.comp.txt",   6u, C::LightVolume },
    };

    for (const ShaderProfileExpectation &spec : kSpecs)
    {
        VerifyShaderReflection(reflectionDir, spec);
    }
}

} // namespace

int main(int argc, char **argv)
{
    TestProfileMasksAndCounts();

    if (argc >= 2 && argv[1] != nullptr && argv[1][0] != '\0')
    {
        TestReflectionParity(argv[1]);
    }
    else
    {
        Check(false, "missing Reflection/HLSL directory argument");
    }

    if (gFailures != 0)
    {
        std::fprintf(stderr, "LightSetAccessTests FAILED (%d/%d checks failed)\n", gFailures, gChecks);
        return 1;
    }

    std::printf("LightSetAccessTests PASSED (%d checks)\n", gChecks);
    return 0;
}
