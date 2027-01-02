#include "../test.h"
#if defined(__linux__) && __has_include(<vulkan/vulkan.h>)
#include "../../src/gpu/vk.h"
#include <vulkan/vulkan.h>

#define SIZE(name, real) CHECK(sizeof(name) == sizeof(real))
#define AT(name, real, field) CHECK(offsetof(name, field) == offsetof(real, field))
#define IS(name, real) CHECK((i64)(name) == (i64)(real))
#define SWITCH(real, first, index, field)                                                          \
    CHECK(offsetof(real, field) == offsetof(real, first) + (size_t)(index) * sizeof(VkBool32))

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_0(void) {
    SIZE(VcApplicationInfo, VkApplicationInfo);
    AT(VcApplicationInfo, VkApplicationInfo, sType);
    AT(VcApplicationInfo, VkApplicationInfo, pNext);
    AT(VcApplicationInfo, VkApplicationInfo, pApplicationName);
    AT(VcApplicationInfo, VkApplicationInfo, applicationVersion);
    AT(VcApplicationInfo, VkApplicationInfo, pEngineName);
    AT(VcApplicationInfo, VkApplicationInfo, engineVersion);
    AT(VcApplicationInfo, VkApplicationInfo, apiVersion);
    SIZE(VcInstanceCreateInfo, VkInstanceCreateInfo);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, sType);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, pNext);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, flags);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, pApplicationInfo);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, enabledLayerCount);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, ppEnabledLayerNames);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, enabledExtensionCount);
    AT(VcInstanceCreateInfo, VkInstanceCreateInfo, ppEnabledExtensionNames);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_1(void) {
    SIZE(VcImageFormatProperties, VkImageFormatProperties);
    SIZE(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxImageDimension1D);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxImageDimension2D);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxImageDimension3D);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxImageDimensionCube);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxImageArrayLayers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTexelBufferElements);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxUniformBufferRange);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxStorageBufferRange);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPushConstantsSize);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxMemoryAllocationCount);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxSamplerAllocationCount);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, bufferImageGranularity);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, sparseAddressSpaceSize);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxBoundDescriptorSets);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorSamplers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorUniformBuffers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorStorageBuffers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorSampledImages);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorStorageImages);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageDescriptorInputAttachments);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxPerStageResources);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetSamplers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetUniformBuffers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetUniformBuffersDynamic);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetStorageBuffers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetStorageBuffersDynamic);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetSampledImages);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetStorageImages);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDescriptorSetInputAttachments);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxVertexInputAttributes);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxVertexInputBindings);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxVertexInputAttributeOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxVertexInputBindingStride);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxVertexOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTessellationGenerationLevel);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTessellationPatchSize);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits,
       maxTessellationControlPerVertexInputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits,
       maxTessellationControlPerVertexOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits,
       maxTessellationControlPerPatchOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTessellationControlTotalOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTessellationEvaluationInputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTessellationEvaluationOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxGeometryShaderInvocations);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxGeometryInputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxGeometryOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxGeometryOutputVertices);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxGeometryTotalOutputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFragmentInputComponents);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFragmentOutputAttachments);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFragmentDualSrcAttachments);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFragmentCombinedOutputResources);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxComputeSharedMemorySize);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxComputeWorkGroupCount);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxComputeWorkGroupInvocations);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxComputeWorkGroupSize);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, subPixelPrecisionBits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, subTexelPrecisionBits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, mipmapPrecisionBits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDrawIndexedIndexValue);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxDrawIndirectCount);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxSamplerLodBias);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxSamplerAnisotropy);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxViewports);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxViewportDimensions);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, viewportBoundsRange);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, viewportSubPixelBits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minMemoryMapAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minTexelBufferOffsetAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minUniformBufferOffsetAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minStorageBufferOffsetAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minTexelOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTexelOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minTexelGatherOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxTexelGatherOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, minInterpolationOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxInterpolationOffset);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, subPixelInterpolationOffsetBits);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFramebufferWidth);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFramebufferHeight);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxFramebufferLayers);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, framebufferColorSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, framebufferDepthSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, framebufferStencilSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, framebufferNoAttachmentsSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxColorAttachments);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, sampledImageColorSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, sampledImageIntegerSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, sampledImageDepthSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, sampledImageStencilSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, storageImageSampleCounts);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxSampleMaskWords);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, timestampComputeAndGraphics);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, timestampPeriod);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxClipDistances);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxCullDistances);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, maxCombinedClipAndCullDistances);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, discreteQueuePriorities);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, pointSizeRange);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, lineWidthRange);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, pointSizeGranularity);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, lineWidthGranularity);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, strictLines);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, standardSampleLocations);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, optimalBufferCopyOffsetAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, optimalBufferCopyRowPitchAlignment);
    AT(VcPhysicalDeviceLimits, VkPhysicalDeviceLimits, nonCoherentAtomSize);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_2(void) {
    SIZE(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, apiVersion);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, driverVersion);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, vendorID);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, deviceID);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, deviceType);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, deviceName);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, pipelineCacheUUID);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, limits);
    AT(VcPhysicalDeviceProperties, VkPhysicalDeviceProperties, sparseProperties);
    SIZE(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, robustBufferAccess);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, fullDrawIndexUint32);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, imageCubeArray);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, independentBlend);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, geometryShader);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, tessellationShader);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sampleRateShading);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, dualSrcBlend);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, logicOp);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, multiDrawIndirect);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, drawIndirectFirstInstance);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, depthClamp);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, depthBiasClamp);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, fillModeNonSolid);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, depthBounds);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, wideLines);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, largePoints);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, alphaToOne);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, multiViewport);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, samplerAnisotropy);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, textureCompressionETC2);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, textureCompressionASTC_LDR);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, textureCompressionBC);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, occlusionQueryPrecise);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, pipelineStatisticsQuery);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, vertexPipelineStoresAndAtomics);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, fragmentStoresAndAtomics);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderTessellationAndGeometryPointSize);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderImageGatherExtended);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageImageExtendedFormats);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageImageMultisample);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageImageReadWithoutFormat);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageImageWriteWithoutFormat);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderUniformBufferArrayDynamicIndexing);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderSampledImageArrayDynamicIndexing);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageBufferArrayDynamicIndexing);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderStorageImageArrayDynamicIndexing);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderClipDistance);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderCullDistance);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderFloat64);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderInt64);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderInt16);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderResourceResidency);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, shaderResourceMinLod);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseBinding);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidencyBuffer);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidencyImage2D);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidencyImage3D);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidency2Samples);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidency4Samples);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidency8Samples);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidency16Samples);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, sparseResidencyAliased);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, variableMultisampleRate);
    AT(VcPhysicalDeviceFeatures, VkPhysicalDeviceFeatures, inheritedQueries);
    SIZE(VcFormatProperties, VkFormatProperties);
    AT(VcFormatProperties, VkFormatProperties, linearTilingFeatures);
    AT(VcFormatProperties, VkFormatProperties, optimalTilingFeatures);
    AT(VcFormatProperties, VkFormatProperties, bufferFeatures);
    SIZE(VcFeatures2, VkPhysicalDeviceFeatures2);
    AT(VcFeatures2, VkPhysicalDeviceFeatures2, sType);
    AT(VcFeatures2, VkPhysicalDeviceFeatures2, pNext);
    AT(VcFeatures2, VkPhysicalDeviceFeatures2, features);
    SIZE(VcQueueFamilyProperties, VkQueueFamilyProperties);
    AT(VcQueueFamilyProperties, VkQueueFamilyProperties, queueFlags);
    AT(VcQueueFamilyProperties, VkQueueFamilyProperties, queueCount);
    AT(VcQueueFamilyProperties, VkQueueFamilyProperties, timestampValidBits);
    AT(VcQueueFamilyProperties, VkQueueFamilyProperties, minImageTransferGranularity);
    SIZE(VcMemoryProperties, VkPhysicalDeviceMemoryProperties);
    AT(VcMemoryProperties, VkPhysicalDeviceMemoryProperties, memoryTypeCount);
    AT(VcMemoryProperties, VkPhysicalDeviceMemoryProperties, memoryTypes);
    AT(VcMemoryProperties, VkPhysicalDeviceMemoryProperties, memoryHeapCount);
    AT(VcMemoryProperties, VkPhysicalDeviceMemoryProperties, memoryHeaps);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_3(void) {
    SIZE(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, sType);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, pNext);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, flags);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, queueFamilyIndex);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, queueCount);
    AT(VcDeviceQueueCreateInfo, VkDeviceQueueCreateInfo, pQueuePriorities);
    SIZE(VcDeviceCreateInfo, VkDeviceCreateInfo);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, sType);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, pNext);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, flags);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, queueCreateInfoCount);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, pQueueCreateInfos);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, enabledLayerCount);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, ppEnabledLayerNames);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, enabledExtensionCount);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, ppEnabledExtensionNames);
    AT(VcDeviceCreateInfo, VkDeviceCreateInfo, pEnabledFeatures);
    SIZE(VcMemoryRequirements, VkMemoryRequirements);
    AT(VcMemoryRequirements, VkMemoryRequirements, size);
    AT(VcMemoryRequirements, VkMemoryRequirements, alignment);
    AT(VcMemoryRequirements, VkMemoryRequirements, memoryTypeBits);
    SIZE(VcMemoryAllocateInfo, VkMemoryAllocateInfo);
    AT(VcMemoryAllocateInfo, VkMemoryAllocateInfo, sType);
    AT(VcMemoryAllocateInfo, VkMemoryAllocateInfo, pNext);
    AT(VcMemoryAllocateInfo, VkMemoryAllocateInfo, allocationSize);
    AT(VcMemoryAllocateInfo, VkMemoryAllocateInfo, memoryTypeIndex);
    SIZE(VcBufferCreateInfo, VkBufferCreateInfo);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, sType);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, pNext);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, flags);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, size);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, usage);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, sharingMode);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, queueFamilyIndexCount);
    AT(VcBufferCreateInfo, VkBufferCreateInfo, pQueueFamilyIndices);
    SIZE(VcExtent3D, VkExtent3D);
    AT(VcExtent3D, VkExtent3D, width);
    AT(VcExtent3D, VkExtent3D, height);
    AT(VcExtent3D, VkExtent3D, depth);
    SIZE(VcOffset3D, VkOffset3D);
    AT(VcOffset3D, VkOffset3D, x);
    AT(VcOffset3D, VkOffset3D, y);
    AT(VcOffset3D, VkOffset3D, z);
    SIZE(VcImageCreateInfo, VkImageCreateInfo);
    AT(VcImageCreateInfo, VkImageCreateInfo, sType);
    AT(VcImageCreateInfo, VkImageCreateInfo, pNext);
    AT(VcImageCreateInfo, VkImageCreateInfo, flags);
    AT(VcImageCreateInfo, VkImageCreateInfo, imageType);
    AT(VcImageCreateInfo, VkImageCreateInfo, format);
    AT(VcImageCreateInfo, VkImageCreateInfo, extent);
    AT(VcImageCreateInfo, VkImageCreateInfo, mipLevels);
    AT(VcImageCreateInfo, VkImageCreateInfo, arrayLayers);
    AT(VcImageCreateInfo, VkImageCreateInfo, samples);
    AT(VcImageCreateInfo, VkImageCreateInfo, tiling);
    AT(VcImageCreateInfo, VkImageCreateInfo, usage);
    AT(VcImageCreateInfo, VkImageCreateInfo, sharingMode);
    AT(VcImageCreateInfo, VkImageCreateInfo, queueFamilyIndexCount);
    AT(VcImageCreateInfo, VkImageCreateInfo, pQueueFamilyIndices);
    AT(VcImageCreateInfo, VkImageCreateInfo, initialLayout);
    SIZE(VcSubresourceRange, VkImageSubresourceRange);
    AT(VcSubresourceRange, VkImageSubresourceRange, aspectMask);
    AT(VcSubresourceRange, VkImageSubresourceRange, baseMipLevel);
    AT(VcSubresourceRange, VkImageSubresourceRange, levelCount);
    AT(VcSubresourceRange, VkImageSubresourceRange, baseArrayLayer);
    AT(VcSubresourceRange, VkImageSubresourceRange, layerCount);
    SIZE(VcSubresourceLayers, VkImageSubresourceLayers);
    AT(VcSubresourceLayers, VkImageSubresourceLayers, aspectMask);
    AT(VcSubresourceLayers, VkImageSubresourceLayers, mipLevel);
    AT(VcSubresourceLayers, VkImageSubresourceLayers, baseArrayLayer);
    AT(VcSubresourceLayers, VkImageSubresourceLayers, layerCount);
    SIZE(VcImageViewUsageCreateInfo, VkImageViewUsageCreateInfo);
    AT(VcImageViewUsageCreateInfo, VkImageViewUsageCreateInfo, sType);
    AT(VcImageViewUsageCreateInfo, VkImageViewUsageCreateInfo, pNext);
    AT(VcImageViewUsageCreateInfo, VkImageViewUsageCreateInfo, usage);
    SIZE(VcImageViewCreateInfo, VkImageViewCreateInfo);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, sType);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, pNext);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, flags);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, image);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, viewType);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, format);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, components);
    AT(VcImageViewCreateInfo, VkImageViewCreateInfo, subresourceRange);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_4(void) {
    SIZE(VcSamplerCreateInfo, VkSamplerCreateInfo);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, sType);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, pNext);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, flags);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, magFilter);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, minFilter);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, mipmapMode);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, addressModeU);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, addressModeV);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, addressModeW);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, mipLodBias);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, anisotropyEnable);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, maxAnisotropy);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, compareEnable);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, compareOp);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, minLod);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, maxLod);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, borderColor);
    AT(VcSamplerCreateInfo, VkSamplerCreateInfo, unnormalizedCoordinates);
    SIZE(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo);
    AT(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo, sType);
    AT(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo, pNext);
    AT(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo, flags);
    AT(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo, codeSize);
    AT(VcShaderModuleCreateInfo, VkShaderModuleCreateInfo, pCode);
    SIZE(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding);
    AT(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding, binding);
    AT(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding, descriptorType);
    AT(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding, descriptorCount);
    AT(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding, stageFlags);
    AT(VcDescriptorSetLayoutBinding, VkDescriptorSetLayoutBinding, pImmutableSamplers);
    SIZE(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo);
    AT(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo, sType);
    AT(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo, pNext);
    AT(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo, flags);
    AT(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo, bindingCount);
    AT(VcDescriptorSetLayoutCreateInfo, VkDescriptorSetLayoutCreateInfo, pBindings);
    SIZE(VcPushConstantRange, VkPushConstantRange);
    AT(VcPushConstantRange, VkPushConstantRange, stageFlags);
    AT(VcPushConstantRange, VkPushConstantRange, offset);
    AT(VcPushConstantRange, VkPushConstantRange, size);
    SIZE(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, sType);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, pNext);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, flags);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, setLayoutCount);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, pSetLayouts);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, pushConstantRangeCount);
    AT(VcPipelineLayoutCreateInfo, VkPipelineLayoutCreateInfo, pPushConstantRanges);
    SIZE(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, sType);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, pNext);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, flags);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, stage);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, module);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, pName);
    AT(VcShaderStageCreateInfo, VkPipelineShaderStageCreateInfo, pSpecializationInfo);
    SIZE(VcVertexBinding, VkVertexInputBindingDescription);
    AT(VcVertexBinding, VkVertexInputBindingDescription, binding);
    AT(VcVertexBinding, VkVertexInputBindingDescription, stride);
    AT(VcVertexBinding, VkVertexInputBindingDescription, inputRate);
    SIZE(VcVertexAttribute, VkVertexInputAttributeDescription);
    AT(VcVertexAttribute, VkVertexInputAttributeDescription, location);
    AT(VcVertexAttribute, VkVertexInputAttributeDescription, binding);
    AT(VcVertexAttribute, VkVertexInputAttributeDescription, format);
    AT(VcVertexAttribute, VkVertexInputAttributeDescription, offset);
    SIZE(VcVertexInputState, VkPipelineVertexInputStateCreateInfo);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, sType);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, pNext);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, flags);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, vertexBindingDescriptionCount);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, pVertexBindingDescriptions);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, vertexAttributeDescriptionCount);
    AT(VcVertexInputState, VkPipelineVertexInputStateCreateInfo, pVertexAttributeDescriptions);
    SIZE(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo);
    AT(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo, sType);
    AT(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo, pNext);
    AT(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo, flags);
    AT(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo, topology);
    AT(VcInputAssemblyState, VkPipelineInputAssemblyStateCreateInfo, primitiveRestartEnable);
    SIZE(VcViewportState, VkPipelineViewportStateCreateInfo);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, sType);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, pNext);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, flags);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, viewportCount);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, pViewports);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, scissorCount);
    AT(VcViewportState, VkPipelineViewportStateCreateInfo, pScissors);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_5(void) {
    SIZE(VcRasterizationState, VkPipelineRasterizationStateCreateInfo);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, sType);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, pNext);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, flags);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, depthClampEnable);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, rasterizerDiscardEnable);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, polygonMode);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, cullMode);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, frontFace);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, depthBiasEnable);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, depthBiasConstantFactor);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, depthBiasClamp);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, depthBiasSlopeFactor);
    AT(VcRasterizationState, VkPipelineRasterizationStateCreateInfo, lineWidth);
    SIZE(VcMultisampleState, VkPipelineMultisampleStateCreateInfo);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, sType);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, pNext);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, flags);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, rasterizationSamples);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, sampleShadingEnable);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, minSampleShading);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, pSampleMask);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, alphaToCoverageEnable);
    AT(VcMultisampleState, VkPipelineMultisampleStateCreateInfo, alphaToOneEnable);
    SIZE(VcStencilOpState, VkStencilOpState);
    AT(VcStencilOpState, VkStencilOpState, failOp);
    AT(VcStencilOpState, VkStencilOpState, passOp);
    AT(VcStencilOpState, VkStencilOpState, depthFailOp);
    AT(VcStencilOpState, VkStencilOpState, compareOp);
    AT(VcStencilOpState, VkStencilOpState, compareMask);
    AT(VcStencilOpState, VkStencilOpState, writeMask);
    AT(VcStencilOpState, VkStencilOpState, reference);
    SIZE(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, sType);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, pNext);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, flags);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, depthTestEnable);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, depthWriteEnable);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, depthCompareOp);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, depthBoundsTestEnable);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, stencilTestEnable);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, front);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, back);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, minDepthBounds);
    AT(VcDepthStencilState, VkPipelineDepthStencilStateCreateInfo, maxDepthBounds);
    SIZE(VcBlendAttachment, VkPipelineColorBlendAttachmentState);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, blendEnable);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, srcColorBlendFactor);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, dstColorBlendFactor);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, colorBlendOp);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, srcAlphaBlendFactor);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, dstAlphaBlendFactor);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, alphaBlendOp);
    AT(VcBlendAttachment, VkPipelineColorBlendAttachmentState, colorWriteMask);
    SIZE(VcColorBlendState, VkPipelineColorBlendStateCreateInfo);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, sType);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, pNext);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, flags);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, logicOpEnable);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, logicOp);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, attachmentCount);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, pAttachments);
    AT(VcColorBlendState, VkPipelineColorBlendStateCreateInfo, blendConstants);
    SIZE(VcDynamicState, VkPipelineDynamicStateCreateInfo);
    AT(VcDynamicState, VkPipelineDynamicStateCreateInfo, sType);
    AT(VcDynamicState, VkPipelineDynamicStateCreateInfo, pNext);
    AT(VcDynamicState, VkPipelineDynamicStateCreateInfo, flags);
    AT(VcDynamicState, VkPipelineDynamicStateCreateInfo, dynamicStateCount);
    AT(VcDynamicState, VkPipelineDynamicStateCreateInfo, pDynamicStates);
    SIZE(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, sType);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, pNext);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, viewMask);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, colorAttachmentCount);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, pColorAttachmentFormats);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, depthAttachmentFormat);
    AT(VcPipelineRenderingCreateInfo, VkPipelineRenderingCreateInfo, stencilAttachmentFormat);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_6(void) {
    SIZE(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, sType);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pNext);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, flags);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, stageCount);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pStages);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pVertexInputState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pInputAssemblyState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pTessellationState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pViewportState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pRasterizationState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pMultisampleState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pDepthStencilState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pColorBlendState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, pDynamicState);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, layout);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, renderPass);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, subpass);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, basePipelineHandle);
    AT(VcGraphicsPipelineCreateInfo, VkGraphicsPipelineCreateInfo, basePipelineIndex);
    SIZE(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, sType);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, pNext);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, flags);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, stage);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, layout);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, basePipelineHandle);
    AT(VcComputePipelineCreateInfo, VkComputePipelineCreateInfo, basePipelineIndex);
    SIZE(VcDescriptorPoolSize, VkDescriptorPoolSize);
    AT(VcDescriptorPoolSize, VkDescriptorPoolSize, type);
    AT(VcDescriptorPoolSize, VkDescriptorPoolSize, descriptorCount);
    SIZE(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, sType);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, pNext);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, flags);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, maxSets);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, poolSizeCount);
    AT(VcDescriptorPoolCreateInfo, VkDescriptorPoolCreateInfo, pPoolSizes);
    SIZE(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo);
    AT(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo, sType);
    AT(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo, pNext);
    AT(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo, descriptorPool);
    AT(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo, descriptorSetCount);
    AT(VcDescriptorSetAllocateInfo, VkDescriptorSetAllocateInfo, pSetLayouts);
    SIZE(VcDescriptorImageInfo, VkDescriptorImageInfo);
    AT(VcDescriptorImageInfo, VkDescriptorImageInfo, sampler);
    AT(VcDescriptorImageInfo, VkDescriptorImageInfo, imageView);
    AT(VcDescriptorImageInfo, VkDescriptorImageInfo, imageLayout);
    SIZE(VcDescriptorBufferInfo, VkDescriptorBufferInfo);
    AT(VcDescriptorBufferInfo, VkDescriptorBufferInfo, buffer);
    AT(VcDescriptorBufferInfo, VkDescriptorBufferInfo, offset);
    AT(VcDescriptorBufferInfo, VkDescriptorBufferInfo, range);
    SIZE(VcWriteDescriptorSet, VkWriteDescriptorSet);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, sType);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, pNext);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, dstSet);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, dstBinding);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, dstArrayElement);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, descriptorCount);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, descriptorType);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, pImageInfo);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, pBufferInfo);
    AT(VcWriteDescriptorSet, VkWriteDescriptorSet, pTexelBufferView);
    SIZE(VcCommandPoolCreateInfo, VkCommandPoolCreateInfo);
    AT(VcCommandPoolCreateInfo, VkCommandPoolCreateInfo, sType);
    AT(VcCommandPoolCreateInfo, VkCommandPoolCreateInfo, pNext);
    AT(VcCommandPoolCreateInfo, VkCommandPoolCreateInfo, flags);
    AT(VcCommandPoolCreateInfo, VkCommandPoolCreateInfo, queueFamilyIndex);
    SIZE(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo);
    AT(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo, sType);
    AT(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo, pNext);
    AT(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo, commandPool);
    AT(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo, level);
    AT(VcCommandBufferAllocateInfo, VkCommandBufferAllocateInfo, commandBufferCount);
    SIZE(VcCommandBufferBeginInfo, VkCommandBufferBeginInfo);
    AT(VcCommandBufferBeginInfo, VkCommandBufferBeginInfo, sType);
    AT(VcCommandBufferBeginInfo, VkCommandBufferBeginInfo, pNext);
    AT(VcCommandBufferBeginInfo, VkCommandBufferBeginInfo, flags);
    AT(VcCommandBufferBeginInfo, VkCommandBufferBeginInfo, pInheritanceInfo);
    SIZE(VcFenceCreateInfo, VkFenceCreateInfo);
    AT(VcFenceCreateInfo, VkFenceCreateInfo, sType);
    AT(VcFenceCreateInfo, VkFenceCreateInfo, pNext);
    AT(VcFenceCreateInfo, VkFenceCreateInfo, flags);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_7(void) {
    SIZE(VcSubmitInfo, VkSubmitInfo);
    AT(VcSubmitInfo, VkSubmitInfo, sType);
    AT(VcSubmitInfo, VkSubmitInfo, pNext);
    AT(VcSubmitInfo, VkSubmitInfo, waitSemaphoreCount);
    AT(VcSubmitInfo, VkSubmitInfo, pWaitSemaphores);
    AT(VcSubmitInfo, VkSubmitInfo, pWaitDstStageMask);
    AT(VcSubmitInfo, VkSubmitInfo, commandBufferCount);
    AT(VcSubmitInfo, VkSubmitInfo, pCommandBuffers);
    AT(VcSubmitInfo, VkSubmitInfo, signalSemaphoreCount);
    AT(VcSubmitInfo, VkSubmitInfo, pSignalSemaphores);
    SIZE(VcMemoryBarrier, VkMemoryBarrier);
    AT(VcMemoryBarrier, VkMemoryBarrier, sType);
    AT(VcMemoryBarrier, VkMemoryBarrier, pNext);
    AT(VcMemoryBarrier, VkMemoryBarrier, srcAccessMask);
    AT(VcMemoryBarrier, VkMemoryBarrier, dstAccessMask);
    SIZE(VcBufferCopy, VkBufferCopy);
    AT(VcBufferCopy, VkBufferCopy, srcOffset);
    AT(VcBufferCopy, VkBufferCopy, dstOffset);
    AT(VcBufferCopy, VkBufferCopy, size);
    SIZE(VcBufferImageCopy, VkBufferImageCopy);
    AT(VcBufferImageCopy, VkBufferImageCopy, bufferOffset);
    AT(VcBufferImageCopy, VkBufferImageCopy, bufferRowLength);
    AT(VcBufferImageCopy, VkBufferImageCopy, bufferImageHeight);
    AT(VcBufferImageCopy, VkBufferImageCopy, imageSubresource);
    AT(VcBufferImageCopy, VkBufferImageCopy, imageOffset);
    AT(VcBufferImageCopy, VkBufferImageCopy, imageExtent);
    SIZE(VcImageCopy, VkImageCopy);
    AT(VcImageCopy, VkImageCopy, srcSubresource);
    AT(VcImageCopy, VkImageCopy, srcOffset);
    AT(VcImageCopy, VkImageCopy, dstSubresource);
    AT(VcImageCopy, VkImageCopy, dstOffset);
    AT(VcImageCopy, VkImageCopy, extent);
    SIZE(VcImageBlit, VkImageBlit);
    AT(VcImageBlit, VkImageBlit, srcSubresource);
    AT(VcImageBlit, VkImageBlit, srcOffsets);
    AT(VcImageBlit, VkImageBlit, dstSubresource);
    AT(VcImageBlit, VkImageBlit, dstOffsets);
    SIZE(VcImageMemoryBarrier, VkImageMemoryBarrier);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, sType);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, pNext);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, srcAccessMask);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, dstAccessMask);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, oldLayout);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, newLayout);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, srcQueueFamilyIndex);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, dstQueueFamilyIndex);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, image);
    AT(VcImageMemoryBarrier, VkImageMemoryBarrier, subresourceRange);
    SIZE(VcClearValue, VkClearValue);
    AT(VcClearValue, VkClearValue, depthStencil);
    SIZE(VcViewport, VkViewport);
    AT(VcViewport, VkViewport, x);
    AT(VcViewport, VkViewport, y);
    AT(VcViewport, VkViewport, width);
    AT(VcViewport, VkViewport, height);
    AT(VcViewport, VkViewport, minDepth);
    AT(VcViewport, VkViewport, maxDepth);
    SIZE(VcRect2D, VkRect2D);
    AT(VcRect2D, VkRect2D, offset);
    AT(VcRect2D, VkRect2D, extent);
    SIZE(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, sType);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, pNext);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, imageView);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, imageLayout);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, resolveMode);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, resolveImageView);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, resolveImageLayout);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, loadOp);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, storeOp);
    AT(VcRenderingAttachmentInfo, VkRenderingAttachmentInfo, clearValue);
    SIZE(VcRenderingInfo, VkRenderingInfo);
    AT(VcRenderingInfo, VkRenderingInfo, sType);
    AT(VcRenderingInfo, VkRenderingInfo, pNext);
    AT(VcRenderingInfo, VkRenderingInfo, flags);
    AT(VcRenderingInfo, VkRenderingInfo, renderArea);
    AT(VcRenderingInfo, VkRenderingInfo, layerCount);
    AT(VcRenderingInfo, VkRenderingInfo, viewMask);
    AT(VcRenderingInfo, VkRenderingInfo, colorAttachmentCount);
    AT(VcRenderingInfo, VkRenderingInfo, pColorAttachments);
    AT(VcRenderingInfo, VkRenderingInfo, pDepthAttachment);
    AT(VcRenderingInfo, VkRenderingInfo, pStencilAttachment);
}

/**
 * Structs and their fields lie where the real headers have them.
 * @return (void)
 */
static void test_layout_8(void) {
    SIZE(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, sType);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, pNext);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, flags);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, queryType);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, queryCount);
    AT(VcQueryPoolCreateInfo, VkQueryPoolCreateInfo, pipelineStatistics);
}

/**
 * Structs are named by the right numbers.
 * @return (void)
 */
static void test_types(void) {
    IS(VC_S_APPLICATION_INFO, VK_STRUCTURE_TYPE_APPLICATION_INFO);
    IS(VC_S_INSTANCE, VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    IS(VC_S_QUEUE, VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    IS(VC_S_DEVICE, VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    IS(VC_S_SUBMIT, VK_STRUCTURE_TYPE_SUBMIT_INFO);
    IS(VC_S_ALLOCATE, VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    IS(VC_S_FENCE, VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    IS(VC_S_QUERY_POOL, VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
    IS(VC_S_BUFFER, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    IS(VC_S_IMAGE, VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    IS(VC_S_IMAGE_VIEW, VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    IS(VC_S_SHADER_MODULE, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    IS(VC_S_SHADER_STAGE, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    IS(VC_S_VERTEX_INPUT, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    IS(VC_S_INPUT_ASSEMBLY, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    IS(VC_S_VIEWPORT_STATE, VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    IS(VC_S_RASTERIZATION, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    IS(VC_S_MULTISAMPLE, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    IS(VC_S_DEPTH_STENCIL, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    IS(VC_S_COLOR_BLEND, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    IS(VC_S_DYNAMIC_STATE, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    IS(VC_S_GRAPHICS_PIPELINE, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    IS(VC_S_COMPUTE_PIPELINE, VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    IS(VC_S_PIPELINE_LAYOUT, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    IS(VC_S_SAMPLER, VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    IS(VC_S_SET_LAYOUT, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    IS(VC_S_DESCRIPTOR_POOL, VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    IS(VC_S_SET_ALLOCATE, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    IS(VC_S_WRITE_SET, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    IS(VC_S_COMMAND_POOL, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    IS(VC_S_COMMAND_ALLOCATE, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    IS(VC_S_COMMAND_BEGIN, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    IS(VC_S_MEMORY_BARRIER, VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    IS(VC_S_IMAGE_BARRIER, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    IS(VC_S_FEATURES_2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    IS(VC_S_FEATURES_1_2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    IS(VC_S_FEATURES_1_3, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    IS(VC_S_VIEW_USAGE, VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
    IS(VC_S_RENDERING, VK_STRUCTURE_TYPE_RENDERING_INFO);
    IS(VC_S_RENDERING_ATTACHMENT, VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    IS(VC_S_PIPELINE_RENDERING, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
}

/**
 * Constants have their values.
 * @return (void)
 */
static void test_values(void) {
    IS(VC_API_1_3, VK_API_VERSION_1_3);
    IS(VC_DEVICE_INTEGRATED, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    IS(VC_DEVICE_CPU, VK_PHYSICAL_DEVICE_TYPE_CPU);
    IS(VC_QUEUE_GRAPHICS, VK_QUEUE_GRAPHICS_BIT);
    IS(VC_QUEUE_COMPUTE, VK_QUEUE_COMPUTE_BIT);
    IS(VC_MEMORY_DEVICE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    IS(VC_MEMORY_VISIBLE, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    IS(VC_MEMORY_COHERENT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    IS(VC_TIMEOUT, VK_TIMEOUT);
    IS(VC_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    IS(VC_STAGE_ALL, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    IS(VC_STAGE_HOST, VK_PIPELINE_STAGE_HOST_BIT);
    IS(VC_ACCESS_HOST_READ, VK_ACCESS_HOST_READ_BIT);
    IS(VC_ACCESS_MEMORY, (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT));
    IS(VC_BUFFER_USAGE, (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT));
    IS(VC_IMAGE_TRANSFER_SRC, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    IS(VC_IMAGE_TRANSFER_DST, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    IS(VC_IMAGE_SAMPLED, VK_IMAGE_USAGE_SAMPLED_BIT);
    IS(VC_IMAGE_STORAGE, VK_IMAGE_USAGE_STORAGE_BIT);
    IS(VC_IMAGE_COLOR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    IS(VC_IMAGE_DEPTH, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    IS(VC_IMAGE_MUTABLE_FORMAT, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    IS(VC_IMAGE_CUBE_COMPATIBLE, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT);
    IS(VC_IMAGE_ARRAY_COMPATIBLE, VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT);
    IS(VC_ASPECT_COLOR, VK_IMAGE_ASPECT_COLOR_BIT);
    IS(VC_ASPECT_DEPTH, VK_IMAGE_ASPECT_DEPTH_BIT);
    IS(VC_ASPECT_STENCIL, VK_IMAGE_ASPECT_STENCIL_BIT);
    IS(VC_DESCRIPTOR_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLER);
    IS(VC_DESCRIPTOR_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    IS(VC_DESCRIPTOR_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    IS(VC_DESCRIPTOR_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    IS(VC_DESCRIPTOR_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    IS(VC_SHADER_VERTEX, VK_SHADER_STAGE_VERTEX_BIT);
    IS(VC_SHADER_FRAGMENT, VK_SHADER_STAGE_FRAGMENT_BIT);
    IS(VC_SHADER_COMPUTE, VK_SHADER_STAGE_COMPUTE_BIT);
    IS(VC_BIND_GRAPHICS, VK_PIPELINE_BIND_POINT_GRAPHICS);
    IS(VC_BIND_COMPUTE, VK_PIPELINE_BIND_POINT_COMPUTE);
    IS(VC_LOAD_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD);
    IS(VC_LOAD_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR);
    IS(VC_STORE_STORE, VK_ATTACHMENT_STORE_OP_STORE);
    IS(VC_RESOLVE_AVERAGE, VK_RESOLVE_MODE_AVERAGE_BIT);
    IS(VC_QUERY_OCCLUSION, VK_QUERY_TYPE_OCCLUSION);
    IS(VC_QUERY_RESULT_64, VK_QUERY_RESULT_64_BIT);
    IS(VC_QUERY_RESULT_WAIT, VK_QUERY_RESULT_WAIT_BIT);
    IS(VC_DYNAMIC_VIEWPORT, VK_DYNAMIC_STATE_VIEWPORT);
    IS(VC_DYNAMIC_SCISSOR, VK_DYNAMIC_STATE_SCISSOR);
    IS(VC_DYNAMIC_BLEND, VK_DYNAMIC_STATE_BLEND_CONSTANTS);
    IS(VC_DYNAMIC_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_REFERENCE);
    IS(VC_FORMAT_SAMPLED, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    IS(VC_FORMAT_VERTEX, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    IS(VC_FORMAT_DEPTH, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    IS(VC_POOL_EXHAUSTED, VK_ERROR_OUT_OF_POOL_MEMORY);
    IS(VC_POOL_FRAGMENTED, VK_ERROR_FRAGMENTED_POOL);
}

/**
 * The features that are switched on by number are the ones meant.
 * @return (void)
 */
static void test_switches(void) {
    SIZE(VcFeatures12, VkPhysicalDeviceVulkan12Features);
    SIZE(VcFeatures13, VkPhysicalDeviceVulkan13Features);
    SWITCH(VkPhysicalDeviceVulkan12Features, samplerMirrorClampToEdge, VC_12_SCALAR_BLOCK_LAYOUT,
           scalarBlockLayout);
    SWITCH(VkPhysicalDeviceVulkan13Features, robustImageAccess, VC_13_ROBUST_IMAGE_ACCESS,
           robustImageAccess);
    SWITCH(VkPhysicalDeviceVulkan13Features, robustImageAccess, VC_13_DEMOTE,
           shaderDemoteToHelperInvocation);
    SWITCH(VkPhysicalDeviceVulkan13Features, robustImageAccess, VC_13_DYNAMIC_RENDERING,
           dynamicRendering);
    SWITCH(VkPhysicalDeviceVulkan13Features, robustImageAccess, VC_13_ZERO_WORKGROUP,
           shaderZeroInitializeWorkgroupMemory);
}

/**
 * Compare what this browser declares of Vulkan with the headers of the system.
 * @return (int)
 */
int main(void) {
    test_layout_0();
    test_layout_1();
    test_layout_2();
    test_layout_3();
    test_layout_4();
    test_layout_5();
    test_layout_6();
    test_layout_7();
    test_layout_8();
    test_types();
    test_values();
    test_switches();
    TEST_DONE();
}
#else
/**
 * Without the headers of Vulkan there is nothing to compare with.
 * @return (int)
 */
int main(void) { TEST_DONE(); }
#endif
