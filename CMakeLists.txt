# ============================================================================
# qray renderer, vendored into QuakeRay. Built as a STATIC library and
# linked into QuakeRay. The public QR_* API stays an internal interface
# (plain function calls).
# ============================================================================
cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(qray_renderer VERSION 0.98.1 LANGUAGES C CXX)
    set(QR_RENDERER_STANDALONE ON)
else()
    set(QR_RENDERER_STANDALONE OFF)
endif()

include(GNUInstallDirs)

# FidelityFX SDK 2.4 headers (MIT-licensed open-source subset) are vendored under
# Source/FidelityFX_SDK_2.4/Kits/FidelityFX so the SDK compiles without any
# proprietary blobs or hard FFX library linkage. At runtime, FfxApiLoader loads
# the side-by-side signed AMD loader (FSR 4.x / FG 4.x) or the open-source
# provider built by Source/FidelityFX_SDK_1.1.4/{linux,windows}/build_provider.*.
if(NOT DEFINED QR_FFX_SDK_ROOT OR QR_FFX_SDK_ROOT STREQUAL "")
    set(QR_FFX_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/Source/FidelityFX_SDK_2.4/Kits/FidelityFX"
        CACHE PATH "FidelityFX SDK 2.4 source root (contains api/, upscalers/, framegeneration/)")
endif()
file(TO_CMAKE_PATH "${QR_FFX_SDK_ROOT}" QR_FFX_SDK_ROOT)

set(QR_FFX_HEADERS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/Source/FidelityFX_SDK_2.4/Kits/FidelityFX")
if(EXISTS "${QR_FFX_SDK_ROOT}/api/include/ffx_api.h")
    set(QR_FFX_HEADERS_ROOT "${QR_FFX_SDK_ROOT}")
endif()

set(QR_FFX_INCLUDE_DIR "${QR_FFX_HEADERS_ROOT}/api/include")
set(QR_FFX_INCLUDE_DIRS
    "${QR_FFX_HEADERS_ROOT}/api/include"
    "${QR_FFX_HEADERS_ROOT}/upscalers/include"
    "${QR_FFX_HEADERS_ROOT}/framegeneration/include")

if(WIN32)
    set(QR_FFX_VK_LIBRARY "${CMAKE_BINARY_DIR}/ffx/amd_fidelityfx_vk.lib"
        CACHE FILEPATH "Source-built amd_fidelityfx_vk import library")
    set(QR_FFX_VK_RUNTIME_DLL "${CMAKE_BINARY_DIR}/ffx/amd_fidelityfx_vk.dll"
        CACHE FILEPATH "Source-built amd_fidelityfx_vk runtime DLL")
else()
    set(QR_FFX_VK_SO "${CMAKE_BINARY_DIR}/ffx/libamd_fidelityfx_vk.so"
        CACHE FILEPATH "Source-built libamd_fidelityfx_vk.so")
endif()

set(renderer_CXX_STANDARD 20)

option(QR_BUILD_AUDIO "Build the QuakeRaySDK OpenAL Soft acoustics/HRTF library" ON)
option(QR_BUILD_DISMEMBER "Build QuakeRaySDK rig, dismemberment preset, mesh cutter and rig baker library" ON)
option(QR_BUILD_PHYSICS "Build QuakeRaySDK optional Jolt physics/ragdoll/chunks library" ON)
set(QR_JOLT_SOURCE_DIR "" CACHE PATH "Optional path to JoltPhysics source tree (containing Build/CMakeLists.txt)")

# The renderer source + public headers + shaders live in this folder.
set(renderer_PUBLIC_HEADERS
    Include/qray/qray.h
    Include/qray/host_contract.h
    Include/qray/gpu_context.h
    Include/qray/profiler.h
    Include/qray/profiler_overlay.h)

set(renderer_SOURCES
    Source/qray.cpp
    Source/HostContracts.cpp
    Source/GpuContext.cpp
    Source/Profiler/Profiler.cpp
    Source/Profiler/ProfilerCsv.cpp
    Source/Profiler/ProfilerSnapshot.cpp
    Source/VulkanDevice.cpp
    Source/VulkanDevice_Init.cpp
    Source/Buffer.cpp
    Source/Scene.cpp
    Source/PhysicalDevice.cpp
    Source/Queues.cpp
    Source/Swapchain.cpp
    Source/GlobalUniform.cpp
    Source/CommandBufferManager.cpp
    Source/ShaderManager.cpp
    Source/VertexCollector.cpp
    Source/ASManager.cpp
    Source/VertexCollectorFilter.cpp
    Source/ASBuilder.cpp
    Source/ScratchBuffer.cpp
    Source/Utils.cpp
    Source/Common.cpp
    Source/Matrix.cpp
    Source/SpatialFrame.cpp
    Source/RasterizedDataCollector.cpp
    Source/Vma/vk_mem_alloc_imp.cpp
    Source/ImageLoader.cpp
    Source/TextureManager.cpp
    Source/MemoryAllocator.cpp
    Source/SamplerManager.cpp
    Source/TextureOverrides.cpp
    Source/TextureDescriptors.cpp
    Source/TextureUploader.cpp
    Source/VertexCollectorFilterType.cpp
    Source/Generated/ShaderCommonCFramebuf.cpp
    Source/Framebuffers.cpp
    Source/BlueNoise.cpp
    Source/Tonemapping.cpp
    Source/LightManager.cpp
    Source/AutoBuffer.cpp
    Source/ASComponent.cpp
    Source/CubemapManager.cpp
    Source/CubemapUploader.cpp
    Source/GeomInfoManager.cpp
    Source/VisibilityChunkGraph.cpp
    Source/OpacityMicromap.cpp
    Source/UserFunction.cpp
    Source/QrException.cpp
    Source/DLSS.cpp
    Source/FfxApiLoader.cpp
    Source/FfxSpirvLegalize.cpp
    Source/FrameGeneration.cpp
    Source/MlDeviceFeatures.cpp
    Source/HaltonSequence.cpp
    Source/DecalManager.cpp
    Source/Stb/stb_image.cpp
    Source/ImageLoaderDev.cpp
    Source/PortalList.cpp
    Source/TextureObserver.cpp
    Source/RayStats.cpp
    Source/ScreenLiquids.cpp
    Source/VolumetricSmoke.cpp
    Source/UnderwaterLiquidClouds.cpp
    Source/UnderwaterBubbles.cpp
    Source/RHI/NvrhiContext.cpp
    Source/RHI/NvrhiFrameSkeleton.cpp
    Source/RHI/NvrhiRequirements.cpp
    Source/RHI/RhiAccelStructs.cpp
    Source/RHI/RhiBloomPass.cpp
    Source/RHI/RhiCloudsPass.cpp
    Source/RHI/RhiCloudShadowBinding.cpp
    Source/RHI/RhiCommandRecorder.cpp
    Source/RHI/RhiDecalPass.cpp
    Source/RHI/RhiDescriptors.cpp
    Source/RHI/RhiDistortionPass.cpp
    Source/RHI/RhiFrameContext.cpp
    Source/RHI/RhiFsrPass.cpp
    Source/RHI/RhiMotionBlurPass.cpp
    Source/RHI/RhiPipeline.cpp
    Source/RHI/RhiPostEffectPass.cpp
    Source/RHI/RhiProceduralSkyPass.cpp
    Source/RHI/RhiRasterSkyPass.cpp
    Source/RHI/RhiRasterOverlayPass.cpp
    Source/RHI/RhiRtComposePass.cpp
    Source/RHI/RhiRtDirectPass.cpp
    Source/RHI/RhiRtGodRaysPass.cpp
    Source/RHI/RhiLightShaftVolumePass.cpp
    Source/RHI/RhiVolumetricSmokePass.cpp
    Source/RHI/RhiGpuParticlePass.cpp
    Source/LiquidSplash.cpp
    Source/LiquidWaveMesh.cpp
    Source/RHI/RhiLiquidWaveBinding.cpp
    Source/RHI/RhiLiquidWavePass.cpp
    Source/RHI/RhiSubdPass.cpp
    Source/RHI/RhiSurfaceStainBinding.cpp
    Source/RHI/RhiSurfaceStainPass.cpp
    Source/SubdivisionCache.cpp
    Source/SubdivisionMesh.cpp
    Source/RHI/RhiWaterCausticsPass.cpp
    Source/RHI/RhiWaterMurkPass.cpp
    Source/RHI/RhiRtIndirectPass.cpp
    Source/RHI/RhiIdTech8GiPass.cpp
    Source/RHI/RhiIdTech8Specular.cpp
    Source/RHI/RhiRtPrimaryPass.cpp
    Source/RHI/RhiRtReflRefrPass.cpp
    Source/RHI/RhiShadowMapPass.cpp
    Source/RHI/RhiSkyPass.cpp
    Source/RHI/RhiResources.cpp
    Source/RHI/RhiTextureSource.cpp
    Source/RHI/RhiTextureTable.cpp
    Source/RHI/RhiUiPass.cpp
    Source/LightGrid.cpp
    Source/LightVolume.cpp
    Source/RadianceCache.cpp
    Source/TransparencyFroxelVolume.cpp
)

set(renderer_KTX_FOLDER Source/KTX/lib)
set(renderer_KTX_SOURCES
    "${renderer_KTX_FOLDER}/texture.c"
    "${renderer_KTX_FOLDER}/texture1.c"
    "${renderer_KTX_FOLDER}/texture2.c"
    "${renderer_KTX_FOLDER}/hashlist.c"
    "${renderer_KTX_FOLDER}/checkheader.c"
    "${renderer_KTX_FOLDER}/swap.c"
    "${renderer_KTX_FOLDER}/memstream.c"
    "${renderer_KTX_FOLDER}/filestream.c"
    "${renderer_KTX_FOLDER}/vkloader.c"
    "${renderer_KTX_FOLDER}/vk_funcs.c"
    "${renderer_KTX_FOLDER}/basisu/zstd/zstd.c"
    "${renderer_KTX_FOLDER}/dfdutils/createdfd.c"
    "${renderer_KTX_FOLDER}/dfdutils/interpretdfd.c"
    "${renderer_KTX_FOLDER}/dfdutils/queries.c"
    "${renderer_KTX_FOLDER}/dfdutils/vk2dfd.c"
)

# Static build: the QR_* functions are plain internal calls, not exports.
# qray.h turns QRAPI into an empty macro when QR_STATIC is defined.
add_compile_definitions(
    QR_STATIC
    # KTX-Software
    KHRONOS_STATIC
    LIBKTX
)

if(WIN32)
    add_compile_definitions(
        QR_USE_SURFACE_WIN32
        VK_USE_PLATFORM_WIN32_KHR
        NOMINMAX
        QR_USE_FSR3
    )
else()
    add_compile_definitions(QR_USE_SURFACE_XLIB)
    set_source_files_properties(Source/VulkanDevice_Init.cpp
        PROPERTIES COMPILE_DEFINITIONS "VK_USE_PLATFORM_XLIB_KHR")
endif()

if(WIN32)
    # DLSS stays optional (off by default, matching the current qray build)
    option(QR_WITH_NVIDIA_DLSS "Build qray with Nvidia DLSS" OFF)
    if(QR_WITH_NVIDIA_DLSS)
        add_compile_definitions(QR_USE_NVIDIA_DLSS)
        if(DEFINED ENV{DLSS_SDK_PATH})
            target_include_directories(renderer PRIVATE "$ENV{DLSS_SDK_PATH}/include")
            add_compile_definitions(NV_WINDOWS)
            if(CMAKE_BUILD_TYPE STREQUAL "Debug")
                target_link_libraries(renderer PRIVATE "$ENV{DLSS_SDK_PATH}/lib/Windows_x86_64/x86_64/nvsdk_ngx_d_dbg.lib")
            else()
                target_link_libraries(renderer PRIVATE "$ENV{DLSS_SDK_PATH}/lib/Windows_x86_64/x86_64/nvsdk_ngx_d.lib")
            endif()
        else()
            message(FATAL_ERROR "QR_WITH_NVIDIA_DLSS is ON but DLSS_SDK_PATH is not set")
        endif()
    endif()
endif()

option(QR_BUILD_TESTS "Build headless renderer GPU regression tests" OFF)
option(QR_BUILD_EDITOR "Build the standalone QuakeRay editor" OFF)
option(QR_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)
if(QR_RENDERER_STANDALONE)
    if(QR_BUILD_TESTS)
        enable_testing()
    endif()
    if(NOT WIN32)
        link_libraries(m dl pthread)
    endif()
    if(QR_ENABLE_SANITIZERS AND NOT MSVC)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
        add_link_options(-fsanitize=address,undefined)
    endif()

    find_package(Vulkan REQUIRED)

    if(NOT TARGET nvrhi)
        if(NOT DEFINED QR_NVRHI_SOURCE_DIR)
            set(QR_NVRHI_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/nvrhi")
        endif()
        file(TO_CMAKE_PATH "${QR_NVRHI_SOURCE_DIR}" QR_NVRHI_SOURCE_DIR)

        if(NOT EXISTS "${QR_NVRHI_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "NVRHI was not found. Set QR_NVRHI_SOURCE_DIR to the NVRHI source tree "
                "or provide an existing nvrhi target.")
        endif()

        set(QR_NVRHI_HEADER "${QR_NVRHI_SOURCE_DIR}/include/nvrhi/nvrhi.h")
        if(EXISTS "${QR_NVRHI_HEADER}")
            file(READ "${QR_NVRHI_HEADER}" QR_NVRHI_HEADER_TEXT)
            if(QR_NVRHI_HEADER_TEXT MATCHES
                "c_MaxBindingLayouts[ \t\r\n]*=[ \t\r\n]*([0-9]+)")
                if(CMAKE_MATCH_1 LESS 13)
                    message(FATAL_ERROR
                        "QuakeRaySDK requires NVRHI c_MaxBindingLayouts >= 13. "
                        "Apply cmake/nvrhi-max-binding-layouts.patch or use a compatible NVRHI fork.")
                endif()
            else()
                message(FATAL_ERROR
                    "Could not read nvrhi::c_MaxBindingLayouts from ${QR_NVRHI_HEADER}.")
            endif()
        endif()

        set(NVRHI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
        set(NVRHI_INSTALL OFF CACHE BOOL "" FORCE)
        set(NVRHI_WITH_VULKAN ON CACHE BOOL "" FORCE)
        set(NVRHI_WITH_DX11 OFF CACHE BOOL "" FORCE)
        set(NVRHI_WITH_DX12 OFF CACHE BOOL "" FORCE)
        set(NVRHI_WITH_VALIDATION ON CACHE BOOL "" FORCE)
        set(NVRHI_FETCH_VULKAN_HEADERS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${QR_NVRHI_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/nvrhi")
    endif()
endif()

if(QR_BUILD_TESTS)
    add_executable(qray_profiler_tests Tests/ProfilerTests.cpp
        Source/Profiler/Profiler.cpp Source/Profiler/ProfilerCsv.cpp Source/Profiler/ProfilerSnapshot.cpp)
    target_include_directories(qray_profiler_tests PRIVATE Include Source/Profiler)
    target_compile_features(qray_profiler_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_profiler_tests PRIVATE QR_STATIC)
    find_package(Threads REQUIRED)
    target_link_libraries(qray_profiler_tests PRIVATE Threads::Threads)
    add_test(NAME qray_profiler_tests COMMAND qray_profiler_tests)

    add_executable(qray_host_contract_tests Tests/HostContractTests.cpp Source/HostContracts.cpp)
    target_compile_features(qray_host_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_host_contract_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_host_contract_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_host_contract_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_host_contract_tests PRIVATE Include)
    add_test(NAME qray_host_contract_tests COMMAND qray_host_contract_tests)
    set_tests_properties(qray_host_contract_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_gpu_context_tests Tests/GpuContextTests.cpp Source/GpuContext.cpp)
    target_compile_features(qray_gpu_context_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_gpu_context_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_gpu_context_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_gpu_context_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_gpu_context_tests PRIVATE Include)
    target_link_libraries(qray_gpu_context_tests PRIVATE Vulkan::Vulkan nvrhi)
    add_test(NAME qray_gpu_context_tests COMMAND qray_gpu_context_tests)
    set_tests_properties(qray_gpu_context_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_ffx_loader_tests Tests/FfxLoaderAndQueuesTests.cpp Source/FfxApiLoader.cpp Source/FfxSpirvLegalize.cpp)
    target_compile_features(qray_ffx_loader_tests PRIVATE cxx_std_20)
    target_include_directories(qray_ffx_loader_tests SYSTEM PRIVATE ${QR_FFX_INCLUDE_DIRS})
    target_include_directories(qray_ffx_loader_tests PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    target_link_libraries(qray_ffx_loader_tests PRIVATE Vulkan::Vulkan)
    add_test(NAME qray_ffx_loader_tests COMMAND qray_ffx_loader_tests)
    set_tests_properties(qray_ffx_loader_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_readback_api_tests Tests/ReadbackApiTests.cpp)
    target_compile_features(qray_readback_api_tests PRIVATE cxx_std_20)
    target_include_directories(qray_readback_api_tests PRIVATE Include)
    add_test(NAME qray_readback_api_tests COMMAND qray_readback_api_tests)
    set_tests_properties(qray_readback_api_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_swapchain_policy Tests/SwapchainPolicyTests.cpp)
    target_compile_features(qray_swapchain_policy PRIVATE cxx_std_20)
    target_include_directories(qray_swapchain_policy PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    add_test(NAME qray_swapchain_policy COMMAND qray_swapchain_policy)
    set_tests_properties(qray_swapchain_policy PROPERTIES TIMEOUT 30)

    add_executable(qray_effects_policy Tests/EffectsPolicyTests.cpp)
    target_compile_features(qray_effects_policy PRIVATE cxx_std_20)
    target_compile_definitions(qray_effects_policy PRIVATE QR_STATIC)
    target_include_directories(qray_effects_policy PRIVATE Include)
    add_test(NAME qray_effects_policy COMMAND qray_effects_policy)
    set_tests_properties(qray_effects_policy PROPERTIES TIMEOUT 30)

    add_executable(qray_sampler_filter_tests Tests/SamplerFilterTests.cpp)
    target_compile_features(qray_sampler_filter_tests PRIVATE cxx_std_20)
    target_include_directories(qray_sampler_filter_tests PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    add_test(NAME qray_sampler_filter_tests COMMAND qray_sampler_filter_tests)
    set_tests_properties(qray_sampler_filter_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_spatial_contract_tests Tests/SpatialContractTests.cpp Source/SpatialFrame.cpp)
    target_compile_features(qray_spatial_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_spatial_contract_tests PRIVATE QR_STATIC)
    target_include_directories(qray_spatial_contract_tests PRIVATE Include Source)
    add_test(NAME qray_spatial_contract_tests COMMAND qray_spatial_contract_tests)
    set_tests_properties(qray_spatial_contract_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_visibility_chunk_graph_tests
        Tests/VisibilityChunkGraphTests.cpp
        Source/VisibilityChunkGraph.cpp
        Source/Matrix.cpp)
    target_compile_features(qray_visibility_chunk_graph_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_visibility_chunk_graph_tests PRIVATE QR_STATIC)
    target_include_directories(qray_visibility_chunk_graph_tests PRIVATE Include Source)
    add_test(NAME qray_visibility_chunk_graph_tests COMMAND qray_visibility_chunk_graph_tests)
    set_tests_properties(qray_visibility_chunk_graph_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_fx_culling_tests
        Tests/FxCullingTests.cpp
        Source/Matrix.cpp
        Source/VolumetricSmoke.cpp
        editor/EditorOverlayPipeline.cpp)
    target_compile_features(qray_fx_culling_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_fx_culling_tests PRIVATE QR_STATIC)
    target_include_directories(qray_fx_culling_tests PRIVATE Include Source editor ${Vulkan_INCLUDE_DIRS})
    if(MSVC)
        target_link_options(qray_fx_culling_tests PRIVATE /OPT:REF)
    else()
        target_compile_options(qray_fx_culling_tests PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(qray_fx_culling_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME qray_fx_culling_tests COMMAND qray_fx_culling_tests)
    set_tests_properties(qray_fx_culling_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_light_chunk_culling_tests
        Tests/LightChunkCullingTests.cpp
        Source/LightGrid.cpp)
    target_compile_features(qray_light_chunk_culling_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_light_chunk_culling_tests PRIVATE QR_STATIC)
    target_include_directories(qray_light_chunk_culling_tests PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    add_test(NAME qray_light_chunk_culling_tests COMMAND qray_light_chunk_culling_tests)
    set_tests_properties(qray_light_chunk_culling_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_distortion_tests Tests/DistortionTests.cpp)
    target_compile_features(qray_distortion_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_distortion_tests PRIVATE QR_STATIC)
    target_include_directories(qray_distortion_tests PRIVATE Include Source)
    add_test(NAME qray_distortion_tests COMMAND qray_distortion_tests)
    set_tests_properties(qray_distortion_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_screen_liquids_tests Tests/ScreenLiquidsTests.cpp Source/ScreenLiquids.cpp)
    target_compile_features(qray_screen_liquids_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_screen_liquids_tests PRIVATE QR_STATIC)
    target_include_directories(qray_screen_liquids_tests PRIVATE Include Source)
    add_test(NAME qray_screen_liquids_tests COMMAND qray_screen_liquids_tests)
    set_tests_properties(qray_screen_liquids_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_liquid_wave_tests Tests/LiquidWaveTests.cpp
        Source/LiquidWaveMesh.cpp Source/SpatialFrame.cpp)
    target_compile_features(qray_liquid_wave_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_liquid_wave_tests PRIVATE QR_STATIC)
    target_include_directories(qray_liquid_wave_tests PRIVATE Include Source)
    add_test(NAME qray_liquid_wave_tests COMMAND qray_liquid_wave_tests)
    set_tests_properties(qray_liquid_wave_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_subdivision_tests Tests/SubdivisionTests.cpp
        Source/SubdivisionMesh.cpp Source/SubdivisionCache.cpp)
    target_compile_features(qray_subdivision_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_subdivision_tests PRIVATE QR_STATIC)
    target_include_directories(qray_subdivision_tests PRIVATE Include Source)
    add_test(NAME qray_subdivision_tests COMMAND qray_subdivision_tests)
    set_tests_properties(qray_subdivision_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_sprite_effects_tests Tests/SpriteEffectsTests.cpp)
    target_compile_features(qray_sprite_effects_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_sprite_effects_tests PRIVATE QR_STATIC)
    target_include_directories(qray_sprite_effects_tests PRIVATE Include)
    add_test(NAME qray_sprite_effects_tests COMMAND qray_sprite_effects_tests)
    set_tests_properties(qray_sprite_effects_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_entity_effects_tests Tests/EntityEffectsTests.cpp)
    target_compile_features(qray_entity_effects_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_entity_effects_tests PRIVATE QR_STATIC)
    target_include_directories(qray_entity_effects_tests PRIVATE Include)
    add_test(NAME qray_entity_effects_tests COMMAND qray_entity_effects_tests)
    set_tests_properties(qray_entity_effects_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_subsurface_tests Tests/SubsurfaceTests.cpp editor/EditorMaterial.cpp
        editor/Assets.cpp editor/Scene.cpp Source/Stb/stb_image.cpp)
    target_compile_features(qray_subsurface_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_subsurface_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_subsurface_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_subsurface_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_subsurface_tests PRIVATE Include Source Source/Stb editor)
    add_test(NAME qray_subsurface_tests COMMAND qray_subsurface_tests)
    set_tests_properties(qray_subsurface_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_water_material_tests Tests/WaterMaterialTests.cpp Source/SpatialFrame.cpp
        Source/LightVolume.cpp Source/RadianceCache.cpp
        editor/EditorMaterial.cpp editor/EditorSession.cpp editor/Assets.cpp editor/Scene.cpp
        Source/Stb/stb_image.cpp)
    target_compile_features(qray_water_material_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_water_material_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_water_material_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_water_material_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_water_material_tests PRIVATE Include Source Source/Stb editor)
    add_test(NAME qray_water_material_tests COMMAND qray_water_material_tests)
    set_tests_properties(qray_water_material_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_light_grid_tests Tests/LightGridTests.cpp Source/LightGrid.cpp)
    target_compile_features(qray_light_grid_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_light_grid_tests PRIVATE QR_STATIC)
    target_include_directories(qray_light_grid_tests PRIVATE Include Source)
    add_test(NAME qray_light_grid_tests COMMAND qray_light_grid_tests)
    set_tests_properties(qray_light_grid_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_opacity_micromap_tests Tests/OpacityMicromapTests.cpp Source/OpacityMicromap.cpp)
    target_compile_features(qray_opacity_micromap_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_opacity_micromap_tests PRIVATE QR_STATIC)
    target_include_directories(qray_opacity_micromap_tests PRIVATE Include Source)
    target_link_libraries(qray_opacity_micromap_tests PRIVATE Vulkan::Headers)
    add_test(NAME qray_opacity_micromap_tests COMMAND qray_opacity_micromap_tests)
    set_tests_properties(qray_opacity_micromap_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_restir_reservoir_tests Tests/RestirReservoirTests.cpp)
    target_compile_features(qray_restir_reservoir_tests PRIVATE cxx_std_20)
    target_include_directories(qray_restir_reservoir_tests PRIVATE Include Source)
    add_test(NAME qray_restir_reservoir_tests COMMAND qray_restir_reservoir_tests)
    set_tests_properties(qray_restir_reservoir_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_light_volume_tests Tests/LightVolumeTests.cpp Source/LightVolume.cpp Source/RadianceCache.cpp)
    target_compile_features(qray_light_volume_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_light_volume_tests PRIVATE QR_STATIC)
    target_include_directories(qray_light_volume_tests PRIVATE Include Source)
    add_test(NAME qray_light_volume_tests COMMAND qray_light_volume_tests)
    set_tests_properties(qray_light_volume_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_radiance_cache_tests Tests/RadianceCacheTests.cpp Source/RadianceCache.cpp)
    target_compile_features(qray_radiance_cache_tests PRIVATE cxx_std_20)
    target_include_directories(qray_radiance_cache_tests PRIVATE Include Source)
    add_test(NAME qray_radiance_cache_tests COMMAND qray_radiance_cache_tests)
    set_tests_properties(qray_radiance_cache_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_dynamic_dirty_aabb_tests Tests/DynamicDirtyAabbTests.cpp)
    target_compile_features(qray_dynamic_dirty_aabb_tests PRIVATE cxx_std_20)
    target_include_directories(qray_dynamic_dirty_aabb_tests PRIVATE Include Source)
    add_test(NAME qray_dynamic_dirty_aabb_tests COMMAND qray_dynamic_dirty_aabb_tests)
    set_tests_properties(qray_dynamic_dirty_aabb_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_multithreading_upload_tests
        Tests/MultithreadingUploadTests.cpp
        Source/GeomInfoManager.cpp
        Source/VertexCollector.cpp
        Source/VertexCollectorFilter.cpp
        Source/VertexCollectorFilterType.cpp
        Source/Matrix.cpp
        Source/QrException.cpp
        Source/Buffer.cpp
        Source/AutoBuffer.cpp
        Source/MemoryAllocator.cpp
        Source/Vma/vk_mem_alloc_imp.cpp
        Source/PhysicalDevice.cpp
        Source/RHI/NvrhiRequirements.cpp
        Source/RHI/RhiCommandRecorder.cpp
        Source/GpuContext.cpp
        Source/Common.cpp)
    target_compile_features(qray_multithreading_upload_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_multithreading_upload_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_multithreading_upload_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_multithreading_upload_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_multithreading_upload_tests PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    target_link_libraries(qray_multithreading_upload_tests PRIVATE Vulkan::Vulkan nvrhi)
    add_test(NAME qray_multithreading_upload_tests COMMAND qray_multithreading_upload_tests)
    set_tests_properties(qray_multithreading_upload_tests PROPERTIES TIMEOUT 60)

    add_executable(qray_geom_info_tests
        Tests/GeomInfoManagerTests.cpp
        Source/GeomInfoManager.cpp
        Source/VertexCollectorFilterType.cpp
        Source/Matrix.cpp
        Source/QrException.cpp
        Source/Buffer.cpp
        Source/AutoBuffer.cpp
        Source/MemoryAllocator.cpp
        Source/Vma/vk_mem_alloc_imp.cpp
        Source/PhysicalDevice.cpp
        Source/RHI/NvrhiRequirements.cpp
        Source/GpuContext.cpp
        Source/Common.cpp)
    target_compile_features(qray_geom_info_tests PRIVATE cxx_std_20)
    target_compile_definitions(qray_geom_info_tests PRIVATE QR_STATIC)
    if(WIN32)
        target_compile_definitions(qray_geom_info_tests PRIVATE QR_USE_SURFACE_WIN32 NOMINMAX)
    else()
        target_compile_definitions(qray_geom_info_tests PRIVATE QR_USE_SURFACE_XLIB)
    endif()
    target_include_directories(qray_geom_info_tests PRIVATE Include Source ${Vulkan_INCLUDE_DIRS})
    target_link_libraries(qray_geom_info_tests PRIVATE Vulkan::Vulkan nvrhi)
    add_test(NAME qray_geom_info_tests COMMAND qray_geom_info_tests)
    set_tests_properties(qray_geom_info_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_restir_gi_reservoir_tests Tests/RestirGiReservoirTests.cpp)
    target_compile_features(qray_restir_gi_reservoir_tests PRIVATE cxx_std_20)
    target_include_directories(qray_restir_gi_reservoir_tests PRIVATE Include Source)
    add_test(NAME qray_restir_gi_reservoir_tests COMMAND qray_restir_gi_reservoir_tests)
    set_tests_properties(qray_restir_gi_reservoir_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_parallel_cmd_recorder_tests
        Tests/ParallelCommandRecorderTests.cpp
        Source/RHI/RhiCommandRecorder.cpp)
    target_compile_features(qray_parallel_cmd_recorder_tests PRIVATE cxx_std_20)
    target_include_directories(qray_parallel_cmd_recorder_tests PRIVATE Include Source Source/RHI)
    find_package(Threads REQUIRED)
    target_link_libraries(qray_parallel_cmd_recorder_tests PRIVATE Threads::Threads)
    add_test(NAME qray_parallel_cmd_recorder_tests COMMAND qray_parallel_cmd_recorder_tests)
    set_tests_properties(qray_parallel_cmd_recorder_tests PROPERTIES TIMEOUT 60)

    add_executable(qray_parallel_hardening_cpu_tests
        Tests/ParallelHardeningCpuTests.cpp
        Source/UserFunction.cpp
        Source/RHI/RhiCommandRecorder.cpp
        Source/QrException.cpp)
    target_compile_features(qray_parallel_hardening_cpu_tests PRIVATE cxx_std_20)
    target_include_directories(qray_parallel_hardening_cpu_tests PRIVATE Include Source Source/RHI)
    if(WIN32)
        target_compile_definitions(qray_parallel_hardening_cpu_tests PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
    else()
        target_compile_definitions(qray_parallel_hardening_cpu_tests PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(qray_parallel_hardening_cpu_tests PRIVATE Threads::Threads)
    add_test(NAME qray_parallel_hardening_cpu_tests COMMAND qray_parallel_hardening_cpu_tests)
    set_tests_properties(qray_parallel_hardening_cpu_tests PROPERTIES TIMEOUT 60)

    add_executable(qray_transparency_froxel_tests Tests/TransparencyFroxelTests.cpp
        Source/TransparencyFroxelVolume.cpp)
    target_compile_features(qray_transparency_froxel_tests PRIVATE cxx_std_20)
    target_include_directories(qray_transparency_froxel_tests PRIVATE Include Source)
    add_test(NAME qray_transparency_froxel_tests COMMAND qray_transparency_froxel_tests)
    set_tests_properties(qray_transparency_froxel_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_light_set_access_tests Tests/LightSetAccessTests.cpp)
    target_compile_features(qray_light_set_access_tests PRIVATE cxx_std_20)
    target_include_directories(qray_light_set_access_tests PRIVATE Include Source)
    add_test(NAME qray_light_set_access_tests
        COMMAND qray_light_set_access_tests "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders/Reflection/HLSL")
    set_tests_properties(qray_light_set_access_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_core_cleanroom_tests Tests/CoreCleanroomTests.cpp)
    target_compile_features(qray_core_cleanroom_tests PRIVATE cxx_std_20)
    target_include_directories(qray_core_cleanroom_tests PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_core_cleanroom_tests PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_core_cleanroom_tests PRIVATE renderer nvrhi_vk nvrhi user32)
        add_custom_command(TARGET qray_core_cleanroom_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_RUNTIME_DLL}"
                "$<TARGET_FILE_DIR:qray_core_cleanroom_tests>/amd_fidelityfx_vk.dll"
            VERBATIM)
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_core_cleanroom_tests PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_core_cleanroom_tests PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        add_custom_command(TARGET qray_core_cleanroom_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_SO}"
                "$<TARGET_FILE_DIR:qray_core_cleanroom_tests>/libamd_fidelityfx_vk.so"
            VERBATIM)
    endif()
    add_test(NAME qray_core_cleanroom_tests COMMAND qray_core_cleanroom_tests)
    set_tests_properties(qray_core_cleanroom_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_water_caustics_tests Tests/WaterCausticsTests.cpp)
    target_compile_features(qray_water_caustics_tests PRIVATE cxx_std_20)
    target_include_directories(qray_water_caustics_tests PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_water_caustics_tests PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_water_caustics_tests PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_water_caustics_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_water_caustics_tests>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_water_caustics_tests PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_water_caustics_tests PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_water_caustics_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_water_caustics_tests>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_water_caustics_tests COMMAND qray_water_caustics_tests)
    set_tests_properties(qray_water_caustics_tests PROPERTIES TIMEOUT 30)

    add_executable(qray_spatial_twin_gpu Tests/SpatialTwinGpu.cpp)
    target_compile_features(qray_spatial_twin_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_spatial_twin_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_spatial_twin_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_spatial_twin_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_spatial_twin_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_spatial_twin_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_spatial_twin_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_spatial_twin_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_spatial_twin_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_spatial_twin_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    if(DEFINED QR_EDITOR_TEXTURE_DIR AND EXISTS "${QR_EDITOR_TEXTURE_DIR}/BlueNoise_LDR_RGBA_128.png")
        set(QR_TEST_TEXTURE_DIR "${QR_EDITOR_TEXTURE_DIR}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../gfx/textures/BlueNoise_LDR_RGBA_128.png")
        set(QR_TEST_TEXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../gfx/textures")
    else()
        set(QR_TEST_TEXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Assets/textures")
    endif()
    add_test(NAME qray_spatial_twin_gpu COMMAND qray_spatial_twin_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_spatial_twin_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_sky_occluder_gpu Tests/SkyOccluderGpu.cpp)
    target_compile_features(qray_sky_occluder_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_sky_occluder_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_sky_occluder_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_sky_occluder_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_sky_occluder_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_sky_occluder_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_sky_occluder_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_sky_occluder_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_sky_occluder_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_sky_occluder_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_sky_occluder_gpu COMMAND qray_sky_occluder_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_sky_occluder_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_glass_water_regression_gpu Tests/GlassWaterRegressionGpu.cpp)
    target_compile_features(qray_glass_water_regression_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_glass_water_regression_gpu PRIVATE Include Source .)
    if(WIN32)
        target_compile_definitions(qray_glass_water_regression_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_glass_water_regression_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_glass_water_regression_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_glass_water_regression_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_glass_water_regression_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_glass_water_regression_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_glass_water_regression_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_glass_water_regression_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_glass_water_regression_gpu COMMAND qray_glass_water_regression_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_glass_water_regression_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_glass_emission_blend_gpu Tests/GlassEmissionBlendGpu.cpp)
    target_compile_features(qray_glass_emission_blend_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_glass_emission_blend_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_glass_emission_blend_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_glass_emission_blend_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_glass_emission_blend_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_glass_emission_blend_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_glass_emission_blend_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_glass_emission_blend_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_glass_emission_blend_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_glass_emission_blend_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_glass_emission_blend_gpu COMMAND qray_glass_emission_blend_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_glass_emission_blend_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_reflection_motion_gpu Tests/ReflectionMotionGpu.cpp)
    target_compile_features(qray_reflection_motion_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_reflection_motion_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_reflection_motion_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_reflection_motion_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_reflection_motion_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_reflection_motion_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_reflection_motion_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_reflection_motion_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_reflection_motion_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_reflection_motion_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_reflection_motion_gpu COMMAND qray_reflection_motion_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_reflection_motion_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_emissive_denoiser_benchmark Tests/EmissiveDenoiserBenchmark.cpp)
    target_compile_features(qray_emissive_denoiser_benchmark PRIVATE cxx_std_20)
    target_include_directories(qray_emissive_denoiser_benchmark PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_emissive_denoiser_benchmark PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_emissive_denoiser_benchmark PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_emissive_denoiser_benchmark POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_emissive_denoiser_benchmark>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_emissive_denoiser_benchmark PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_emissive_denoiser_benchmark PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_emissive_denoiser_benchmark POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_emissive_denoiser_benchmark>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_emissive_denoiser_gpu COMMAND qray_emissive_denoiser_benchmark
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_emissive_denoiser_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_idtech8_lighting_gpu Tests/IdTech8LightingGpuSmoke.cpp)
    target_compile_features(qray_idtech8_lighting_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_idtech8_lighting_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_idtech8_lighting_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_idtech8_lighting_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_idtech8_lighting_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_idtech8_lighting_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_idtech8_lighting_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_idtech8_lighting_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_idtech8_lighting_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_idtech8_lighting_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_idtech8_lighting_gpu COMMAND qray_idtech8_lighting_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_idtech8_lighting_gpu PROPERTIES TIMEOUT 240
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_material_lifetime_gpu Tests/MaterialLifetimeGpuSmoke.cpp)
    target_compile_features(qray_material_lifetime_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_material_lifetime_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_material_lifetime_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_material_lifetime_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_material_lifetime_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_material_lifetime_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_material_lifetime_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_material_lifetime_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_material_lifetime_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_material_lifetime_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_material_lifetime_gpu COMMAND qray_material_lifetime_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_material_lifetime_gpu PROPERTIES TIMEOUT 120
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    # Prefer the Vulkan SDK's dxc. The Windows SDK also ships a dxc.exe on
    # PATH, but it is built without SPIR-V code generation and fails the
    # renderer probes with "SPIR-V CodeGen not available".
    set(QR_DXC_HINTS)
    if(DEFINED ENV{QR_DXC})
        get_filename_component(QR_ENV_DXC_DIR "$ENV{QR_DXC}" DIRECTORY)
        list(APPEND QR_DXC_HINTS "${QR_ENV_DXC_DIR}")
    endif()
    if(DEFINED ENV{VULKAN_SDK})
        list(APPEND QR_DXC_HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    endif()
    if(Vulkan_GLSLC_EXECUTABLE)
        get_filename_component(QR_VULKAN_BIN "${Vulkan_GLSLC_EXECUTABLE}" DIRECTORY)
        list(APPEND QR_DXC_HINTS "${QR_VULKAN_BIN}")
    endif()
    find_program(QR_DXC NAMES dxc HINTS ${QR_DXC_HINTS} REQUIRED)
    set(QR_PROBE_DIR "${CMAKE_CURRENT_BINARY_DIR}/Tests")

    set(QR_VERTEX_TRANSFORM_PROBE "${QR_PROBE_DIR}/VertexTransformProbe.comp.spv")
    add_custom_command(OUTPUT "${QR_VERTEX_TRANSFORM_PROBE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/VertexTransformProbe.comp.hlsl"
            -Fo "${QR_VERTEX_TRANSFORM_PROBE}"
        DEPENDS
            Tests/VertexTransformProbe.comp.hlsl
            Source/Shaders/VertexTransform.hlsli
            Source/Shaders/Utils.hlsli
        VERBATIM)
    add_executable(qray_vertex_transform_gpu Tests/VertexTransformProbe.cpp
        "${QR_VERTEX_TRANSFORM_PROBE}")
    target_compile_features(qray_vertex_transform_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_vertex_transform_gpu PRIVATE Source)
    target_link_libraries(qray_vertex_transform_gpu PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_vertex_transform_gpu PRIVATE user32)
    endif()
    add_test(NAME qray_vertex_transform_gpu COMMAND qray_vertex_transform_gpu "${QR_VERTEX_TRANSFORM_PROBE}")
    set_tests_properties(qray_vertex_transform_gpu PROPERTIES TIMEOUT 60
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    set(QR_RAY_QUERY_PROBE "${QR_PROBE_DIR}/RayQueryRegressionProbe.comp.spv")
    add_custom_command(OUTPUT "${QR_RAY_QUERY_PROBE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_ray_query
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/RayQueryRegressionProbe.comp.hlsl"
            -Fo "${QR_RAY_QUERY_PROBE}"
        DEPENDS
            Tests/RayQueryRegressionProbe.comp.hlsl
            Source/Shaders/AlphaTestInline.hlsli
            Source/Shaders/Media.hlsli
            Source/Shaders/Structs.hlsli
            Source/Shaders/ShaderCommonHLSLFunc.hlsli
            Source/Shaders/TurbWarp.hlsli
            Source/Shaders/Utils.hlsli
            Source/Shaders/VertexData.hlsli
            Source/Shaders/VertexTransform.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_executable(qray_ray_query_regression_gpu Tests/RayQueryRegressionGpu.cpp
        "${QR_RAY_QUERY_PROBE}")
    target_compile_features(qray_ray_query_regression_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_ray_query_regression_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_ray_query_regression_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_ray_query_regression_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_ray_query_regression_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_ray_query_regression_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_ray_query_regression_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_ray_query_regression_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_ray_query_regression_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_ray_query_regression_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_ray_query_regression_gpu COMMAND qray_ray_query_regression_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_RAY_QUERY_PROBE}")
    set_tests_properties(qray_ray_query_regression_gpu PROPERTIES TIMEOUT 60
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    set(QR_PROBE_DEPENDENCIES
        Tests/CloudsProbe.comp.hlsl
        Source/Shaders/SkyMotion.hlsli
        Source/Shaders/CloudLayer.hlsli
        Source/Shaders/CloudShadowWorld.hlsli
        Source/Shaders/CloudShadowMap.hlsli
        Source/Shaders/ProceduralCelestial.hlsli
        Source/Shaders/CosmicSkyCommon.hlsli
        Source/Generated/ShaderCommonHLSL.hlsli)
    add_custom_command(OUTPUT "${QR_PROBE_DIR}/CloudsProbe.comp.spv" "${QR_PROBE_DIR}/CloudsPush.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.3 -fvk-use-gl-layout -T cs_6_6 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders" "${CMAKE_CURRENT_SOURCE_DIR}/Tests/CloudsProbe.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/CloudsProbe.comp.spv"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.3 -fvk-use-gl-layout -T cs_6_6 -E main
            -DDESC_SET_CLOUD_SHADOW=5 -DWITH_PUSH_CONSTANTS=1
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders" "${CMAKE_CURRENT_SOURCE_DIR}/Tests/CloudsProbe.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/CloudsPush.comp.spv"
        DEPENDS ${QR_PROBE_DEPENDENCIES}
        VERBATIM)
    add_executable(qray_clouds_smoke Tests/CloudsSmoke.cpp
        "${QR_PROBE_DIR}/CloudsProbe.comp.spv" "${QR_PROBE_DIR}/CloudsPush.comp.spv")
    target_compile_features(qray_clouds_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_clouds_smoke PRIVATE Source)
    target_link_libraries(qray_clouds_smoke PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_clouds_smoke PRIVATE user32)
    endif()
    add_test(NAME qray_clouds_gpu COMMAND qray_clouds_smoke "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_PROBE_DIR}")
    set_tests_properties(qray_clouds_gpu PROPERTIES TIMEOUT 300 ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_custom_command(OUTPUT "${QR_PROBE_DIR}/LocalExposureProbe.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/LocalExposureProbe.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/LocalExposureProbe.comp.spv"
        DEPENDS Tests/LocalExposureProbe.comp.hlsl Source/Shaders/LocalExposure.hlsli
        VERBATIM)
    add_custom_command(OUTPUT "${QR_PROBE_DIR}/ColorCompositingProbe.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/ColorCompositingProbe.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/ColorCompositingProbe.comp.spv"
        DEPENDS Tests/ColorCompositingProbe.comp.hlsl Source/Shaders/ColorCompositing.hlsli
        VERBATIM)
    add_custom_command(OUTPUT "${QR_PROBE_DIR}/NearDofProbe.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/NearDofProbe.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/NearDofProbe.comp.spv"
        DEPENDS Tests/NearDofProbe.comp.hlsl Source/Shaders/NearDof.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_executable(qray_posteffects_smoke Tests/PostEffectsSmoke.cpp
        "${QR_PROBE_DIR}/LocalExposureProbe.comp.spv" "${QR_PROBE_DIR}/ColorCompositingProbe.comp.spv"
        "${QR_PROBE_DIR}/NearDofProbe.comp.spv")
    target_compile_features(qray_posteffects_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_posteffects_smoke PRIVATE Source)
    target_link_libraries(qray_posteffects_smoke PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_posteffects_smoke PRIVATE user32)
    endif()
    add_test(NAME qray_posteffects_gpu COMMAND qray_posteffects_smoke "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_PROBE_DIR}")
    set_tests_properties(qray_posteffects_gpu PROPERTIES TIMEOUT 120 ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    set(QR_REFLECTIONS_SHADER_DEPS
        Source/Shaders/Q2Asvgf.hlsli
        Source/Shaders/BRDF.hlsli
        Source/Shaders/Subsurface.hlsli
        Source/Shaders/ShaderCommonHLSLFunc.hlsli
        Source/Shaders/ShaderCommonHLSL.hlsli
        Source/Generated/ShaderCommonHLSL.hlsli
        Source/Shaders/Structs.hlsli
        Source/Shaders/VertexData.hlsli
        Source/Shaders/SphericalHarmonics.hlsli
        Source/Shaders/Utils.hlsli
        Source/Shaders/Random.hlsli
        Source/Shaders/Exposure.hlsli
        Source/Shaders/TonemappingUtils.hlsli
        Source/Shaders/LocalExposure.hlsli
        Source/Shaders/ColorCompositing.hlsli
        Source/Shaders/Volumetric.hlsli
        Source/Shaders/NearDof.hlsli
        Source/Shaders/PrepareFinalCommon.hlsli
        Source/Shaders/LPM/ffx_a.h)
    set(QR_REFLECTIONS_PROD_SHADERS
        CmQ2GradientReproject
        CmQ2Adapter
        CmQ2GradientImg
        CmQ2GradientAtrous
        CmQ2Temporal
        CmQ2AtrousLF
        CmQ2Atrous
        CmPrepareFinal)
    set(QR_REFLECTIONS_SPVS
        "${QR_PROBE_DIR}/SynthGbuffer.comp.spv"
        "${QR_PROBE_DIR}/SynthShade.comp.spv")
    foreach(QR_SHADER_NAME IN LISTS QR_REFLECTIONS_PROD_SHADERS)
        set(QR_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders/HLSL/${QR_SHADER_NAME}.comp.hlsl")
        set(QR_SHADER_OUT "${QR_PROBE_DIR}/${QR_SHADER_NAME}.comp.spv")
        add_custom_command(OUTPUT "${QR_SHADER_OUT}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
            COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
                -fspv-extension=SPV_KHR_ray_tracing
                -fspv-extension=SPV_EXT_descriptor_indexing
                -fspv-extension=SPV_KHR_compute_shader_derivatives
                -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
                -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Generated"
                "${QR_SHADER_SRC}"
                -Fo "${QR_SHADER_OUT}"
            DEPENDS "${QR_SHADER_SRC}" ${QR_REFLECTIONS_SHADER_DEPS}
            VERBATIM)
        list(APPEND QR_REFLECTIONS_SPVS "${QR_SHADER_OUT}")
    endforeach()

    add_custom_command(OUTPUT "${QR_PROBE_DIR}/SynthGbuffer.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main -DPASS_GBUFFER=1
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Generated"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/ReflectionsSynthScene.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/SynthGbuffer.comp.spv"
        DEPENDS Tests/ReflectionsSynthScene.comp.hlsl
            Source/Shaders/ShaderCommonHLSLFunc.hlsli Source/Shaders/BRDF.hlsli Source/Shaders/Q2Asvgf.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_custom_command(OUTPUT "${QR_PROBE_DIR}/SynthShade.comp.spv"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main -DPASS_SHADE=1
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Generated"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/ReflectionsSynthScene.comp.hlsl"
            -Fo "${QR_PROBE_DIR}/SynthShade.comp.spv"
        DEPENDS Tests/ReflectionsSynthScene.comp.hlsl
            Source/Shaders/ShaderCommonHLSLFunc.hlsli Source/Shaders/BRDF.hlsli Source/Shaders/Q2Asvgf.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_executable(qray_reflections_denoiser_smoke Tests/ReflectionsDenoiserSmoke.cpp
        ${QR_REFLECTIONS_SPVS})
    target_compile_features(qray_reflections_denoiser_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_reflections_denoiser_smoke PRIVATE Source)
    target_link_libraries(qray_reflections_denoiser_smoke PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_reflections_denoiser_smoke PRIVATE user32)
    endif()
    add_test(NAME qray_reflections_denoiser_gpu COMMAND qray_reflections_denoiser_smoke
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_PROBE_DIR}")
    set_tests_properties(qray_reflections_denoiser_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)
    set(QR_DTAL_PROBE "${QR_PROBE_DIR}/DtalPerf.comp.spv")
    add_custom_command(OUTPUT "${QR_DTAL_PROBE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.3 -fvk-use-gl-layout -T cs_6_6 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders" "${CMAKE_CURRENT_SOURCE_DIR}/Tests/DtalPerf.comp.hlsl"
            -Fo "${QR_DTAL_PROBE}"
        DEPENDS
            Tests/DtalPerf.comp.hlsl
            Source/Shaders/Light.hlsli
            Source/Shaders/Random.hlsli
            Source/Shaders/ShaderCommonHLSLFunc.hlsli
            Source/Shaders/ShaderCommonHLSL.hlsli
            Source/Shaders/Structs.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_executable(qray_dtal_perf Tests/DtalPerf.cpp "${QR_DTAL_PROBE}")
    target_compile_features(qray_dtal_perf PRIVATE cxx_std_20)
    target_include_directories(qray_dtal_perf PRIVATE Source)
    target_link_libraries(qray_dtal_perf PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_dtal_perf PRIVATE user32)
    endif()
    add_test(NAME qray_dtal_perf COMMAND qray_dtal_perf "${QR_DTAL_PROBE}" "${QR_PROBE_DIR}/DtalPerf.baseline.txt")
    set_tests_properties(qray_dtal_perf PROPERTIES TIMEOUT 300 ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_light_shaft_tests
        Tests/LightShaftTests.cpp
    )
    target_compile_features(qray_light_shaft_tests PRIVATE cxx_std_20)
    target_include_directories(qray_light_shaft_tests PRIVATE
        Source
    )
    add_test(NAME qray_light_shaft_tests COMMAND qray_light_shaft_tests)
    set_tests_properties(qray_light_shaft_tests PROPERTIES TIMEOUT 300 ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~")

    add_executable(qray_volumetric_smoke_tests
        Tests/VolumetricSmokeTests.cpp
    )
    target_compile_features(qray_volumetric_smoke_tests PRIVATE cxx_std_20)
    target_include_directories(qray_volumetric_smoke_tests PRIVATE
        Include
        Source
    )
    target_link_libraries(qray_volumetric_smoke_tests PRIVATE renderer)
    if(WIN32)
        target_link_libraries(qray_volumetric_smoke_tests PRIVATE user32)
    endif()
    add_test(NAME qray_volumetric_smoke_tests COMMAND qray_volumetric_smoke_tests)
    set_tests_properties(qray_volumetric_smoke_tests PROPERTIES TIMEOUT 120 ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~")

    add_executable(qray_volumetric_smoke_gpu
        Tests/VolumetricSmokeGpu.cpp
    )
    target_compile_features(qray_volumetric_smoke_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_volumetric_smoke_gpu PRIVATE
        Include
        Source
    )
    target_link_libraries(qray_volumetric_smoke_gpu PRIVATE renderer nvrhi_vk nvrhi)
    if(WIN32)
        target_link_libraries(qray_volumetric_smoke_gpu PRIVATE user32)
    endif()
    add_test(NAME qray_volumetric_smoke_gpu COMMAND qray_volumetric_smoke_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_volumetric_smoke_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_gpu_particles_tests
        Tests/GpuParticlesTests.cpp
        editor/EditorParticles.cpp
        editor/EditorSpatial.cpp
        editor/Assets.cpp
        editor/Scene.cpp
        Source/Stb/stb_image.cpp
    )
    target_compile_features(qray_gpu_particles_tests PRIVATE cxx_std_20)
    target_include_directories(qray_gpu_particles_tests PRIVATE Include Source Source/Stb editor)
    if(WIN32)
        target_compile_definitions(qray_gpu_particles_tests PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_gpu_particles_tests PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_gpu_particles_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_gpu_particles_tests>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_gpu_particles_tests PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_gpu_particles_tests PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_gpu_particles_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_gpu_particles_tests>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_gpu_particles_tests COMMAND qray_gpu_particles_tests)
    set_tests_properties(qray_gpu_particles_tests PROPERTIES TIMEOUT 60)

    add_executable(qray_gpu_particles_smoke Tests/GpuParticlesSmoke.cpp)
    target_compile_features(qray_gpu_particles_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_gpu_particles_smoke PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_gpu_particles_smoke PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_gpu_particles_smoke PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_gpu_particles_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_gpu_particles_smoke>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_gpu_particles_smoke PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_gpu_particles_smoke PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_gpu_particles_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_gpu_particles_smoke>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_gpu_particles_smoke COMMAND qray_gpu_particles_smoke
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_TEST_TEXTURE_DIR}")
    set_tests_properties(qray_gpu_particles_smoke PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_accel_struct_spike_tests Tests/AccelStructSpikeTests.cpp)
    target_compile_features(qray_accel_struct_spike_tests PRIVATE cxx_std_20)
    target_include_directories(qray_accel_struct_spike_tests PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_accel_struct_spike_tests PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_accel_struct_spike_tests PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_accel_struct_spike_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_accel_struct_spike_tests>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_accel_struct_spike_tests PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_accel_struct_spike_tests PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_accel_struct_spike_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_accel_struct_spike_tests>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_accel_struct_spike_tests COMMAND qray_accel_struct_spike_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_accel_struct_spike_tests PROPERTIES TIMEOUT 120
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    set(QR_STAIN_PROBE_SPV "${QR_PROBE_DIR}/SurfaceStainsProbe.comp.spv")
    add_custom_command(OUTPUT "${QR_STAIN_PROBE_SPV}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_2 -E main
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders"
            -I "${CMAKE_CURRENT_SOURCE_DIR}/Source/Generated"
            "${CMAKE_CURRENT_SOURCE_DIR}/Tests/SurfaceStainsProbe.comp.hlsl"
            -Fo "${QR_STAIN_PROBE_SPV}"
        DEPENDS
            Tests/SurfaceStainsProbe.comp.hlsl
            Source/Shaders/SurfaceStains.hlsli
            Source/Shaders/LiquidOptics.hlsli
            Source/Shaders/Utils.hlsli
            Source/Generated/ShaderCommonHLSL.hlsli
        VERBATIM)
    add_executable(qray_surface_stains_smoke Tests/SurfaceStainsSmoke.cpp "${QR_STAIN_PROBE_SPV}")
    target_compile_features(qray_surface_stains_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_surface_stains_smoke PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_surface_stains_smoke PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_surface_stains_smoke PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_surface_stains_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_surface_stains_smoke>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_surface_stains_smoke PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_surface_stains_smoke PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_surface_stains_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_surface_stains_smoke>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_surface_stains_smoke COMMAND qray_surface_stains_smoke
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" "${QR_PROBE_DIR}")
    set_tests_properties(qray_surface_stains_smoke PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_liquid_wave_gpu_smoke Tests/LiquidWaveGpuSmoke.cpp)
    target_compile_features(qray_liquid_wave_gpu_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_liquid_wave_gpu_smoke PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_liquid_wave_gpu_smoke PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_liquid_wave_gpu_smoke PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_liquid_wave_gpu_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_liquid_wave_gpu_smoke>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_liquid_wave_gpu_smoke PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_liquid_wave_gpu_smoke PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_liquid_wave_gpu_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_liquid_wave_gpu_smoke>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_liquid_wave_gpu_smoke COMMAND qray_liquid_wave_gpu_smoke
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_liquid_wave_gpu_smoke PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_hybrid_culling_gpu Tests/HybridCullingGpuSmoke.cpp)
    target_compile_features(qray_hybrid_culling_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_hybrid_culling_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_hybrid_culling_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_hybrid_culling_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_hybrid_culling_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_hybrid_culling_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_hybrid_culling_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_hybrid_culling_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_hybrid_culling_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_hybrid_culling_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_hybrid_culling_gpu COMMAND qray_hybrid_culling_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_hybrid_culling_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_stage32_pipeline_gpu Tests/Stage32PipelineGpuTests.cpp)
    target_compile_features(qray_stage32_pipeline_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_stage32_pipeline_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_stage32_pipeline_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_stage32_pipeline_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_stage32_pipeline_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_stage32_pipeline_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_stage32_pipeline_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_stage32_pipeline_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_stage32_pipeline_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_stage32_pipeline_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_stage32_pipeline_gpu COMMAND qray_stage32_pipeline_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_stage32_pipeline_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_water_caustics_gpu_smoke Tests/WaterCausticsGpuSmoke.cpp)
    target_compile_features(qray_water_caustics_gpu_smoke PRIVATE cxx_std_20)
    target_include_directories(qray_water_caustics_gpu_smoke PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_water_caustics_gpu_smoke PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_water_caustics_gpu_smoke PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_water_caustics_gpu_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_water_caustics_gpu_smoke>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_water_caustics_gpu_smoke PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_water_caustics_gpu_smoke PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_water_caustics_gpu_smoke POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_water_caustics_gpu_smoke>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_water_caustics_gpu_smoke COMMAND qray_water_caustics_gpu_smoke
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_water_caustics_gpu_smoke PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_parallel_cmd_recording_gpu Tests/ParallelCommandRecordingGpu.cpp)
    target_compile_features(qray_parallel_cmd_recording_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_parallel_cmd_recording_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} Include Source)
    if(WIN32)
        target_compile_definitions(qray_parallel_cmd_recording_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_parallel_cmd_recording_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        add_custom_command(TARGET qray_parallel_cmd_recording_gpu POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_RUNTIME_DLL}"
                "$<TARGET_FILE_DIR:qray_parallel_cmd_recording_gpu>/amd_fidelityfx_vk.dll"
            VERBATIM)
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_parallel_cmd_recording_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_parallel_cmd_recording_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        add_custom_command(TARGET qray_parallel_cmd_recording_gpu POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_SO}"
                "$<TARGET_FILE_DIR:qray_parallel_cmd_recording_gpu>/libamd_fidelityfx_vk.so"
            VERBATIM)
    endif()
    add_test(NAME qray_parallel_cmd_recording_gpu COMMAND qray_parallel_cmd_recording_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_parallel_cmd_recording_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_parallel_stress_chaos_gpu Tests/ParallelStressChaosGpu.cpp)
    target_compile_features(qray_parallel_stress_chaos_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_parallel_stress_chaos_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} Include Source)
    if(WIN32)
        target_compile_definitions(qray_parallel_stress_chaos_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_parallel_stress_chaos_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        add_custom_command(TARGET qray_parallel_stress_chaos_gpu POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_RUNTIME_DLL}"
                "$<TARGET_FILE_DIR:qray_parallel_stress_chaos_gpu>/amd_fidelityfx_vk.dll"
            VERBATIM)
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_parallel_stress_chaos_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_parallel_stress_chaos_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        add_custom_command(TARGET qray_parallel_stress_chaos_gpu POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QR_FFX_VK_SO}"
                "$<TARGET_FILE_DIR:qray_parallel_stress_chaos_gpu>/libamd_fidelityfx_vk.so"
            VERBATIM)
    endif()
    add_test(NAME qray_parallel_stress_chaos_gpu COMMAND qray_parallel_stress_chaos_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build" --scenario all --mode both)
    set_tests_properties(qray_parallel_stress_chaos_gpu PROPERTIES TIMEOUT 300
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    set(QR_SHADOW_MAP_SPV "${QR_PROBE_DIR}/ShadowMap.vert.spv")
    add_custom_command(OUTPUT "${QR_SHADOW_MAP_SPV}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${QR_PROBE_DIR}"
        COMMAND "${QR_DXC}" -spirv -fspv-target-env=vulkan1.2 -T vs_6_2 -E main
            "${CMAKE_CURRENT_SOURCE_DIR}/Source/Shaders/HLSL/ShadowMap.vert.hlsl"
            -Fo "${QR_SHADOW_MAP_SPV}"
        DEPENDS Source/Shaders/HLSL/ShadowMap.vert.hlsl
        VERBATIM)
    add_executable(qray_shadow_map_pass_gpu Tests/ShadowMapPassGpu.cpp "${QR_SHADOW_MAP_SPV}")
    target_compile_features(qray_shadow_map_pass_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_shadow_map_pass_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_shadow_map_pass_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_shadow_map_pass_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_shadow_map_pass_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_shadow_map_pass_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_shadow_map_pass_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_shadow_map_pass_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_shadow_map_pass_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_shadow_map_pass_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_shadow_map_pass_gpu COMMAND qray_shadow_map_pass_gpu "${QR_PROBE_DIR}")
    set_tests_properties(qray_shadow_map_pass_gpu PROPERTIES TIMEOUT 120
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)

    add_executable(qray_subdivision_gpu Tests/SubdivisionGpuSmoke.cpp)
    target_compile_features(qray_subdivision_gpu PRIVATE cxx_std_20)
    target_include_directories(qray_subdivision_gpu PRIVATE Include Source)
    if(WIN32)
        target_compile_definitions(qray_subdivision_gpu PRIVATE QR_STATIC QR_USE_SURFACE_WIN32 UNICODE _UNICODE)
        target_link_libraries(qray_subdivision_gpu PRIVATE renderer nvrhi_vk nvrhi user32)
        if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
            add_custom_command(TARGET qray_subdivision_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:qray_subdivision_gpu>/amd_fidelityfx_vk.dll"
                VERBATIM)
        endif()
    else()
        find_package(X11 REQUIRED)
        target_compile_definitions(qray_subdivision_gpu PRIVATE QR_STATIC QR_USE_SURFACE_XLIB)
        target_link_libraries(qray_subdivision_gpu PRIVATE renderer nvrhi_vk nvrhi X11::X11)
        if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
            add_custom_command(TARGET qray_subdivision_gpu POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QR_FFX_VK_SO}"
                    "$<TARGET_FILE_DIR:qray_subdivision_gpu>/libamd_fidelityfx_vk.so"
                VERBATIM)
        endif()
    endif()
    add_test(NAME qray_subdivision_gpu COMMAND qray_subdivision_gpu
        "${CMAKE_CURRENT_SOURCE_DIR}/Build")
    set_tests_properties(qray_subdivision_gpu PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LOADER_LAYERS_DISABLE=~implicit~" LABELS gpu)
endif()

add_library(qray_alias OBJECT Source/rt_alias.c)
target_compile_features(qray_alias PRIVATE c_std_11)

add_library(renderer STATIC
    ${renderer_SOURCES}
    ${renderer_KTX_SOURCES}
    ${renderer_PUBLIC_HEADERS}
    $<TARGET_OBJECTS:qray_alias>
)

add_library(qray::renderer ALIAS renderer)

# Shared six-tab performance overlay: compiled inside the consumer's target against the
# consumer's Dear ImGui (the consumer provides <imgui.h>), so hosts and quakerayeditor draw the
# same overlay without the SDK forcing its own ImGui copy on them.
add_library(qray_profiler_overlay INTERFACE)
add_library(qray::profiler_overlay ALIAS qray_profiler_overlay)
target_sources(qray_profiler_overlay INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Source/Profiler/ProfilerOverlayImGui.cpp>)
target_link_libraries(qray_profiler_overlay INTERFACE renderer)

target_compile_features(renderer PRIVATE cxx_std_20)

# Keep the vendored renderer warnings under control (the host build uses /WX).
if(MSVC)
    target_compile_options(renderer PRIVATE /W3 /EHsc /WX- /MP)
    target_compile_options(renderer PRIVATE /wd4244 /wd4267 /wd4018 /wd4305 /wd4996 /wd4100 /wd4505 /wd5287 /wd4005)
else()
    target_compile_options(renderer PRIVATE -w)
endif()

# KTX includes
target_include_directories(renderer PRIVATE
    "Source/KTX/include"
    "Source/KTX/other_include"
    "Source/KTX/lib/basisu/zstd"
)

# Public include dir (qray/qray.h) — needed by the host and by qray sources
target_include_directories(renderer PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# qray.h selects the surface declarations and the static-library calling
# convention from these definitions. They must travel with the exported target;
# directory-scope definitions do not reach a host in another CMake directory.
target_compile_definitions(renderer INTERFACE QR_STATIC)
if(WIN32)
    target_compile_definitions(renderer INTERFACE
        QR_USE_SURFACE_WIN32
        $<$<COMPILE_LANGUAGE:CXX>:NOMINMAX>
    )
else()
    target_compile_definitions(renderer INTERFACE QR_USE_SURFACE_XLIB)
endif()

# Vulkan (found in the parent scope or by the standalone package setup)
target_link_libraries(renderer PUBLIC Vulkan::Vulkan)

# RHI layer: NVRHI built by the root CMakeLists (target nvrhi_vk is the static
# Vulkan backend, nvrhi holds the shared interface and the validation layer).
target_link_libraries(renderer PRIVATE $<BUILD_INTERFACE:nvrhi_vk>)
target_link_libraries(renderer PUBLIC $<BUILD_INTERFACE:nvrhi>)

if(NOT EXISTS "${QR_FFX_INCLUDE_DIR}/ffx_api.h")
    message(FATAL_ERROR "FidelityFX 2.4 headers were not found at ${QR_FFX_INCLUDE_DIR}")
endif()

add_library(qray_ffx INTERFACE)
target_include_directories(qray_ffx SYSTEM INTERFACE
    $<BUILD_INTERFACE:${QR_FFX_HEADERS_ROOT}/api/include>
    $<BUILD_INTERFACE:${QR_FFX_HEADERS_ROOT}/upscalers/include>
    $<BUILD_INTERFACE:${QR_FFX_HEADERS_ROOT}/framegeneration/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/ffx>
)

target_sources(renderer PRIVATE "Source/FSR.cpp")
target_link_libraries(renderer PRIVATE $<BUILD_INTERFACE:qray_ffx>)

if(QR_BUILD_AUDIO)
    if(NOT TARGET OpenAL::OpenAL)
        find_package(OpenAL QUIET)
    endif()
    if(TARGET OpenAL::OpenAL)
        set(QRAY_AUDIO_PUBLIC_HEADERS
            Include/qray/audio_acoustics.h
            Include/qray/audio_device.h
            Include/qray/audio_efx.h)
        set(QRAY_AUDIO_SOURCES
            Source/Audio/AudioAcoustics.c
            Source/Audio/AudioDevice.c
            Source/Audio/AudioEfx.c)
        add_library(qray_audio STATIC
            ${QRAY_AUDIO_SOURCES}
            ${QRAY_AUDIO_PUBLIC_HEADERS})
        add_library(qray::audio ALIAS qray_audio)
        target_compile_features(qray_audio PUBLIC c_std_11)
        target_include_directories(qray_audio PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_link_libraries(qray_audio
            PUBLIC $<BUILD_INTERFACE:OpenAL::OpenAL>
            PRIVATE $<$<NOT:$<BOOL:${WIN32}>>:m>)
        if(MSVC)
            target_compile_options(qray_audio PRIVATE /W4)
        else()
            target_compile_options(qray_audio PRIVATE -Wall -Wextra)
        endif()

        if(QR_BUILD_TESTS)
            add_executable(qray_audio_tests Tests/AudioTests.c)
            target_compile_features(qray_audio_tests PRIVATE c_std_11)
            target_link_libraries(qray_audio_tests PRIVATE
                qray_audio
                $<$<NOT:$<BOOL:${WIN32}>>:m>)
            if(MSVC)
                target_compile_options(qray_audio_tests PRIVATE /W4)
            else()
                target_compile_options(qray_audio_tests PRIVATE -Wall -Wextra)
            endif()
            add_custom_command(TARGET qray_audio_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                    "$<TARGET_FILE_DIR:qray_audio_tests>/hrtf"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/Assets/audio/quakeray-neutral.mhr"
                    "$<TARGET_FILE_DIR:qray_audio_tests>/hrtf/quakeray-neutral.mhr")
            if(WIN32 AND TARGET OpenAL)
                add_custom_command(TARGET qray_audio_tests POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:OpenAL>"
                        "$<TARGET_FILE_DIR:qray_audio_tests>")
            endif()
            add_test(NAME qray_audio_tests COMMAND qray_audio_tests)
            set_tests_properties(qray_audio_tests PROPERTIES
                TIMEOUT 60
                ENVIRONMENT "ALSOFT_DRIVERS=null")
        endif()
    else()
        message(STATUS "QuakeRaySDK: OpenAL::OpenAL not found; skipping qray_audio")
    endif()
endif()

if(QR_BUILD_DISMEMBER)
    set(QRAY_DISMEMBER_PUBLIC_HEADERS
        Include/qray/rig.h
        Include/qray/dismember_preset.h
        Include/qray/mesh_cut.h
        Include/qray/rig_baker.h)
    set(QRAY_DISMEMBER_SOURCES
        Source/Physics/Rig.c
        Source/Physics/DismemberPreset.cpp
        Source/Physics/MeshCut.cpp
        Source/Physics/RigBaker.cpp)
    add_library(qray_dismember STATIC
        ${QRAY_DISMEMBER_SOURCES}
        ${QRAY_DISMEMBER_PUBLIC_HEADERS})
    add_library(qray::dismember ALIAS qray_dismember)
    set_target_properties(qray_dismember PROPERTIES EXPORT_NAME dismember)
    target_compile_features(qray_dismember PUBLIC c_std_11)
    target_compile_features(qray_dismember PRIVATE cxx_std_20)
    target_include_directories(qray_dismember PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_definitions(qray_dismember PUBLIC
        QR_STATIC
        $<$<AND:$<BOOL:${WIN32}>,$<COMPILE_LANGUAGE:CXX>>:NOMINMAX>)
    target_link_libraries(qray_dismember PRIVATE $<$<NOT:$<BOOL:${WIN32}>>:m>)
    if(MSVC)
        target_compile_options(qray_dismember PRIVATE /W4 $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    else()
        target_compile_options(qray_dismember PRIVATE -Wall -Wextra)
    endif()

    if(QR_BUILD_TESTS)
        add_executable(qray_dismember_tests Tests/DismemberCoreTests.cpp)
        target_compile_features(qray_dismember_tests PRIVATE cxx_std_20)
        target_link_libraries(qray_dismember_tests PRIVATE qray_dismember $<$<NOT:$<BOOL:${WIN32}>>:m>)
        if(MSVC)
            target_compile_options(qray_dismember_tests PRIVATE /W4 /EHsc)
        else()
            target_compile_options(qray_dismember_tests PRIVATE -Wall -Wextra)
        endif()
        add_test(NAME qray_dismember_tests COMMAND qray_dismember_tests)
        set_tests_properties(qray_dismember_tests PROPERTIES TIMEOUT 30)
    endif()
endif()

if(QR_BUILD_PHYSICS AND TARGET qray_dismember)
    set(QR_JOLT_TARGET "")
    if(TARGET Jolt)
        set(QR_JOLT_TARGET Jolt)
    elseif(TARGET Jolt::Jolt)
        set(QR_JOLT_TARGET Jolt::Jolt)
    else()
        set(QR_RESOLVED_JOLT_DIR "${QR_JOLT_SOURCE_DIR}")
        if(QR_RESOLVED_JOLT_DIR STREQUAL "" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/JoltPhysics/Build/CMakeLists.txt")
            set(QR_RESOLVED_JOLT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/JoltPhysics")
        endif()
        file(TO_CMAKE_PATH "${QR_RESOLVED_JOLT_DIR}" QR_RESOLVED_JOLT_DIR)
        if(NOT QR_RESOLVED_JOLT_DIR STREQUAL "" AND EXISTS "${QR_RESOLVED_JOLT_DIR}/Build/CMakeLists.txt")
            set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
            set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
            set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
            set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
            set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
            set(DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
            set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
            set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
            set(CROSS_PLATFORM_DETERMINISTIC OFF CACHE BOOL "" FORCE)
            set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
            set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
            set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
            set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
            set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
            set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
            set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
            set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
            set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
            set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
            set(USE_AVX OFF CACHE BOOL "" FORCE)
            set(USE_AVX2 OFF CACHE BOOL "" FORCE)
            set(USE_LZCNT OFF CACHE BOOL "" FORCE)
            set(USE_TZCNT OFF CACHE BOOL "" FORCE)
            set(USE_F16C OFF CACHE BOOL "" FORCE)
            set(USE_FMADD OFF CACHE BOOL "" FORCE)
            if(QR_ENABLE_SANITIZERS AND NOT MSVC)
                set(DISABLE_CUSTOM_ALLOCATOR ON CACHE BOOL "" FORCE)
            else()
                set(DISABLE_CUSTOM_ALLOCATOR OFF CACHE BOOL "" FORCE)
            endif()
            add_subdirectory("${QR_RESOLVED_JOLT_DIR}/Build" "${CMAKE_CURRENT_BINARY_DIR}/jolt" EXCLUDE_FROM_ALL)
            if(MSVC)
                target_compile_options(Jolt PRIVATE /W0 /WX-)
            else()
                target_compile_options(Jolt PRIVATE -w)
            endif()
            set(QR_JOLT_TARGET Jolt)
        else()
            find_package(Jolt CONFIG QUIET)
            if(TARGET Jolt::Jolt)
                set(QR_JOLT_TARGET Jolt::Jolt)
            elseif(TARGET Jolt)
                set(QR_JOLT_TARGET Jolt)
            endif()
        endif()
    endif()

    if(QR_JOLT_TARGET)
        set(QRAY_PHYSICS_PUBLIC_HEADERS Include/qray/physics.h)
        set(QRAY_PHYSICS_SOURCES
            Source/Physics/PhysicsInternal.hpp
            Source/Physics/PhysicsWorld.cpp
            Source/Physics/Ragdoll.cpp
            Source/Physics/Chunks.cpp
            Source/Physics/RigidBodies.cpp
            Source/Physics/PhysicsDebug.cpp
            Source/Physics/PhysicsSave.cpp)
        add_library(qray_physics STATIC
            ${QRAY_PHYSICS_SOURCES}
            ${QRAY_PHYSICS_PUBLIC_HEADERS})
        add_library(qray::physics ALIAS qray_physics)
        set_target_properties(qray_physics PROPERTIES EXPORT_NAME physics)
        target_compile_features(qray_physics PRIVATE cxx_std_20)
        target_include_directories(qray_physics PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_compile_definitions(qray_physics PRIVATE
            $<$<CONFIG:Debug>:_DEBUG>
            $<$<CONFIG:Release>:NDEBUG>)
        target_link_libraries(qray_physics
            PUBLIC qray_dismember
            PRIVATE $<BUILD_INTERFACE:${QR_JOLT_TARGET}> $<$<NOT:$<BOOL:${WIN32}>>:m>)
        if(MSVC)
            target_compile_options(qray_physics PRIVATE /W4 /EHsc)
        else()
            target_compile_options(qray_physics PRIVATE -Wall -Wextra)
        endif()

        if(QR_BUILD_TESTS)
            add_executable(qray_physics_world_tests Tests/PhysicsWorldTests.cpp)
            target_compile_features(qray_physics_world_tests PRIVATE cxx_std_20)
            target_link_libraries(qray_physics_world_tests PRIVATE qray_physics $<$<NOT:$<BOOL:${WIN32}>>:m>)
            add_test(NAME qray_physics_world_tests COMMAND qray_physics_world_tests)
            set_tests_properties(qray_physics_world_tests PROPERTIES TIMEOUT 30)

            add_executable(qray_ragdoll_runtime_tests Tests/RagdollRuntimeTests.cpp)
            target_compile_features(qray_ragdoll_runtime_tests PRIVATE cxx_std_20)
            target_link_libraries(qray_ragdoll_runtime_tests PRIVATE qray_physics $<$<NOT:$<BOOL:${WIN32}>>:m>)
            add_test(NAME qray_ragdoll_runtime_tests COMMAND qray_ragdoll_runtime_tests)
            set_tests_properties(qray_ragdoll_runtime_tests PROPERTIES TIMEOUT 30)
        endif()
    else()
        message(STATUS "QuakeRaySDK: Jolt not found; skipping qray_physics")
    endif()
endif()

include(CMakePackageConfigHelpers)

set(QRAY_RENDERER_CONFIG_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/qray_renderer")
set(QRAY_RENDERER_VERSION "0.98.1")

if(TARGET qray_dismember)
    install(TARGETS qray_dismember
        EXPORT qray_rendererTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(FILES
        Include/qray/rig.h
        Include/qray/dismember_preset.h
        Include/qray/mesh_cut.h
        Include/qray/rig_baker.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qray)
endif()

if(TARGET qray_physics)
    install(TARGETS qray_physics
        EXPORT qray_rendererTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(FILES Include/qray/physics.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qray)
endif()

if(TARGET qray_audio)
    install(TARGETS qray_audio
        EXPORT qray_rendererTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(FILES
        Include/qray/audio_acoustics.h
        Include/qray/audio_device.h
        Include/qray/audio_efx.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qray)
    if(DEFINED CMAKE_INSTALL_DATADIR)
        install(FILES Assets/audio/quakeray-neutral.mhr
            DESTINATION ${CMAKE_INSTALL_DATADIR}/quakeray/hrtf)
    endif()
endif()

if(WIN32)
    install(TARGETS renderer
        EXPORT qray_rendererTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(FILES Include/qray/qray.h Include/qray/effects_policy.h
        Include/qray/host_contract.h Include/qray/gpu_context.h
        Include/qray/sprite_effects.h Include/qray/level_effects.h
        Include/qray/entity_effects.h
        Include/qray/profiler.h Include/qray/profiler_overlay.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qray)
    install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/api/include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
    install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/upscalers/include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
    install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/framegeneration/include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
    if(QR_FFX_VK_RUNTIME_DLL AND EXISTS "${QR_FFX_VK_RUNTIME_DLL}")
        install(FILES "${QR_FFX_VK_RUNTIME_DLL}"
            DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
else()
    install(TARGETS renderer
        EXPORT qray_rendererTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(FILES Include/qray/qray.h Include/qray/effects_policy.h
        Include/qray/host_contract.h Include/qray/gpu_context.h
        Include/qray/sprite_effects.h Include/qray/level_effects.h
        Include/qray/entity_effects.h
        Include/qray/profiler.h Include/qray/profiler_overlay.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/qray)
    if(EXISTS "${QR_FFX_HEADERS_ROOT}/api/include")
        install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/api/include/"
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
        install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/upscalers/include/"
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
        install(DIRECTORY "${QR_FFX_HEADERS_ROOT}/framegeneration/include/"
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ffx)
    endif()
    if(QR_FFX_VK_SO AND EXISTS "${QR_FFX_VK_SO}")
        install(PROGRAMS "${QR_FFX_VK_SO}"
            DESTINATION ${CMAKE_INSTALL_LIBDIR})
    endif()
endif()

install(FILES
    AGENTS.md
    docs/README.md
    docs/agent-integration-guide.md
    docs/api.md
    docs/concurrency.md
    docs/editor-parity.md
    docs/gpu-context.md
    docs/host-driver-contract.md
    docs/host-contract.md
    docs/sky-and-atmosphere.md
    docs/sun-and-god-rays.md
    docs/lights-and-sampling.md
    docs/gi-and-denoiser.md
    docs/idtech8-architecture.md
    docs/host-feature-matrix.md
    docs/spatial-contract.md
    docs/embedding.md
    cmake/nvrhi-max-binding-layouts.patch
    cmake/nvrhi-opacity-micromap.patch
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)
install(DIRECTORY
    docs/features
    docs/examples
    docs/media
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)

set(QRAY_FFX_INCLUDE_INSTALL_DIR "${CMAKE_INSTALL_INCLUDEDIR}/ffx")
set(QRAY_FFX_LIBRARY_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}")

install(EXPORT qray_rendererTargets
    FILE qray_rendererTargets.cmake
    NAMESPACE qray::
    DESTINATION ${QRAY_RENDERER_CONFIG_INSTALL_DIR}
)

configure_package_config_file(
    cmake/qray_rendererConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/qray_rendererConfig.cmake"
    INSTALL_DESTINATION ${QRAY_RENDERER_CONFIG_INSTALL_DIR}
    PATH_VARS QRAY_FFX_INCLUDE_INSTALL_DIR QRAY_FFX_LIBRARY_INSTALL_DIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/qray_rendererConfigVersion.cmake"
    VERSION ${QRAY_RENDERER_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/qray_rendererConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/qray_rendererConfigVersion.cmake"
    DESTINATION ${QRAY_RENDERER_CONFIG_INSTALL_DIR}
)

if(QR_BUILD_EDITOR)
    add_subdirectory(editor)
endif()
