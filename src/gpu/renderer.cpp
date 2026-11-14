// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/renderer.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "base/log.h"
#include "base/png.h"
#include "core/runtime.h"
#include "gpu/gcn_interp.h"
#include "gpu/gcn_spirv.h"
#include "gpu/spirv.h"
#include "host/presenter.h"
#include "kernel/memory.h"
#include "libs/gnm_pm4.h"

// Register numbers used here are listed at the top of geometry_view.cpp; one more:
//   context 0x204 clipping control (bit 19: clip space z runs from 0 to w; clear: from -w to w)
namespace Gpu::Renderer {
namespace {

using Host::Presenter::Graphics;

constexpr const char* kLog = "gpu.render";
constexpr u32 kSpaceSize = 0x400;
constexpr u32 kWidth = 1920; // the game's own picture size
constexpr u32 kHeight = 1080;
constexpr VkFormat kColourFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr u32 kCheckVertices = 255; // vertices compared per program by translator_check

struct PipelineKind {
    bool capture;        // for translator_check: no picture, positions into a buffer
    bool z_minus_w_to_w; // the game's clip space
};

// One translation of a vertex program as the card takes it. The graphics driver needs a few
// tenths of a second to make each pipeline, so helper threads do that; until a pipeline is
// ready, the draws that need it are left out and the game does not wait.
struct Variant {
    enum : u8 { kWaiting, kReady, kRefused };
    std::atomic<u8> state{kWaiting};
    std::atomic<VkPipeline> pipeline{VK_NULL_HANDLE};
    bool compared = false; // translator_check has looked at it
};

struct Job {
    Variant* variant;
    std::vector<u32> spirv;
    PipelineKind kind;
    u64 program;
};

struct VertexProgram {
    bool known = false;
    bool failed = false;
    s32 call_register = -1;
    std::map<u64, Variant> variants; // by subroutine address and clip-space kind
};

struct State {
    bool enabled = false;
    bool broken = false; // something basic failed: nothing more is drawn
    const Graphics* g = nullptr;

    // The game's GPU registers, as the command stream sets them.
    u32 sh[kSpaceSize] = {};
    u32 ctx[kSpaceSize] = {};
    u32 uconfig[kSpaceSize] = {};
    u32 index_type = 0;
    u32 instances = 1;
    bool nearer_is_greater = true;
    u64 frame = 1;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE; // the frame's draws
    VkCommandBuffer side = VK_NULL_HANDLE;     // presenting and checks
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    VkImage colour = VK_NULL_HANDLE, depth = VK_NULL_HANDLE;
    VkImageView colour_view = VK_NULL_HANDLE, depth_view = VK_NULL_HANDLE;
    VkImageLayout colour_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool depth_ready = false;

    // The game's memory as the card sees it.
    VkBuffer memory = VK_NULL_HANDLE;
    u64 memory_base = 0, memory_size = 0;
    bool memory_failed = false;

    bool recording = false;     // `commands` is open, inside the picture's rendering scope
    bool frame_started = false; // this frame's picture has been cleared
    u32 recorded_draws = 0;
    std::map<u64, VertexProgram> programs;

    // translator_check
    VkBuffer capture = VK_NULL_HANDLE;
    const float* capture_data = nullptr;
    u32 checked = 0, agreed = 0;
    u64 checked_vertices = 0;
    double worst = 0;

    VkBuffer readback = VK_NULL_HANDLE;
    const u8* readback_data = nullptr;

    u32 frame_draws = 0, frame_skipped = 0;
    u64 total_draws = 0, total_frames = 0;
    u32 not_translated = 0;
    double translate_ms = 0;
    u32 frame_waiting = 0;

    // Work for the helper threads that make pipelines.
    SRWLOCK jobs_lock = SRWLOCK_INIT;
    CONDITION_VARIABLE jobs_wake = CONDITION_VARIABLE_INIT;
    std::deque<Job> jobs;
    u32 helpers = 0;
    std::atomic<u32> made{0}, refused{0};
    std::atomic<u64> driver_microseconds{0};
    bool clip_warned = false;
    u64 first_scene_frame = 0, first_complete_frame = 0;
    ULONGLONG last_log = 0;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

float F(u32 bits) { return std::bit_cast<float>(bits); }

bool Check(State& s, VkResult result, const char* what) {
    if (result == VK_SUCCESS) {
        return true;
    }
    LOG_ERROR(kLog, "%s: %s; the GPU view stops", what, Vk::ResultName(result));
    s.broken = true;
    return false;
}

u32 MemoryType(const Graphics& g, u32 allowed, VkMemoryPropertyFlags wanted) {
    for (u32 i = 0; i < g.memory.memoryTypeCount; ++i) {
        if (((allowed >> i) & 1) != 0 && (g.memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return i;
        }
    }
    return ~0u;
}

bool CreateImage(State& s, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                 VkImage* image, VkImageView* view) {
    const Graphics& g = *s.g;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = VkExtent3D{kWidth, kHeight, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!Check(s, Vk::vkCreateImage(g.device, &info, nullptr, image), "vkCreateImage")) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetImageMemoryRequirements(g.device, *image, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory block = VK_NULL_HANDLE;
    if (!Check(s, Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block), "image memory") ||
        !Check(s, Vk::vkBindImageMemory(g.device, *image, block, 0), "vkBindImageMemory")) {
        return false;
    }
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = *image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = VkImageSubresourceRange{aspect, 0, 1, 0, 1};
    return Check(s, Vk::vkCreateImageView(g.device, &view_info, nullptr, view), "vkCreateImageView");
}

// A buffer the CPU can read, kept mapped.
bool CreateHostBuffer(State& s, u64 size, VkBufferUsageFlags usage, VkBuffer* buffer, void** data) {
    const Graphics& g = *s.g;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(s, Vk::vkCreateBuffer(g.device, &info, nullptr, buffer), "vkCreateBuffer")) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(g.device, *buffer, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex =
        MemoryType(g, needs.memoryTypeBits,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory block = VK_NULL_HANDLE;
    return Check(s, Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block), "buffer memory") &&
           Check(s, Vk::vkBindBufferMemory(g.device, *buffer, block, 0), "vkBindBufferMemory") &&
           Check(s, Vk::vkMapMemory(g.device, block, 0, VK_WHOLE_SIZE, 0, data), "vkMapMemory");
}

VkShaderModule CreateModule(State& s, const std::vector<u32>& words) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * sizeof(u32);
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = Vk::vkCreateShaderModule(s.g->device, &info, nullptr, &module);
    if (result != VK_SUCCESS) {
        LOG_WARN(kLog, "vkCreateShaderModule: %s", Vk::ResultName(result));
        return VK_NULL_HANDLE;
    }
    return module;
}

// The stand-in pixel program: a grey that says how much the surface faces the viewer, fading to
// a haze colour with distance. The surface's direction comes from how the view-space position
// changes from pixel to pixel, so it needs nothing from the vertex program but the position.
std::vector<u32> BuildFragmentProgram() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_void = m.Void(), t_float = m.Float();
    const Id t_vec3 = m.Vector(t_float, 3), t_vec4 = m.Vector(t_float, 4);
    const Id coord_in = m.Global(t_vec4, spv::StorageClassInput);
    m.Decorate(coord_in, spv::DecorationBuiltIn, {spv::BuiltInFragCoord});
    const Id colour_out = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(colour_out, spv::DecorationLocation, {0});

    const Id main = m.BeginFunction(t_void);
    const auto f = [&](spv::Op op, Id a, Id b) { return m.Op(op, t_float, {a, b}); };
    const Id coord = m.Load(t_vec4, coord_in);
    const Id x = m.Op(spv::OpCompositeExtract, t_float, {coord, 0});
    const Id y = m.Op(spv::OpCompositeExtract, t_float, {coord, 1});
    const Id distance = f(spv::OpFDiv, m.ConstF(1.0f), m.Op(spv::OpCompositeExtract, t_float, {coord, 3}));
    // View space, for a view about 53 degrees tall (the same guess as the CPU picture).
    const Id scale = f(spv::OpFDiv, distance, m.ConstF(static_cast<float>(kHeight)));
    const Id view = m.Op(spv::OpCompositeConstruct, t_vec3,
                         {f(spv::OpFMul, f(spv::OpFSub, x, m.ConstF(kWidth * 0.5f)), scale),
                          f(spv::OpFMul, f(spv::OpFSub, y, m.ConstF(kHeight * 0.5f)), scale), distance});
    const Id normal = m.Ext(GLSLstd450Cross, t_vec3,
                            {m.Op(spv::OpDPdx, t_vec3, {view}), m.Op(spv::OpDPdy, t_vec3, {view})});
    const Id cosine = m.Op(spv::OpDot, t_float, {m.Ext(GLSLstd450Normalize, t_vec3, {normal}),
                                                 m.Ext(GLSLstd450Normalize, t_vec3, {view})});
    const Id facing = m.Ext(GLSLstd450NClamp, t_float,
                            {m.Ext(GLSLstd450FAbs, t_float, {cosine}), m.ConstF(0.0f), m.ConstF(1.0f)});
    // The game's unit is the centimetre: the haze becomes visible some tens of metres away.
    const Id fade = m.Ext(GLSLstd450Exp, t_float,
                          {f(spv::OpFDiv, m.Op(spv::OpFNegate, t_float, {distance}), m.ConstF(6000.0f))});
    const Id haze = f(spv::OpFMul, m.ConstF(0.6f), f(spv::OpFSub, m.ConstF(1.0f), fade));
    const Id grey = f(spv::OpFAdd, m.ConstF(45.0f / 255.0f), f(spv::OpFMul, m.ConstF(190.0f / 255.0f), facing));
    const Id far_colour = m.ConstComposite(t_vec3, {m.ConstF(150.0f / 255.0f), m.ConstF(170.0f / 255.0f),
                                                    m.ConstF(200.0f / 255.0f)});
    const Id mixed = m.Ext(GLSLstd450FMix, t_vec3,
                           {m.Op(spv::OpCompositeConstruct, t_vec3, {grey, grey, grey}), far_colour,
                            m.Op(spv::OpCompositeConstruct, t_vec3, {haze, haze, haze})});
    m.Store(colour_out, m.Op(spv::OpCompositeConstruct, t_vec4, {mixed, m.ConstF(1.0f)}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

bool Init(State& s) {
    s.g = Host::Presenter::GetGraphics();
    if (s.g == nullptr) {
        return false;
    }
    const Graphics& g = *s.g;
    if (g.host_pointer_alignment == 0 || Vk::vkGetMemoryHostPointerPropertiesEXT == nullptr) {
        LOG_ERROR(kLog, "the graphics card cannot be given the game's memory "
                        "(VK_EXT_external_memory_host is missing): no GPU view");
        return false;
    }
    Host::Presenter::TakeOver();
    Host::Presenter::SetStatus(L"geometria do jogo desenhada pela placa de vídeo (sem texturas)");

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = g.queue_family;
    VkCommandBuffer buffers[2] = {};
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 2;
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!Check(s, Vk::vkCreateCommandPool(g.device, &pool, nullptr, &s.pool), "vkCreateCommandPool")) {
        return false;
    }
    allocate.commandPool = s.pool;
    if (!Check(s, Vk::vkAllocateCommandBuffers(g.device, &allocate, buffers), "vkAllocateCommandBuffers") ||
        !Check(s, Vk::vkCreateFence(g.device, &fence, nullptr, &s.fence), "vkCreateFence")) {
        return false;
    }
    s.commands = buffers[0];
    s.side = buffers[1];

    // What translated programs expect around them (gcn_spirv.h).
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo set_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_layout.bindingCount = 1;
    set_layout.pBindings = &binding;
    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo descriptor_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool.maxSets = 1;
    descriptor_pool.poolSizeCount = 1;
    descriptor_pool.pPoolSizes = &pool_size;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    if (!Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &set_layout, nullptr, &s.set_layout),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorPool(g.device, &descriptor_pool, nullptr, &descriptors),
               "vkCreateDescriptorPool")) {
        return false;
    }
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set.descriptorPool = descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = &s.set_layout;
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Gcn::ShaderConstants)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &s.set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!Check(s, Vk::vkAllocateDescriptorSets(g.device, &set, &s.set), "vkAllocateDescriptorSets") ||
        !Check(s, Vk::vkCreatePipelineLayout(g.device, &layout, nullptr, &s.layout),
               "vkCreatePipelineLayout")) {
        return false;
    }

    s.fragment = CreateModule(s, BuildFragmentProgram());
    if (s.fragment == VK_NULL_HANDLE) {
        s.broken = true;
        return false;
    }
    if (!CreateImage(s, kColourFormat,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &s.colour, &s.colour_view) ||
        !CreateImage(s, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &s.depth, &s.depth_view)) {
        return false;
    }
    if (Config::Get().translator_check) {
        if (!g.transform_feedback || Vk::vkCmdBeginTransformFeedbackEXT == nullptr) {
            LOG_WARN(kLog, "translator_check needs vertex capture, which this card lacks");
        } else {
            void* data = nullptr;
            if (!CreateHostBuffer(s, 16ull * kCheckVertices,
                                  VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT, &s.capture, &data)) {
                return false;
            }
            s.capture_data = static_cast<const float*>(data);
        }
    }
    LOG_INFO(kLog, "GPU view on: the scene's geometry is drawn by the graphics card, %ux%u", kWidth,
             kHeight);
    return true;
}

// Hands the card the part of the game's memory the game marked as visible to the GPU.
bool EnsureMemory(State& s) {
    if (s.memory != VK_NULL_HANDLE) {
        return true;
    }
    if (s.memory_failed) {
        return false;
    }
    u64 low = ~0ull, high = 0, total = 0;
    for (const Kernel::Memory::Mapping& mapping : Kernel::Memory::All()) {
        if (mapping.reserved_only ||
            (mapping.prot & (Kernel::Memory::kProtGpuRead | Kernel::Memory::kProtGpuWrite)) == 0) {
            continue;
        }
        low = mapping.address < low ? mapping.address : low;
        high = mapping.address + mapping.size > high ? mapping.address + mapping.size : high;
        total += mapping.size;
    }
    if (high == 0) {
        return false; // the game has not mapped any yet
    }
    const Graphics& g = *s.g;
    const auto fail = [&](const char* what, VkResult result) {
        LOG_ERROR(kLog, "the game's memory could not be handed to the card: %s (%s)", what,
                  Vk::ResultName(result));
        s.memory_failed = true;
        return false;
    };
    const u64 size = high - low;
    if (total != size || size > 0xFFFF0000ull || low % g.host_pointer_alignment != 0 ||
        size % g.host_pointer_alignment != 0) {
        LOG_ERROR(kLog, "GPU-visible memory %#llx..%#llx (%llu MiB mapped) does not fit one buffer",
                  low, high, total >> 20);
        s.memory_failed = true;
        return false;
    }
    const VkExternalMemoryHandleTypeFlagBits kind = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes = kind;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.pNext = &external;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkResult result = Vk::vkCreateBuffer(g.device, &info, nullptr, &buffer);
    if (result != VK_SUCCESS) {
        return fail("vkCreateBuffer", result);
    }
    VkMemoryHostPointerPropertiesEXT host{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    result = Vk::vkGetMemoryHostPointerPropertiesEXT(g.device, kind, reinterpret_cast<void*>(low), &host);
    if (result != VK_SUCCESS) {
        return fail("vkGetMemoryHostPointerPropertiesEXT", result);
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(g.device, buffer, &needs);
    const u32 type = MemoryType(g, needs.memoryTypeBits & host.memoryTypeBits, 0);
    if (type == ~0u || needs.size > size) {
        return fail("no memory type takes it", VK_ERROR_FEATURE_NOT_PRESENT);
    }
    VkImportMemoryHostPointerInfoEXT import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    import.handleType = kind;
    import.pHostPointer = reinterpret_cast<void*>(low);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.pNext = &import;
    allocate.allocationSize = size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory block = VK_NULL_HANDLE;
    const ULONGLONG start = GetTickCount64();
    result = Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block);
    if (result != VK_SUCCESS) {
        return fail("vkAllocateMemory with the game's pages", result);
    }
    result = Vk::vkBindBufferMemory(g.device, buffer, block, 0);
    if (result != VK_SUCCESS) {
        return fail("vkBindBufferMemory", result);
    }
    VkDescriptorBufferInfo range{buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s.set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &range;
    Vk::vkUpdateDescriptorSets(g.device, 1, &write, 0, nullptr);
    s.memory = buffer;
    s.memory_base = low;
    s.memory_size = size;
    LOG_INFO(kLog, "the card now sees the game's memory %#llx..%#llx (%llu MiB) directly, set up "
                   "in %llu ms",
             low, high, size >> 20, GetTickCount64() - start);
    return true;
}

void ImageBarrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect,
                  VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = barrier.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = VkImageSubresourceRange{aspect, 0, 1, 0, 1};
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

// Sends a finished command buffer to the card and waits until the card is done with it.
bool SubmitAndWait(State& s, VkCommandBuffer commands, const Host::Presenter::Target* target) {
    const Graphics& g = *s.g;
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    if (target != nullptr) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &target->acquired;
        submit.pWaitDstStageMask = &wait_stage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &target->rendered;
    }
    Vk::vkResetFences(g.device, 1, &s.fence);
    return Check(s, Vk::vkQueueSubmit(g.queue, 1, &submit, s.fence), "vkQueueSubmit") &&
           Check(s, Vk::vkWaitForFences(g.device, 1, &s.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
}

void BeginRecording(State& s) {
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.commands, 0);
    Vk::vkBeginCommandBuffer(s.commands, &begin);
    const bool clear = !s.frame_started;
    if (s.colour_layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        ImageBarrier(s.commands, s.colour, VK_IMAGE_ASPECT_COLOR_BIT,
                     clear ? VK_IMAGE_LAYOUT_UNDEFINED : s.colour_layout,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        s.colour_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (!s.depth_ready) {
        ImageBarrier(s.commands, s.depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        s.depth_ready = true;
    }
    VkRenderingAttachmentInfo colour{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    colour.imageView = s.colour_view;
    colour.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colour.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colour.clearValue.color = VkClearColorValue{{0.10f, 0.11f, 0.14f, 1.0f}};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = s.depth_view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = colour.loadOp;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = VkClearDepthStencilValue{s.nearer_is_greater ? 0.0f : 1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = VkRect2D{{0, 0}, {kWidth, kHeight}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &colour;
    rendering.pDepthAttachment = &depth;
    Vk::vkCmdBeginRendering(s.commands, &rendering);
    Vk::vkCmdBindDescriptorSets(s.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 1, &s.set,
                                0, nullptr);
    const VkRect2D scissor{{0, 0}, {kWidth, kHeight}};
    Vk::vkCmdSetScissor(s.commands, 0, 1, &scissor);
    s.recording = true;
    s.frame_started = true;
    s.recorded_draws = 0;
}

void Flush(State& s) {
    if (!s.recording) {
        return;
    }
    Vk::vkCmdEndRendering(s.commands);
    Vk::vkEndCommandBuffer(s.commands);
    s.recording = false;
    SubmitAndWait(s, s.commands, nullptr);
}

VkPipeline CreatePipeline(State& s, VkShaderModule vertex, PipelineKind kind) {
    const Graphics& g = *s.g;
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = s.fragment;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    clip.negativeOneToOne = VK_TRUE;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    if (kind.z_minus_w_to_w && g.depth_clip_control) {
        viewport.pNext = &clip;
    }
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    raster.rasterizerDiscardEnable = kind.capture ? VK_TRUE : VK_FALSE;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                             VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<u32>(std::size(dynamic_states));
    dynamic.pDynamicStates = dynamic_states;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pRasterizationState = &raster;
    info.layout = s.layout;
    if (kind.capture) {
        info.stageCount = 1;
    } else {
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &kColourFormat;
        rendering.depthAttachmentFormat = kDepthFormat;
        info.stageCount = 2;
        info.pViewportState = &viewport;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result =
        Vk::vkCreateGraphicsPipelines(g.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        LOG_WARN(kLog, "vkCreateGraphicsPipelines: %s", Vk::ResultName(result));
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

DWORD WINAPI PipelineHelper(void*) {
    SetThreadDescription(GetCurrentThread(), L"pipeline helper");
    State& s = GetState();
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    for (;;) {
        AcquireSRWLockExclusive(&s.jobs_lock);
        while (s.jobs.empty()) {
            SleepConditionVariableSRW(&s.jobs_wake, &s.jobs_lock, INFINITE, 0);
        }
        Job job = std::move(s.jobs.front());
        s.jobs.pop_front();
        ReleaseSRWLockExclusive(&s.jobs_lock);

        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkShaderModule module = CreateModule(s, job.spirv);
        if (module != VK_NULL_HANDLE) {
            pipeline = CreatePipeline(s, module, job.kind);
            Vk::vkDestroyShaderModule(s.g->device, module, nullptr);
        }
        QueryPerformanceCounter(&end);
        const u64 microseconds =
            static_cast<u64>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart);
        s.driver_microseconds.fetch_add(microseconds, std::memory_order_relaxed);
        if (pipeline == VK_NULL_HANDLE) {
            LOG_WARN(kLog, "vertex program at %#llx: the card did not take the translation; its "
                           "draws are left out",
                     job.program);
            s.refused.fetch_add(1, std::memory_order_relaxed);
            job.variant->state.store(Variant::kRefused, std::memory_order_release);
        } else {
            LOG_DEBUG(kLog, "vertex program %#llx: pipeline made in %.1f ms", job.program,
                      static_cast<double>(microseconds) / 1000.0);
            s.made.fetch_add(1, std::memory_order_relaxed);
            job.variant->pipeline.store(pipeline, std::memory_order_relaxed);
            job.variant->state.store(Variant::kReady, std::memory_order_release);
        }
    }
}

void QueuePipeline(State& s, Job job) {
    if (s.helpers == 0) {
        SYSTEM_INFO system;
        GetSystemInfo(&system);
        const u32 half = system.dwNumberOfProcessors / 2;
        s.helpers = half < 1 ? 1 : half > 8 ? 8 : half; // the game's own threads need the rest
        for (u32 i = 0; i < s.helpers; ++i) {
            const HANDLE thread = CreateThread(nullptr, 0, &PipelineHelper, nullptr, 0, nullptr);
            if (thread != nullptr) {
                SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
                CloseHandle(thread);
            }
        }
        LOG_INFO(kLog, "%u helper threads make the pipelines", s.helpers);
    }
    AcquireSRWLockExclusive(&s.jobs_lock);
    s.jobs.push_back(std::move(job));
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeConditionVariable(&s.jobs_wake);
}

void DumpShader(u64 program, u64 subroutine, const std::vector<u32>& words) {
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures\\spirv";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\vs_%llx_%llx.spv", program, subroutine);
    const HANDLE file = CreateFileW((folder + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, words.data(), static_cast<DWORD>(words.size() * sizeof(u32)), &written, nullptr);
        CloseHandle(file);
    }
}

struct DrawCall {
    u64 program;
    const u32* user_data;
    u64 index_address; // 0 = no index buffer
    u32 index_count;
    u32 index_bytes;
    s32 index_offset;
};

void FillConstants(const State& s, const DrawCall& draw, Gcn::ShaderConstants* out) {
    std::memcpy(out->user_data, draw.user_data, sizeof(out->user_data));
    out->memory_base = static_cast<u32>(s.memory_base);
    out->memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
}

// Runs the first vertices of `draw` through the translated program on the card and through the
// interpreter on the CPU, and compares the positions.
void CompareWithInterpreter(State& s, const DrawCall& draw, bool z_minus_w_to_w) {
    if (s.capture == VK_NULL_HANDLE) {
        return;
    }
    const Gcn::Translation translation = Gcn::TranslateVertexProgram(draw.program, draw.user_data, true);
    if (!translation.ok) {
        return;
    }
    const VkShaderModule module = CreateModule(s, translation.spirv);
    if (module == VK_NULL_HANDLE) {
        return;
    }
    const VkPipeline pipeline = CreatePipeline(s, module, PipelineKind{true, z_minus_w_to_w});
    Vk::vkDestroyShaderModule(s.g->device, module, nullptr);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    const u32 count = (draw.index_count < kCheckVertices ? draw.index_count : kCheckVertices) / 3 * 3;
    Gcn::ShaderConstants constants;
    FillConstants(s, draw, &constants);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = VkRect2D{{0, 0}, {1, 1}};
    rendering.layerCount = 1;
    Vk::vkCmdBeginRendering(s.side, &rendering);
    Vk::vkCmdBindPipeline(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    Vk::vkCmdBindDescriptorSets(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 1, &s.set, 0,
                                nullptr);
    Vk::vkCmdPushConstants(s.side, s.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(constants), &constants);
    const VkDeviceSize zero = 0;
    Vk::vkCmdBindTransformFeedbackBuffersEXT(s.side, 0, 1, &s.capture, &zero, nullptr);
    Vk::vkCmdBeginTransformFeedbackEXT(s.side, 0, 0, nullptr, nullptr);
    if (draw.index_address != 0) {
        Vk::vkCmdBindIndexBuffer(s.side, s.memory, draw.index_address - s.memory_base,
                                 draw.index_bytes == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        Vk::vkCmdDrawIndexed(s.side, count, 1, 0, draw.index_offset, 0);
    } else {
        Vk::vkCmdDraw(s.side, count, 1, static_cast<u32>(draw.index_offset), 0);
    }
    Vk::vkCmdEndTransformFeedbackEXT(s.side, 0, 0, nullptr, nullptr);
    Vk::vkCmdEndRendering(s.side);
    Vk::vkEndCommandBuffer(s.side);
    const bool ran = SubmitAndWait(s, s.side, nullptr);
    Vk::vkDestroyPipeline(s.g->device, pipeline, nullptr);
    if (!ran) {
        return;
    }

    double worst = 0;
    u32 worst_vertex = 0;
    for (u32 i = 0; i < count; ++i) {
        u32 index = i;
        if (draw.index_address != 0) {
            if (draw.index_bytes == 2) {
                u16 value;
                std::memcpy(&value, reinterpret_cast<const void*>(draw.index_address + 2ull * i), 2);
                index = value;
            } else {
                std::memcpy(&index, reinterpret_cast<const void*>(draw.index_address + 4ull * i), 4);
            }
        }
        float expected[4];
        const Gcn::RunReport report = Gcn::RunVertexProgram(
            draw.program, draw.user_data, index + static_cast<u32>(draw.index_offset), 0, expected);
        if (report.status != Gcn::RunStatus::Ok) {
            LOG_WARN(kLog, "translator check: the interpreter cannot run the program at %#llx (%s)",
                     draw.program, Gcn::StatusName(report.status));
            return;
        }
        const float* got = s.capture_data + 4ull * i;
        double size = 1.0;
        for (u32 k = 0; k < 4; ++k) {
            const double magnitude = std::fabs(static_cast<double>(expected[k]));
            size = magnitude > size ? magnitude : size;
        }
        for (u32 k = 0; k < 4; ++k) {
            const bool both_nan = std::isnan(expected[k]) && std::isnan(got[k]);
            const double difference =
                both_nan ? 0.0 : std::fabs(static_cast<double>(expected[k]) - got[k]) / size;
            if (!(difference <= worst)) { // also catches a NaN on one side only
                worst = std::isnan(difference) ? 1.0e30 : difference;
                worst_vertex = i;
            }
        }
    }
    ++s.checked;
    s.checked_vertices += count;
    const bool agrees = worst < 1.0e-3;
    s.agreed += agrees ? 1 : 0;
    s.worst = worst > s.worst ? worst : s.worst;
    if (!agrees) {
        const float* got = s.capture_data + 4ull * worst_vertex;
        LOG_WARN(kLog, "translator check: program %#llx differs from the interpreter by %.3g of the "
                       "position's size at vertex %u (card: %g %g %g %g)",
                 draw.program, worst, worst_vertex, got[0], got[1], got[2], got[3]);
    } else {
        LOG_DEBUG(kLog, "translator check: program %#llx agrees over %u vertices (worst %.2g)",
                  draw.program, count, worst);
    }
}

// The pipeline for a draw, or null while it is not ready (or cannot be made).
VkPipeline PipelineFor(State& s, const DrawCall& draw, bool z_minus_w_to_w) {
    VertexProgram& program = s.programs[draw.program];
    if (program.failed) {
        return VK_NULL_HANDLE;
    }
    if (program.known) {
        u64 subroutine = 0;
        if (program.call_register >= 0) {
            subroutine = draw.user_data[program.call_register] |
                         (static_cast<u64>(draw.user_data[program.call_register + 1]) << 32);
        }
        const auto found = program.variants.find(subroutine | (z_minus_w_to_w ? 1ull << 63 : 0));
        if (found != program.variants.end()) {
            Variant& variant = found->second;
            const u8 state = variant.state.load(std::memory_order_acquire);
            if (state != Variant::kReady) {
                s.frame_waiting += state == Variant::kWaiting ? 1 : 0;
                return VK_NULL_HANDLE;
            }
            if (Config::Get().translator_check && !variant.compared) {
                variant.compared = true;
                CompareWithInterpreter(s, draw, z_minus_w_to_w);
            }
            return variant.pipeline.load(std::memory_order_relaxed);
        }
    }
    LARGE_INTEGER frequency, start, end;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    Gcn::Translation translation = Gcn::TranslateVertexProgram(draw.program, draw.user_data, false);
    QueryPerformanceCounter(&end);
    s.translate_ms += static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                      static_cast<double>(frequency.QuadPart);
    if (!translation.ok) {
        LOG_WARN(kLog, "vertex program at %#llx is not translated: %s; its draws are left out",
                 draw.program, translation.error.c_str());
        program.failed = true;
        ++s.not_translated;
        return VK_NULL_HANDLE;
    }
    program.known = true;
    program.call_register = translation.call_register;
    Variant& variant = program.variants[translation.call_target | (z_minus_w_to_w ? 1ull << 63 : 0)];
    LOG_DEBUG(kLog, "vertex program %#llx (+ subroutine %#llx): %u instructions, %u block(s), %zu "
                    "words of SPIR-V%s",
              draw.program, translation.call_target, translation.instructions, translation.blocks,
              translation.spirv.size(), translation.reads_textures ? ", reads textures (as zero)" : "");
    if (Config::Get().shader_dump) {
        DumpShader(draw.program, translation.call_target, translation.spirv);
    }
    QueuePipeline(s, Job{&variant, std::move(translation.spirv), PipelineKind{false, z_minus_w_to_w},
                         draw.program});
    ++s.frame_waiting;
    return VK_NULL_HANDLE;
}

// The scene's geometry: full-size passes with a depth buffer that write the material targets
// (three or more colour targets). Same choice as the CPU picture.
bool IsScenePass(const State& s) {
    if ((s.ctx[0x00D] & 0xFFFF) != 1920 || (s.ctx[0x00D] >> 16) != 1080 || (s.ctx[0x010] & 3) == 0) {
        return false;
    }
    u32 targets = 0;
    for (u32 n = 0; n < 8; ++n) {
        if (((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0 && s.ctx[0x318 + 15 * n] != 0) {
            ++targets;
        }
    }
    return targets >= 3;
}

void Draw(State& s, u64 index_address, u32 index_count) {
    if (s.broken || !IsScenePass(s)) {
        return;
    }
    DrawCall draw;
    draw.program = (static_cast<u64>(s.sh[Pm4::kShPgmLoVs]) << 8) |
                   (static_cast<u64>(s.sh[Pm4::kShPgmLoVs + 1] & 0xFF) << 40);
    draw.user_data = &s.sh[0x04C];
    draw.index_address = index_address;
    draw.index_count = index_count;
    draw.index_bytes = s.index_type == 1 ? 4 : 2;
    draw.index_offset = static_cast<s32>(s.ctx[0x102]);
    const float x_scale = F(s.ctx[0x10F]), x_offset = F(s.ctx[0x110]);
    const float y_scale = F(s.ctx[0x111]), y_offset = F(s.ctx[0x112]);
    const float z_scale = F(s.ctx[0x113]), z_offset = F(s.ctx[0x114]);
    // Draws of one or two triangles in these passes are screen-covering helpers, not scenery.
    if (s.uconfig[0x242] != 4 || index_count <= 6 || draw.program == 0 || !(x_scale > 0.0f) ||
        y_scale == 0.0f || !EnsureMemory(s)) {
        ++s.frame_skipped;
        return;
    }
    if (index_address != 0 &&
        (index_address < s.memory_base ||
         index_address + static_cast<u64>(index_count) * draw.index_bytes > s.memory_base + s.memory_size)) {
        ++s.frame_skipped;
        return;
    }
    const bool z_minus_w_to_w = ((s.ctx[0x204] >> 19) & 1) == 0;
    if (z_minus_w_to_w && !s.g->depth_clip_control && !s.clip_warned) {
        s.clip_warned = true;
        LOG_WARN(kLog, "the game's clip space has z from -w to w and this card cannot be asked for "
                       "that: the near half of the depth range is cut off");
    }
    const VkPipeline pipeline = PipelineFor(s, draw, z_minus_w_to_w);
    if (pipeline == VK_NULL_HANDLE || s.broken) {
        ++s.frame_skipped;
        return;
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    // Which way "nearer" goes is taken from the draws that say it (less or greater). Draws that
    // test for equality rely on a depth pass this view does not draw: they get the direction of
    // the draws before them, with "or equal".
    const u32 z_function = (s.ctx[0x200] >> 4) & 7;
    if (z_function == 4 || z_function == 6) {
        s.nearer_is_greater = true;
    } else if (z_function == 1 || z_function == 3) {
        s.nearer_is_greater = false;
    }
    Vk::vkCmdSetDepthCompareOp(s.commands, s.nearer_is_greater ? VK_COMPARE_OP_GREATER_OR_EQUAL
                                                               : VK_COMPARE_OP_LESS_OR_EQUAL);
    // The game's viewport maps clip space to pixels as scale * coordinate + offset.
    const auto unit = [](float value) { return value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value; };
    VkViewport viewport{};
    viewport.x = x_offset - x_scale;
    viewport.y = y_offset - y_scale;
    viewport.width = 2.0f * x_scale;
    viewport.height = 2.0f * y_scale;
    viewport.minDepth = unit(z_minus_w_to_w ? z_offset - z_scale : z_offset);
    viewport.maxDepth = unit(z_offset + z_scale);
    Vk::vkCmdSetViewport(s.commands, 0, 1, &viewport);
    Gcn::ShaderConstants constants;
    FillConstants(s, draw, &constants);
    Vk::vkCmdPushConstants(s.commands, s.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(constants),
                           &constants);
    Vk::vkCmdBindPipeline(s.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const u32 instances = s.instances == 0 ? 1 : s.instances;
    if (index_address != 0) {
        Vk::vkCmdBindIndexBuffer(s.commands, s.memory, index_address - s.memory_base,
                                 draw.index_bytes == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        Vk::vkCmdDrawIndexed(s.commands, index_count, instances, 0, draw.index_offset, 0);
    } else {
        Vk::vkCmdDraw(s.commands, index_count, instances, static_cast<u32>(draw.index_offset), 0);
    }
    ++s.recorded_draws;
    ++s.frame_draws;
}

void SavePicture(State& s) {
    std::vector<u32> pixels(static_cast<size_t>(kWidth) * kHeight);
    for (size_t i = 0; i < pixels.size(); ++i) {
        const u8* p = s.readback_data + 4 * i;
        pixels[i] = 0xFF000000u | (static_cast<u32>(p[0]) << 16) | (static_cast<u32>(p[1]) << 8) | p[2];
    }
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[64];
    std::swprintf(name, std::size(name), L"\\gpu-%llu.png", s.frame);
    if (Png::Write(folder + name, pixels.data(), kWidth, kHeight)) {
        LOG_INFO(kLog, "frame %llu saved as local\\captures\\gpu-%llu.png", s.frame, s.frame);
    } else {
        LOG_WARN(kLog, "the picture could not be saved");
    }
}

void Present(State& s) {
    if (!s.frame_started) {
        BeginRecording(s); // a frame without scene draws still shows the cleared picture
    }
    Flush(s);
    if (s.broken) {
        return;
    }
    const bool save = Config::Get().gpu_save != 0 && s.frame == Config::Get().gpu_save;
    if (save && s.readback == VK_NULL_HANDLE) {
        void* data = nullptr;
        if (CreateHostBuffer(s, 4ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.readback,
                             &data)) {
            s.readback_data = static_cast<const u8*>(data);
        }
    }
    Host::Presenter::Target target;
    const bool show = Host::Presenter::AcquireTarget(&target);
    if (!show && !save) {
        return;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    ImageBarrier(s.side, s.colour, VK_IMAGE_ASPECT_COLOR_BIT, s.colour_layout,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    s.colour_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (show) {
        ImageBarrier(s.side, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit{};
        blit.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = VkOffset3D{static_cast<s32>(kWidth), static_cast<s32>(kHeight), 1};
        blit.dstSubresource = blit.srcSubresource;
        blit.dstOffsets[1] = VkOffset3D{static_cast<s32>(target.extent.width),
                                        static_cast<s32>(target.extent.height), 1};
        Vk::vkCmdBlitImage(s.side, s.colour, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        ImageBarrier(s.side, target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    if (save && s.readback != VK_NULL_HANDLE) {
        VkBufferImageCopy region{};
        region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = VkExtent3D{kWidth, kHeight, 1};
        Vk::vkCmdCopyImageToBuffer(s.side, s.colour, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.readback,
                                   1, &region);
    }
    Vk::vkEndCommandBuffer(s.side);
    if (!SubmitAndWait(s, s.side, show ? &target : nullptr)) {
        return;
    }
    if (show) {
        Host::Presenter::PresentTarget(target);
    }
    if (save && s.readback != VK_NULL_HANDLE) {
        SavePicture(s);
    }
}

void LogReport() {
    const State& s = GetState();
    if (!s.enabled) {
        return;
    }
    LOG_INFO(kLog, "GPU view: %llu frames, %llu draws by the card (%.0f a frame); vertex programs: "
                   "%u translated, %u not",
             s.total_frames, s.total_draws,
             s.total_frames != 0 ? static_cast<double>(s.total_draws) / s.total_frames : 0.0,
             s.made.load(), s.not_translated + s.refused.load());
    LOG_INFO(kLog, "making the vertex programs took %.0f ms of translation and %.0f ms of the "
                   "graphics driver's time, spread over %u helper threads",
             s.translate_ms, static_cast<double>(s.driver_microseconds.load()) / 1000.0, s.helpers);
    if (Config::Get().translator_check) {
        LOG_INFO(kLog, "translator check: %u programs compared with the interpreter over %llu "
                       "vertices: %u agree, %u differ; largest difference %.2g of the position's size",
                 s.checked, s.checked_vertices, s.agreed, s.checked - s.agreed, s.worst);
    }
}
const int g_report = (Runtime::AddShutdownReport(&LogReport), 0);

} // namespace

bool Enabled() {
    static const bool configured = [] {
        State& s = GetState();
        s.enabled = Config::Get().gpu_view && Init(s);
        return s.enabled;
    }();
    return configured;
}

void OnPacket(u32 header, const u32* body, u32 body_words) {
    State& s = GetState();
    const u32 op = Pm4::PacketOp(header);
    switch (op) {
    case Pm4::kOpSetShReg:
    case Pm4::kOpSetContextReg:
    case Pm4::kOpSetUconfigReg: {
        if (body_words < 2) {
            break;
        }
        u32* space = op == Pm4::kOpSetShReg ? s.sh : op == Pm4::kOpSetContextReg ? s.ctx : s.uconfig;
        const u32 first = body[0] & 0xFFFF;
        for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
            space[first + k - 1] = body[k];
        }
        break;
    }
    case Pm4::kOpNop:
        if (body_words >= 2 && (body[0] & 0xFFFF0000u) == Pm4::kMarkContextUpdate) {
            const u32 first = body[0] & 0xFFFF;
            for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                s.ctx[first + k - 1] = body[k];
            }
        }
        break;
    case Pm4::kOpIndexType:
        if (body_words >= 1) {
            s.index_type = body[0] & 3;
        }
        break;
    case Pm4::kOpNumInstances:
        if (body_words >= 1) {
            s.instances = body[0];
        }
        break;
    case Pm4::kOpDrawIndex2:
        if (body_words >= 4) {
            Draw(s, body[1] | (static_cast<u64>(body[2]) << 32), body[3]);
        }
        break;
    case Pm4::kOpDrawIndexAuto:
        if (body_words >= 1) {
            Draw(s, 0, body[0]);
        }
        break;
    default:
        break;
    }
}

void OnSubmitEnd() {
    State& s = GetState();
    if (!s.broken && s.recording && s.recorded_draws != 0) {
        Flush(s);
    }
}

void OnFlip() {
    State& s = GetState();
    if (s.broken) {
        return;
    }
    Present(s);
    s.total_draws += s.frame_draws;
    s.total_frames += 1;
    const ULONGLONG now = GetTickCount64();
    if (now - s.last_log >= 10000) {
        s.last_log = now;
        LOG_INFO(kLog, "frame %llu: %u scene draws by the card, %u left out (%u of them waiting "
                       "for a pipeline); %u vertex programs translated, %u not",
                 s.frame, s.frame_draws, s.frame_skipped, s.frame_waiting, s.made.load(),
                 s.not_translated + s.refused.load());
    }
    if (s.first_scene_frame == 0 && s.frame_draws + s.frame_waiting != 0) {
        s.first_scene_frame = s.frame;
    }
    if (s.first_complete_frame == 0 && s.frame_draws != 0 && s.frame_waiting == 0) {
        s.first_complete_frame = s.frame;
        LOG_INFO(kLog, "frame %llu is the first with every pipeline ready (%u draws); the first "
                       "scene draw came in frame %llu",
                 s.frame, s.frame_draws, s.first_scene_frame);
    }
    s.frame += 1;
    s.frame_started = false;
    s.frame_draws = s.frame_skipped = s.frame_waiting = 0;
}

} // namespace Gpu::Renderer
