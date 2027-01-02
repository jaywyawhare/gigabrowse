#ifndef GPU_VK_H
#define GPU_VK_H
#include "budget.h"
#include "gpu_work.h"
#include "internal.h"
#include "wgsl.h"

typedef struct VcInstance_* VcInstance;
typedef struct VcPhysicalDevice_* VcPhysicalDevice;
typedef struct VcDevice_* VcDevice;
typedef struct VcQueue_* VcQueue;
typedef struct VcCommandBuffer_* VcCommandBuffer;
typedef u64 VcHandle;
typedef u32 VcBool32, VcFlags;
typedef i32 VcResult;

enum {
    VC_API_1_3                   = 1u << 22 | 3u << 12,
    VC_DEVICE_INTEGRATED         = 1,
    VC_DEVICE_CPU                = 4,
    VC_QUEUE_GRAPHICS            = 1,
    VC_QUEUE_COMPUTE             = 2,
    VC_MEMORY_DEVICE             = 1,
    VC_MEMORY_VISIBLE            = 2,
    VC_MEMORY_COHERENT           = 4,
    VC_NOT_READY                 = 1,
    VC_TIMEOUT                   = 2,
    VC_LAYOUT_UNDEFINED          = 0,
    VC_LAYOUT_GENERAL            = 1,
    VC_STAGE_ALL                 = 0x10000,
    VC_STAGE_HOST                = 0x4000,
    VC_ACCESS_HOST_READ          = 0x2000,
    VC_ACCESS_MEMORY             = 0x8000 | 0x10000,
    VC_BUFFER_USAGE              = 0x1 | 0x2 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100,
    VC_IMAGE_TRANSFER_SRC        = 0x1,
    VC_IMAGE_TRANSFER_DST        = 0x2,
    VC_IMAGE_SAMPLED             = 0x4,
    VC_IMAGE_STORAGE             = 0x8,
    VC_IMAGE_COLOR               = 0x10,
    VC_IMAGE_DEPTH               = 0x20,
    VC_IMAGE_MUTABLE_FORMAT      = 0x8,
    VC_IMAGE_CUBE_COMPATIBLE     = 0x10,
    VC_IMAGE_ARRAY_COMPATIBLE    = 0x20,
    VC_ASPECT_COLOR              = 1,
    VC_ASPECT_DEPTH              = 2,
    VC_ASPECT_STENCIL            = 4,
    VC_DESCRIPTOR_SAMPLER        = 0,
    VC_DESCRIPTOR_SAMPLED_IMAGE  = 2,
    VC_DESCRIPTOR_STORAGE_IMAGE  = 3,
    VC_DESCRIPTOR_UNIFORM_BUFFER = 6,
    VC_DESCRIPTOR_STORAGE_BUFFER = 7,
    VC_SHADER_VERTEX             = 1,
    VC_SHADER_FRAGMENT           = 0x10,
    VC_SHADER_COMPUTE            = 0x20,
    VC_BIND_GRAPHICS             = 0,
    VC_BIND_COMPUTE              = 1,
    VC_LOAD_LOAD                 = 0,
    VC_LOAD_CLEAR                = 1,
    VC_STORE_STORE               = 0,
    VC_RESOLVE_AVERAGE           = 2,
    VC_QUERY_OCCLUSION           = 0,
    VC_QUERY_RESULT_64           = 1,
    VC_QUERY_RESULT_WAIT         = 2,
    VC_DYNAMIC_VIEWPORT          = 0,
    VC_DYNAMIC_SCISSOR           = 1,
    VC_DYNAMIC_BLEND             = 4,
    VC_DYNAMIC_STENCIL_REFERENCE = 8,
    VC_FORMAT_SAMPLED            = 0x1,
    VC_FORMAT_STORAGE            = 0x2,
    VC_FORMAT_COLOR              = 0x80,
    VC_FORMAT_BLEND              = 0x100,
    VC_FORMAT_BLIT_SRC           = 0x400,
    VC_FORMAT_BLIT_DST           = 0x800,
    VC_FORMAT_VERTEX             = 0x40,
    VC_FORMAT_DEPTH              = 0x200,
    VC_POOL_EXHAUSTED            = -1000069000,
    VC_POOL_FRAGMENTED           = -12
};

enum {
    VC_S_APPLICATION_INFO     = 0,
    VC_S_INSTANCE             = 1,
    VC_S_QUEUE                = 2,
    VC_S_DEVICE               = 3,
    VC_S_SUBMIT               = 4,
    VC_S_ALLOCATE             = 5,
    VC_S_FENCE                = 8,
    VC_S_QUERY_POOL           = 11,
    VC_S_BUFFER               = 12,
    VC_S_IMAGE                = 14,
    VC_S_IMAGE_VIEW           = 15,
    VC_S_SHADER_MODULE        = 16,
    VC_S_SHADER_STAGE         = 18,
    VC_S_VERTEX_INPUT         = 19,
    VC_S_INPUT_ASSEMBLY       = 20,
    VC_S_VIEWPORT_STATE       = 22,
    VC_S_RASTERIZATION        = 23,
    VC_S_MULTISAMPLE          = 24,
    VC_S_DEPTH_STENCIL        = 25,
    VC_S_COLOR_BLEND          = 26,
    VC_S_DYNAMIC_STATE        = 27,
    VC_S_GRAPHICS_PIPELINE    = 28,
    VC_S_COMPUTE_PIPELINE     = 29,
    VC_S_PIPELINE_LAYOUT      = 30,
    VC_S_SAMPLER              = 31,
    VC_S_SET_LAYOUT           = 32,
    VC_S_DESCRIPTOR_POOL      = 33,
    VC_S_SET_ALLOCATE         = 34,
    VC_S_WRITE_SET            = 35,
    VC_S_COMMAND_POOL         = 39,
    VC_S_COMMAND_ALLOCATE     = 40,
    VC_S_COMMAND_BEGIN        = 42,
    VC_S_IMAGE_BARRIER        = 45,
    VC_S_MEMORY_BARRIER       = 46,
    VC_S_FEATURES_2           = 1000059000,
    VC_S_FEATURES_1_2         = 51,
    VC_S_FEATURES_1_3         = 53,
    VC_S_VIEW_USAGE           = 1000117002,
    VC_S_RENDERING            = 1000044000,
    VC_S_RENDERING_ATTACHMENT = 1000044001,
    VC_S_PIPELINE_RENDERING   = 1000044002
};

typedef struct VcApplicationInfo {
    u32 sType;
    const void* pNext;
    const char* pApplicationName;
    u32 applicationVersion;
    const char* pEngineName;
    u32 engineVersion;
    u32 apiVersion;
} VcApplicationInfo;

typedef struct VcInstanceCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    const VcApplicationInfo* pApplicationInfo;
    u32 enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    u32 enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
} VcInstanceCreateInfo;

typedef struct VcPhysicalDeviceLimits {
    u32 maxImageDimension1D, maxImageDimension2D, maxImageDimension3D, maxImageDimensionCube,
        maxImageArrayLayers, maxTexelBufferElements, maxUniformBufferRange, maxStorageBufferRange,
        maxPushConstantsSize, maxMemoryAllocationCount, maxSamplerAllocationCount;
    u64 bufferImageGranularity, sparseAddressSpaceSize;
    u32 maxBoundDescriptorSets, maxPerStageDescriptorSamplers, maxPerStageDescriptorUniformBuffers,
        maxPerStageDescriptorStorageBuffers, maxPerStageDescriptorSampledImages,
        maxPerStageDescriptorStorageImages, maxPerStageDescriptorInputAttachments,
        maxPerStageResources, maxDescriptorSetSamplers, maxDescriptorSetUniformBuffers,
        maxDescriptorSetUniformBuffersDynamic, maxDescriptorSetStorageBuffers,
        maxDescriptorSetStorageBuffersDynamic, maxDescriptorSetSampledImages,
        maxDescriptorSetStorageImages, maxDescriptorSetInputAttachments, maxVertexInputAttributes,
        maxVertexInputBindings, maxVertexInputAttributeOffset, maxVertexInputBindingStride,
        maxVertexOutputComponents, maxTessellationGenerationLevel, maxTessellationPatchSize,
        maxTessellationControlPerVertexInputComponents,
        maxTessellationControlPerVertexOutputComponents,
        maxTessellationControlPerPatchOutputComponents, maxTessellationControlTotalOutputComponents,
        maxTessellationEvaluationInputComponents, maxTessellationEvaluationOutputComponents,
        maxGeometryShaderInvocations, maxGeometryInputComponents, maxGeometryOutputComponents,
        maxGeometryOutputVertices, maxGeometryTotalOutputComponents, maxFragmentInputComponents,
        maxFragmentOutputAttachments, maxFragmentDualSrcAttachments,
        maxFragmentCombinedOutputResources, maxComputeSharedMemorySize, maxComputeWorkGroupCount[3],
        maxComputeWorkGroupInvocations, maxComputeWorkGroupSize[3], subPixelPrecisionBits,
        subTexelPrecisionBits, mipmapPrecisionBits, maxDrawIndexedIndexValue, maxDrawIndirectCount;
    f32 maxSamplerLodBias, maxSamplerAnisotropy;
    u32 maxViewports, maxViewportDimensions[2];
    f32 viewportBoundsRange[2];
    u32 viewportSubPixelBits;
    size_t minMemoryMapAlignment;
    u64 minTexelBufferOffsetAlignment, minUniformBufferOffsetAlignment,
        minStorageBufferOffsetAlignment;
    i32 minTexelOffset;
    u32 maxTexelOffset;
    i32 minTexelGatherOffset;
    u32 maxTexelGatherOffset;
    f32 minInterpolationOffset, maxInterpolationOffset;
    u32 subPixelInterpolationOffsetBits, maxFramebufferWidth, maxFramebufferHeight,
        maxFramebufferLayers;
    VcFlags framebufferColorSampleCounts, framebufferDepthSampleCounts,
        framebufferStencilSampleCounts, framebufferNoAttachmentsSampleCounts;
    u32 maxColorAttachments;
    VcFlags sampledImageColorSampleCounts, sampledImageIntegerSampleCounts,
        sampledImageDepthSampleCounts, sampledImageStencilSampleCounts, storageImageSampleCounts;
    u32 maxSampleMaskWords;
    VcBool32 timestampComputeAndGraphics;
    f32 timestampPeriod;
    u32 maxClipDistances, maxCullDistances, maxCombinedClipAndCullDistances,
        discreteQueuePriorities;
    f32 pointSizeRange[2], lineWidthRange[2], pointSizeGranularity, lineWidthGranularity;
    VcBool32 strictLines, standardSampleLocations;
    u64 optimalBufferCopyOffsetAlignment, optimalBufferCopyRowPitchAlignment, nonCoherentAtomSize;
} VcPhysicalDeviceLimits;

typedef struct VcPhysicalDeviceProperties {
    u32 apiVersion, driverVersion, vendorID, deviceID, deviceType;
    char deviceName[256];
    u8 pipelineCacheUUID[16];
    VcPhysicalDeviceLimits limits;
    VcBool32 sparseProperties[5];
} VcPhysicalDeviceProperties;

typedef struct VcPhysicalDeviceFeatures {
    VcBool32 robustBufferAccess, fullDrawIndexUint32, imageCubeArray, independentBlend,
        geometryShader, tessellationShader, sampleRateShading, dualSrcBlend, logicOp,
        multiDrawIndirect, drawIndirectFirstInstance, depthClamp, depthBiasClamp, fillModeNonSolid,
        depthBounds, wideLines, largePoints, alphaToOne, multiViewport, samplerAnisotropy,
        textureCompressionETC2, textureCompressionASTC_LDR, textureCompressionBC,
        occlusionQueryPrecise, pipelineStatisticsQuery, vertexPipelineStoresAndAtomics,
        fragmentStoresAndAtomics, shaderTessellationAndGeometryPointSize, shaderImageGatherExtended,
        shaderStorageImageExtendedFormats, shaderStorageImageMultisample,
        shaderStorageImageReadWithoutFormat, shaderStorageImageWriteWithoutFormat,
        shaderUniformBufferArrayDynamicIndexing, shaderSampledImageArrayDynamicIndexing,
        shaderStorageBufferArrayDynamicIndexing, shaderStorageImageArrayDynamicIndexing,
        shaderClipDistance, shaderCullDistance, shaderFloat64, shaderInt64, shaderInt16,
        shaderResourceResidency, shaderResourceMinLod, sparseBinding, sparseResidencyBuffer,
        sparseResidencyImage2D, sparseResidencyImage3D, sparseResidency2Samples,
        sparseResidency4Samples, sparseResidency8Samples, sparseResidency16Samples,
        sparseResidencyAliased, variableMultisampleRate, inheritedQueries;
} VcPhysicalDeviceFeatures;

typedef struct VcImageFormatProperties {
    u32 maxExtent[3], maxMipLevels, maxArrayLayers;
    VcFlags sampleCounts;
    u64 maxResourceSize;
} VcImageFormatProperties;

typedef struct VcFormatProperties {
    VcFlags linearTilingFeatures, optimalTilingFeatures, bufferFeatures;
} VcFormatProperties;

typedef struct VcFeatures2 {
    u32 sType;
    void* pNext;
    VcPhysicalDeviceFeatures features;
} VcFeatures2;

enum {
    VC_12_SCALAR_BLOCK_LAYOUT = 31,
    VC_12_FEATURES            = 47,
    VC_13_ROBUST_IMAGE_ACCESS = 0,
    VC_13_DEMOTE              = 5,
    VC_13_DYNAMIC_RENDERING   = 12,
    VC_13_ZERO_WORKGROUP      = 11,
    VC_13_FEATURES            = 15
};

typedef struct VcFeatures12 {
    u32 sType;
    void* pNext;
    VcBool32 on[VC_12_FEATURES];
} VcFeatures12;

typedef struct VcFeatures13 {
    u32 sType;
    void* pNext;
    VcBool32 on[VC_13_FEATURES];
} VcFeatures13;

typedef struct VcQueueFamilyProperties {
    VcFlags queueFlags;
    u32 queueCount, timestampValidBits, minImageTransferGranularity[3];
} VcQueueFamilyProperties;

typedef struct VcMemoryProperties {
    u32 memoryTypeCount;

    struct {
        VcFlags propertyFlags;
        u32 heapIndex;
    } memoryTypes[32];

    u32 memoryHeapCount;

    struct {
        u64 size;
        VcFlags flags;
    } memoryHeaps[16];
} VcMemoryProperties;

typedef struct VcDeviceQueueCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 queueFamilyIndex, queueCount;
    const f32* pQueuePriorities;
} VcDeviceQueueCreateInfo;

typedef struct VcDeviceCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 queueCreateInfoCount;
    const VcDeviceQueueCreateInfo* pQueueCreateInfos;
    u32 enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    u32 enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
    const VcPhysicalDeviceFeatures* pEnabledFeatures;
} VcDeviceCreateInfo;

typedef struct VcMemoryRequirements {
    u64 size, alignment;
    u32 memoryTypeBits;
} VcMemoryRequirements;

typedef struct VcMemoryAllocateInfo {
    u32 sType;
    const void* pNext;
    u64 allocationSize;
    u32 memoryTypeIndex;
} VcMemoryAllocateInfo;

typedef struct VcBufferCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u64 size;
    VcFlags usage;
    u32 sharingMode, queueFamilyIndexCount;
    const u32* pQueueFamilyIndices;
} VcBufferCreateInfo;

typedef struct VcExtent3D {
    u32 width, height, depth;
} VcExtent3D;

typedef struct VcOffset3D {
    i32 x, y, z;
} VcOffset3D;

typedef struct VcImageCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 imageType, format;
    VcExtent3D extent;
    u32 mipLevels, arrayLayers, samples, tiling;
    VcFlags usage;
    u32 sharingMode, queueFamilyIndexCount;
    const u32* pQueueFamilyIndices;
    u32 initialLayout;
} VcImageCreateInfo;

typedef struct VcSubresourceRange {
    VcFlags aspectMask;
    u32 baseMipLevel, levelCount, baseArrayLayer, layerCount;
} VcSubresourceRange;

typedef struct VcSubresourceLayers {
    VcFlags aspectMask;
    u32 mipLevel, baseArrayLayer, layerCount;
} VcSubresourceLayers;

typedef struct VcImageViewUsageCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags usage;
} VcImageViewUsageCreateInfo;

typedef struct VcImageViewCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcHandle image;
    u32 viewType, format;
    u32 components[4];
    VcSubresourceRange subresourceRange;
} VcImageViewCreateInfo;

typedef struct VcSamplerCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 magFilter, minFilter, mipmapMode, addressModeU, addressModeV, addressModeW;
    f32 mipLodBias;
    VcBool32 anisotropyEnable;
    f32 maxAnisotropy;
    VcBool32 compareEnable;
    u32 compareOp;
    f32 minLod, maxLod;
    u32 borderColor;
    VcBool32 unnormalizedCoordinates;
} VcSamplerCreateInfo;

typedef struct VcShaderModuleCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    size_t codeSize;
    const u32* pCode;
} VcShaderModuleCreateInfo;

typedef struct VcDescriptorSetLayoutBinding {
    u32 binding, descriptorType, descriptorCount;
    VcFlags stageFlags;
    const VcHandle* pImmutableSamplers;
} VcDescriptorSetLayoutBinding;

typedef struct VcDescriptorSetLayoutCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 bindingCount;
    const VcDescriptorSetLayoutBinding* pBindings;
} VcDescriptorSetLayoutCreateInfo;

typedef struct VcPushConstantRange {
    VcFlags stageFlags;
    u32 offset, size;
} VcPushConstantRange;

typedef struct VcPipelineLayoutCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 setLayoutCount;
    const VcHandle* pSetLayouts;
    u32 pushConstantRangeCount;
    const VcPushConstantRange* pPushConstantRanges;
} VcPipelineLayoutCreateInfo;

typedef struct VcShaderStageCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 stage;
    VcHandle module;
    const char* pName;
    const void* pSpecializationInfo;
} VcShaderStageCreateInfo;

typedef struct VcVertexBinding {
    u32 binding, stride, inputRate;
} VcVertexBinding;

typedef struct VcVertexAttribute {
    u32 location, binding, format, offset;
} VcVertexAttribute;

typedef struct VcVertexInputState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 vertexBindingDescriptionCount;
    const VcVertexBinding* pVertexBindingDescriptions;
    u32 vertexAttributeDescriptionCount;
    const VcVertexAttribute* pVertexAttributeDescriptions;
} VcVertexInputState;

typedef struct VcInputAssemblyState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 topology;
    VcBool32 primitiveRestartEnable;
} VcInputAssemblyState;

typedef struct VcViewportState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 viewportCount;
    const void* pViewports;
    u32 scissorCount;
    const void* pScissors;
} VcViewportState;

typedef struct VcRasterizationState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcBool32 depthClampEnable, rasterizerDiscardEnable;
    u32 polygonMode;
    VcFlags cullMode;
    u32 frontFace;
    VcBool32 depthBiasEnable;
    f32 depthBiasConstantFactor, depthBiasClamp, depthBiasSlopeFactor, lineWidth;
} VcRasterizationState;

typedef struct VcMultisampleState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 rasterizationSamples;
    VcBool32 sampleShadingEnable;
    f32 minSampleShading;
    const u32* pSampleMask;
    VcBool32 alphaToCoverageEnable, alphaToOneEnable;
} VcMultisampleState;

typedef struct VcStencilOpState {
    u32 failOp, passOp, depthFailOp, compareOp, compareMask, writeMask, reference;
} VcStencilOpState;

typedef struct VcDepthStencilState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcBool32 depthTestEnable, depthWriteEnable;
    u32 depthCompareOp;
    VcBool32 depthBoundsTestEnable, stencilTestEnable;
    VcStencilOpState front, back;
    f32 minDepthBounds, maxDepthBounds;
} VcDepthStencilState;

typedef struct VcBlendAttachment {
    VcBool32 blendEnable;
    u32 srcColorBlendFactor, dstColorBlendFactor, colorBlendOp, srcAlphaBlendFactor,
        dstAlphaBlendFactor, alphaBlendOp;
    VcFlags colorWriteMask;
} VcBlendAttachment;

typedef struct VcColorBlendState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcBool32 logicOpEnable;
    u32 logicOp, attachmentCount;
    const VcBlendAttachment* pAttachments;
    f32 blendConstants[4];
} VcColorBlendState;

typedef struct VcDynamicState {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 dynamicStateCount;
    const u32* pDynamicStates;
} VcDynamicState;

typedef struct VcPipelineRenderingCreateInfo {
    u32 sType;
    const void* pNext;
    u32 viewMask, colorAttachmentCount;
    const u32* pColorAttachmentFormats;
    u32 depthAttachmentFormat, stencilAttachmentFormat;
} VcPipelineRenderingCreateInfo;

typedef struct VcGraphicsPipelineCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 stageCount;
    const VcShaderStageCreateInfo* pStages;
    const VcVertexInputState* pVertexInputState;
    const VcInputAssemblyState* pInputAssemblyState;
    const void* pTessellationState;
    const VcViewportState* pViewportState;
    const VcRasterizationState* pRasterizationState;
    const VcMultisampleState* pMultisampleState;
    const VcDepthStencilState* pDepthStencilState;
    const VcColorBlendState* pColorBlendState;
    const VcDynamicState* pDynamicState;
    VcHandle layout, renderPass;
    u32 subpass;
    VcHandle basePipelineHandle;
    i32 basePipelineIndex;
} VcGraphicsPipelineCreateInfo;

typedef struct VcComputePipelineCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcShaderStageCreateInfo stage;
    VcHandle layout, basePipelineHandle;
    i32 basePipelineIndex;
} VcComputePipelineCreateInfo;

typedef struct VcDescriptorPoolSize {
    u32 type, descriptorCount;
} VcDescriptorPoolSize;

typedef struct VcDescriptorPoolCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 maxSets, poolSizeCount;
    const VcDescriptorPoolSize* pPoolSizes;
} VcDescriptorPoolCreateInfo;

typedef struct VcDescriptorSetAllocateInfo {
    u32 sType;
    const void* pNext;
    VcHandle descriptorPool;
    u32 descriptorSetCount;
    const VcHandle* pSetLayouts;
} VcDescriptorSetAllocateInfo;

typedef struct VcDescriptorImageInfo {
    VcHandle sampler, imageView;
    u32 imageLayout;
} VcDescriptorImageInfo;

typedef struct VcDescriptorBufferInfo {
    VcHandle buffer;
    u64 offset, range;
} VcDescriptorBufferInfo;

typedef struct VcWriteDescriptorSet {
    u32 sType;
    const void* pNext;
    VcHandle dstSet;
    u32 dstBinding, dstArrayElement, descriptorCount, descriptorType;
    const VcDescriptorImageInfo* pImageInfo;
    const VcDescriptorBufferInfo* pBufferInfo;
    const VcHandle* pTexelBufferView;
} VcWriteDescriptorSet;

typedef struct VcCommandPoolCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 queueFamilyIndex;
} VcCommandPoolCreateInfo;

typedef struct VcCommandBufferAllocateInfo {
    u32 sType;
    const void* pNext;
    VcHandle commandPool;
    u32 level, commandBufferCount;
} VcCommandBufferAllocateInfo;

typedef struct VcCommandBufferBeginInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    const void* pInheritanceInfo;
} VcCommandBufferBeginInfo;

typedef struct VcFenceCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
} VcFenceCreateInfo;

typedef struct VcSubmitInfo {
    u32 sType;
    const void* pNext;
    u32 waitSemaphoreCount;
    const VcHandle* pWaitSemaphores;
    const VcFlags* pWaitDstStageMask;
    u32 commandBufferCount;
    const VcCommandBuffer* pCommandBuffers;
    u32 signalSemaphoreCount;
    const VcHandle* pSignalSemaphores;
} VcSubmitInfo;

typedef struct VcMemoryBarrier {
    u32 sType;
    const void* pNext;
    VcFlags srcAccessMask, dstAccessMask;
} VcMemoryBarrier;

typedef struct VcBufferCopy {
    u64 srcOffset, dstOffset, size;
} VcBufferCopy;

typedef struct VcBufferImageCopy {
    u64 bufferOffset;
    u32 bufferRowLength, bufferImageHeight;
    VcSubresourceLayers imageSubresource;
    VcOffset3D imageOffset;
    VcExtent3D imageExtent;
} VcBufferImageCopy;

typedef struct VcImageCopy {
    VcSubresourceLayers srcSubresource;
    VcOffset3D srcOffset;
    VcSubresourceLayers dstSubresource;
    VcOffset3D dstOffset;
    VcExtent3D extent;
} VcImageCopy;

typedef struct VcImageBlit {
    VcSubresourceLayers srcSubresource;
    VcOffset3D srcOffsets[2];
    VcSubresourceLayers dstSubresource;
    VcOffset3D dstOffsets[2];
} VcImageBlit;

typedef struct VcImageMemoryBarrier {
    u32 sType;
    const void* pNext;
    VcFlags srcAccessMask, dstAccessMask;
    u32 oldLayout, newLayout, srcQueueFamilyIndex, dstQueueFamilyIndex;
    VcHandle image;
    VcSubresourceRange subresourceRange;
} VcImageMemoryBarrier;

typedef union VcClearValue {
    f32 float32[4];
    i32 int32[4];
    u32 uint32[4];

    struct {
        f32 depth;
        u32 stencil;
    } depthStencil;
} VcClearValue;

typedef struct VcViewport {
    f32 x, y, width, height, minDepth, maxDepth;
} VcViewport;

typedef struct VcRect2D {
    struct {
        i32 x, y;
    } offset;

    struct {
        u32 width, height;
    } extent;
} VcRect2D;

typedef struct VcRenderingAttachmentInfo {
    u32 sType;
    const void* pNext;
    VcHandle imageView;
    u32 imageLayout, resolveMode;
    VcHandle resolveImageView;
    u32 resolveImageLayout, loadOp, storeOp;
    VcClearValue clearValue;
} VcRenderingAttachmentInfo;

typedef struct VcRenderingInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    VcRect2D renderArea;
    u32 layerCount, viewMask, colorAttachmentCount;
    const VcRenderingAttachmentInfo* pColorAttachments;
    const VcRenderingAttachmentInfo *pDepthAttachment, *pStencilAttachment;
} VcRenderingInfo;

typedef struct VcQueryPoolCreateInfo {
    u32 sType;
    const void* pNext;
    VcFlags flags;
    u32 queryType, queryCount;
    VcFlags pipelineStatistics;
} VcQueryPoolCreateInfo;

#define VC_CALLS(F)                                                                                \
    F(void, GetPhysicalDeviceFormatProperties, (VcPhysicalDevice, u32, VcFormatProperties*))       \
    F(VcResult, GetPhysicalDeviceImageFormatProperties,                                            \
      (VcPhysicalDevice, u32, u32, u32, VcFlags, VcFlags, VcImageFormatProperties*))               \
    F(void, GetPhysicalDeviceProperties, (VcPhysicalDevice, VcPhysicalDeviceProperties*))          \
    F(void, GetPhysicalDeviceFeatures2, (VcPhysicalDevice, VcFeatures2*))                          \
    F(void, GetPhysicalDeviceQueueFamilyProperties,                                                \
      (VcPhysicalDevice, u32*, VcQueueFamilyProperties*))                                          \
    F(void, GetPhysicalDeviceMemoryProperties, (VcPhysicalDevice, VcMemoryProperties*))            \
    F(VcResult, EnumeratePhysicalDevices, (VcInstance, u32*, VcPhysicalDevice*))                   \
    F(VcResult, CreateDevice,                                                                      \
      (VcPhysicalDevice, const VcDeviceCreateInfo*, const void*, VcDevice*))                       \
    F(void, GetDeviceQueue, (VcDevice, u32, u32, VcQueue*))                                        \
    F(VcResult, AllocateMemory, (VcDevice, const VcMemoryAllocateInfo*, const void*, VcHandle*))   \
    F(void, FreeMemory, (VcDevice, VcHandle, const void*))                                         \
    F(VcResult, MapMemory, (VcDevice, VcHandle, u64, u64, VcFlags, void**))                        \
    F(VcResult, CreateBuffer, (VcDevice, const VcBufferCreateInfo*, const void*, VcHandle*))       \
    F(void, DestroyBuffer, (VcDevice, VcHandle, const void*))                                      \
    F(void, GetBufferMemoryRequirements, (VcDevice, VcHandle, VcMemoryRequirements*))              \
    F(VcResult, BindBufferMemory, (VcDevice, VcHandle, VcHandle, u64))                             \
    F(VcResult, CreateImage, (VcDevice, const VcImageCreateInfo*, const void*, VcHandle*))         \
    F(void, DestroyImage, (VcDevice, VcHandle, const void*))                                       \
    F(void, GetImageMemoryRequirements, (VcDevice, VcHandle, VcMemoryRequirements*))               \
    F(VcResult, BindImageMemory, (VcDevice, VcHandle, VcHandle, u64))                              \
    F(VcResult, CreateImageView, (VcDevice, const VcImageViewCreateInfo*, const void*, VcHandle*)) \
    F(void, DestroyImageView, (VcDevice, VcHandle, const void*))                                   \
    F(VcResult, CreateSampler, (VcDevice, const VcSamplerCreateInfo*, const void*, VcHandle*))     \
    F(void, DestroySampler, (VcDevice, VcHandle, const void*))                                     \
    F(VcResult, CreateShaderModule,                                                                \
      (VcDevice, const VcShaderModuleCreateInfo*, const void*, VcHandle*))                         \
    F(void, DestroyShaderModule, (VcDevice, VcHandle, const void*))                                \
    F(VcResult, CreateDescriptorSetLayout,                                                         \
      (VcDevice, const VcDescriptorSetLayoutCreateInfo*, const void*, VcHandle*))                  \
    F(void, DestroyDescriptorSetLayout, (VcDevice, VcHandle, const void*))                         \
    F(VcResult, CreatePipelineLayout,                                                              \
      (VcDevice, const VcPipelineLayoutCreateInfo*, const void*, VcHandle*))                       \
    F(void, DestroyPipelineLayout, (VcDevice, VcHandle, const void*))                              \
    F(VcResult, CreateGraphicsPipelines,                                                           \
      (VcDevice, VcHandle, u32, const VcGraphicsPipelineCreateInfo*, const void*, VcHandle*))      \
    F(VcResult, CreateComputePipelines,                                                            \
      (VcDevice, VcHandle, u32, const VcComputePipelineCreateInfo*, const void*, VcHandle*))       \
    F(void, DestroyPipeline, (VcDevice, VcHandle, const void*))                                    \
    F(VcResult, CreateDescriptorPool,                                                              \
      (VcDevice, const VcDescriptorPoolCreateInfo*, const void*, VcHandle*))                       \
    F(VcResult, ResetDescriptorPool, (VcDevice, VcHandle, VcFlags))                                \
    F(VcResult, AllocateDescriptorSets, (VcDevice, const VcDescriptorSetAllocateInfo*, VcHandle*)) \
    F(void, UpdateDescriptorSets, (VcDevice, u32, const VcWriteDescriptorSet*, u32, const void*))  \
    F(VcResult, CreateCommandPool,                                                                 \
      (VcDevice, const VcCommandPoolCreateInfo*, const void*, VcHandle*))                          \
    F(VcResult, AllocateCommandBuffers,                                                            \
      (VcDevice, const VcCommandBufferAllocateInfo*, VcCommandBuffer*))                            \
    F(VcResult, BeginCommandBuffer, (VcCommandBuffer, const VcCommandBufferBeginInfo*))            \
    F(VcResult, EndCommandBuffer, (VcCommandBuffer))                                               \
    F(VcResult, CreateFence, (VcDevice, const VcFenceCreateInfo*, const void*, VcHandle*))         \
    F(VcResult, ResetFences, (VcDevice, u32, const VcHandle*))                                     \
    F(VcResult, WaitForFences, (VcDevice, u32, const VcHandle*, VcBool32, u64))                    \
    F(VcResult, QueueSubmit, (VcQueue, u32, const VcSubmitInfo*, VcHandle))                        \
    F(VcResult, CreateQueryPool, (VcDevice, const VcQueryPoolCreateInfo*, const void*, VcHandle*)) \
    F(void, DestroyQueryPool, (VcDevice, VcHandle, const void*))                                   \
    F(void, CmdPipelineBarrier,                                                                    \
      (VcCommandBuffer, VcFlags, VcFlags, VcFlags, u32, const VcMemoryBarrier*, u32, const void*,  \
       u32, const VcImageMemoryBarrier*))                                                          \
    F(void, CmdCopyBuffer, (VcCommandBuffer, VcHandle, VcHandle, u32, const VcBufferCopy*))        \
    F(void, CmdFillBuffer, (VcCommandBuffer, VcHandle, u64, u64, u32))                             \
    F(void, CmdCopyBufferToImage,                                                                  \
      (VcCommandBuffer, VcHandle, VcHandle, u32, u32, const VcBufferImageCopy*))                   \
    F(void, CmdCopyImageToBuffer,                                                                  \
      (VcCommandBuffer, VcHandle, u32, VcHandle, u32, const VcBufferImageCopy*))                   \
    F(void, CmdCopyImage,                                                                          \
      (VcCommandBuffer, VcHandle, u32, VcHandle, u32, u32, const VcImageCopy*))                    \
    F(void, CmdBlitImage,                                                                          \
      (VcCommandBuffer, VcHandle, u32, VcHandle, u32, u32, const VcImageBlit*, u32))               \
    F(void, CmdClearColorImage,                                                                    \
      (VcCommandBuffer, VcHandle, u32, const VcClearValue*, u32, const VcSubresourceRange*))       \
    F(void, CmdClearDepthStencilImage,                                                             \
      (VcCommandBuffer, VcHandle, u32, const void*, u32, const VcSubresourceRange*))               \
    F(void, CmdBeginRendering, (VcCommandBuffer, const VcRenderingInfo*))                          \
    F(void, CmdEndRendering, (VcCommandBuffer))                                                    \
    F(void, CmdBindPipeline, (VcCommandBuffer, u32, VcHandle))                                     \
    F(void, CmdBindDescriptorSets,                                                                 \
      (VcCommandBuffer, u32, VcHandle, u32, u32, const VcHandle*, u32, const u32*))                \
    F(void, CmdPushConstants, (VcCommandBuffer, VcHandle, VcFlags, u32, u32, const void*))         \
    F(void, CmdBindVertexBuffers, (VcCommandBuffer, u32, u32, const VcHandle*, const u64*))        \
    F(void, CmdBindIndexBuffer, (VcCommandBuffer, VcHandle, u64, u32))                             \
    F(void, CmdSetViewport, (VcCommandBuffer, u32, u32, const VcViewport*))                        \
    F(void, CmdSetScissor, (VcCommandBuffer, u32, u32, const VcRect2D*))                           \
    F(void, CmdSetBlendConstants, (VcCommandBuffer, const f32*))                                   \
    F(void, CmdSetStencilReference, (VcCommandBuffer, VcFlags, u32))                               \
    F(void, CmdDraw, (VcCommandBuffer, u32, u32, u32, u32))                                        \
    F(void, CmdDrawIndexed, (VcCommandBuffer, u32, u32, u32, i32, u32))                            \
    F(void, CmdDrawIndirect, (VcCommandBuffer, VcHandle, u64, u32, u32))                           \
    F(void, CmdDrawIndexedIndirect, (VcCommandBuffer, VcHandle, u64, u32, u32))                    \
    F(void, CmdDispatch, (VcCommandBuffer, u32, u32, u32))                                         \
    F(void, CmdDispatchIndirect, (VcCommandBuffer, VcHandle, u64))                                 \
    F(void, CmdResetQueryPool, (VcCommandBuffer, VcHandle, u32, u32))                              \
    F(void, CmdBeginQuery, (VcCommandBuffer, VcHandle, u32, VcFlags))                              \
    F(void, CmdEndQuery, (VcCommandBuffer, VcHandle, u32))                                         \
    F(void, CmdCopyQueryPoolResults,                                                               \
      (VcCommandBuffer, VcHandle, u32, u32, VcHandle, u64, u64, VcFlags))

#define VC_MEMBER(gives, name, takes) gives(*name) takes;

typedef struct Vc {
    VC_CALLS(VC_MEMBER)
} Vc;

extern Vc vc;

bool vk_load(void);
#endif
