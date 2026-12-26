# Shared GPU context contract

`qray/gpu_context.h` exposes the renderer's NVRHI/Vulkan device to a C++ host.
The SDK creates and owns exactly one device per `QrInstance`; the host receives
a borrowed NVRHI device and the negotiated native Vulkan handles.

This is a source-level C++20 contract over the existing renderer package. The
C ABI in `qray.h` remains the transport for scene and frame data. The GPU
contract does not create a second renderer or a second scene path.

## Choose one ownership path

Use exactly one instance path for a render target:

| Host needs | Creation path |
|---|---|
| C host, scene-only integration, or GPU host that accepts the SDK-default device requirements | `qrCreateInstance` |
| C++ NVRHI host that must request custom extensions, features, queues or formats before creation | `qray::qrCreateInstanceWithGpuRequirements` |

Do not call `qrCreateInstance` first and then create an unrelated
`VkDevice`/NVRHI device for the same renderer or window. There must be one
device for the SDK renderer and all participating host GPU resources.
Both creation paths expose the SDK-owned device through `qrGetGpuContext`;
`qrCreateInstanceWithGpuRequirements` only adds host-specific negotiation.
If the host does not need GPU access, do not use `gpu_context.h`.

## Non-negotiable rules

- The SDK owns the one `VkInstance`, `VkPhysicalDevice`, `VkDevice` and NVRHI
  device associated with a `QrInstance`.
- The host must not create a second Vulkan/NVRHI device for the same rendering
  context. Different `VkDevice` objects cannot share ordinary images, buffers
  or memory without an explicit external-memory protocol.
- Every host resource that participates in SDK frames must be created through
  `context.pDevice` (or the returned native `VkDevice` when NVRHI is not used).
- The host may own resources and their allocators, but not the device,
  swapchain, queues or present operation.
- If native Vulkan resources are required, keep their allocator on the returned
  `context.nativeVulkan.device`; do not create a second device just to obtain a
  separate allocator instance.
- One `QrInstance` is one SDK-owned GPU context. Independent windows need
  independent instances; every instance creates another device and memory
  context. Do not create one instance per pass, camera or view.
- Destroy all host resources and remove frame hooks before
  `qrDestroyInstance`.

The host must provide the same compatible `nvrhi` and `nvrhi_vk` targets as the
rest of the package:

```cmake
find_package(Vulkan REQUIRED)
add_subdirectory(path/to/nvrhi)
find_package(qray_renderer CONFIG REQUIRED)
target_link_libraries(my_host PRIVATE qray::renderer)
```

## Ownership model

```text
qray::qrCreateInstanceWithGpuRequirements
  SDK selects VkPhysicalDevice
  SDK creates VkDevice and queues
  SDK creates the NVRHI device
  SDK negotiates host requirements and SDK requirements

qray::qrGetGpuContext
  host receives borrowed NVRHI/Vulkan handles

host and SDK both use the same NVRHI device

host releases its own NVRHI resources
SDK releases renderer resources, NVRHI device, VkDevice and VkInstance
```

The host must not destroy the NVRHI device, `VkDevice`, queues, surface or
swapchain. A `QrayGpuContext` and all pointers inside it become invalid when
`qrDestroyInstance` is called.

## Requirements before device creation

Requirements are passed to a separate creation function because
`QrInstanceCreateInfo` has no extensible header:

The examples below assume `using namespace qray;`.

```cpp
QrayGpuRequirements gpuRequirements = {};
gpuRequirements.header = {
    sizeof(QrayGpuRequirements),
    qray::kGpuContextContractVersion,
};

QrInstance instance = nullptr;
QrResult result = qray::qrCreateInstanceWithGpuRequirements(
    &instanceInfo,
    &gpuRequirements,
    &instance);
```

The original `qrCreateInstance` remains valid and uses the SDK defaults. Its
resulting device can still be retrieved with `qrGetGpuContext`, but custom
requirements must be passed through the dedicated function before creation.

`QrayGpuRequirements` supports:

| Requirement | Meaning |
|---|---|
| `minVulkanApiVersion` | Minimum physical-device Vulkan version; at least `VK_API_VERSION_1_3` |
| `minimumFramesInFlight` | Required frame slots; must not exceed `QrayGpuContractInfo::maximumFramesInFlight` |
| `requiredInstanceExtensions` | Instance extensions that must be present before `vkCreateInstance` |
| `requiredDeviceExtensions` | Device extensions that must be enabled at `vkCreateDevice` |
| `requiredNvrhiFeatures` | NVRHI features checked immediately after NVRHI device creation |
| `requiredFormats` | Image formats, usage, tiling and sample counts checked before device creation |
| `queues` | Required graphics/present, compute and transfer queue counts |
| `preferredPhysicalDevice` | Candidate tried first; other valid devices may remain fallbacks |
| `pfnValidateDevice` | Optional host callback for limits, memory policy or other native checks |
| `pfnGetVulkanFeatureChain` | Optional host feature-chain extension for native Vulkan features |

`minimumFramesInFlight` is a lower bound; `QrayGpuContext::capabilities.framesInFlight`
reports the actual SDK slot count.

Queue defaults are one graphics/present queue, one compute queue and one
transfer queue. A family may serve multiple roles. The dedicated flags require
a compute family without graphics capability, or a transfer family without
graphics or compute capability. The current maximum is 16 queues per family and
is reported by `qrayGetGpuContractInfo()`. The SDK's graphics/present family
must also support compute and transfer; a graphics-only family is not a valid
renderer queue.

Format requirements are checked as 2D images:

```cpp
QrayGpuFormatRequirement format = {};
format.format = VK_FORMAT_R16G16B16A16_SFLOAT;
format.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
format.tiling = VK_IMAGE_TILING_OPTIMAL;
format.samples = VK_SAMPLE_COUNT_1_BIT;
format.requiredFormatFeatures =
    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
    VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
gpuRequirements.requiredFormats = { &format, 1 };
```

The SDK merges these requirements with its own RT, NVRHI and presentation
requirements. Required instance extensions are checked against the Vulkan
loader before `vkCreateInstance`; a missing extension returns
`QR_GRAPHICS_API_ERROR`. API version, device extensions, queues, formats and
host-validation failures reject a physical-device candidate. If no candidate
passes those physical-device checks, creation returns
`QR_CANT_FIND_PHYSICAL_DEVICE`.

`requiredNvrhiFeatures` is different: NVRHI can report some features only after
it wraps the selected Vulkan device. The SDK checks those features after NVRHI
device creation and returns `QR_FEATURE_UNAVAILABLE` if one is missing; the
constructor then releases the partially created device resources.
All requirement arrays, strings, callbacks and callback-owned feature chains
are borrowed only for the synchronous create call.

### Native validation callback

Use `pfnValidateDevice` for requirements that cannot be expressed by the common
fields:

```cpp
struct ValidationData
{
    uint64_t requiredBytes;
};

QrResult QRCONV ValidateDevice(VkPhysicalDevice device, void *userData)
{
    VkPhysicalDeviceProperties properties = {};
    vkGetPhysicalDeviceProperties(device, &properties);

    const auto *required = static_cast<const ValidationData *>(userData);
    return required != nullptr &&
           properties.limits.maxStorageBufferRange >= required->requiredBytes
        ? QR_SUCCESS
        : QR_FEATURE_UNAVAILABLE;
}
```

Returning anything other than `QR_SUCCESS` rejects the candidate. The callback
runs synchronously before `vkCreateDevice` and must not retain the physical
device outside the call.

### Native feature chain

`pfnGetVulkanFeatureChain` returns a `VkBaseOutStructure` chain. The SDK
preserves its own chain and links the host chain at the end:

```cpp
QrResult QRCONV GetFeatures(VkPhysicalDevice device, VkBaseOutStructure **ppChain, void *userData)
{
    if (ppChain == nullptr || userData == nullptr)
        return QR_WRONG_ARGUMENT;
    *ppChain = nullptr;

    auto *features = static_cast<VkPhysicalDeviceFooFeaturesEXT *>(userData);
    features->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FOO_FEATURES_EXT;
    features->pNext = nullptr;
    features->foo = VK_TRUE;
    *ppChain = reinterpret_cast<VkBaseOutStructure *>(features);
    return QR_SUCCESS;
}
```

`VkPhysicalDeviceFooFeaturesEXT` is a placeholder for the actual extension
feature structure required by the host.

The host must have checked support against the selected physical device and
must keep the chain alive until the create function returns. The callback must
return only host-owned structures; the SDK links the returned chain at the end
of its own feature chain.

## Retrieving the shared context

```cpp
QrayGpuContext context = {};
context.header = {
    sizeof(QrayGpuContext),
    qray::kGpuContextContractVersion,
};
const QrResult contextResult = qray::qrGetGpuContext(instance, &context);
if (contextResult != QR_SUCCESS)
    return contextResult; // in a function returning QrResult

nvrhi::IDevice *device = context.pDevice;
```

The returned fields include:

- borrowed `nvrhi::IDevice*` and `nvrhi::vulkan::IDevice*`;
- `VkInstance`, `VkPhysicalDevice`, `VkDevice` and surface;
- graphics, compute and transfer queues with family indices and counts;
- actual frames in flight and Vulkan API version;
- native physical-device properties and memory properties;
- capability flags for the shared device, native Vulkan, timeline semaphores
  and additional queues.

The context returns queue index 0 for each SDK role. If a requested queue count
is greater than one, the host can call `vkGetDeviceQueue` with the reported
family index and another index below the reported count.

Host-created NVRHI resources are legal on this device:

```cpp
nvrhi::BufferDesc desc;
desc.byteSize = 256;
desc.initialState = nvrhi::ResourceStates::CopyDest;
nvrhi::BufferHandle buffer = device->createBuffer(desc);
```

The host owns and releases every such resource. The SDK does not track or
destroy unknown host resources. Release them before `qrDestroyInstance`.
`memoryProperties` describes the shared physical device; host allocations made
through the returned device consume the same device memory as SDK allocations.
For resources consumed through the returned device and frame callbacks, no CPU
copy, second device or second swapchain is needed.

## Frame protocol

Install at most one frame callback:

```cpp
void QRCONV RecordHostWork(const QrayGpuFrameCallbackInfo *info, void *userData);

QrayGpuFrameHooks hooks = {};
hooks.header = { sizeof(hooks), qray::kGpuContextContractVersion };
hooks.pfnCallback = RecordHostWork;
hooks.pUserData = &hostRenderer;
const QrResult hooksResult = qray::qrSetGpuFrameHooks(instance, &hooks);
if (hooksResult != QR_SUCCESS)
    return hooksResult; // in a function returning QrResult
```

The callback is record-only and runs synchronously on the frame owner thread.
It receives an already-open NVRHI command list. It must not:

- open, close, submit or wait on the command list;
- call `qrDrawFrame`, destroy the device or change frame hooks recursively;
- retain the command list or textures after the callback returns;
- submit work on another thread while the SDK is recording;
- throw exceptions. The SDK catches them, but commands already recorded remain
  in the current frame.

The SDK defines two phases:

| Phase | Position | Useful work |
|---|---|---|
| `BeforeRenderer` | After the slot fence wait and command-list open, before RT scene recording | Host uploads, copies, setup and auxiliary compute |
| `BeforePresent` | After scene, composition, UI and post-UI; before the SDK present draw | Host post-process or overlay recording into `pOutputColor` |

`BeforeRenderer` has no output-color texture. `BeforePresent` exposes
`pOutputColor` and the acquired `pBackBuffer`. The SDK performs state
transitions and the actual queue submission after the callback.
`frameIndex` is the SDK in-flight slot (`0 <= frameIndex < framesInFlight`),
not a monotonic frame counter.
`pOutputColor` can be null on a frame where the SDK has no valid composed
target; hosts must handle that case. Use `pOutputColor` for pre-present
composition; the SDK's present draw subsequently overwrites `pBackBuffer`.

Pass `nullptr` to `qrSetGpuFrameHooks` to remove the callback.
Install or remove hooks outside `qrStartFrame`/`qrDrawFrame`, on the frame
owner thread.

## Submission and synchronization

The SDK owns the main frame submission and present. Host command lists submitted
outside the callback must be serialized by the host and submitted on the same
owner thread. Submit them before `qrStartFrame` or after `qrDrawFrame`, never
while the SDK is recording the frame. Same-queue submissions are ordered by
submission order; work submitted after `qrDrawFrame` cannot affect that
presented frame.
If host work uses the compute or transfer queue and its result is consumed by
the SDK graphics queue, add explicit Vulkan synchronization. Host-thread
ordering alone does not order different queues. Raw Vulkan resources that move
between queue families also follow Vulkan queue-family ownership rules.

Do not call `vkDeviceWaitIdle` or an equivalent full-device wait in the normal
frame path. Use NVRHI queue completion and the documented frame boundaries.

The current contract has one renderer camera and one SDK present per
`qrDrawFrame`. Additional host work can be recorded in the two callback phases.
A host-owned frame graph and host-owned presentation remain outside this
contract.

## Destruction order

```text
destroy all host-created NVRHI resources
qrSetGpuFrameHooks(instance, nullptr)        optional
qrDestroyInstance(instance)
```

The callback must not remain installed after its user data is released. Do not
destroy the window while the instance is alive. The SDK destroys its renderer
resources, NVRHI device, surface, Vulkan device and instance in that order.

## Compatibility and limits

- The SDK requires Vulkan 1.3 plus `VK_KHR_acceleration_structure`,
  `VK_KHR_ray_query` and `VK_KHR_deferred_host_operations`. Ray-traced passes
  run as compute shaders with inline `VK_KHR_ray_query`; the SDK no longer
  requires or enables `VK_KHR_ray_tracing_pipeline` or `VK_KHR_pipeline_library`.
- `qrayGetGpuContractInfo()` reports contract version, maximum frames in flight,
  queue limits and minimum Vulkan API version before creation.
- `qrayValidateGpuRequirements()` validates a descriptor without creating a
  device.
- New fields are append-only and guarded by `QrayContractHeader`.
- The contract is C++-only because it exposes NVRHI interfaces. C hosts keep
  using `qray.h`; a C bridge can hide the NVRHI pointer when needed.
- External host-owned `VkDevice` injection is not part of this contract. The SDK
  is the sole device owner.

## Reference validation

`qray_gpu_context_tests` covers descriptor validation and contract metadata.
`qray_spatial_twin_gpu` creates the instance through the GPU requirements path,
retrieves the shared NVRHI/Vulkan handles, creates a host NVRHI buffer and
verifies both frame callback phases while rendering the full RT test scene.
