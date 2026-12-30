/* Copyright 2015-2024 The Khronos Group Inc.
 * Minimal Vulkan ABI declarations used by LightUI. Derived from the Khronos
 * Vulkan registry (Apache-2.0); no SDK is required to consume this header.
 * Do not shorten structures: drivers write their complete declared layout.
 * SPDX-License-Identifier: Apache-2.0 */
#ifndef LIGHTUI_GPU_VK_H
#define LIGHTUI_GPU_VK_H
#include "gpu.h"
#include <stdint.h>
#include <stddef.h>
#define LUI_VK_MAX_EXTENSION_NAME_SIZE 256U
#define LUI_VK_MAX_MEMORY_HEAPS 16U
#define LUI_VK_MAX_MEMORY_TYPES 32U
#define LUI_VK_MAX_PHYSICAL_DEVICE_NAME_SIZE 256U
#define LUI_VK_UUID_SIZE 16U
typedef void(LUI_GPU_CALL *lui_PFN_vkVoidFunction)(void);

typedef struct lui_VkInstance_T *lui_VkInstance;

typedef lui_PFN_vkVoidFunction(LUI_GPU_CALL *lui_PFN_vkGetInstanceProcAddr)(lui_VkInstance instance,
                                                                            const char *pName);

typedef struct lui_VkDevice_T *lui_VkDevice;

typedef lui_PFN_vkVoidFunction(LUI_GPU_CALL *lui_PFN_vkGetDeviceProcAddr)(lui_VkDevice device,
                                                                          const char *pName);

typedef int32_t lui_VkResult;

typedef int32_t lui_VkStructureType;

typedef uint32_t lui_VkFlags;

typedef lui_VkFlags lui_VkInstanceCreateFlags;

typedef struct lui_VkApplicationInfo {
    lui_VkStructureType sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} lui_VkApplicationInfo;

typedef struct lui_VkInstanceCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkInstanceCreateFlags flags;
    const lui_VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} lui_VkInstanceCreateInfo;

typedef int32_t lui_VkSystemAllocationScope;

typedef void *(LUI_GPU_CALL *lui_PFN_vkAllocationFunction)(
    void *pUserData, size_t size, size_t alignment, lui_VkSystemAllocationScope allocationScope);

typedef void *(LUI_GPU_CALL *lui_PFN_vkReallocationFunction)(
    void *pUserData, void *pOriginal, size_t size, size_t alignment,
    lui_VkSystemAllocationScope allocationScope);

typedef void(LUI_GPU_CALL *lui_PFN_vkFreeFunction)(void *pUserData, void *pMemory);

typedef int32_t lui_VkInternalAllocationType;

typedef void(LUI_GPU_CALL *lui_PFN_vkInternalAllocationNotification)(
    void *pUserData, size_t size, lui_VkInternalAllocationType allocationType,
    lui_VkSystemAllocationScope allocationScope);

typedef void(LUI_GPU_CALL *lui_PFN_vkInternalFreeNotification)(
    void *pUserData, size_t size, lui_VkInternalAllocationType allocationType,
    lui_VkSystemAllocationScope allocationScope);

typedef struct lui_VkAllocationCallbacks {
    void *pUserData;
    lui_PFN_vkAllocationFunction pfnAllocation;
    lui_PFN_vkReallocationFunction pfnReallocation;
    lui_PFN_vkFreeFunction pfnFree;
    lui_PFN_vkInternalAllocationNotification pfnInternalAllocation;
    lui_PFN_vkInternalFreeNotification pfnInternalFree;
} lui_VkAllocationCallbacks;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateInstance)(
    const lui_VkInstanceCreateInfo *pCreateInfo, const lui_VkAllocationCallbacks *pAllocator,
    lui_VkInstance *pInstance);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyInstance)(lui_VkInstance instance,
                                                      const lui_VkAllocationCallbacks *pAllocator);

typedef struct lui_VkExtensionProperties {
    char extensionName[LUI_VK_MAX_EXTENSION_NAME_SIZE];
    uint32_t specVersion;
} lui_VkExtensionProperties;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkEnumerateInstanceExtensionProperties)(
    const char *pLayerName, uint32_t *pPropertyCount, lui_VkExtensionProperties *pProperties);

typedef struct lui_VkPhysicalDevice_T *lui_VkPhysicalDevice;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkEnumeratePhysicalDevices)(
    lui_VkInstance instance, uint32_t *pPhysicalDeviceCount,
    lui_VkPhysicalDevice *pPhysicalDevices);

typedef int32_t lui_VkPhysicalDeviceType;

typedef uint64_t lui_VkDeviceSize;

typedef lui_VkFlags lui_VkSampleCountFlags;

typedef uint32_t lui_VkBool32;

typedef struct lui_VkPhysicalDeviceLimits {
    uint32_t maxImageDimension1D;
    uint32_t maxImageDimension2D;
    uint32_t maxImageDimension3D;
    uint32_t maxImageDimensionCube;
    uint32_t maxImageArrayLayers;
    uint32_t maxTexelBufferElements;
    uint32_t maxUniformBufferRange;
    uint32_t maxStorageBufferRange;
    uint32_t maxPushConstantsSize;
    uint32_t maxMemoryAllocationCount;
    uint32_t maxSamplerAllocationCount;
    lui_VkDeviceSize bufferImageGranularity;
    lui_VkDeviceSize sparseAddressSpaceSize;
    uint32_t maxBoundDescriptorSets;
    uint32_t maxPerStageDescriptorSamplers;
    uint32_t maxPerStageDescriptorUniformBuffers;
    uint32_t maxPerStageDescriptorStorageBuffers;
    uint32_t maxPerStageDescriptorSampledImages;
    uint32_t maxPerStageDescriptorStorageImages;
    uint32_t maxPerStageDescriptorInputAttachments;
    uint32_t maxPerStageResources;
    uint32_t maxDescriptorSetSamplers;
    uint32_t maxDescriptorSetUniformBuffers;
    uint32_t maxDescriptorSetUniformBuffersDynamic;
    uint32_t maxDescriptorSetStorageBuffers;
    uint32_t maxDescriptorSetStorageBuffersDynamic;
    uint32_t maxDescriptorSetSampledImages;
    uint32_t maxDescriptorSetStorageImages;
    uint32_t maxDescriptorSetInputAttachments;
    uint32_t maxVertexInputAttributes;
    uint32_t maxVertexInputBindings;
    uint32_t maxVertexInputAttributeOffset;
    uint32_t maxVertexInputBindingStride;
    uint32_t maxVertexOutputComponents;
    uint32_t maxTessellationGenerationLevel;
    uint32_t maxTessellationPatchSize;
    uint32_t maxTessellationControlPerVertexInputComponents;
    uint32_t maxTessellationControlPerVertexOutputComponents;
    uint32_t maxTessellationControlPerPatchOutputComponents;
    uint32_t maxTessellationControlTotalOutputComponents;
    uint32_t maxTessellationEvaluationInputComponents;
    uint32_t maxTessellationEvaluationOutputComponents;
    uint32_t maxGeometryShaderInvocations;
    uint32_t maxGeometryInputComponents;
    uint32_t maxGeometryOutputComponents;
    uint32_t maxGeometryOutputVertices;
    uint32_t maxGeometryTotalOutputComponents;
    uint32_t maxFragmentInputComponents;
    uint32_t maxFragmentOutputAttachments;
    uint32_t maxFragmentDualSrcAttachments;
    uint32_t maxFragmentCombinedOutputResources;
    uint32_t maxComputeSharedMemorySize;
    uint32_t maxComputeWorkGroupCount[3];
    uint32_t maxComputeWorkGroupInvocations;
    uint32_t maxComputeWorkGroupSize[3];
    uint32_t subPixelPrecisionBits;
    uint32_t subTexelPrecisionBits;
    uint32_t mipmapPrecisionBits;
    uint32_t maxDrawIndexedIndexValue;
    uint32_t maxDrawIndirectCount;
    float maxSamplerLodBias;
    float maxSamplerAnisotropy;
    uint32_t maxViewports;
    uint32_t maxViewportDimensions[2];
    float viewportBoundsRange[2];
    uint32_t viewportSubPixelBits;
    size_t minMemoryMapAlignment;
    lui_VkDeviceSize minTexelBufferOffsetAlignment;
    lui_VkDeviceSize minUniformBufferOffsetAlignment;
    lui_VkDeviceSize minStorageBufferOffsetAlignment;
    int32_t minTexelOffset;
    uint32_t maxTexelOffset;
    int32_t minTexelGatherOffset;
    uint32_t maxTexelGatherOffset;
    float minInterpolationOffset;
    float maxInterpolationOffset;
    uint32_t subPixelInterpolationOffsetBits;
    uint32_t maxFramebufferWidth;
    uint32_t maxFramebufferHeight;
    uint32_t maxFramebufferLayers;
    lui_VkSampleCountFlags framebufferColorSampleCounts;
    lui_VkSampleCountFlags framebufferDepthSampleCounts;
    lui_VkSampleCountFlags framebufferStencilSampleCounts;
    lui_VkSampleCountFlags framebufferNoAttachmentsSampleCounts;
    uint32_t maxColorAttachments;
    lui_VkSampleCountFlags sampledImageColorSampleCounts;
    lui_VkSampleCountFlags sampledImageIntegerSampleCounts;
    lui_VkSampleCountFlags sampledImageDepthSampleCounts;
    lui_VkSampleCountFlags sampledImageStencilSampleCounts;
    lui_VkSampleCountFlags storageImageSampleCounts;
    uint32_t maxSampleMaskWords;
    lui_VkBool32 timestampComputeAndGraphics;
    float timestampPeriod;
    uint32_t maxClipDistances;
    uint32_t maxCullDistances;
    uint32_t maxCombinedClipAndCullDistances;
    uint32_t discreteQueuePriorities;
    float pointSizeRange[2];
    float lineWidthRange[2];
    float pointSizeGranularity;
    float lineWidthGranularity;
    lui_VkBool32 strictLines;
    lui_VkBool32 standardSampleLocations;
    lui_VkDeviceSize optimalBufferCopyOffsetAlignment;
    lui_VkDeviceSize optimalBufferCopyRowPitchAlignment;
    lui_VkDeviceSize nonCoherentAtomSize;
} lui_VkPhysicalDeviceLimits;

typedef struct lui_VkPhysicalDeviceSparseProperties {
    lui_VkBool32 residencyStandard2DBlockShape;
    lui_VkBool32 residencyStandard2DMultisampleBlockShape;
    lui_VkBool32 residencyStandard3DBlockShape;
    lui_VkBool32 residencyAlignedMipSize;
    lui_VkBool32 residencyNonResidentStrict;
} lui_VkPhysicalDeviceSparseProperties;

typedef struct lui_VkPhysicalDeviceProperties {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    lui_VkPhysicalDeviceType deviceType;
    char deviceName[LUI_VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint8_t pipelineCacheUUID[LUI_VK_UUID_SIZE];
    lui_VkPhysicalDeviceLimits limits;
    lui_VkPhysicalDeviceSparseProperties sparseProperties;
} lui_VkPhysicalDeviceProperties;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceProperties)(
    lui_VkPhysicalDevice physicalDevice, lui_VkPhysicalDeviceProperties *pProperties);

typedef struct lui_VkPhysicalDeviceFeatures {
    lui_VkBool32 robustBufferAccess;
    lui_VkBool32 fullDrawIndexUint32;
    lui_VkBool32 imageCubeArray;
    lui_VkBool32 independentBlend;
    lui_VkBool32 geometryShader;
    lui_VkBool32 tessellationShader;
    lui_VkBool32 sampleRateShading;
    lui_VkBool32 dualSrcBlend;
    lui_VkBool32 logicOp;
    lui_VkBool32 multiDrawIndirect;
    lui_VkBool32 drawIndirectFirstInstance;
    lui_VkBool32 depthClamp;
    lui_VkBool32 depthBiasClamp;
    lui_VkBool32 fillModeNonSolid;
    lui_VkBool32 depthBounds;
    lui_VkBool32 wideLines;
    lui_VkBool32 largePoints;
    lui_VkBool32 alphaToOne;
    lui_VkBool32 multiViewport;
    lui_VkBool32 samplerAnisotropy;
    lui_VkBool32 textureCompressionETC2;
    lui_VkBool32 textureCompressionASTC_LDR;
    lui_VkBool32 textureCompressionBC;
    lui_VkBool32 occlusionQueryPrecise;
    lui_VkBool32 pipelineStatisticsQuery;
    lui_VkBool32 vertexPipelineStoresAndAtomics;
    lui_VkBool32 fragmentStoresAndAtomics;
    lui_VkBool32 shaderTessellationAndGeometryPointSize;
    lui_VkBool32 shaderImageGatherExtended;
    lui_VkBool32 shaderStorageImageExtendedFormats;
    lui_VkBool32 shaderStorageImageMultisample;
    lui_VkBool32 shaderStorageImageReadWithoutFormat;
    lui_VkBool32 shaderStorageImageWriteWithoutFormat;
    lui_VkBool32 shaderUniformBufferArrayDynamicIndexing;
    lui_VkBool32 shaderSampledImageArrayDynamicIndexing;
    lui_VkBool32 shaderStorageBufferArrayDynamicIndexing;
    lui_VkBool32 shaderStorageImageArrayDynamicIndexing;
    lui_VkBool32 shaderClipDistance;
    lui_VkBool32 shaderCullDistance;
    lui_VkBool32 shaderFloat64;
    lui_VkBool32 shaderInt64;
    lui_VkBool32 shaderInt16;
    lui_VkBool32 shaderResourceResidency;
    lui_VkBool32 shaderResourceMinLod;
    lui_VkBool32 sparseBinding;
    lui_VkBool32 sparseResidencyBuffer;
    lui_VkBool32 sparseResidencyImage2D;
    lui_VkBool32 sparseResidencyImage3D;
    lui_VkBool32 sparseResidency2Samples;
    lui_VkBool32 sparseResidency4Samples;
    lui_VkBool32 sparseResidency8Samples;
    lui_VkBool32 sparseResidency16Samples;
    lui_VkBool32 sparseResidencyAliased;
    lui_VkBool32 variableMultisampleRate;
    lui_VkBool32 inheritedQueries;
} lui_VkPhysicalDeviceFeatures;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceFeatures)(
    lui_VkPhysicalDevice physicalDevice, lui_VkPhysicalDeviceFeatures *pFeatures);

typedef lui_VkFlags lui_VkQueueFlags;

typedef struct lui_VkExtent3D {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} lui_VkExtent3D;

typedef struct lui_VkQueueFamilyProperties {
    lui_VkQueueFlags queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    lui_VkExtent3D minImageTransferGranularity;
} lui_VkQueueFamilyProperties;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceQueueFamilyProperties)(
    lui_VkPhysicalDevice physicalDevice, uint32_t *pQueueFamilyPropertyCount,
    lui_VkQueueFamilyProperties *pQueueFamilyProperties);

typedef lui_VkFlags lui_VkMemoryPropertyFlags;

typedef struct lui_VkMemoryType {
    lui_VkMemoryPropertyFlags propertyFlags;
    uint32_t heapIndex;
} lui_VkMemoryType;

typedef lui_VkFlags lui_VkMemoryHeapFlags;

typedef struct lui_VkMemoryHeap {
    lui_VkDeviceSize size;
    lui_VkMemoryHeapFlags flags;
} lui_VkMemoryHeap;

typedef struct lui_VkPhysicalDeviceMemoryProperties {
    uint32_t memoryTypeCount;
    lui_VkMemoryType memoryTypes[LUI_VK_MAX_MEMORY_TYPES];
    uint32_t memoryHeapCount;
    lui_VkMemoryHeap memoryHeaps[LUI_VK_MAX_MEMORY_HEAPS];
} lui_VkPhysicalDeviceMemoryProperties;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceMemoryProperties)(
    lui_VkPhysicalDevice physicalDevice, lui_VkPhysicalDeviceMemoryProperties *pMemoryProperties);

typedef int32_t lui_VkFormat;

typedef lui_VkFlags lui_VkFormatFeatureFlags;

typedef struct lui_VkFormatProperties {
    lui_VkFormatFeatureFlags linearTilingFeatures;
    lui_VkFormatFeatureFlags optimalTilingFeatures;
    lui_VkFormatFeatureFlags bufferFeatures;
} lui_VkFormatProperties;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceFormatProperties)(
    lui_VkPhysicalDevice physicalDevice, lui_VkFormat format,
    lui_VkFormatProperties *pFormatProperties);

typedef lui_VkFlags lui_VkDeviceCreateFlags;

typedef lui_VkFlags lui_VkDeviceQueueCreateFlags;

typedef struct lui_VkDeviceQueueCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDeviceQueueCreateFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    const float *pQueuePriorities;
} lui_VkDeviceQueueCreateInfo;

typedef struct lui_VkDeviceCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDeviceCreateFlags flags;
    uint32_t queueCreateInfoCount;
    const lui_VkDeviceQueueCreateInfo *pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
    const lui_VkPhysicalDeviceFeatures *pEnabledFeatures;
} lui_VkDeviceCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateDevice)(
    lui_VkPhysicalDevice physicalDevice, const lui_VkDeviceCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkDevice *pDevice);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyDevice)(lui_VkDevice device,
                                                    const lui_VkAllocationCallbacks *pAllocator);

typedef struct lui_VkQueue_T *lui_VkQueue;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetDeviceQueue)(lui_VkDevice device, uint32_t queueFamilyIndex,
                                                     uint32_t queueIndex, lui_VkQueue *pQueue);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkDeviceWaitIdle)(lui_VkDevice device);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkQueueWaitIdle)(lui_VkQueue queue);

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkSurfaceKHR_T *lui_VkSurfaceKHR;
#else
typedef uint64_t lui_VkSurfaceKHR;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceSurfaceSupportKHR)(
    lui_VkPhysicalDevice physicalDevice, uint32_t queueFamilyIndex, lui_VkSurfaceKHR surface,
    lui_VkBool32 *pSupported);

typedef struct lui_VkExtent2D {
    uint32_t width;
    uint32_t height;
} lui_VkExtent2D;

typedef lui_VkFlags lui_VkSurfaceTransformFlagsKHR;

typedef int32_t lui_VkSurfaceTransformFlagBitsKHR;

typedef lui_VkFlags lui_VkCompositeAlphaFlagsKHR;

typedef lui_VkFlags lui_VkImageUsageFlags;

typedef struct lui_VkSurfaceCapabilitiesKHR {
    uint32_t minImageCount;
    uint32_t maxImageCount;
    lui_VkExtent2D currentExtent;
    lui_VkExtent2D minImageExtent;
    lui_VkExtent2D maxImageExtent;
    uint32_t maxImageArrayLayers;
    lui_VkSurfaceTransformFlagsKHR supportedTransforms;
    lui_VkSurfaceTransformFlagBitsKHR currentTransform;
    lui_VkCompositeAlphaFlagsKHR supportedCompositeAlpha;
    lui_VkImageUsageFlags supportedUsageFlags;
} lui_VkSurfaceCapabilitiesKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(
    lui_VkPhysicalDevice physicalDevice, lui_VkSurfaceKHR surface,
    lui_VkSurfaceCapabilitiesKHR *pSurfaceCapabilities);

typedef int32_t lui_VkColorSpaceKHR;

typedef struct lui_VkSurfaceFormatKHR {
    lui_VkFormat format;
    lui_VkColorSpaceKHR colorSpace;
} lui_VkSurfaceFormatKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)(
    lui_VkPhysicalDevice physicalDevice, lui_VkSurfaceKHR surface, uint32_t *pSurfaceFormatCount,
    lui_VkSurfaceFormatKHR *pSurfaceFormats);

typedef int32_t lui_VkPresentModeKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)(
    lui_VkPhysicalDevice physicalDevice, lui_VkSurfaceKHR surface, uint32_t *pPresentModeCount,
    lui_VkPresentModeKHR *pPresentModes);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroySurfaceKHR)(
    lui_VkInstance instance, lui_VkSurfaceKHR surface, const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkSwapchainCreateFlagsKHR;

typedef int32_t lui_VkSharingMode;

typedef int32_t lui_VkCompositeAlphaFlagBitsKHR;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkSwapchainKHR_T *lui_VkSwapchainKHR;
#else
typedef uint64_t lui_VkSwapchainKHR;
#endif

typedef struct lui_VkSwapchainCreateInfoKHR {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkSwapchainCreateFlagsKHR flags;
    lui_VkSurfaceKHR surface;
    uint32_t minImageCount;
    lui_VkFormat imageFormat;
    lui_VkColorSpaceKHR imageColorSpace;
    lui_VkExtent2D imageExtent;
    uint32_t imageArrayLayers;
    lui_VkImageUsageFlags imageUsage;
    lui_VkSharingMode imageSharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
    lui_VkSurfaceTransformFlagBitsKHR preTransform;
    lui_VkCompositeAlphaFlagBitsKHR compositeAlpha;
    lui_VkPresentModeKHR presentMode;
    lui_VkBool32 clipped;
    lui_VkSwapchainKHR oldSwapchain;
} lui_VkSwapchainCreateInfoKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateSwapchainKHR)(
    lui_VkDevice device, const lui_VkSwapchainCreateInfoKHR *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkSwapchainKHR *pSwapchain);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroySwapchainKHR)(
    lui_VkDevice device, lui_VkSwapchainKHR swapchain, const lui_VkAllocationCallbacks *pAllocator);

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkImage_T *lui_VkImage;
#else
typedef uint64_t lui_VkImage;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkGetSwapchainImagesKHR)(lui_VkDevice device,
                                                                    lui_VkSwapchainKHR swapchain,
                                                                    uint32_t *pSwapchainImageCount,
                                                                    lui_VkImage *pSwapchainImages);

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkSemaphore_T *lui_VkSemaphore;
#else
typedef uint64_t lui_VkSemaphore;
#endif

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkFence_T *lui_VkFence;
#else
typedef uint64_t lui_VkFence;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkAcquireNextImageKHR)(
    lui_VkDevice device, lui_VkSwapchainKHR swapchain, uint64_t timeout, lui_VkSemaphore semaphore,
    lui_VkFence fence, uint32_t *pImageIndex);

typedef struct lui_VkPresentInfoKHR {
    lui_VkStructureType sType;
    const void *pNext;
    uint32_t waitSemaphoreCount;
    const lui_VkSemaphore *pWaitSemaphores;
    uint32_t swapchainCount;
    const lui_VkSwapchainKHR *pSwapchains;
    const uint32_t *pImageIndices;
    lui_VkResult *pResults;
} lui_VkPresentInfoKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkQueuePresentKHR)(
    lui_VkQueue queue, const lui_VkPresentInfoKHR *pPresentInfo);

typedef lui_VkFlags lui_VkImageViewCreateFlags;

typedef int32_t lui_VkImageViewType;

typedef int32_t lui_VkComponentSwizzle;

typedef struct lui_VkComponentMapping {
    lui_VkComponentSwizzle r;
    lui_VkComponentSwizzle g;
    lui_VkComponentSwizzle b;
    lui_VkComponentSwizzle a;
} lui_VkComponentMapping;

typedef lui_VkFlags lui_VkImageAspectFlags;

typedef struct lui_VkImageSubresourceRange {
    lui_VkImageAspectFlags aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} lui_VkImageSubresourceRange;

typedef struct lui_VkImageViewCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkImageViewCreateFlags flags;
    lui_VkImage image;
    lui_VkImageViewType viewType;
    lui_VkFormat format;
    lui_VkComponentMapping components;
    lui_VkImageSubresourceRange subresourceRange;
} lui_VkImageViewCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkImageView_T *lui_VkImageView;
#else
typedef uint64_t lui_VkImageView;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateImageView)(
    lui_VkDevice device, const lui_VkImageViewCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkImageView *pView);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyImageView)(lui_VkDevice device,
                                                       lui_VkImageView imageView,
                                                       const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkImageCreateFlags;

typedef int32_t lui_VkImageType;

typedef int32_t lui_VkSampleCountFlagBits;

typedef int32_t lui_VkImageTiling;

typedef int32_t lui_VkImageLayout;

typedef struct lui_VkImageCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkImageCreateFlags flags;
    lui_VkImageType imageType;
    lui_VkFormat format;
    lui_VkExtent3D extent;
    uint32_t mipLevels;
    uint32_t arrayLayers;
    lui_VkSampleCountFlagBits samples;
    lui_VkImageTiling tiling;
    lui_VkImageUsageFlags usage;
    lui_VkSharingMode sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
    lui_VkImageLayout initialLayout;
} lui_VkImageCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateImage)(
    lui_VkDevice device, const lui_VkImageCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkImage *pImage);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyImage)(lui_VkDevice device, lui_VkImage image,
                                                   const lui_VkAllocationCallbacks *pAllocator);

typedef struct lui_VkMemoryRequirements {
    lui_VkDeviceSize size;
    lui_VkDeviceSize alignment;
    uint32_t memoryTypeBits;
} lui_VkMemoryRequirements;

typedef void(LUI_GPU_CALL *lui_PFN_vkGetImageMemoryRequirements)(
    lui_VkDevice device, lui_VkImage image, lui_VkMemoryRequirements *pMemoryRequirements);

typedef struct lui_VkMemoryAllocateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDeviceSize allocationSize;
    uint32_t memoryTypeIndex;
} lui_VkMemoryAllocateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkDeviceMemory_T *lui_VkDeviceMemory;
#else
typedef uint64_t lui_VkDeviceMemory;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkAllocateMemory)(
    lui_VkDevice device, const lui_VkMemoryAllocateInfo *pAllocateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkDeviceMemory *pMemory);

typedef void(LUI_GPU_CALL *lui_PFN_vkFreeMemory)(lui_VkDevice device, lui_VkDeviceMemory memory,
                                                 const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkBindImageMemory)(lui_VkDevice device,
                                                              lui_VkImage image,
                                                              lui_VkDeviceMemory memory,
                                                              lui_VkDeviceSize memoryOffset);

typedef lui_VkFlags lui_VkBufferCreateFlags;

typedef lui_VkFlags lui_VkBufferUsageFlags;

typedef struct lui_VkBufferCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkBufferCreateFlags flags;
    lui_VkDeviceSize size;
    lui_VkBufferUsageFlags usage;
    lui_VkSharingMode sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t *pQueueFamilyIndices;
} lui_VkBufferCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkBuffer_T *lui_VkBuffer;
#else
typedef uint64_t lui_VkBuffer;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateBuffer)(
    lui_VkDevice device, const lui_VkBufferCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkBuffer *pBuffer);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyBuffer)(lui_VkDevice device, lui_VkBuffer buffer,
                                                    const lui_VkAllocationCallbacks *pAllocator);

typedef void(LUI_GPU_CALL *lui_PFN_vkGetBufferMemoryRequirements)(
    lui_VkDevice device, lui_VkBuffer buffer, lui_VkMemoryRequirements *pMemoryRequirements);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkBindBufferMemory)(lui_VkDevice device,
                                                               lui_VkBuffer buffer,
                                                               lui_VkDeviceMemory memory,
                                                               lui_VkDeviceSize memoryOffset);

typedef lui_VkFlags lui_VkMemoryMapFlags;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkMapMemory)(lui_VkDevice device,
                                                        lui_VkDeviceMemory memory,
                                                        lui_VkDeviceSize offset,
                                                        lui_VkDeviceSize size,
                                                        lui_VkMemoryMapFlags flags, void **ppData);

typedef void(LUI_GPU_CALL *lui_PFN_vkUnmapMemory)(lui_VkDevice device, lui_VkDeviceMemory memory);

typedef struct lui_VkMappedMemoryRange {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDeviceMemory memory;
    lui_VkDeviceSize offset;
    lui_VkDeviceSize size;
} lui_VkMappedMemoryRange;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkFlushMappedMemoryRanges)(
    lui_VkDevice device, uint32_t memoryRangeCount, const lui_VkMappedMemoryRange *pMemoryRanges);

typedef lui_VkFlags lui_VkCommandPoolCreateFlags;

typedef struct lui_VkCommandPoolCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkCommandPoolCreateFlags flags;
    uint32_t queueFamilyIndex;
} lui_VkCommandPoolCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkCommandPool_T *lui_VkCommandPool;
#else
typedef uint64_t lui_VkCommandPool;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateCommandPool)(
    lui_VkDevice device, const lui_VkCommandPoolCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkCommandPool *pCommandPool);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyCommandPool)(
    lui_VkDevice device, lui_VkCommandPool commandPool,
    const lui_VkAllocationCallbacks *pAllocator);

typedef int32_t lui_VkCommandBufferLevel;

typedef struct lui_VkCommandBufferAllocateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkCommandPool commandPool;
    lui_VkCommandBufferLevel level;
    uint32_t commandBufferCount;
} lui_VkCommandBufferAllocateInfo;

typedef struct lui_VkCommandBuffer_T *lui_VkCommandBuffer;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkAllocateCommandBuffers)(
    lui_VkDevice device, const lui_VkCommandBufferAllocateInfo *pAllocateInfo,
    lui_VkCommandBuffer *pCommandBuffers);

typedef lui_VkFlags lui_VkCommandPoolResetFlags;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkResetCommandPool)(lui_VkDevice device,
                                                               lui_VkCommandPool commandPool,
                                                               lui_VkCommandPoolResetFlags flags);

typedef lui_VkFlags lui_VkCommandBufferUsageFlags;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkRenderPass_T *lui_VkRenderPass;
#else
typedef uint64_t lui_VkRenderPass;
#endif

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkFramebuffer_T *lui_VkFramebuffer;
#else
typedef uint64_t lui_VkFramebuffer;
#endif

typedef lui_VkFlags lui_VkQueryControlFlags;

typedef lui_VkFlags lui_VkQueryPipelineStatisticFlags;

typedef struct lui_VkCommandBufferInheritanceInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkRenderPass renderPass;
    uint32_t subpass;
    lui_VkFramebuffer framebuffer;
    lui_VkBool32 occlusionQueryEnable;
    lui_VkQueryControlFlags queryFlags;
    lui_VkQueryPipelineStatisticFlags pipelineStatistics;
} lui_VkCommandBufferInheritanceInfo;

typedef struct lui_VkCommandBufferBeginInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkCommandBufferUsageFlags flags;
    const lui_VkCommandBufferInheritanceInfo *pInheritanceInfo;
} lui_VkCommandBufferBeginInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkBeginCommandBuffer)(
    lui_VkCommandBuffer commandBuffer, const lui_VkCommandBufferBeginInfo *pBeginInfo);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkEndCommandBuffer)(lui_VkCommandBuffer commandBuffer);

typedef lui_VkFlags lui_VkFenceCreateFlags;

typedef struct lui_VkFenceCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkFenceCreateFlags flags;
} lui_VkFenceCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateFence)(
    lui_VkDevice device, const lui_VkFenceCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkFence *pFence);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyFence)(lui_VkDevice device, lui_VkFence fence,
                                                   const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkWaitForFences)(lui_VkDevice device,
                                                            uint32_t fenceCount,
                                                            const lui_VkFence *pFences,
                                                            lui_VkBool32 waitAll, uint64_t timeout);

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkResetFences)(lui_VkDevice device, uint32_t fenceCount,
                                                          const lui_VkFence *pFences);

typedef lui_VkFlags lui_VkSemaphoreCreateFlags;

typedef struct lui_VkSemaphoreCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkSemaphoreCreateFlags flags;
} lui_VkSemaphoreCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateSemaphore)(
    lui_VkDevice device, const lui_VkSemaphoreCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkSemaphore *pSemaphore);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroySemaphore)(lui_VkDevice device,
                                                       lui_VkSemaphore semaphore,
                                                       const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkPipelineStageFlags;

typedef struct lui_VkSubmitInfo {
    lui_VkStructureType sType;
    const void *pNext;
    uint32_t waitSemaphoreCount;
    const lui_VkSemaphore *pWaitSemaphores;
    const lui_VkPipelineStageFlags *pWaitDstStageMask;
    uint32_t commandBufferCount;
    const lui_VkCommandBuffer *pCommandBuffers;
    uint32_t signalSemaphoreCount;
    const lui_VkSemaphore *pSignalSemaphores;
} lui_VkSubmitInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkQueueSubmit)(lui_VkQueue queue, uint32_t submitCount,
                                                          const lui_VkSubmitInfo *pSubmits,
                                                          lui_VkFence fence);

typedef lui_VkFlags lui_VkRenderPassCreateFlags;

typedef lui_VkFlags lui_VkAttachmentDescriptionFlags;

typedef int32_t lui_VkAttachmentLoadOp;

typedef int32_t lui_VkAttachmentStoreOp;

typedef struct lui_VkAttachmentDescription {
    lui_VkAttachmentDescriptionFlags flags;
    lui_VkFormat format;
    lui_VkSampleCountFlagBits samples;
    lui_VkAttachmentLoadOp loadOp;
    lui_VkAttachmentStoreOp storeOp;
    lui_VkAttachmentLoadOp stencilLoadOp;
    lui_VkAttachmentStoreOp stencilStoreOp;
    lui_VkImageLayout initialLayout;
    lui_VkImageLayout finalLayout;
} lui_VkAttachmentDescription;

typedef lui_VkFlags lui_VkSubpassDescriptionFlags;

typedef int32_t lui_VkPipelineBindPoint;

typedef struct lui_VkAttachmentReference {
    uint32_t attachment;
    lui_VkImageLayout layout;
} lui_VkAttachmentReference;

typedef struct lui_VkSubpassDescription {
    lui_VkSubpassDescriptionFlags flags;
    lui_VkPipelineBindPoint pipelineBindPoint;
    uint32_t inputAttachmentCount;
    const lui_VkAttachmentReference *pInputAttachments;
    uint32_t colorAttachmentCount;
    const lui_VkAttachmentReference *pColorAttachments;
    const lui_VkAttachmentReference *pResolveAttachments;
    const lui_VkAttachmentReference *pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t *pPreserveAttachments;
} lui_VkSubpassDescription;

typedef lui_VkFlags lui_VkAccessFlags;

typedef lui_VkFlags lui_VkDependencyFlags;

typedef struct lui_VkSubpassDependency {
    uint32_t srcSubpass;
    uint32_t dstSubpass;
    lui_VkPipelineStageFlags srcStageMask;
    lui_VkPipelineStageFlags dstStageMask;
    lui_VkAccessFlags srcAccessMask;
    lui_VkAccessFlags dstAccessMask;
    lui_VkDependencyFlags dependencyFlags;
} lui_VkSubpassDependency;

typedef struct lui_VkRenderPassCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkRenderPassCreateFlags flags;
    uint32_t attachmentCount;
    const lui_VkAttachmentDescription *pAttachments;
    uint32_t subpassCount;
    const lui_VkSubpassDescription *pSubpasses;
    uint32_t dependencyCount;
    const lui_VkSubpassDependency *pDependencies;
} lui_VkRenderPassCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateRenderPass)(
    lui_VkDevice device, const lui_VkRenderPassCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkRenderPass *pRenderPass);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyRenderPass)(
    lui_VkDevice device, lui_VkRenderPass renderPass, const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkFramebufferCreateFlags;

typedef struct lui_VkFramebufferCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkFramebufferCreateFlags flags;
    lui_VkRenderPass renderPass;
    uint32_t attachmentCount;
    const lui_VkImageView *pAttachments;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
} lui_VkFramebufferCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateFramebuffer)(
    lui_VkDevice device, const lui_VkFramebufferCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkFramebuffer *pFramebuffer);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyFramebuffer)(
    lui_VkDevice device, lui_VkFramebuffer framebuffer,
    const lui_VkAllocationCallbacks *pAllocator);

typedef struct lui_VkOffset2D {
    int32_t x;
    int32_t y;
} lui_VkOffset2D;

typedef struct lui_VkRect2D {
    lui_VkOffset2D offset;
    lui_VkExtent2D extent;
} lui_VkRect2D;

typedef union lui_VkClearColorValue {
    float float32[4];
    int32_t int32[4];
    uint32_t uint32[4];
} lui_VkClearColorValue;

typedef struct lui_VkClearDepthStencilValue {
    float depth;
    uint32_t stencil;
} lui_VkClearDepthStencilValue;

typedef union lui_VkClearValue {
    lui_VkClearColorValue color;
    lui_VkClearDepthStencilValue depthStencil;
} lui_VkClearValue;

typedef struct lui_VkRenderPassBeginInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkRenderPass renderPass;
    lui_VkFramebuffer framebuffer;
    lui_VkRect2D renderArea;
    uint32_t clearValueCount;
    const lui_VkClearValue *pClearValues;
} lui_VkRenderPassBeginInfo;

typedef int32_t lui_VkSubpassContents;

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdBeginRenderPass)(
    lui_VkCommandBuffer commandBuffer, const lui_VkRenderPassBeginInfo *pRenderPassBegin,
    lui_VkSubpassContents contents);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdEndRenderPass)(lui_VkCommandBuffer commandBuffer);

typedef struct lui_VkMemoryBarrier {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkAccessFlags srcAccessMask;
    lui_VkAccessFlags dstAccessMask;
} lui_VkMemoryBarrier;

typedef struct lui_VkBufferMemoryBarrier {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkAccessFlags srcAccessMask;
    lui_VkAccessFlags dstAccessMask;
    uint32_t srcQueueFamilyIndex;
    uint32_t dstQueueFamilyIndex;
    lui_VkBuffer buffer;
    lui_VkDeviceSize offset;
    lui_VkDeviceSize size;
} lui_VkBufferMemoryBarrier;

typedef struct lui_VkImageMemoryBarrier {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkAccessFlags srcAccessMask;
    lui_VkAccessFlags dstAccessMask;
    lui_VkImageLayout oldLayout;
    lui_VkImageLayout newLayout;
    uint32_t srcQueueFamilyIndex;
    uint32_t dstQueueFamilyIndex;
    lui_VkImage image;
    lui_VkImageSubresourceRange subresourceRange;
} lui_VkImageMemoryBarrier;

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdPipelineBarrier)(
    lui_VkCommandBuffer commandBuffer, lui_VkPipelineStageFlags srcStageMask,
    lui_VkPipelineStageFlags dstStageMask, lui_VkDependencyFlags dependencyFlags,
    uint32_t memoryBarrierCount, const lui_VkMemoryBarrier *pMemoryBarriers,
    uint32_t bufferMemoryBarrierCount, const lui_VkBufferMemoryBarrier *pBufferMemoryBarriers,
    uint32_t imageMemoryBarrierCount, const lui_VkImageMemoryBarrier *pImageMemoryBarriers);

typedef struct lui_VkImageSubresourceLayers {
    lui_VkImageAspectFlags aspectMask;
    uint32_t mipLevel;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} lui_VkImageSubresourceLayers;

typedef struct lui_VkOffset3D {
    int32_t x;
    int32_t y;
    int32_t z;
} lui_VkOffset3D;

typedef struct lui_VkBufferImageCopy {
    lui_VkDeviceSize bufferOffset;
    uint32_t bufferRowLength;
    uint32_t bufferImageHeight;
    lui_VkImageSubresourceLayers imageSubresource;
    lui_VkOffset3D imageOffset;
    lui_VkExtent3D imageExtent;
} lui_VkBufferImageCopy;

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdCopyBufferToImage)(
    lui_VkCommandBuffer commandBuffer, lui_VkBuffer srcBuffer, lui_VkImage dstImage,
    lui_VkImageLayout dstImageLayout, uint32_t regionCount, const lui_VkBufferImageCopy *pRegions);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdCopyImageToBuffer)(
    lui_VkCommandBuffer commandBuffer, lui_VkImage srcImage, lui_VkImageLayout srcImageLayout,
    lui_VkBuffer dstBuffer, uint32_t regionCount, const lui_VkBufferImageCopy *pRegions);

typedef lui_VkFlags lui_VkSamplerCreateFlags;

typedef int32_t lui_VkFilter;

typedef int32_t lui_VkSamplerMipmapMode;

typedef int32_t lui_VkSamplerAddressMode;

typedef int32_t lui_VkCompareOp;

typedef int32_t lui_VkBorderColor;

typedef struct lui_VkSamplerCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkSamplerCreateFlags flags;
    lui_VkFilter magFilter;
    lui_VkFilter minFilter;
    lui_VkSamplerMipmapMode mipmapMode;
    lui_VkSamplerAddressMode addressModeU;
    lui_VkSamplerAddressMode addressModeV;
    lui_VkSamplerAddressMode addressModeW;
    float mipLodBias;
    lui_VkBool32 anisotropyEnable;
    float maxAnisotropy;
    lui_VkBool32 compareEnable;
    lui_VkCompareOp compareOp;
    float minLod;
    float maxLod;
    lui_VkBorderColor borderColor;
    lui_VkBool32 unnormalizedCoordinates;
} lui_VkSamplerCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkSampler_T *lui_VkSampler;
#else
typedef uint64_t lui_VkSampler;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateSampler)(
    lui_VkDevice device, const lui_VkSamplerCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkSampler *pSampler);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroySampler)(lui_VkDevice device, lui_VkSampler sampler,
                                                     const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkDescriptorSetLayoutCreateFlags;

typedef int32_t lui_VkDescriptorType;

typedef lui_VkFlags lui_VkShaderStageFlags;

typedef struct lui_VkDescriptorSetLayoutBinding {
    uint32_t binding;
    lui_VkDescriptorType descriptorType;
    uint32_t descriptorCount;
    lui_VkShaderStageFlags stageFlags;
    const lui_VkSampler *pImmutableSamplers;
} lui_VkDescriptorSetLayoutBinding;

typedef struct lui_VkDescriptorSetLayoutCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDescriptorSetLayoutCreateFlags flags;
    uint32_t bindingCount;
    const lui_VkDescriptorSetLayoutBinding *pBindings;
} lui_VkDescriptorSetLayoutCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkDescriptorSetLayout_T *lui_VkDescriptorSetLayout;
#else
typedef uint64_t lui_VkDescriptorSetLayout;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateDescriptorSetLayout)(
    lui_VkDevice device, const lui_VkDescriptorSetLayoutCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkDescriptorSetLayout *pSetLayout);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyDescriptorSetLayout)(
    lui_VkDevice device, lui_VkDescriptorSetLayout descriptorSetLayout,
    const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkDescriptorPoolCreateFlags;

typedef struct lui_VkDescriptorPoolSize {
    lui_VkDescriptorType type;
    uint32_t descriptorCount;
} lui_VkDescriptorPoolSize;

typedef struct lui_VkDescriptorPoolCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDescriptorPoolCreateFlags flags;
    uint32_t maxSets;
    uint32_t poolSizeCount;
    const lui_VkDescriptorPoolSize *pPoolSizes;
} lui_VkDescriptorPoolCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkDescriptorPool_T *lui_VkDescriptorPool;
#else
typedef uint64_t lui_VkDescriptorPool;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateDescriptorPool)(
    lui_VkDevice device, const lui_VkDescriptorPoolCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkDescriptorPool *pDescriptorPool);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyDescriptorPool)(
    lui_VkDevice device, lui_VkDescriptorPool descriptorPool,
    const lui_VkAllocationCallbacks *pAllocator);

typedef struct lui_VkDescriptorSetAllocateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDescriptorPool descriptorPool;
    uint32_t descriptorSetCount;
    const lui_VkDescriptorSetLayout *pSetLayouts;
} lui_VkDescriptorSetAllocateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkDescriptorSet_T *lui_VkDescriptorSet;
#else
typedef uint64_t lui_VkDescriptorSet;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkAllocateDescriptorSets)(
    lui_VkDevice device, const lui_VkDescriptorSetAllocateInfo *pAllocateInfo,
    lui_VkDescriptorSet *pDescriptorSets);

typedef struct lui_VkDescriptorImageInfo {
    lui_VkSampler sampler;
    lui_VkImageView imageView;
    lui_VkImageLayout imageLayout;
} lui_VkDescriptorImageInfo;

typedef struct lui_VkDescriptorBufferInfo {
    lui_VkBuffer buffer;
    lui_VkDeviceSize offset;
    lui_VkDeviceSize range;
} lui_VkDescriptorBufferInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkBufferView_T *lui_VkBufferView;
#else
typedef uint64_t lui_VkBufferView;
#endif

typedef struct lui_VkWriteDescriptorSet {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDescriptorSet dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    lui_VkDescriptorType descriptorType;
    const lui_VkDescriptorImageInfo *pImageInfo;
    const lui_VkDescriptorBufferInfo *pBufferInfo;
    const lui_VkBufferView *pTexelBufferView;
} lui_VkWriteDescriptorSet;

typedef struct lui_VkCopyDescriptorSet {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkDescriptorSet srcSet;
    uint32_t srcBinding;
    uint32_t srcArrayElement;
    lui_VkDescriptorSet dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
} lui_VkCopyDescriptorSet;

typedef void(LUI_GPU_CALL *lui_PFN_vkUpdateDescriptorSets)(
    lui_VkDevice device, uint32_t descriptorWriteCount,
    const lui_VkWriteDescriptorSet *pDescriptorWrites, uint32_t descriptorCopyCount,
    const lui_VkCopyDescriptorSet *pDescriptorCopies);

typedef lui_VkFlags lui_VkShaderModuleCreateFlags;

typedef struct lui_VkShaderModuleCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkShaderModuleCreateFlags flags;
    size_t codeSize;
    const uint32_t *pCode;
} lui_VkShaderModuleCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkShaderModule_T *lui_VkShaderModule;
#else
typedef uint64_t lui_VkShaderModule;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateShaderModule)(
    lui_VkDevice device, const lui_VkShaderModuleCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkShaderModule *pShaderModule);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyShaderModule)(
    lui_VkDevice device, lui_VkShaderModule shaderModule,
    const lui_VkAllocationCallbacks *pAllocator);

typedef lui_VkFlags lui_VkPipelineLayoutCreateFlags;

typedef struct lui_VkPushConstantRange {
    lui_VkShaderStageFlags stageFlags;
    uint32_t offset;
    uint32_t size;
} lui_VkPushConstantRange;

typedef struct lui_VkPipelineLayoutCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineLayoutCreateFlags flags;
    uint32_t setLayoutCount;
    const lui_VkDescriptorSetLayout *pSetLayouts;
    uint32_t pushConstantRangeCount;
    const lui_VkPushConstantRange *pPushConstantRanges;
} lui_VkPipelineLayoutCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkPipelineLayout_T *lui_VkPipelineLayout;
#else
typedef uint64_t lui_VkPipelineLayout;
#endif

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreatePipelineLayout)(
    lui_VkDevice device, const lui_VkPipelineLayoutCreateInfo *pCreateInfo,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkPipelineLayout *pPipelineLayout);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyPipelineLayout)(
    lui_VkDevice device, lui_VkPipelineLayout pipelineLayout,
    const lui_VkAllocationCallbacks *pAllocator);

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkPipelineCache_T *lui_VkPipelineCache;
#else
typedef uint64_t lui_VkPipelineCache;
#endif

typedef lui_VkFlags lui_VkPipelineCreateFlags;

typedef lui_VkFlags lui_VkPipelineShaderStageCreateFlags;

typedef int32_t lui_VkShaderStageFlagBits;

typedef struct lui_VkSpecializationMapEntry {
    uint32_t constantID;
    uint32_t offset;
    size_t size;
} lui_VkSpecializationMapEntry;

typedef struct lui_VkSpecializationInfo {
    uint32_t mapEntryCount;
    const lui_VkSpecializationMapEntry *pMapEntries;
    size_t dataSize;
    const void *pData;
} lui_VkSpecializationInfo;

typedef struct lui_VkPipelineShaderStageCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineShaderStageCreateFlags flags;
    lui_VkShaderStageFlagBits stage;
    lui_VkShaderModule module;
    const char *pName;
    const lui_VkSpecializationInfo *pSpecializationInfo;
} lui_VkPipelineShaderStageCreateInfo;

typedef lui_VkFlags lui_VkPipelineVertexInputStateCreateFlags;

typedef int32_t lui_VkVertexInputRate;

typedef struct lui_VkVertexInputBindingDescription {
    uint32_t binding;
    uint32_t stride;
    lui_VkVertexInputRate inputRate;
} lui_VkVertexInputBindingDescription;

typedef struct lui_VkVertexInputAttributeDescription {
    uint32_t location;
    uint32_t binding;
    lui_VkFormat format;
    uint32_t offset;
} lui_VkVertexInputAttributeDescription;

typedef struct lui_VkPipelineVertexInputStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineVertexInputStateCreateFlags flags;
    uint32_t vertexBindingDescriptionCount;
    const lui_VkVertexInputBindingDescription *pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const lui_VkVertexInputAttributeDescription *pVertexAttributeDescriptions;
} lui_VkPipelineVertexInputStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineInputAssemblyStateCreateFlags;

typedef int32_t lui_VkPrimitiveTopology;

typedef struct lui_VkPipelineInputAssemblyStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineInputAssemblyStateCreateFlags flags;
    lui_VkPrimitiveTopology topology;
    lui_VkBool32 primitiveRestartEnable;
} lui_VkPipelineInputAssemblyStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineTessellationStateCreateFlags;

typedef struct lui_VkPipelineTessellationStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineTessellationStateCreateFlags flags;
    uint32_t patchControlPoints;
} lui_VkPipelineTessellationStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineViewportStateCreateFlags;

typedef struct lui_VkViewport {
    float x;
    float y;
    float width;
    float height;
    float minDepth;
    float maxDepth;
} lui_VkViewport;

typedef struct lui_VkPipelineViewportStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineViewportStateCreateFlags flags;
    uint32_t viewportCount;
    const lui_VkViewport *pViewports;
    uint32_t scissorCount;
    const lui_VkRect2D *pScissors;
} lui_VkPipelineViewportStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineRasterizationStateCreateFlags;

typedef int32_t lui_VkPolygonMode;

typedef lui_VkFlags lui_VkCullModeFlags;

typedef int32_t lui_VkFrontFace;

typedef struct lui_VkPipelineRasterizationStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineRasterizationStateCreateFlags flags;
    lui_VkBool32 depthClampEnable;
    lui_VkBool32 rasterizerDiscardEnable;
    lui_VkPolygonMode polygonMode;
    lui_VkCullModeFlags cullMode;
    lui_VkFrontFace frontFace;
    lui_VkBool32 depthBiasEnable;
    float depthBiasConstantFactor;
    float depthBiasClamp;
    float depthBiasSlopeFactor;
    float lineWidth;
} lui_VkPipelineRasterizationStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineMultisampleStateCreateFlags;

typedef uint32_t lui_VkSampleMask;

typedef struct lui_VkPipelineMultisampleStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineMultisampleStateCreateFlags flags;
    lui_VkSampleCountFlagBits rasterizationSamples;
    lui_VkBool32 sampleShadingEnable;
    float minSampleShading;
    const lui_VkSampleMask *pSampleMask;
    lui_VkBool32 alphaToCoverageEnable;
    lui_VkBool32 alphaToOneEnable;
} lui_VkPipelineMultisampleStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineDepthStencilStateCreateFlags;

typedef int32_t lui_VkStencilOp;

typedef struct lui_VkStencilOpState {
    lui_VkStencilOp failOp;
    lui_VkStencilOp passOp;
    lui_VkStencilOp depthFailOp;
    lui_VkCompareOp compareOp;
    uint32_t compareMask;
    uint32_t writeMask;
    uint32_t reference;
} lui_VkStencilOpState;

typedef struct lui_VkPipelineDepthStencilStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineDepthStencilStateCreateFlags flags;
    lui_VkBool32 depthTestEnable;
    lui_VkBool32 depthWriteEnable;
    lui_VkCompareOp depthCompareOp;
    lui_VkBool32 depthBoundsTestEnable;
    lui_VkBool32 stencilTestEnable;
    lui_VkStencilOpState front;
    lui_VkStencilOpState back;
    float minDepthBounds;
    float maxDepthBounds;
} lui_VkPipelineDepthStencilStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineColorBlendStateCreateFlags;

typedef int32_t lui_VkLogicOp;

typedef int32_t lui_VkBlendFactor;

typedef int32_t lui_VkBlendOp;

typedef lui_VkFlags lui_VkColorComponentFlags;

typedef struct lui_VkPipelineColorBlendAttachmentState {
    lui_VkBool32 blendEnable;
    lui_VkBlendFactor srcColorBlendFactor;
    lui_VkBlendFactor dstColorBlendFactor;
    lui_VkBlendOp colorBlendOp;
    lui_VkBlendFactor srcAlphaBlendFactor;
    lui_VkBlendFactor dstAlphaBlendFactor;
    lui_VkBlendOp alphaBlendOp;
    lui_VkColorComponentFlags colorWriteMask;
} lui_VkPipelineColorBlendAttachmentState;

typedef struct lui_VkPipelineColorBlendStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineColorBlendStateCreateFlags flags;
    lui_VkBool32 logicOpEnable;
    lui_VkLogicOp logicOp;
    uint32_t attachmentCount;
    const lui_VkPipelineColorBlendAttachmentState *pAttachments;
    float blendConstants[4];
} lui_VkPipelineColorBlendStateCreateInfo;

typedef lui_VkFlags lui_VkPipelineDynamicStateCreateFlags;

typedef int32_t lui_VkDynamicState;

typedef struct lui_VkPipelineDynamicStateCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineDynamicStateCreateFlags flags;
    uint32_t dynamicStateCount;
    const lui_VkDynamicState *pDynamicStates;
} lui_VkPipelineDynamicStateCreateInfo;

#if UINTPTR_MAX == UINT64_MAX
typedef struct lui_VkPipeline_T *lui_VkPipeline;
#else
typedef uint64_t lui_VkPipeline;
#endif

typedef struct lui_VkGraphicsPipelineCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineCreateFlags flags;
    uint32_t stageCount;
    const lui_VkPipelineShaderStageCreateInfo *pStages;
    const lui_VkPipelineVertexInputStateCreateInfo *pVertexInputState;
    const lui_VkPipelineInputAssemblyStateCreateInfo *pInputAssemblyState;
    const lui_VkPipelineTessellationStateCreateInfo *pTessellationState;
    const lui_VkPipelineViewportStateCreateInfo *pViewportState;
    const lui_VkPipelineRasterizationStateCreateInfo *pRasterizationState;
    const lui_VkPipelineMultisampleStateCreateInfo *pMultisampleState;
    const lui_VkPipelineDepthStencilStateCreateInfo *pDepthStencilState;
    const lui_VkPipelineColorBlendStateCreateInfo *pColorBlendState;
    const lui_VkPipelineDynamicStateCreateInfo *pDynamicState;
    lui_VkPipelineLayout layout;
    lui_VkRenderPass renderPass;
    uint32_t subpass;
    lui_VkPipeline basePipelineHandle;
    int32_t basePipelineIndex;
} lui_VkGraphicsPipelineCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateGraphicsPipelines)(
    lui_VkDevice device, lui_VkPipelineCache pipelineCache, uint32_t createInfoCount,
    const lui_VkGraphicsPipelineCreateInfo *pCreateInfos,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkPipeline *pPipelines);

typedef struct lui_VkComputePipelineCreateInfo {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkPipelineCreateFlags flags;
    lui_VkPipelineShaderStageCreateInfo stage;
    lui_VkPipelineLayout layout;
    lui_VkPipeline basePipelineHandle;
    int32_t basePipelineIndex;
} lui_VkComputePipelineCreateInfo;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateComputePipelines)(
    lui_VkDevice device, lui_VkPipelineCache pipelineCache, uint32_t createInfoCount,
    const lui_VkComputePipelineCreateInfo *pCreateInfos,
    const lui_VkAllocationCallbacks *pAllocator, lui_VkPipeline *pPipelines);

typedef void(LUI_GPU_CALL *lui_PFN_vkDestroyPipeline)(lui_VkDevice device, lui_VkPipeline pipeline,
                                                      const lui_VkAllocationCallbacks *pAllocator);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdBindPipeline)(lui_VkCommandBuffer commandBuffer,
                                                      lui_VkPipelineBindPoint pipelineBindPoint,
                                                      lui_VkPipeline pipeline);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdBindDescriptorSets)(
    lui_VkCommandBuffer commandBuffer, lui_VkPipelineBindPoint pipelineBindPoint,
    lui_VkPipelineLayout layout, uint32_t firstSet, uint32_t descriptorSetCount,
    const lui_VkDescriptorSet *pDescriptorSets, uint32_t dynamicOffsetCount,
    const uint32_t *pDynamicOffsets);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdSetViewport)(lui_VkCommandBuffer commandBuffer,
                                                     uint32_t firstViewport, uint32_t viewportCount,
                                                     const lui_VkViewport *pViewports);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdSetScissor)(lui_VkCommandBuffer commandBuffer,
                                                    uint32_t firstScissor, uint32_t scissorCount,
                                                    const lui_VkRect2D *pScissors);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdDraw)(lui_VkCommandBuffer commandBuffer,
                                              uint32_t vertexCount, uint32_t instanceCount,
                                              uint32_t firstVertex, uint32_t firstInstance);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdPushConstants)(lui_VkCommandBuffer commandBuffer,
                                                       lui_VkPipelineLayout layout,
                                                       lui_VkShaderStageFlags stageFlags,
                                                       uint32_t offset, uint32_t size,
                                                       const void *pValues);

typedef void(LUI_GPU_CALL *lui_PFN_vkCmdDispatch)(lui_VkCommandBuffer commandBuffer,
                                                  uint32_t groupCountX, uint32_t groupCountY,
                                                  uint32_t groupCountZ);

typedef uint32_t lui_VkXlibSurfaceCreateFlagsKHR;

typedef struct lui_VkXlibSurfaceCreateInfoKHR {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkXlibSurfaceCreateFlagsKHR flags;
    void *dpy;
    unsigned long window;
} lui_VkXlibSurfaceCreateInfoKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateXlibSurfaceKHR)(
    lui_VkInstance, const lui_VkXlibSurfaceCreateInfoKHR *, const lui_VkAllocationCallbacks *,
    lui_VkSurfaceKHR *);

typedef uint32_t lui_VkWaylandSurfaceCreateFlagsKHR;

typedef struct lui_VkWaylandSurfaceCreateInfoKHR {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkWaylandSurfaceCreateFlagsKHR flags;
    void *display;
    void *surface;
} lui_VkWaylandSurfaceCreateInfoKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateWaylandSurfaceKHR)(
    lui_VkInstance, const lui_VkWaylandSurfaceCreateInfoKHR *, const lui_VkAllocationCallbacks *,
    lui_VkSurfaceKHR *);

typedef uint32_t lui_VkWin32SurfaceCreateFlagsKHR;

typedef struct lui_VkWin32SurfaceCreateInfoKHR {
    lui_VkStructureType sType;
    const void *pNext;
    lui_VkWin32SurfaceCreateFlagsKHR flags;
    void *hinstance;
    void *hwnd;
} lui_VkWin32SurfaceCreateInfoKHR;

typedef lui_VkResult(LUI_GPU_CALL *lui_PFN_vkCreateWin32SurfaceKHR)(
    lui_VkInstance, const lui_VkWin32SurfaceCreateInfoKHR *, const lui_VkAllocationCallbacks *,
    lui_VkSurfaceKHR *);

typedef struct lui_vk_api {
    lui_PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
    lui_PFN_vkGetDeviceProcAddr GetDeviceProcAddr;
    lui_PFN_vkCreateInstance CreateInstance;
    lui_PFN_vkDestroyInstance DestroyInstance;
    lui_PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    lui_PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices;
    lui_PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties;
    lui_PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures;
    lui_PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;
    lui_PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    lui_PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
    lui_PFN_vkCreateDevice CreateDevice;
    lui_PFN_vkDestroyDevice DestroyDevice;
    lui_PFN_vkGetDeviceQueue GetDeviceQueue;
    lui_PFN_vkDeviceWaitIdle DeviceWaitIdle;
    lui_PFN_vkQueueWaitIdle QueueWaitIdle;
    lui_PFN_vkGetPhysicalDeviceSurfaceSupportKHR GetPhysicalDeviceSurfaceSupportKHR;
    lui_PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR;
    lui_PFN_vkGetPhysicalDeviceSurfaceFormatsKHR GetPhysicalDeviceSurfaceFormatsKHR;
    lui_PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPhysicalDeviceSurfacePresentModesKHR;
    lui_PFN_vkDestroySurfaceKHR DestroySurfaceKHR;
    lui_PFN_vkCreateSwapchainKHR CreateSwapchainKHR;
    lui_PFN_vkDestroySwapchainKHR DestroySwapchainKHR;
    lui_PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR;
    lui_PFN_vkAcquireNextImageKHR AcquireNextImageKHR;
    lui_PFN_vkQueuePresentKHR QueuePresentKHR;
    lui_PFN_vkCreateImageView CreateImageView;
    lui_PFN_vkDestroyImageView DestroyImageView;
    lui_PFN_vkCreateImage CreateImage;
    lui_PFN_vkDestroyImage DestroyImage;
    lui_PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    lui_PFN_vkAllocateMemory AllocateMemory;
    lui_PFN_vkFreeMemory FreeMemory;
    lui_PFN_vkBindImageMemory BindImageMemory;
    lui_PFN_vkCreateBuffer CreateBuffer;
    lui_PFN_vkDestroyBuffer DestroyBuffer;
    lui_PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    lui_PFN_vkBindBufferMemory BindBufferMemory;
    lui_PFN_vkMapMemory MapMemory;
    lui_PFN_vkUnmapMemory UnmapMemory;
    lui_PFN_vkFlushMappedMemoryRanges FlushMappedMemoryRanges;
    lui_PFN_vkCreateCommandPool CreateCommandPool;
    lui_PFN_vkDestroyCommandPool DestroyCommandPool;
    lui_PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    lui_PFN_vkResetCommandPool ResetCommandPool;
    lui_PFN_vkBeginCommandBuffer BeginCommandBuffer;
    lui_PFN_vkEndCommandBuffer EndCommandBuffer;
    lui_PFN_vkCreateFence CreateFence;
    lui_PFN_vkDestroyFence DestroyFence;
    lui_PFN_vkWaitForFences WaitForFences;
    lui_PFN_vkResetFences ResetFences;
    lui_PFN_vkCreateSemaphore CreateSemaphore_;
    lui_PFN_vkDestroySemaphore DestroySemaphore;
    lui_PFN_vkQueueSubmit QueueSubmit;
    lui_PFN_vkCreateRenderPass CreateRenderPass;
    lui_PFN_vkDestroyRenderPass DestroyRenderPass;
    lui_PFN_vkCreateFramebuffer CreateFramebuffer;
    lui_PFN_vkDestroyFramebuffer DestroyFramebuffer;
    lui_PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
    lui_PFN_vkCmdEndRenderPass CmdEndRenderPass;
    lui_PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    lui_PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
    lui_PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    lui_PFN_vkCreateSampler CreateSampler;
    lui_PFN_vkDestroySampler DestroySampler;
    lui_PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
    lui_PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
    lui_PFN_vkCreateDescriptorPool CreateDescriptorPool;
    lui_PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
    lui_PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
    lui_PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
    lui_PFN_vkCreateShaderModule CreateShaderModule;
    lui_PFN_vkDestroyShaderModule DestroyShaderModule;
    lui_PFN_vkCreatePipelineLayout CreatePipelineLayout;
    lui_PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
    lui_PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    lui_PFN_vkCreateComputePipelines CreateComputePipelines;
    lui_PFN_vkDestroyPipeline DestroyPipeline;
    lui_PFN_vkCmdBindPipeline CmdBindPipeline;
    lui_PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
    lui_PFN_vkCmdSetViewport CmdSetViewport;
    lui_PFN_vkCmdSetScissor CmdSetScissor;
    lui_PFN_vkCmdDraw CmdDraw;
    lui_PFN_vkCmdPushConstants CmdPushConstants;
    lui_PFN_vkCmdDispatch CmdDispatch;
    lui_PFN_vkCreateXlibSurfaceKHR CreateXlibSurfaceKHR;
    lui_PFN_vkCreateWaylandSurfaceKHR CreateWaylandSurfaceKHR;
    lui_PFN_vkCreateWin32SurfaceKHR CreateWin32SurfaceKHR;
} lui_vk_api_t;

/* Constants for the supported graphics / compute / presentation subset. */
#define LUI_VK_SUCCESS 0
#define LUI_VK_ERROR_DEVICE_LOST -4
#define LUI_VK_SUBOPTIMAL_KHR 1000001003
#define LUI_VK_ERROR_OUT_OF_DATE_KHR -1000001004
#define LUI_VK_STRUCTURE_TYPE_APPLICATION_INFO 0
#define LUI_VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define LUI_VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO 2
#define LUI_VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO 3
#define LUI_VK_STRUCTURE_TYPE_SUBMIT_INFO 4
#define LUI_VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 5
#define LUI_VK_STRUCTURE_TYPE_FENCE_CREATE_INFO 8
#define LUI_VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO 9
#define LUI_VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 12
#define LUI_VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO 14
#define LUI_VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO 15
#define LUI_VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO 16
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO 18
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO 19
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO 20
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO 22
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO 23
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO 24
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO 25
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO 26
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO 27
#define LUI_VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO 28
#define LUI_VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO 30
#define LUI_VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO 31
#define LUI_VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO 32
#define LUI_VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO 33
#define LUI_VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO 34
#define LUI_VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET 35
#define LUI_VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO 37
#define LUI_VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO 38
#define LUI_VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO 39
#define LUI_VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO 40
#define LUI_VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO 42
#define LUI_VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO 43
#define LUI_VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER 45
#define LUI_VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR 1000001000
#define LUI_VK_STRUCTURE_TYPE_PRESENT_INFO_KHR 1000001001
#define LUI_VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR 1000004000
#define LUI_VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR 1000006000
#define LUI_VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR 1000009000
#define LUI_VK_IMAGE_LAYOUT_UNDEFINED 0
#define LUI_VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL 2
#define LUI_VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL 3
#define LUI_VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL 5
#define LUI_VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL 6
#define LUI_VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL 7
#define LUI_VK_IMAGE_LAYOUT_PRESENT_SRC_KHR 1000001002
#define LUI_VK_FORMAT_UNDEFINED 0
#define LUI_VK_FORMAT_R8G8B8A8_UNORM 37
#define LUI_VK_FORMAT_B8G8R8A8_UNORM 44
#define LUI_VK_FORMAT_D32_SFLOAT 126
#define LUI_VK_IMAGE_TILING_OPTIMAL 0
#define LUI_VK_IMAGE_TYPE_2D 1
#define LUI_VK_SHARING_MODE_EXCLUSIVE 0
#define LUI_VK_IMAGE_VIEW_TYPE_2D 1
#define LUI_VK_BLEND_FACTOR_ONE 1
#define LUI_VK_BLEND_FACTOR_SRC_ALPHA 6
#define LUI_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA 7
#define LUI_VK_DYNAMIC_STATE_VIEWPORT 0
#define LUI_VK_DYNAMIC_STATE_SCISSOR 1
#define LUI_VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST 3
#define LUI_VK_POLYGON_MODE_FILL 0
#define LUI_VK_FILTER_LINEAR 1
#define LUI_VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE 2
#define LUI_VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER 1
#define LUI_VK_ATTACHMENT_LOAD_OP_CLEAR 1
#define LUI_VK_ATTACHMENT_LOAD_OP_DONT_CARE 2
#define LUI_VK_ATTACHMENT_STORE_OP_STORE 0
#define LUI_VK_ATTACHMENT_STORE_OP_DONT_CARE 1
#define LUI_VK_PIPELINE_BIND_POINT_GRAPHICS 0
#define LUI_VK_COMMAND_BUFFER_LEVEL_PRIMARY 0
#define LUI_VK_SUBPASS_CONTENTS_INLINE 0
#define LUI_VK_ACCESS_SHADER_READ_BIT 0x00000020
#define LUI_VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT 0x00000100
#define LUI_VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT 0x00000400
#define LUI_VK_ACCESS_TRANSFER_READ_BIT 0x00000800
#define LUI_VK_ACCESS_TRANSFER_WRITE_BIT 0x00001000
#define LUI_VK_IMAGE_ASPECT_COLOR_BIT 0x00000001
#define LUI_VK_IMAGE_ASPECT_DEPTH_BIT 0x00000002
#define LUI_VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000200
#define LUI_VK_SAMPLE_COUNT_1_BIT 0x00000001
#define LUI_VK_IMAGE_USAGE_TRANSFER_SRC_BIT 0x00000001
#define LUI_VK_IMAGE_USAGE_TRANSFER_DST_BIT 0x00000002
#define LUI_VK_IMAGE_USAGE_SAMPLED_BIT 0x00000004
#define LUI_VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT 0x00000010
#define LUI_VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT 0x00000020
#define LUI_VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 0x00000001
#define LUI_VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 0x00000002
#define LUI_VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 0x00000004
#define LUI_VK_QUEUE_GRAPHICS_BIT 0x00000001
#define LUI_VK_QUEUE_COMPUTE_BIT 0x00000002
#define LUI_VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT 0x00000001
#define LUI_VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT 0x00000080
#define LUI_VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT 0x00000100
#define LUI_VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT 0x00000200
#define LUI_VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT 0x00000400
#define LUI_VK_PIPELINE_STAGE_TRANSFER_BIT 0x00001000
#define LUI_VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT 0x00002000
#define LUI_VK_FENCE_CREATE_SIGNALED_BIT 0x00000001
#define LUI_VK_BUFFER_USAGE_TRANSFER_SRC_BIT 0x00000001
#define LUI_VK_BUFFER_USAGE_TRANSFER_DST_BIT 0x00000002
#define LUI_VK_SHADER_STAGE_VERTEX_BIT 0x00000001
#define LUI_VK_SHADER_STAGE_FRAGMENT_BIT 0x00000010
#define LUI_VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT 0x00000001
#define LUI_VK_PRESENT_MODE_FIFO_KHR 2
#define LUI_VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR 0x00000001
#define LUI_VK_QUEUE_FAMILY_IGNORED (~(uint32_t)0)
#define LUI_VK_API_VERSION_1_0 (1u << 22)
#define LUI_VK_ACCESS_SHADER_WRITE_BIT 0x00000040
#define LUI_VK_DESCRIPTOR_TYPE_STORAGE_IMAGE 3
#define LUI_VK_IMAGE_LAYOUT_GENERAL 1
#define LUI_VK_IMAGE_USAGE_STORAGE_BIT 0x00000008
#define LUI_VK_PIPELINE_BIND_POINT_COMPUTE 1
#define LUI_VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT 0x00000800
#define LUI_VK_SHADER_STAGE_COMPUTE_BIT 0x00000020
#define LUI_VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO 29
#endif
