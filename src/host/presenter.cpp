// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/presenter.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "host/vk.h"
#include "host/window.h"
#include "libs/videoout.h"

namespace Host::Presenter {
namespace {

constexpr const char* kLog = "presenter";
constexpr u32 kWindowWidth = kPictureWidth;
constexpr u32 kWindowHeight = kPictureHeight;
constexpr u64 kFlipsPerColourTurn = 600; // the test colour goes round once every 10 s of game

struct Context {
    Window::Info window;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    u32 queue_family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkSemaphore image_acquired = VK_NULL_HANDLE;
    VkSemaphore rendered = VK_NULL_HANDLE;
    VkFence frame_done = VK_NULL_HANDLE;
    // A picture made on the CPU, waiting in memory the graphics card can copy from.
    VkBuffer picture_buffer = VK_NULL_HANDLE;
    u32* picture_pixels = nullptr;
    SRWLOCK picture_lock = SRWLOCK_INIT;
    bool have_picture = false;
    bool started = false;
};

Context g_context;

bool Fail(std::string* error, const char* what, VkResult result) {
    if (error != nullptr) {
        *error = std::string(what) + ": " + Vk::ResultName(result);
    }
    return false;
}

bool CreateInstance(Context& c, std::string* error) {
    if (!Vk::LoadGlobal(error)) {
        return false;
    }
    u32 version = 0;
    Vk::vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        if (error != nullptr) {
            *error = "the graphics driver offers Vulkan " +
                     std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                     std::to_string(VK_API_VERSION_MINOR(version)) + "; 1.3 is needed";
        }
        return false;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Second Son Native";
    app.apiVersion = VK_API_VERSION_1_3;
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<u32>(std::size(extensions));
    info.ppEnabledExtensionNames = extensions;
    const VkResult result = Vk::vkCreateInstance(&info, nullptr, &c.instance);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateInstance", result);
    }
    return Vk::LoadInstance(c.instance, error);
}

bool CreateSurface(Context& c, std::string* error) {
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = static_cast<HINSTANCE>(c.window.hinstance);
    info.hwnd = static_cast<HWND>(c.window.hwnd);
    const VkResult result = Vk::vkCreateWin32SurfaceKHR(c.instance, &info, nullptr, &c.surface);
    return result == VK_SUCCESS ? true : Fail(error, "vkCreateWin32SurfaceKHR", result);
}

// The graphics card to use: a discrete one when there is a choice, with a queue that can both
// draw and show pictures in our window.
bool PickDevice(Context& c, std::string* error) {
    u32 count = 0;
    Vk::vkEnumeratePhysicalDevices(c.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    Vk::vkEnumeratePhysicalDevices(c.instance, &count, devices.data());
    int best_score = -1;
    for (const VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties properties;
        Vk::vkGetPhysicalDeviceProperties(device, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        u32 family_count = 0;
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
        for (u32 family = 0; family < family_count; ++family) {
            VkBool32 can_present = VK_FALSE;
            Vk::vkGetPhysicalDeviceSurfaceSupportKHR(device, family, c.surface, &can_present);
            const bool usable = (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
                                (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                                can_present == VK_TRUE;
            if (!usable) {
                continue;
            }
            const int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
                              : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                                                : 0;
            if (score > best_score) {
                best_score = score;
                c.physical = device;
                c.queue_family = family;
                LOG_INFO(kLog, "graphics card: %s (Vulkan %u.%u.%u)", properties.deviceName,
                         VK_API_VERSION_MAJOR(properties.apiVersion),
                         VK_API_VERSION_MINOR(properties.apiVersion),
                         VK_API_VERSION_PATCH(properties.apiVersion));
            }
            break;
        }
    }
    if (c.physical == VK_NULL_HANDLE) {
        if (error != nullptr) {
            *error = "no graphics card with Vulkan 1.3 can draw into the window";
        }
        return false;
    }
    return true;
}

bool CreateDevice(Context& c, std::string* error) {
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = c.queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    features13.dynamicRendering = VK_TRUE;
    features13.synchronization2 = VK_TRUE;
    const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &features13;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<u32>(std::size(extensions));
    info.ppEnabledExtensionNames = extensions;
    const VkResult result = Vk::vkCreateDevice(c.physical, &info, nullptr, &c.device);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateDevice", result);
    }
    if (!Vk::LoadDevice(c.device, error)) {
        return false;
    }
    Vk::vkGetDeviceQueue(c.device, c.queue_family, 0, &c.queue);
    return true;
}

bool CreateSwapchain(Context& c, std::string* error) {
    VkSurfaceCapabilitiesKHR caps{};
    VkResult result = Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
    }
    u32 format_count = 0;
    Vk::vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, c.surface, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    Vk::vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, c.surface, &format_count, formats.data());
    if (formats.empty()) {
        if (error != nullptr) {
            *error = "the window surface offers no picture format";
        }
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_UNORM &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = format;
        }
    }
    c.format = chosen.format;
    c.extent = caps.currentExtent;
    if (c.extent.width == 0xFFFFFFFFu) {
        c.extent = VkExtent2D{c.window.width, c.window.height};
    }
    u32 image_count = caps.minImageCount + 1;
    if (caps.maxImageCount != 0 && image_count > caps.maxImageCount) {
        image_count = caps.maxImageCount;
    }
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = c.surface;
    info.minImageCount = image_count;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = c.extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR; // in step with the screen; always available
    info.clipped = VK_TRUE;
    result = Vk::vkCreateSwapchainKHR(c.device, &info, nullptr, &c.swapchain);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateSwapchainKHR", result);
    }
    u32 actual = 0;
    Vk::vkGetSwapchainImagesKHR(c.device, c.swapchain, &actual, nullptr);
    c.images.resize(actual);
    Vk::vkGetSwapchainImagesKHR(c.device, c.swapchain, &actual, c.images.data());
    c.views.resize(actual);
    for (u32 i = 0; i < actual; ++i) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = c.images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = c.format;
        view.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = Vk::vkCreateImageView(c.device, &view, nullptr, &c.views[i]);
        if (result != VK_SUCCESS) {
            return Fail(error, "vkCreateImageView", result);
        }
    }
    LOG_INFO(kLog, "swapchain: %u images of %ux%u, format %d", actual, c.extent.width,
             c.extent.height, static_cast<int>(c.format));
    return true;
}

bool CreateFrameObjects(Context& c, std::string* error) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = c.queue_family;
    VkResult result = Vk::vkCreateCommandPool(c.device, &pool, nullptr, &c.pool);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateCommandPool", result);
    }
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = c.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    result = Vk::vkAllocateCommandBuffers(c.device, &allocate, &c.commands);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkAllocateCommandBuffers", result);
    }
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if ((result = Vk::vkCreateSemaphore(c.device, &semaphore, nullptr, &c.image_acquired)) !=
            VK_SUCCESS ||
        (result = Vk::vkCreateSemaphore(c.device, &semaphore, nullptr, &c.rendered)) !=
            VK_SUCCESS ||
        (result = Vk::vkCreateFence(c.device, &fence, nullptr, &c.frame_done)) != VK_SUCCESS) {
        return Fail(error, "creating the frame's semaphores and fence", result);
    }
    return true;
}

// Memory both sides can reach, for pictures made on the CPU.
bool CreatePictureBuffer(Context& c, std::string* error) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 4ull * kPictureWidth * kPictureHeight;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = Vk::vkCreateBuffer(c.device, &info, nullptr, &c.picture_buffer);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateBuffer", result);
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(c.device, c.picture_buffer, &needs);
    VkPhysicalDeviceMemoryProperties memory{};
    Vk::vkGetPhysicalDeviceMemoryProperties(c.physical, &memory);
    const VkMemoryPropertyFlags wanted =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    u32 type = memory.memoryTypeCount;
    for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
        if (((needs.memoryTypeBits >> i) & 1) != 0 &&
            (memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            type = i;
            break;
        }
    }
    if (type == memory.memoryTypeCount) {
        if (error != nullptr) {
            *error = "the graphics card offers no memory the CPU can write";
        }
        return false;
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory block = VK_NULL_HANDLE;
    void* mapped = nullptr;
    if ((result = Vk::vkAllocateMemory(c.device, &allocate, nullptr, &block)) != VK_SUCCESS ||
        (result = Vk::vkBindBufferMemory(c.device, c.picture_buffer, block, 0)) != VK_SUCCESS ||
        (result = Vk::vkMapMemory(c.device, block, 0, VK_WHOLE_SIZE, 0, &mapped)) != VK_SUCCESS) {
        return Fail(error, "memory for CPU pictures", result);
    }
    c.picture_pixels = static_cast<u32*>(mapped);
    return true;
}

// A fully saturated colour for a position on the colour wheel (0..1).
VkClearColorValue WheelColour(float turn) {
    const float two_pi = 6.2831853f;
    VkClearColorValue colour{};
    colour.float32[0] = 0.5f + 0.5f * std::cos(two_pi * turn);
    colour.float32[1] = 0.5f + 0.5f * std::cos(two_pi * (turn - 1.0f / 3.0f));
    colour.float32[2] = 0.5f + 0.5f * std::cos(two_pi * (turn - 2.0f / 3.0f));
    colour.float32[3] = 1.0f;
    return colour;
}

void Barrier(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to,
             VkAccessFlags from_access, VkAccessFlags to_access, VkPipelineStageFlags from_stage,
             VkPipelineStageFlags to_stage) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = from_access;
    barrier.dstAccessMask = to_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    Vk::vkCmdPipelineBarrier(commands, from_stage, to_stage, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
}

// One picture: the test colour over the whole window. Returns false when presenting has to stop.
bool PresentOne(Context& c, u64 flips) {
    Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, UINT64_MAX);
    u32 index = 0;
    VkResult result = Vk::vkAcquireNextImageKHR(c.device, c.swapchain, UINT64_MAX, c.image_acquired,
                                                VK_NULL_HANDLE, &index);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkAcquireNextImageKHR: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    Vk::vkResetFences(c.device, 1, &c.frame_done);
    Vk::vkResetCommandBuffer(c.commands, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkBeginCommandBuffer(c.commands, &begin);
    AcquireSRWLockShared(&c.picture_lock);
    const bool picture = c.have_picture && c.extent.width == kPictureWidth &&
                         c.extent.height == kPictureHeight;
    if (picture) {
        // The CPU picture goes straight into the window's image.
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = VkExtent3D{c.extent.width, c.extent.height, 1};
        Vk::vkCmdCopyBufferToImage(c.commands, c.picture_buffer, c.images[index],
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else {
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageView = c.views[index];
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.clearValue.color =
            WheelColour(static_cast<float>(flips % kFlipsPerColourTurn) / kFlipsPerColourTurn);
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = VkRect2D{{0, 0}, c.extent};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &attachment;
        Vk::vkCmdBeginRendering(c.commands, &rendering);
        Vk::vkCmdEndRendering(c.commands);
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    Vk::vkEndCommandBuffer(c.commands);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &c.image_acquired;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &c.commands;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &c.rendered;
    result = Vk::vkQueueSubmit(c.queue, 1, &submit, c.frame_done);
    if (result == VK_SUCCESS && picture) {
        // The copy reads the picture's memory: let it finish before the next picture may land.
        Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, UINT64_MAX);
    }
    ReleaseSRWLockShared(&c.picture_lock);
    if (result != VK_SUCCESS) {
        LOG_ERROR(kLog, "vkQueueSubmit: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &c.rendered;
    present.swapchainCount = 1;
    present.pSwapchains = &c.swapchain;
    present.pImageIndices = &index;
    result = Vk::vkQueuePresentKHR(c.queue, &present);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkQueuePresentKHR: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    return true;
}

DWORD WINAPI PresentThread(void*) {
    SetThreadDescription(GetCurrentThread(), L"presenter");
    Context& c = g_context;
    u64 presented = 0;
    u64 last_title_flips = ~0ull;
    ULONGLONG last_title_time = 0;
    for (;;) {
        if (Window::Minimized()) {
            Sleep(100);
            continue;
        }
        const u64 flips = VideoOut::FlipCount();
        if (!PresentOne(c, flips)) {
            return 1;
        }
        if (++presented == 1) {
            LOG_INFO(kLog, "first picture presented (test screen)");
        }
        const ULONGLONG now = GetTickCount64();
        if (now - last_title_time >= 500 && flips != last_title_flips) {
            wchar_t title[160];
            std::swprintf(title, std::size(title),
                          L"Second Son Native \u2014 %ls \u2014 quadro %llu do jogo",
                          c.have_picture ? L"geometria do jogo (sem texturas)" : L"tela de teste",
                          flips);
            Window::SetTitle(title);
            last_title_time = now;
            last_title_flips = flips;
        }
    }
}

} // namespace

bool Start(std::string* error) {
    Context& c = g_context;
    if (!Window::Create(Config::Get().display, kWindowWidth, kWindowHeight, &c.window, error)) {
        return false;
    }
    if (!CreateInstance(c, error) || !CreateSurface(c, error) || !PickDevice(c, error) ||
        !CreateDevice(c, error) || !CreateSwapchain(c, error) || !CreateFrameObjects(c, error) ||
        !CreatePictureBuffer(c, error)) {
        return false;
    }
    const HANDLE thread = CreateThread(nullptr, 0, &PresentThread, nullptr, 0, nullptr);
    if (thread == nullptr) {
        if (error != nullptr) {
            *error = "the presenter thread could not be created";
        }
        return false;
    }
    CloseHandle(thread);
    c.started = true;
    return true;
}

void ShowPicture(const u32* pixels) {
    Context& c = g_context;
    if (!c.started || c.picture_pixels == nullptr || pixels == nullptr) {
        return;
    }
    AcquireSRWLockExclusive(&c.picture_lock);
    std::memcpy(c.picture_pixels, pixels, 4ull * kPictureWidth * kPictureHeight);
    c.have_picture = true;
    ReleaseSRWLockExclusive(&c.picture_lock);
}

} // namespace Host::Presenter
