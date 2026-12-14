#ifndef NEXUS_VK_COMMON_HLSLI
#define NEXUS_VK_COMMON_HLSLI

// What the SPIR-V builds need, and nothing for DXIL. A storage image's format must match its view's (DXC would deduce
// Rgba32f from float4); NEXUS_VK_SOURCE_STORAGE=1 reads the source from the storage target in place (After DLSS on Vulkan), whose format is
// NEXUS_VK_TARGET_FORMAT.
#if defined(__spirv__)
#define NEXUS_IMAGE_FORMAT(format) [[vk::image_format(format)]]
#else
#define NEXUS_IMAGE_FORMAT(format)
#endif

#ifndef NEXUS_VK_SOURCE_STORAGE
#define NEXUS_VK_SOURCE_STORAGE 0
#endif
#ifndef NEXUS_VK_TARGET_FORMAT
#define NEXUS_VK_TARGET_FORMAT "rgba16f"
#endif

#endif  // NEXUS_VK_COMMON_HLSLI
