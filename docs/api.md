# Renderer API guide

See [README.md](README.md) for the recommended integration reading order.

This is the concise host-facing map of the QuakeRaySDK renderer. The normative
C ABI and exact field layouts are in the installed `qray/qray.h`. Start
with [embedding.md](embedding.md) for a walkthrough and use
[host-contract.md](host-contract.md) for the adapter boundary,
[sky-and-atmosphere.md](sky-and-atmosphere.md) for sky/cloud setup and
[spatial-contract.md](spatial-contract.md) for units, axes and handedness.
The [host feature matrix](host-feature-matrix.md) links the focused guides for
sun/god rays, lights/DTAL/NEE, GI/ReSTIR/denoiser and other frame blocks.

Current API version: `QR_API_VERSION 1.12.0000`.

The package is source-level: rebuild the host and SDK together when updating.
`QR_API_VERSION`, `QR_SPATIAL_CONVENTION_VERSION` and the in/out
`QrSpatialConvention` header are compatibility checks for the C ABI. The C++
host/sidecar/GPU contracts use their own `QrayContractHeader` versions. This
revision does not promise a binary plugin ABI.

## Supported integration model

- The current package is a Windows (Win32) and Linux (X11/Xlib via
  `QR_USE_SURFACE_XLIB`), SDK-owned Vulkan/NVRHI renderer.
- The host creates a platform window (`HWND` on Windows via
  `pWin32SurfaceInfo`, or an Xlib `Display`/`Window` on Linux via
  `pXlibSurfaceCreateInfo`) and supplies it through `QrInstanceCreateInfo`.
- The SDK owns the Vulkan device, acceleration structures, render targets,
  swapchain and presentation. `qrDrawFrame` renders and presents.
- A C++20 host can pass requirements before device creation and retrieve the
  shared NVRHI/Vulkan context through `qray/gpu_context.h`. The SDK remains the
  sole device owner. See [gpu-context.md](gpu-context.md).
- The host owns game logic, scene extraction, assets, window lifetime, input
  and its application frame loop.
- Native Wayland surfaces and host-owned external Vulkan device / render-target
  injection are not part of this API revision.
- All spatial inputs are meters. See [spatial-contract.md](spatial-contract.md).

## Minimal lifecycle

```text
qrCreateInstance                         (SDK-default requirements)
  or qray::qrCreateInstanceWithGpuRequirements (host-specified requirements)
qray::qrGetGpuContext                    (optional shared GPU access)
  qrSetSpatialConvention
  create materials / cubemaps
  upload static geometry
  upload world partitions and scene lights

repeat each frame:
  qrStartFrame
  concurrently:
    renderer worker: qrAcquireFrame
    host: upload dynamic geometry / overlays / particles / frame lights
          and fill QrDrawFrameInfo
  join host producer work
  qrDrawFrame

qrDestroyInstance before destroying the platform window (HWND / Xlib Window)
```

Use only one creation path. A host that needs the shared NVRHI device must not
create a second device after `qrCreateInstance`.

`qrStartFrame` begins the frame but does not acquire its swapchain image. The
recommended split issues `qrAcquireFrame` after a successful start on a worker
while host CPU producer work runs concurrently. `qrAcquireFrame` performs the
swapchain acquire and waits for the waitable-FIFO present dependency. Join the
host producer branch before `qrDrawFrame`; an acquire still waiting may remain
in flight. The renderer records the scene first and joins the acquire
immediately before its present pass, so scene recording overlaps the display
wait. Pending pre-frame material commands are submitted after acquire and before
the main frame submission.

The original sequence remains compatible: a host may continue directly from
`qrStartFrame` to its frame uploads and then call `qrDrawFrame`. In that case
`qrDrawFrame` performs the acquire lazily after scene recording and before the
present pass.

There is no separate `qrEndFrame`: `qrDrawFrame` ends, submits and presents the
frame. If `qrStartFrame` succeeds, call `qrDrawFrame` before starting another
frame.

### Instance creation

The create-info struct itself is borrowed only for instance creation, through
either `qrCreateInstance` or `qray::qrCreateInstanceWithGpuRequirements`. Its
platform surface descriptor (`pWin32SurfaceInfo` on Windows or
`pXlibSurfaceCreateInfo` on Linux) must describe a window that outlives the
instance, and the file callbacks plus `pUserLoadFileData` must remain callable
for the instance lifetime. Keep every string and path alive through the
creation call; do not assume the SDK retains those character buffers.

The create info must contain a valid platform surface (`pWin32SurfaceInfo` on
Windows or `pXlibSurfaceCreateInfo` on Linux) and a non-zero
`rasterizedSkyCubemapSize`; both albedo-layer limits must not exceed the
renderer's three-layer material limit. A host should also set an application
name, shader folder, blue-noise file, file callbacks and sensible raster vertex
and index capacities.

`pConfigPath` selects the renderer's local configuration file and may be null.
The full set of texture-override paths and color-space flags controls optional
asset overrides; they are not required for a host that creates materials from
in-memory RGBA8 data or its own UTF-8 relative texture paths.

## Ownership and lifetime

| Item | Owner | Lifetime rule |
|---|---|---|
| Platform window (`HWND` / Xlib `Window` & `Display`) | Host | Must outlive `QrInstance`. Destroy the instance first. |
| Vulkan/NVRHI device, swapchain, render targets, BLAS/TLAS | SDK | Owned and released by `qrDestroyInstance`. |
| Shared `QrayGpuContext` | SDK | Borrowed through `qrGetGpuContext`; invalid after `qrDestroyInstance`. |
| Host-created NVRHI/Vulkan resources | Host | Use the returned device; release before `qrDestroyInstance`. |
| `QrMaterial`, `QrCubemap` | SDK object, host handle | Destroy with their API when no scene object references them; otherwise instance teardown releases them. |
| Geometry `uniqueID` | Host-assigned | Stable for the object's rendered lifetime; changing winding sign requires re-upload. |
| Upload pointers (`pVertices`, `pLights`, frame parameter pointers, readback `pDst`) | Host | Must remain valid for the duration of the call. The SDK copies scene uploads synchronously. |
| Readback destination | Host | Must remain valid until `qrGetFrameReadbackStatus` reports done. |
| Shaders, blue-noise asset, FSR provider (`.dll` / `.so`) | Host deployment | Paths are supplied to instance creation; files must exist at runtime. |

Use one render/frame thread unless a narrower concurrency rule is explicitly
documented. `qrAcquireFrame` is such a rule: after `qrStartFrame`, one caller
may run the acquire on a worker concurrently with host CPU producer work. This
does not make other uploads or arbitrary host containers thread-safe. Keep one
owner for the explicit acquire. Join every producer before `qrDrawFrame`; the
acquire may still be running and is joined inside `qrDrawFrame` at the present
boundary. Keep the instance and window alive for the worker call.
Upload-lane and dynamic-shape calls are diagnostics or tuning, not a general
thread-safety promise. See [concurrency.md](concurrency.md) for the consolidated
host threading, deferred-light, and upload-order determinism contract.

### State lifetime

| State | Lifetime |
|---|---|
| Spatial convention | Instance lifetime after the first spatial/fog upload or drawn frame; set it before either. |
| Static and static-movable geometry, cluster topology, world-light faces | Persistent until explicitly replaced or the instance is destroyed. |
| Dynamic geometry | Current frame; upload it again after every `qrStartFrame` in which it is visible. |
| Rasterized geometry, particle points, decals, portals and distortions | Current frame; the queues are reset at the frame boundary. |
| Frame lights and deferred-light batch | Current frame. |
| Fog volumes, smoke wind, material and cubemap handles | Persistent until replaced/destroyed or the instance is destroyed. |
| `QrDrawFrameInfo` and its parameter blocks | Borrowed only for `qrDrawFrame`. |

## Public handles and common types

- `QrInstance` - renderer/device/swapchain instance.
- `QrMaterial` - immutable or updateable material handle; `QR_NO_MATERIAL` is
  the null value.
- `QrCubemap` - cubemap handle; `QR_EMPTY_CUBEMAP` is the null value.
- `QrResult` - every fallible call returns a status. Use
  `qrGetResultDescription` for logs.
- `QrFloat2D`, `QrFloat3D`, `QrFloat4D`, `QrExtent2D`, `QrExtent3D`,
  `QrRect2D`, `QrViewport`, `QrTransform`, `QrMatrix3D` - shared value types.
- `QrBool32` uses `QR_TRUE` / `QR_FALSE`; zero initialization is safe.
- `packedColor` in `QrVertex` and `QrParticlePoint` is little-endian RGBA8:
  red in bits 0..7, green in 8..15, blue in 16..23 and alpha in 24..31.

## API catalogue

### Host driver contract layer

`qray/host_contract.h` is an optional C++20 source-level layer over the C ABI.
It defines `QraySceneAsset`, `QrayFrameView`, `QrayFrameUpdates`,
`IQrayHost` and `QraySidecar`, plus `QraySceneBinding` for lowering scene and
frame records into the existing `qr*` calls.

The C ABI remains normative for transport and resource ownership. The contract
layer does not create a second scene path. It prevalidates borrowed input,
creates and owns scene materials, preserves source/runtime identity separation
and dispatches only supported updates. See
[host-driver-contract.md](host-driver-contract.md).

### Shared GPU context

`qray/gpu_context.h` is the optional NVRHI/Vulkan contract. It is independent
from the C scene transport and is versioned by `kGpuContextContractVersion`.

| Function | Purpose |
|---|---|
| `qray::qrCreateInstanceWithGpuRequirements` | Create the SDK-owned device after merging host requirements |
| `qray::qrGetGpuContext` | Retrieve borrowed NVRHI and native Vulkan handles |
| `qray::qrSetGpuFrameHooks` | Record host work in `BeforeRenderer` or `BeforePresent` |
| `qray::qrayValidateGpuRequirements` | Validate a requirements descriptor without creating a device |
| `qray::qrayGetGpuContractInfo` | Query limits, contract version and minimum Vulkan version |
| `qray::qrayGetGpuContextContractVersion` | Query the numeric GPU-context contract version |

See [gpu-context.md](gpu-context.md) for ownership, callbacks and the complete
creation sequence.

### Instance, spatial frame and global scene state

| Function | Purpose |
|---|---|
| `qrCreateInstance` | Create the renderer from `QrInstanceCreateInfo`. |
| `qrDestroyInstance` | Destroy all SDK GPU resources; call before destroying the platform window (`HWND` / Xlib `Window`). |
| `qrSetSpatialConvention` | Declare host axes and handedness before spatial uploads. |
| `qrGetSpatialConvention` | Read the active convention; initialize its `size` and `version` before the call. |
| `qrSetSmokeWindDirection` | Set persistent smoke advection direction in host scene space. |
| `qrGetSmokeWindDirection` | Read the current smoke wind direction. |
| `qrSetSmokeRenderMode` | Select volumetric (`QR_SMOKE_RENDER_MODE_VOLUMETRIC`, default) or legacy billboard (`QR_SMOKE_RENDER_MODE_LEGACY`) smoke rendering. |
| `qrGetSmokeRenderMode` | Read the active smoke rendering mode. |

Instance creation also selects texture limits, shader and blue-noise paths,
texture override conventions, color spaces and optional feature budgets. See
`QrInstanceCreateInfo` for the complete field list.

### Ray-traced geometry

| Function | Purpose |
|---|---|
| `qrBeginStaticGeometries` | Open a static world submission window. |
| `qrUploadGeometry` | Upload static, static-movable or dynamic triangle geometry described by `QrGeometryUploadInfo` (including optional `stainObjectId` for moving-brush local-space surface stains). |
| `qrSubmitStaticGeometries` | Close the static window and build/update the static acceleration structures. |
| `qrUpdateGeometryTransform` | Change the transform of stable static-movable or dynamic geometry. |
| `qrUpdateGeometryTexCoords` | Patch one or more UV layers without re-uploading the mesh. |

Static geometry normally uploads once per map. Movable and dynamic geometry can
be uploaded again after `qrStartFrame`; use stable `uniqueID` values so history,
lights and renderer-side matching remain coherent.

### Rasterized scene, overlays, particles, decals and portals

| Function | Purpose |
|---|---|
| `qrUploadRasterizedGeometry` | Upload `DEFAULT`, `SKY` or `SWAPCHAIN` raster geometry using the pipeline state in the payload. |
| `qrUploadParticles` | Upload per-frame camera-facing or smoke particle points. |
| `qrUploadDecal` | Upload a decal transform, material and optional `QrDecalUploadFlags` (including `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT` to project strictly onto dynamic non-brush meshes). |
| `qrUploadPortal` | Upload the two-sided transform data for a portal. |
| `qrSetParticleProxyGate` | Control traced particle proxies behind reflection/refraction surfaces. `gate`: `0` force open, `1` automatic, `2` force closed; `glassParticles` enables proxy capture for the frame. |

`DEFAULT` and `SKY` are world-space. `SWAPCHAIN` is screen-space in pixels and
is used for HUD, menus and other overlays. `FORCE_LINE_LIST` geometry is not
triangle-rewound. The raster upload limits come from `QrInstanceCreateInfo`.
`SWAPCHAIN` has no depth attachment and rejects depth-test/depth-write state.
For `SWAPCHAIN`, positions use a top-left pixel origin and `pViewProjection`
converts them to clip space; `scissor` uses the same pixel origin. A
full-viewport orthographic matrix has `m[0] = 2/width`,
`m[5] = 2/height`, `m[10] = -1`, `m[12] = m[13] = -1` and `m[15] = 1`
in the column-major array.

Raster entries preserve upload order only inside each emitted category. The
overlay records `DEFAULT` entries carrying `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY`
first (immediately after the RT depth copy and before all visible overlay draws),
then ordinary `DEFAULT` world draws, lit particle geometry, point-particle batches,
GPU particles and smoke in that fixed order; `SKY` and `SWAPCHAIN` remain separate
ordered streams. `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY` writes to the overlay
D32 depth buffer with color output disabled on both color targets and backface
culling matching primary RT rays (`rayCullBackFacingTriangles`), leaving
`framebufDepthNdc` unmodified for FSR/DLSS; it does not trigger the raster overlay
pass when no visible overlay draws exist in the frame. The SDK does not sort
opaque, alpha-tested or blended draws. Submit opaque/alpha-tested first, then
blended far-to-near, and sort vertices/points inside a batch before upload when
their overlap makes order observable. The full contract is in the public header
and the host pattern is in
[embedding.md](embedding.md#6-sprite-and-effect-adapter-pattern). Blend state is
a source/destination pair from `QrBlendFactor` with an add operation;
DST_ALPHA, subtract/min/max and separate alpha equations are not exposed.
Concurrent upload calls are made safe by the renderer lock, but their relative
order is unspecified; a host must serialize calls itself when blending makes
that order observable.

`DEPTH_ONLY`, `SMOKE` and particle state are valid only for `DEFAULT` geometry
(`SWAPCHAIN` and `SKY` reject them with `QR_WRONG_ARGUMENT`). `DEPTH_ONLY`,
`SMOKE` and `PARTICLE` / `PARTICLE_SPRITE` are mutually exclusive.
`qrUploadParticles` is a specialized point-sprite batch and always uses
`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`; use `qrUploadRasterizedGeometry` when another
blend equation is required.

### Materials and cubemaps

| Function | Purpose |
|---|---|
| `qrCreateMaterial` | Create a material from albedo/alpha, roughness-metallic-emission and normal textures or a relative path. |
| `qrCreateAnimatedMaterial` | Create a material with multiple switchable frames. |
| `qrChangeAnimatedMaterialFrame` | Select the active frame of an animated material. |
| `qrUpdateMaterialContents` | Replace texture contents for an updateable material. |
| `qrCanUpdateMaterialContents` | Query whether a material accepts an update of the given size. |
| `qrDestroyMaterial` | Destroy a material handle when no remaining scene object uses it. |
| `qrCreateCubemap` | Create a cubemap from six faces or relative face paths. |
| `qrDestroyCubemap` | Destroy a cubemap handle. |

Materials are referenced by `QrLayeredMaterial` in geometry and by raster,
decal and area-light payloads. The primary texture contract is three logical
inputs: albedo/alpha, combined roughness/metallic/emission and normal. An
in-memory texture is one tightly packed RGBA8 level of
`QrMaterialCreateInfo.size`; the SDK generates mipmaps unless
`QR_MATERIAL_CREATE_DONT_GENERATE_MIPMAPS_BIT` is set. The
`QrTextureSwizzling` value defines the RME channel order. Albedo follows the
instance's original/override sRGB flags; material data and normals are linear.
A host that owns palette, 16-bit or compressed source formats must decode them
before this upload.

Cubemap faces are RGBA8 and square, with `sideSize` applying to in-memory
faces. The face order in `QrCubemapFaceData` and `QrCubemapFacePaths` is the
field order: `+X`, `-X`, `+Y`, `-Y`, `+Z`, `-Z`. Supply either six in-memory
faces or six relative paths; the host owns any source-image decoding.

### Scene and dynamic lights

| Function | Purpose |
|---|---|
| `qrUploadDirectionalLight` | Upload sun/global directional light via `QrDirectionalLightUploadInfo`. |
| `qrUploadSphericalLight` | Upload a point/spherical light. |
| `qrUploadSpotLight` | Upload a cone light. |
| `qrUploadPolygonalLight` | Upload a three-vertex polygonal light. |
| `qrUploadTexturedAreaLight` | Upload one textured area light. |
| `qrUploadTexturedAreaLights` | Upload a batch of textured area lights. |
| `qrUploadDtalGroups` | Upload dynamic textured area-light groups and their members. |
| `qrBeginDeferredLightUploads` | Open an optional balanced deferred light upload batch. |
| `qrEndDeferredLightUploads` | Close the deferred upload batch. |
| `qrFlushDeferredLightUploads` | Commit the deferred upload batch to the active frame. |

Light types use the color and area conventions in
[spatial-contract.md](spatial-contract.md). For ordinary hosts, upload the
lights relevant to the current frame after `qrStartFrame`. Deferred batching is
an optional optimization for hosts with parallel scene producers.

### Sky visibility, LightGrid diagnostics, and local irradiance volumes

| Function | Purpose |
|---|---|
| `qrUploadClusterSkyVisibility` | Upload optional 1-shifted per-cluster sky-visibility bitset (`<= 8191` clusters; omitted/null defaults all clusters sky-visible). |
| `qrSetLightGridReachOverrides` | Override auto-estimated GPU LightGrid culling reaches per light `uniqueID`. |
| `qrGenerateLocalLightVolumes` | Auto-generate `QrLightVolumeLocal` room AABBs from cluster bounds (or scene bounds). |
| `qrGetLightGridStats` | Inspect CPU light-grid oracle counts and cascade cell saturation statistics. |
| `qrGetLightGridList` | Inspect the CPU light-grid light IDs resolved for a metric world position. |
| `qrGetLightGridTail` | Inspect the CPU light-grid tail reservoir entries resolved for a metric world position. |

Hierarchy:

```text
per-frame lights (directional / spherical / spot / polygonal / DTAL)
  -> optional qrUploadClusterSkyVisibility / qrSetLightGridReachOverrides
  -> qrDrawFrame (GPU LightGrid + Direct ReSTIR + Wave 3 GI)
```

Lights are evaluated on the GPU by the host-independent cascaded LightGrid and
Direct ReSTIR passes. Cluster sky-visibility bits are topology, not spatial
units; omitting `qrUploadClusterSkyVisibility` requests the SDK's all-sky-visible
fallback (`0xFF`). Stable light `uniqueID` values across frames preserve temporal
ReSTIR remapping (`prevToCur`) and prevent `DirtyLightPolicy` cache thrashing,
and allow `qrSetLightGridReachOverrides` and LightGrid diagnostics to identify
lights. The SDK does not parse the host's entity or map format.

### Frame lifecycle, fog and global availability

| Function | Purpose |
|---|---|
| `qrStartFrame` | Begin the frame slot described by `QrStartFrameInfo` and prepare its frame-scoped state. It does not acquire the swapchain image. |
| `qrAcquireFrame` | After `qrStartFrame`, acquire the swapchain image and wait for the waitable-FIFO present dependency. It may run on a worker concurrently with host CPU producer work and renderer scene recording. |
| `qrDrawFrame` | Consume `QrDrawFrameInfo`, record the scene, join a pending acquire at the present boundary, submit and present. If no explicit acquire occurred, it acquires lazily at that boundary. |
| `qrSetFogVolumes` | Replace the persistent local fog-volume set. |
| `qrIsSuspended` | Query whether presentation is currently suspended (for example when minimized). |
| `qrIsRenderUpscaleTechniqueAvailable` | Query FSR 3 / FSR 4 / DLSS / fallback availability (`AMD_FSR4` checks ML provider support directly with no 3.x fallback). |
| `qrIsFrameGenerationAvailable` | Query whether `QR_FRAME_GENERATION_MODE_FSR4` (ML 4.x+, no 3.x fallback) or `QR_FRAME_GENERATION_MODE_FSR3` (analytical 3.x) is supported on the active device and installed FFX libraries. |
| `qrSetFrameGeneration` | Request `QrFrameGenerationMode` (`OFF`, `FSR4`, `FSR3`) and async-compute / debug line flags via `QrFrameGenerationInfo` (recreates swapchain when toggled). |
| `qrGetFrameGenerationStatus` | Read live availability, active state, provider versions (`pUpscaleProvider`, `pFrameGenerationProvider`, `pSwapchainProvider`), and `presentedFpsX10` (actual presented FPS including generated frames). |

At runtime, the FidelityFX loader discovers providers in priority order: `$QRAY_FFX_DIR`, `<exe>/` and `<exe>/ffx/`, renderer module directory (and `<module>/ffx/`), and system search paths. On Windows it loads the signed AMD add-on DLLs (`amd_fidelityfx_loader_vk.dll` + signed provider DLLs) or `amd_fidelityfx_vk.dll`; on Linux it can load both a preferred ML provider (`libamd_fidelityfx_loader_vk.so`, `libamd_fidelityfx_upscaler_vk.so`, or `amd_fidelityfx_upscaler_vk.so`) and the open-source `Source/FidelityFX_SDK_1.1.4` fallback (`libamd_fidelityfx_vk.so`), routing each context directly to its owning library. `QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4` queries loaded providers dynamically on both Windows and Linux with no silent fallback to analytical 3.x (hosts report `"Not available"` when no ML provider is loaded), while `QR_FRAME_GENERATION_MODE_FSR4` remains disabled on native Linux until official Linux FG 4.x binaries exist. While frame generation is active on the swapchain, the SDK enforces `QR_PRESENT_MODE_VSYNC` (`VK_PRESENT_MODE_FIFO_KHR`) to preserve valid interpolation pacing and restores the caller's requested present mode once frame generation turns off.

For the recommended flow, call `qrAcquireFrame` after a successful
`qrStartFrame` and run it alongside preparation and upload of frame-scoped
geometry, overlays, particles and frame lights. Join the host producer branch,
then call `qrDrawFrame` exactly once; the still-running acquire is joined after
scene recording and before present. Pre-frame material commands are submitted
after acquire and before the main frame submission. A host that omits the
explicit acquire keeps the legacy sequence: upload the frame data, then call
`qrDrawFrame`, which acquires lazily at the same present boundary.

As with other `qr*` calls, a suspended instance follows the existing `Call`
behavior (`QR_SUCCESS` without invoking the acquire). Calling
`qrAcquireFrame` while no frame is active, including before a successful
`qrStartFrame` or after `qrDrawFrame`, returns `QR_FRAME_WASNT_STARTED`.
Starting another frame before drawing the active one follows the existing
`QR_FRAME_WASNT_ENDED` path, and an invalid instance returns
`QR_WRONG_INSTANCE`. Check the result before continuing to `qrDrawFrame`.

The SDK maps presentation modes explicitly and does not substitute another
mode when the surface does not support the requested one:

| Mode | Vulkan present mode | Behavior |
|---|---|---|
| `QR_PRESENT_MODE_MAILBOX` | `VK_PRESENT_MODE_MAILBOX_KHR` | Uncapped rendering; the latest queued image is displayed. |
| `QR_PRESENT_MODE_VSYNC` | `VK_PRESENT_MODE_FIFO_KHR` | Display-paced FIFO presentation. |
| `QR_PRESENT_MODE_ADAPTIVE` | `VK_PRESENT_MODE_FIFO_RELAXED_KHR` | Display-paced until a frame is late. |
| `QR_PRESENT_MODE_IMMEDIATE` | `VK_PRESENT_MODE_IMMEDIATE_KHR` | Unsynchronised experimental presentation with tearing. |

For interactive presentation use `QR_PRESENT_MODE_VSYNC` and
`maxFrameLatency = 1`. This enables waitable FIFO pacing. A latency of `0`
allows several submitted frames to precede their display and is intended for
throughput measurements, not normal gameplay. With waitable FIFO pacing,
`qrAcquireFrame` is the explicit point that waits for the previous displayed
frame; the wait can overlap scene recording, and the lazy acquire in
`qrDrawFrame` has the same behavior. Mailbox and Immediate presentation do not
use this wait.

### Frame payload

The required camera portion of `QrDrawFrameInfo` contains the column-major
world-to-view matrix, vertical FOV, near/far planes, ray length, optional up
vector, ray-cull mask and current time. The renderer constructs projection and
owns all output images. Optional pointer blocks select rendering features:

| Block | Controls |
|---|---|
| `QrDrawFrameRenderResolutionParams` | Native/custom render size, upscaler and sharpen technique. |
| `QrDrawFrameIlluminationParams` | Bounces, denoiser, light sampling, ReSTIR and GI controls. |
| `QrDrawFrameVolumetricParams` | Supplies `volumetricFar` (meters) for volumetric / froxel light-shaft range (`ResolveVolumetricCameraFar`). All other fields (`enable`, `useSimpleDepthBased`, `ambientColor`, `scaterring`, `sourceColor`, `sourceDirection`, `sourceAssymetry`) are currently bypassed while `coreQ2RTX = 1u` in `CmPrepareFinal.comp.hlsl`. |
| `QrDrawFrameTonemappingParams` | Exposure and tone curve. |
| `QrDrawFrameBloomParams` | Bloom intensity and threshold. |
| `QrDrawFrameReflectRefractParams` | Water, acid, glass, portals and their media properties. |
| `QrDrawFrameSkyParams` | Sky type, sun disc, clouds, god rays (`godRaysQuality` `0..4` scales `sunStepScale`) and cubemap rotation; see [sky-and-atmosphere.md](sky-and-atmosphere.md). |
| `QrDrawFrameTexturesParams` | Normal strength, material sampling (`samplerMipmapMode`: trilinear linear / bilinear nearest; `samplerAnisotropy`: `0` = default 16x clamped to device limit, `1` = off, `2/4/8/16`), emission and light-style behavior. |
| `QrDrawFrameLevelFogParams` | Global level fog color and density. |
| `QrDrawFrameDebugParams` | Diagnostic visualization flags. |
| `QrDrawFramePostEffectsParams` | Wipe, radial/motion blur, tint, bloom, HDR distortion, color grading, sharpen, DOF, vignette, film grain, local exposure, screen drops/liquids, underwater atmosphere (`pUnderwater`), and gameplay effects. |

Pass `nullptr` for optional blocks to use renderer defaults. The SDK does not
retain these pointers after `qrDrawFrame`.

### GPU Physics Particles and 3D Vector Fields

| Function | Purpose |
|---|---|
| `qrSpawnParticleBurst` | Queue a one-shot GPU particle burst (`QrParticleBurstInfo`) with world-collision (`RayQuery`) and optional vector-field flags (`SPARK`, `BILLBOARD`, `RETRO_SQUARE`, `DEBRIS_3D`, `LIQUID`). |
| `qrUploadParticleEmitters` | Replace persistent GPU particle emitters (`QrParticleEmitterInfo`: continuous `spawnRate`, optional `lightStyleIndex` + `QrParticleLightStyleMode` sync `MODULATE`/`FLICKER_BURST`/`ON_LOW`/`ON_HIGH` driven by `lightStyleScales[]`). |
| `qrResetGpuParticles` | Clear all active GPU particles and reset continuous emitter/light-style state accumulators. Call explicitly on map/scene transitions (`qrBeginStaticGeometries` preserves active particles and surface stains and re-validates resting attachments against the updated static scene). |
| `qrCreateVectorField` | Upload a 3D velocity LUT (`QrVectorFieldCreateInfo`, meters per second) into the GPU 3D atlas (up to 16 active `QrVectorField` handles). |
| `qrDestroyVectorField` | Free a `QrVectorField` slot allocated by `qrCreateVectorField`. |
| `qrSetVectorFieldVolumes` | Set up to `QR_MAX_VECTOR_FIELD_VOLUMES` (16) active oriented 3D vector field boxes (`LUT_3D`, `CURL_NOISE`, `VORTEX`, `POINT_FORCE`, `DIRECTIONAL`). |

### Post-processing and distortion primitives

| Function / block | Purpose |
|---|---|
| `qrUploadDistortions` | Upload per-frame 3D `QrDistortionPrimitive` emitters (`QR_DISTORTION_TYPE_HEAT_HAZE`, `QR_DISTORTION_TYPE_SHOCKWAVE`, `QR_DISTORTION_TYPE_VORTEX`), cleared on `qrStartFrame`. |
| `QrPostEffectsDistortionParams` | HDR refraction post-pass (`pDistortion`): scales heat haze, shockwave, vortex, chromatic dispersion, max pixel offset and quality; emits a per-pixel reactive mask for upscalers. |
| `QrPostEffectsColorGradingParams` | Scene color grading (`pColorGrading`): temperature, tint, log-pivot contrast, saturation, vibrance and lift/gamma/gain. |
| `QrPostEffectsMotionBlurParams` | Per-object and optional camera-motion velocity blur (`pMotionBlur`) with sample count, max pixel radius and first-person weapon toggle. |
| `QrPostEffectsUnderwaterParams` | Underwater atmosphere post-pass (`pUnderwater`): murk intensity/density, depth blur strength, and suspended particle intensity/density (paired with liquid-transmitting god rays). |

`QrDistortionPrimitive` positions, radii and heights are in world-space meters;
a `{0, 0, 0}` `axis` falls back to `worldUpVector`. Up to `QR_MAX_DISTORTION_PRIMITIVES`
(64) culled and distance-sorted primitives are evaluated per frame. When distortion
or wave refraction is active, the distortion pass writes an `R8_UNORM` reactive
mask consumed by FSR 3.1 (`QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3`) and Q2 TAAU
(`CmQ2TAAU`) to suppress temporal ghosting over refracting pixels.

`QrPostEffectCRT` and `QrDrawFramePostEffectsParams.pCRT` were removed in
`1.08.0000`. `QrPostEffectsLensFlareParams`,
`QrDrawFramePostEffectsParams.pLensFlare`, and
`QrComposePostGpuTimings.composeFlareMs` were removed in `1.12.0000`.

### Readback, screenshots and diagnostics

| Function | Purpose |
|---|---|
| `qrGetFrameReadbackRequirements` | Get final-image dimensions, pitch and buffer size for a supported format. |
| `qrRequestFrameReadback` | Queue final LDR pixels into a host buffer. |
| `qrGetFrameReadbackStatus` | Poll an asynchronous readback request. |
| `qrRequestScreenshot` | File-based screenshot convenience; not a hot-path API. |
| `qrGetFrameStats` | Read legacy ray/FPS counters. |
| `qrGetFrameStatsEx` | Read detailed frame, GPU, CPU, raster and dynamic-BLAS statistics. |
| `qrGetCpuPassName` | Map a `QrCpuPassIndex` to a display name. |
| `qrGetGpuPassName` | Map a GPU pass index to a display name. |
| `qrGetAdapterInfo` | Read Vulkan adapter, driver and API identities. |
| `qrGetResultDescription` | Convert a `QrResult` to a stable human-readable description. |

Readback is asynchronous and returns the composited final image. Do not wait
for device idle; poll the request. `qrRequestScreenshot` may synchronize and
should be used outside performance-sensitive frames.

### Upload and dynamic-shape instrumentation

These calls are optional tuning/diagnostics for advanced hosts:

| Function | Purpose |
|---|---|
| `qrUploadLanePush` | Attribute subsequent uploads to a `QrUploadLane`. |
| `qrUploadLanePop` | Leave the current lane. |
| `qrSetUploadLockTracing` | Enable upload-lock timing collection. |
| `qrUploadLockStatsReset` | Clear upload-lock statistics. |
| `qrGetUploadLockStats` | Read `QrUploadLockStats`. |
| `qrSetDynamicShapeSortedReuse` | Enable/disable sorted dynamic-BLAS shape reuse. |
| `qrSetDynamicShapeHeadroom` | Set dynamic shape allocation headroom. |
| `qrSetDynamicShapeRefit` | Enable/disable refit policy where supported. |

They are not required for a first correct integration.

## Error and initialization rules

- Check every `QrResult`; fail initialization on `qrCreateInstance` or
  `qray::qrCreateInstanceWithGpuRequirements`, and on `qrSetSpatialConvention`
  failure.
- Zero-initialize public structs before filling them.
- Call `qrSetSpatialConvention` before the first spatial upload or frame.
- The `qr*` C ABI does not accept host-owned Vulkan objects. Device sharing is
  the separate C++ `gpu_context.h` contract: create host resources on the
  returned device and use the documented frame callbacks.
- Upload arrays are borrowed for the call. Do not free them while the call is
  executing.
- Destroy the renderer instance before destroying the platform window (`HWND` on
  Windows, Xlib `Window`/`Display` on Linux).
- Deploy compiled shaders, the blue-noise texture and the FidelityFX provider
  next to the executable or configure their paths explicitly.
- Link through `qray::renderer`; the target exports `QR_STATIC` plus
  `QR_USE_SURFACE_WIN32` and `NOMINMAX` on Windows, or `QR_USE_SURFACE_XLIB` on
  Linux. Do not mix a DLL-style `qray.h` declaration with the static library.

## Conformance expectations

The engine-free tests exercise spatial conversion, frame readback, world-light
fallback, mirrored scenes, clouds, post effects, dynamic geometry and
non-uniform vertex transforms. A new host adapter should preserve the API
contract rather than reproducing QuakeRay's native units or coordinate frame.
The adapter-side feature mapping and unsupported legacy effects are in
[host-contract.md](host-contract.md).

## Optional Rig, Dismemberment & Jolt Physics Modules

In addition to `qray::renderer` and `qray::audio`, the SDK provides two optional
host-independent CPU libraries for character dismemberment and physics simulation:

- **`qray::dismember`** (`QR_BUILD_DISMEMBER=ON`, zero external dependencies):
  - `qray/rig.h` — Skeletal/SSDR `.qrig` binary loader, FK pose evaluator, and
    default part rules (`QR_Rig_ApplyDefaultPartRules`).
  - `qray/rig_baker.h` — Host-agnostic procedural rig & SSDR weight baker
    (`QR_RigBaker_Bake`) supporting any vertex-animated mesh or optional reference
    skeleton transfer without Quake asset formats.
  - `qray/dismember_preset.h` — Dependency-free YAML parser/formatter for authored
    cut presets (`qray.dismember.yaml`) plus Euler/plane-basis math shared between
    runtime and `quakerayeditor`.
  - `qray/mesh_cut.h` — Capped bounded-plane mesh slicing (`QR_MeshCut_*`), also
    shared directly by `quakerayeditor` via `QR_MeshCut_SliceByBoundedPlaneEx`.
- **`qray::physics`** (`QR_BUILD_PHYSICS=ON`, requires Jolt Physics):
  - `qray/physics.h` — Jolt Physics simulation world, articulated ragdolls,
    dismembered chunk dynamics, and wall-pinning (`QR_PhysicsCore_*`), plus
    real-collider wireframe debug extraction (`QR_PhysicsCore_CollectDebugColliders`
    and `QR_PhysicsCore_BuildChunkDebugCollider`).
  - Configure spatial scale, optional game-specific hit/sever/impulse policies,
    and optional external worker-pool hooks (`submit_job`, `get_max_concurrency`,
    `job_user_data` — avoiding a duplicate Jolt thread pool when sharing the
    host's task system) at initialization via
    `QR_PhysicsCore_InitEx(&qr_physics_config_t)` without coupling the SDK to
    host game rules.
