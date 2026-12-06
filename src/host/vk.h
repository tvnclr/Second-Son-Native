// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include "base/types.h"

// The Vulkan functions this program calls, found at run time in the vulkan-1.dll that comes with
// the graphics driver (no import library, no SDK needed to run). A function is added to one of
// the three lists below when code starts to use it.
//
//   global    callable before an instance exists
//   instance  need the instance (looked up with vkGetInstanceProcAddr)
//   device    need the device (looked up with vkGetDeviceProcAddr: no dispatch through the loader)
#define SSN_VK_GLOBAL_FUNCTIONS(X)                                                                 \
    X(vkCreateInstance)                                                                            \
    X(vkEnumerateInstanceLayerProperties)                                                          \
    X(vkEnumerateInstanceExtensionProperties)                                                      \
    X(vkEnumerateInstanceVersion)

#define SSN_VK_INSTANCE_FUNCTIONS(X)                                                               \
    X(vkDestroyInstance)                                                                           \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceMemoryProperties2)                                                        \
    X(vkGetPhysicalDeviceFormatProperties)                                                         \
    X(vkGetPhysicalDeviceFormatProperties2)                                                        \
    X(vkGetPhysicalDeviceProperties2)                                                              \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkEnumerateDeviceExtensionProperties)                                                        \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)                                                   \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                        \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                                   \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                        \
    X(vkCreateWin32SurfaceKHR)                                                                     \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceProcAddr)

#define SSN_VK_DEVICE_FUNCTIONS(X)                                                                 \
    X(vkGetDeviceQueue)                                                                            \
    X(vkDeviceWaitIdle)                                                                            \
    X(vkCreateSwapchainKHR)                                                                        \
    X(vkGetSwapchainImagesKHR)                                                                     \
    X(vkAcquireNextImageKHR)                                                                       \
    X(vkQueuePresentKHR)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkDestroyImageView)                                                                          \
    X(vkCreateCommandPool)                                                                         \
    X(vkDestroyCommandPool)                                                                        \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkResetCommandBuffer)                                                                        \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateSemaphore)                                                                           \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkGetFenceStatus)                                                                            \
    X(vkWaitSemaphores)                                                                            \
    X(vkGetSemaphoreCounterValue)                                                                  \
    X(vkResetFences)                                                                               \
    X(vkQueueSubmit)                                                                               \
    X(vkQueueWaitIdle)                                                                             \
    X(vkQueueBindSparse)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkAllocateMemory)                                                                            \
    X(vkBindBufferMemory)                                                                          \
    X(vkMapMemory)                                                                                 \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkFreeMemory)                                                                                \
    X(vkDestroyBuffer)                                                                             \
    X(vkCreateImage)                                                                               \
    X(vkDestroyImage)                                                                              \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateShaderModule)                                                                        \
    X(vkDestroyShaderModule)                                                                       \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkDestroyDescriptorSetLayout)                                                                \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkDestroyDescriptorPool)                                                                     \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkDestroyPipelineLayout)                                                                     \
    X(vkCreatePipelineCache)                                                                       \
    X(vkGetPipelineCacheData)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkDestroyPipeline)                                                                           \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdBindIndexBuffer)                                                                        \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdDrawIndexed)                                                                            \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdSetDepthCompareOp)                                                                      \
    X(vkCmdBlitImage)                                                                              \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCreateSampler)                                                                             \
    X(vkDestroySampler)                                                                            \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdCopyImage)                                                                              \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdClearDepthStencilImage)                                                                 \
    X(vkCmdSetCullMode)                                                                            \
    X(vkCmdSetFrontFace)                                                                           \
    X(vkCmdSetDepthTestEnable)                                                                     \
    X(vkCmdSetDepthWriteEnable)                                                                    \
    X(vkCmdSetStencilTestEnable)                                                                   \
    X(vkCmdSetStencilOp)                                                                           \
    X(vkCmdSetStencilCompareMask)                                                                  \
    X(vkCmdSetStencilWriteMask)                                                                    \
    X(vkCmdSetStencilReference)                                                                    \
    X(vkCmdSetDepthBias)                                                                           \
    X(vkCmdSetDepthBiasEnable)                                                                     \
    X(vkCmdSetBlendConstants)                                                                      \
    X(vkCmdSetDepthBounds)                                                                         \
    X(vkCmdSetDepthBoundsTestEnable)                                                               \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdCopyBuffer)                                                                             \
    X(vkCmdFillBuffer)                                                                             \
    X(vkCreateQueryPool)                                                                           \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdWriteTimestamp)                                                                         \
    X(vkCmdDrawIndirect)                                                                           \
    X(vkCmdDrawIndexedIndirect)                                                                    \
    X(vkCmdDispatchIndirect)                                                                       \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkGetQueryPoolResults)

// Functions of extensions: null when the driver or the device does not have them.
#define SSN_VK_INSTANCE_OPTIONAL_FUNCTIONS(X)                                                      \
    X(vkCreateDebugUtilsMessengerEXT)

#define SSN_VK_DEVICE_OPTIONAL_FUNCTIONS(X)                                                        \
    X(vkGetMemoryHostPointerPropertiesEXT)                                                         \
    X(vkCmdBindTransformFeedbackBuffersEXT)                                                        \
    X(vkCmdBeginTransformFeedbackEXT)                                                              \
    X(vkCmdEndTransformFeedbackEXT)                                                                \
    X(vkCmdSetAttachmentFeedbackLoopEnableEXT)                                                     \
    X(vkGetPipelineExecutablePropertiesKHR)                                                        \
    X(vkGetPipelineExecutableStatisticsKHR)

namespace Vk {

#define SSN_VK_DECLARE(name) extern PFN_##name name;
SSN_VK_GLOBAL_FUNCTIONS(SSN_VK_DECLARE)
SSN_VK_INSTANCE_FUNCTIONS(SSN_VK_DECLARE)
SSN_VK_DEVICE_FUNCTIONS(SSN_VK_DECLARE)
SSN_VK_INSTANCE_OPTIONAL_FUNCTIONS(SSN_VK_DECLARE)
SSN_VK_DEVICE_OPTIONAL_FUNCTIONS(SSN_VK_DECLARE)
#undef SSN_VK_DECLARE

// Opens vulkan-1.dll and finds the global functions.
bool LoadGlobal(std::string* error);
// vkGetInstanceProcAddr itself, once LoadGlobal has run (for code that looks up functions on its own).
PFN_vkGetInstanceProcAddr GetInstanceProcAddr();
bool LoadInstance(VkInstance instance, std::string* error);
bool LoadDevice(VkDevice device, std::string* error);

// "VK_ERROR_DEVICE_LOST" for the common results, the number for the others.
const char* ResultName(VkResult result);

} // namespace Vk
