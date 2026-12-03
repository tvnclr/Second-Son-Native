// SPDX-License-Identifier: GPL-3.0-or-later
// tools\check.ps1 -Exe out\present-blit\test.exe src\tests\present_blit_test.cpp
//     src\gpu\present_blit.cpp src\gpu\spirv.cpp src\host\vk.cpp
// Set VK_LAYER_PATH to the Vulkan SDK's Bin directory and pass --validate to enable validation.

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "base/log.h"
#include "gpu/present_blit.h"

bool Log::Enabled(Level) { return true; }
void Log::Write(Level, const char*, const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}

namespace {

constexpr VkExtent2D kExtent{256, 3};
constexpr VkDeviceSize kBytes = kExtent.width * kExtent.height * 4;
constexpr VkImageSubresourceRange kRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
constexpr VkBufferImageCopy kRegion{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {},
                                     {kExtent.width, kExtent.height, 1}};

void Require(bool condition, const char* task) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", task);
        std::exit(2);
    }
}

void Check(VkResult result, const char* task) {
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "Vulkan: %s\n", Vk::ResultName(result));
        Require(false, task);
    }
}

VkDeviceMemory Allocate(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory,
                        VkMemoryRequirements needs, VkMemoryPropertyFlags flags) {
    for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
        if ((needs.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) {
            const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, needs.size, i};
            VkDeviceMemory result = VK_NULL_HANDLE;
            Check(Vk::vkAllocateMemory(device, &info, nullptr, &result), "allocate memory");
            return result;
        }
    }
    Require(false, "find memory type");
    return VK_NULL_HANDLE;
}

struct Image {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
};

Image MakeImage(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory,
                VkFormat format, VkImageUsageFlags usage) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = kRegion.imageExtent;
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    Image result{};
    Check(Vk::vkCreateImage(device, &info, nullptr, &result.image), "create image");
    VkMemoryRequirements needs{};
    Vk::vkGetImageMemoryRequirements(device, result.image, &needs);
    result.memory = Allocate(device, memory, needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    Check(Vk::vkBindImageMemory(device, result.image, result.memory, 0), "bind image");
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = result.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = kRange;
    Check(Vk::vkCreateImageView(device, &view, nullptr, &result.view), "create image view");
    return result;
}

void Move(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to,
          VkAccessFlags src, VkAccessFlags dst) {
    const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, src, dst,
                                        from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, kRange};
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool CheckRamp(VkDevice device, VkPhysicalDevice physical, u32 family) {
    VkPhysicalDeviceMemoryProperties memory{};
    Vk::vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    VkQueue queue;
    Vk::vkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool;
    Check(Vk::vkCreateCommandPool(device, &pool_info, nullptr, &pool), "create command pool");
    const VkCommandBufferAllocateInfo commands_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
                                                     pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer commands;
    Check(Vk::vkAllocateCommandBuffers(device, &commands_info, &commands), "allocate commands");
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = 2 * kBytes;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer;
    Check(Vk::vkCreateBuffer(device, &buffer_info, nullptr, &buffer), "create ramp buffer");
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(device, buffer, &needs);
    const VkDeviceMemory buffer_memory = Allocate(device, memory, needs,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Check(Vk::vkBindBufferMemory(device, buffer, buffer_memory, 0), "bind ramp buffer");
    void* data = nullptr;
    Check(Vk::vkMapMemory(device, buffer_memory, 0, VK_WHOLE_SIZE, 0, &data), "map ramp buffer");
    auto* ramp = static_cast<u8*>(data);
    for (u32 y = 0; y < kExtent.height; ++y) {
        for (u32 x = 0; x < kExtent.width; ++x) {
            const u32 i = 4 * (y * kExtent.width + x);
            ramp[i] = static_cast<u8>(x);
            ramp[i + 1] = static_cast<u8>(255 - x);
            ramp[i + 2] = static_cast<u8>(x + 73 * y);
            ramp[i + 3] = static_cast<u8>(17 * x + y);
        }
    }
    const auto source = MakeImage(device, memory, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);

    Gpu::GammaBlit blit;
    bool passed = true;
    for (VkFormat format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
        const auto output = MakeImage(device, memory, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        for (float gamma : {1.833f, 1.0f, 0.611f}) {
            const bool adjust = gamma != 1.0f;
            const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            Check(Vk::vkBeginCommandBuffer(commands, &begin), "begin ramp commands");
            Move(commands, source.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            Vk::vkCmdCopyBufferToImage(commands, buffer, source.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &kRegion);
            Move(commands, source.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 adjust ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_ACCESS_TRANSFER_WRITE_BIT, adjust ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT);
            const auto output_layout = adjust ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            const VkAccessFlags output_write = adjust ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
            Move(commands, output.image, VK_IMAGE_LAYOUT_UNDEFINED, output_layout, 0, output_write);
            if (adjust) {
                const VkPipeline pipeline = blit.Pipeline(device, format);
                Require(pipeline != VK_NULL_HANDLE, "create gamma pipeline");
                blit.SetSource(device, 0, source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                blit.Draw(commands, pipeline, 0, output.view, kExtent, gamma, 0.0f, kExtent);
            } else {
                Gpu::Blit(commands, source.image, kExtent, output.image, kExtent);
            }
            Move(commands, output.image, output_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 output_write, VK_ACCESS_TRANSFER_READ_BIT);
            auto read_region = kRegion;
            read_region.bufferOffset = kBytes;
            Vk::vkCmdCopyImageToBuffer(commands, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &read_region);
            const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
            Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                     0, 1, &host, 0, nullptr, 0, nullptr);
            Check(Vk::vkEndCommandBuffer(commands), "end ramp commands");
            const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
                                       1, &commands, 0, nullptr};
            Check(Vk::vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit ramp");
            Check(Vk::vkQueueWaitIdle(queue), "wait for ramp");
            int misses = 0, largest = 0;
            const double exponent = Gpu::kUseReciprocalGamma ? 1.0 / gamma : gamma;
            for (u32 i = 0; i < kBytes; ++i) {
                const u32 component = i % 4;
                const u32 read_component = format == VK_FORMAT_B8G8R8A8_UNORM && component < 3
                                               ? 2 - component : component;
                const int expected = component == 3 || !adjust
                                         ? ramp[i] : static_cast<int>(std::lround(255 * std::pow(ramp[i] / 255.0, exponent)));
                const int error = std::abs(ramp[kBytes + i - component + read_component] - expected);
                if (error > largest) {
                    largest = error;
                }
                misses += error > (component == 3 || !adjust ? 0 : 1);
            }
            std::printf("%s: format %d, gamma %.3f, %llu channel values, largest error %d level(s), %d outside tolerance\n",
                        misses == 0 ? "PASS" : "FAIL", format, gamma, kBytes, largest, misses);
            passed &= misses == 0;
            Check(Vk::vkResetCommandBuffer(commands, 0), "reset ramp commands");
        }
        Vk::vkDestroyImageView(device, output.view, nullptr);
        Vk::vkDestroyImage(device, output.image, nullptr);
        Vk::vkFreeMemory(device, output.memory, nullptr);
    }
    Vk::vkDestroyImageView(device, source.view, nullptr);
    Vk::vkDestroyImage(device, source.image, nullptr);
    Vk::vkFreeMemory(device, source.memory, nullptr);
    const auto unmap = reinterpret_cast<PFN_vkUnmapMemory>(Vk::vkGetDeviceProcAddr(device, "vkUnmapMemory"));
    unmap(device, buffer_memory);
    Vk::vkDestroyBuffer(device, buffer, nullptr);
    Vk::vkFreeMemory(device, buffer_memory, nullptr);
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(Vk::vkGetDeviceProcAddr(device, "vkDestroyCommandPool"));
    destroy_pool(device, pool, nullptr);
    return passed;
}

} // namespace

int main(int argc, char** argv) {
    const bool validate = argc == 2 && std::string_view(argv[1]) == "--validate";
    std::string error;
    if (!Vk::LoadGlobal(&error)) {
        Require(false, error.c_str());
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0,
                                             &app, validate ? 1u : 0u, &layer, 2, extensions};
    VkInstance instance;
    Check(Vk::vkCreateInstance(&instance_info, nullptr, &instance), "create instance");
    if (!Vk::LoadInstance(instance, &error)) {
        Require(false, error.c_str());
    }
    u32 devices = 0;
    Check(Vk::vkEnumeratePhysicalDevices(instance, &devices, nullptr), "count physical devices");
    Require(devices != 0, "find physical device");
    std::vector<VkPhysicalDevice> physical_devices(devices);
    Check(Vk::vkEnumeratePhysicalDevices(instance, &devices, physical_devices.data()), "find physical devices");
    const VkPhysicalDevice physical = physical_devices[0];
    u32 families = 0;
    Vk::vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> queues(families);
    Vk::vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, queues.data());
    u32 family = 0;
    while (family < families && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        ++family;
    }
    Require(family != families, "find graphics queue");
    constexpr float kPriority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &kPriority};
    const VkPhysicalDeviceDynamicRenderingFeatures rendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
                                                              nullptr, VK_TRUE};
    const char* swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    const VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &rendering, 0,
                                         1, &queue_info, 0, nullptr, 1, &swapchain};
    VkDevice device;
    Check(Vk::vkCreateDevice(physical, &device_info, nullptr, &device), "create device");
    if (!Vk::LoadDevice(device, &error)) {
        Require(false, error.c_str());
    }
    const bool passed = CheckRamp(device, physical, family);
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(Vk::vkGetDeviceProcAddr(device, "vkDestroyDevice"));
    destroy(device, nullptr);
    Vk::vkDestroyInstance(instance, nullptr);
    return passed ? 0 : 1;
}
