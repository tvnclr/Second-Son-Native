// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/renderer.h"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <compare>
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
#include "gpu/textures.h"
#include "host/presenter.h"
#include "kernel/memory.h"
#include "libs/gnm_pm4.h"

// Register numbers used here (the GPU's, relative to their space):
//
//   context  0x00D screen scissor bottom-right     0x010 depth info (bits 0..1: 0 = no depth)
//            0x08E colour target write masks, four bits a target
//            0x102 number added to every index
//            0x10F..0x114 viewport: x scale, x offset, y scale, y offset, z scale, z offset
//            0x191 + n which vertex parameter feeds pixel attribute n
//            0x1B3 / 0x1B4 what the rasteriser hands the pixel program, and in which registers
//            0x1C5 how the pixel program packs each colour it writes, four bits a target
//            0x200 depth control (bits 4..6: compare function, 4 and 6 = "greater")
//            0x204 clipping control (bit 19: clip space z runs from 0 to w; clear: from -w to w)
//            0x318 + 15 * n colour target n: address / 256; + 4: its format word
//   shader   0x008 / 0x009 pixel program address, 0x00C..0x01B its 16 user-data registers
//            0x048 / 0x049 vertex program address, 0x04C..0x05B its 16 user-data registers
//   user     0x242 primitive type (4 = triangle list)
namespace Gpu::Renderer {
namespace {

using Host::Presenter::Graphics;

constexpr const char* kLog = "gpu.render";
constexpr u32 kSpaceSize = 0x400;
constexpr u32 kWidth = 1920; // the game's own picture size
constexpr u32 kHeight = 1080;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr u32 kCheckVertices = 255; // vertices compared per program by translator_check
constexpr u32 kMaxTargets = 8;

struct VertexVariant {
    std::vector<u32> spirv;
    u32 parameters = 0;
};

struct VertexProgram {
    bool known = false;
    bool failed = false;
    s32 call_register = -1;
    std::map<u64, VertexVariant> variants; // by the address of the subroutine it calls
};

struct PixelVariant {
    bool ok = false;
    std::vector<u32> spirv;
    u32 targets = 0;
};

struct PixelProgram {
    bool analysed = false;
    Gcn::PixelInfo info;
    std::map<u64, PixelVariant> variants; // by the GPU state the translation depends on
};

// Everything a pipeline is made from. The graphics driver needs a few tenths of a second to make
// one, so helper threads do that; until a pipeline is ready, the draws that need it are left out
// and the game does not wait.
struct PipelineKey {
    const VertexVariant* vertex = nullptr;
    const PixelVariant* pixel = nullptr;         // null: the stand-in pixel program
    std::array<VkFormat, kMaxTargets> formats{}; // per colour target; undefined = none
    u32 write_mask = 0;                          // four bits a target
    bool z_minus_w_to_w = false;                 // the game's clip space
    bool capture = false;                        // for translator_check: positions into a buffer
    auto operator<=>(const PipelineKey&) const = default;
};

struct Pipeline {
    enum : u8 { kWaiting, kReady, kRefused };
    std::atomic<u8> state{kWaiting};
    std::atomic<VkPipeline> pipeline{VK_NULL_HANDLE};
};

struct Job {
    Pipeline* pipeline;
    PipelineKey key;
};

// A picture the game draws into, known by its address in the game's memory.
struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    u64 cleared_in_frame = 0;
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
    VkDescriptorSet memory_set = VK_NULL_HANDLE;
    VkDescriptorSet texture_set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule stand_in = VK_NULL_HANDLE;
    Target depth;
    Target blank;           // shown when a frame has no scene draws
    Target capture_picture; // gpu_save: the shown picture as 8-bit colours
    Textures::Cache textures;

    // The game's memory as the card sees it.
    VkBuffer memory = VK_NULL_HANDLE;
    u64 memory_base = 0, memory_size = 0;
    bool memory_failed = false;

    // What is being recorded into `commands`.
    bool recording = false; // `commands` is open
    bool in_scope = false;  // inside a rendering scope
    std::array<Target*, kMaxTargets> scope_targets{};
    u32 recorded_draws = 0;
    Target* shown = nullptr; // what goes to the window at the end of the frame

    std::map<u64, VertexProgram> vertex_programs;
    std::map<u64, PixelProgram> pixel_programs;
    std::map<PipelineKey, Pipeline> pipelines;
    std::map<u64, Target> targets;

    // Work for the helper threads that make pipelines.
    SRWLOCK jobs_lock = SRWLOCK_INIT;
    CONDITION_VARIABLE jobs_wake = CONDITION_VARIABLE_INIT;
    std::deque<Job> jobs;
    u32 helpers = 0;
    std::atomic<u32> made{0}, refused{0};
    std::atomic<u64> driver_microseconds{0};

    // translator_check
    VkBuffer capture = VK_NULL_HANDLE;
    const float* capture_data = nullptr;
    u32 checked = 0, agreed = 0;
    u64 checked_vertices = 0;
    double worst = 0;

    VkBuffer readback = VK_NULL_HANDLE;
    const u8* readback_data = nullptr;

    u32 frame_draws = 0, frame_skipped = 0, frame_waiting = 0, frame_stand_in = 0;
    u64 total_draws = 0, total_frames = 0;
    u32 vertex_translated = 0, vertex_failed = 0, pixel_translated = 0, pixel_failed = 0;
    double translate_ms = 0;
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

bool CreateTarget(State& s, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                  Target* out) {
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
    if (!Check(s, Vk::vkCreateImage(g.device, &info, nullptr, &out->image), "vkCreateImage")) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetImageMemoryRequirements(g.device, out->image, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory block = VK_NULL_HANDLE;
    if (!Check(s, Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block), "image memory") ||
        !Check(s, Vk::vkBindImageMemory(g.device, out->image, block, 0), "vkBindImageMemory")) {
        return false;
    }
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = out->image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = VkImageSubresourceRange{aspect, 0, 1, 0, 1};
    out->format = format;
    out->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return Check(s, Vk::vkCreateImageView(g.device, &view, nullptr, &out->view), "vkCreateImageView");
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

// The stand-in pixel program, for draws whose own pixel program is not translated: a grey that
// says how much the surface faces the viewer, fading to a haze colour with distance. The
// surface's direction comes from how the view-space position changes from pixel to pixel, so it
// needs nothing from the vertex program but the position.
std::vector<u32> BuildStandInProgram() {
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

void ImageBarrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect,
                  VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = barrier.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = VkImageSubresourceRange{aspect, 0, 1, 0, 1};
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void MoveTo(VkCommandBuffer commands, Target& target, VkImageLayout layout, bool keep_contents = true) {
    if (target.layout != layout) {
        ImageBarrier(commands, target.image,
                     target.format == kDepthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                     keep_contents ? target.layout : VK_IMAGE_LAYOUT_UNDEFINED, layout);
        target.layout = layout;
    }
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
    if (g.push_constant_bytes < sizeof(Gcn::ShaderConstants)) {
        LOG_ERROR(kLog, "the graphics card takes %u bytes of per-draw constants and %zu are needed: "
                        "no GPU view",
                  g.push_constant_bytes, sizeof(Gcn::ShaderConstants));
        return false;
    }
    Host::Presenter::TakeOver();
    Host::Presenter::SetStatus(L"cena do jogo desenhada pela placa de vídeo");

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

    // What translated programs expect around them (gcn_spirv.h): the game's memory in set 0, the
    // textures and samplers in set 1, and the per-draw constants.
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding memory_binding{};
    memory_binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    memory_binding.descriptorCount = 1;
    memory_binding.stageFlags = stages;
    VkDescriptorSetLayoutBinding texture_bindings[2] = {};
    texture_bindings[0].binding = 0;
    texture_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    texture_bindings[0].descriptorCount = Gcn::kTextureSlots;
    texture_bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    texture_bindings[1].binding = 1;
    texture_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    texture_bindings[1].descriptorCount = Gcn::kSamplerSlots;
    texture_bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo memory_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    memory_layout.bindingCount = 1;
    memory_layout.pBindings = &memory_binding;
    VkDescriptorSetLayoutCreateInfo texture_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    texture_layout.bindingCount = 2;
    texture_layout.pBindings = texture_bindings;
    const VkDescriptorPoolSize pool_sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
                                               {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, Gcn::kTextureSlots},
                                               {VK_DESCRIPTOR_TYPE_SAMPLER, Gcn::kSamplerSlots}};
    VkDescriptorPoolCreateInfo descriptor_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool.maxSets = 2;
    descriptor_pool.poolSizeCount = static_cast<u32>(std::size(pool_sizes));
    descriptor_pool.pPoolSizes = pool_sizes;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSetLayout layouts[2] = {};
    if (!Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &memory_layout, nullptr, &layouts[0]),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &texture_layout, nullptr, &layouts[1]),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorPool(g.device, &descriptor_pool, nullptr, &descriptors),
               "vkCreateDescriptorPool")) {
        return false;
    }
    VkDescriptorSet sets[2] = {};
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set.descriptorPool = descriptors;
    set.descriptorSetCount = 2;
    set.pSetLayouts = layouts;
    VkPushConstantRange range{stages, 0, sizeof(Gcn::ShaderConstants)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 2;
    layout.pSetLayouts = layouts;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!Check(s, Vk::vkAllocateDescriptorSets(g.device, &set, sets), "vkAllocateDescriptorSets") ||
        !Check(s, Vk::vkCreatePipelineLayout(g.device, &layout, nullptr, &s.layout),
               "vkCreatePipelineLayout")) {
        return false;
    }
    s.memory_set = sets[0];
    s.texture_set = sets[1];

    s.stand_in = CreateModule(s, BuildStandInProgram());
    if (s.stand_in == VK_NULL_HANDLE) {
        s.broken = true;
        return false;
    }
    const VkImageUsageFlags colour_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!CreateTarget(s, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                      VK_IMAGE_ASPECT_DEPTH_BIT, &s.depth) ||
        !CreateTarget(s, VK_FORMAT_R8G8B8A8_UNORM, colour_usage, VK_IMAGE_ASPECT_COLOR_BIT, &s.blank) ||
        !CreateTarget(s, VK_FORMAT_R8G8B8A8_UNORM, colour_usage, VK_IMAGE_ASPECT_COLOR_BIT,
                      &s.capture_picture)) {
        return false;
    }
    Textures::Setup setup;
    setup.graphics = s.g;
    setup.pool = s.pool;
    setup.descriptor_set = s.texture_set;
    if (!s.textures.Start(setup)) {
        s.broken = true;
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
    LOG_INFO(kLog, "GPU view on: the scene is drawn by the graphics card, %ux%u, showing colour "
                   "target %u of the scene passes",
             kWidth, kHeight, Config::Get().gpu_target);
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
    write.dstSet = s.memory_set;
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

void EndScope(State& s) {
    if (s.in_scope) {
        Vk::vkCmdEndRendering(s.commands);
        s.in_scope = false;
    }
}

// Sends what was recorded to the card and waits for it.
void Flush(State& s) {
    if (!s.recording) {
        return;
    }
    EndScope(s);
    Vk::vkEndCommandBuffer(s.commands);
    s.recording = false;
    SubmitAndWait(s, s.commands, nullptr);
}

void BeginRecording(State& s) {
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.commands, 0);
    Vk::vkBeginCommandBuffer(s.commands, &begin);
    const VkDescriptorSet sets[2] = {s.memory_set, s.texture_set};
    Vk::vkCmdBindDescriptorSets(s.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0,
                                nullptr);
    s.recording = true;
    s.in_scope = false;
    s.recorded_draws = 0;
}

// Starts drawing into `targets` (and the depth picture). A picture is cleared the first time a
// frame draws into it.
void BeginScope(State& s, const std::array<Target*, kMaxTargets>& targets) {
    EndScope(s);
    VkRenderingAttachmentInfo colours[kMaxTargets] = {};
    u32 count = 0;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        colours[n].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        Target* target = targets[n];
        if (target == nullptr) {
            continue;
        }
        const bool clear = target->cleared_in_frame != s.frame;
        target->cleared_in_frame = s.frame;
        MoveTo(s.commands, *target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, !clear);
        colours[n].imageView = target->view;
        colours[n].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colours[n].loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        colours[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        count = n + 1;
    }
    const bool clear_depth = s.depth.cleared_in_frame != s.frame;
    s.depth.cleared_in_frame = s.frame;
    MoveTo(s.commands, s.depth, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, !clear_depth);
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = s.depth.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = VkClearDepthStencilValue{s.nearer_is_greater ? 0.0f : 1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = VkRect2D{{0, 0}, {kWidth, kHeight}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = count;
    rendering.pColorAttachments = colours;
    rendering.pDepthAttachment = &depth;
    Vk::vkCmdBeginRendering(s.commands, &rendering);
    const VkRect2D scissor{{0, 0}, {kWidth, kHeight}};
    Vk::vkCmdSetScissor(s.commands, 0, 1, &scissor);
    s.in_scope = true;
    s.scope_targets = targets;
}

VkPipeline CreatePipeline(State& s, VkShaderModule vertex, VkShaderModule fragment, const PipelineKey& key) {
    const Graphics& g = *s.g;
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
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
    if (key.z_minus_w_to_w && g.depth_clip_control) {
        viewport.pNext = &clip;
    }
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    raster.rasterizerDiscardEnable = key.capture ? VK_TRUE : VK_FALSE;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    VkPipelineColorBlendAttachmentState attachments[kMaxTargets] = {};
    u32 count = 0;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (key.formats[n] != VK_FORMAT_UNDEFINED) {
            attachments[n].colorWriteMask = (key.write_mask >> (4 * n)) & 0xF; // same bit order
            count = n + 1;
        }
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = count;
    blend.pAttachments = attachments;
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
    if (key.capture) {
        info.stageCount = 1;
    } else {
        rendering.colorAttachmentCount = count;
        rendering.pColorAttachmentFormats = key.formats.data();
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

// The pipeline for `key`, made here and now.
VkPipeline MakePipeline(State& s, const PipelineKey& key) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkShaderModule vertex = CreateModule(s, key.vertex->spirv);
    const VkShaderModule fragment =
        key.pixel != nullptr ? CreateModule(s, key.pixel->spirv) : VK_NULL_HANDLE;
    if (vertex != VK_NULL_HANDLE && (key.pixel == nullptr || fragment != VK_NULL_HANDLE)) {
        pipeline = CreatePipeline(s, vertex, key.pixel != nullptr ? fragment : s.stand_in, key);
    }
    if (vertex != VK_NULL_HANDLE) {
        Vk::vkDestroyShaderModule(s.g->device, vertex, nullptr);
    }
    if (fragment != VK_NULL_HANDLE) {
        Vk::vkDestroyShaderModule(s.g->device, fragment, nullptr);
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
        const Job job = s.jobs.front();
        s.jobs.pop_front();
        ReleaseSRWLockExclusive(&s.jobs_lock);

        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
        const VkPipeline pipeline = MakePipeline(s, job.key);
        QueryPerformanceCounter(&end);
        s.driver_microseconds.fetch_add(
            static_cast<u64>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart),
            std::memory_order_relaxed);
        if (pipeline == VK_NULL_HANDLE) {
            LOG_WARN(kLog, "the card did not take a pair of translated programs; their draws are "
                           "left out");
            s.refused.fetch_add(1, std::memory_order_relaxed);
            job.pipeline->state.store(Pipeline::kRefused, std::memory_order_release);
        } else {
            s.made.fetch_add(1, std::memory_order_relaxed);
            job.pipeline->pipeline.store(pipeline, std::memory_order_relaxed);
            job.pipeline->state.store(Pipeline::kReady, std::memory_order_release);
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
    s.jobs.push_back(job);
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeConditionVariable(&s.jobs_wake);
}

void DumpShader(const char* stage, u64 program, u64 variant, const std::vector<u32>& words) {
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures\\spirv";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\%hs_%llx_%llx.spv", stage, program, variant);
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
    VertexVariant variant;
    variant.spirv = translation.spirv;
    PipelineKey key;
    key.vertex = &variant;
    key.z_minus_w_to_w = z_minus_w_to_w;
    key.capture = true;
    const VkPipeline pipeline = MakePipeline(s, key);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    const u32 count = (draw.index_count < kCheckVertices ? draw.index_count : kCheckVertices) / 3 * 3;
    Gcn::ShaderConstants constants{};
    std::memcpy(constants.vertex_user_data, draw.user_data, sizeof(constants.vertex_user_data));
    constants.memory_base = static_cast<u32>(s.memory_base);
    constants.memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
    const bool was_recording = s.recording;
    Flush(s); // the capture uses the queue: what was recorded goes first
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = VkRect2D{{0, 0}, {1, 1}};
    rendering.layerCount = 1;
    Vk::vkCmdBeginRendering(s.side, &rendering);
    Vk::vkCmdBindPipeline(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    Vk::vkCmdBindDescriptorSets(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 1, &s.memory_set,
                                0, nullptr);
    Vk::vkCmdPushConstants(s.side, s.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(constants), &constants);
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
    if (was_recording && !s.broken) {
        BeginRecording(s);
    }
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
    }
}

double MillisecondsSince(const LARGE_INTEGER& start) {
    LARGE_INTEGER frequency, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - start.QuadPart) * 1000.0 /
           static_cast<double>(frequency.QuadPart);
}

// The translation of the vertex program a draw uses, or null.
const VertexVariant* VertexFor(State& s, const DrawCall& draw, bool z_minus_w_to_w) {
    VertexProgram& program = s.vertex_programs[draw.program];
    if (program.failed) {
        return nullptr;
    }
    if (program.known) {
        u64 subroutine = 0;
        if (program.call_register >= 0) {
            subroutine = draw.user_data[program.call_register] |
                         (static_cast<u64>(draw.user_data[program.call_register + 1]) << 32);
        }
        const auto found = program.variants.find(subroutine);
        if (found != program.variants.end()) {
            return &found->second;
        }
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    Gcn::Translation translation = Gcn::TranslateVertexProgram(draw.program, draw.user_data, false);
    s.translate_ms += MillisecondsSince(start);
    if (!translation.ok) {
        LOG_WARN(kLog, "vertex program at %#llx is not translated: %s; its draws are left out",
                 draw.program, translation.error.c_str());
        program.failed = true;
        ++s.vertex_failed;
        return nullptr;
    }
    program.known = true;
    program.call_register = translation.call_register;
    VertexVariant& variant = program.variants[translation.call_target];
    variant.spirv = std::move(translation.spirv);
    variant.parameters = translation.parameters;
    ++s.vertex_translated;
    LOG_DEBUG(kLog, "vertex program %#llx (+ subroutine %#llx): %u instructions, %u block(s), %zu "
                    "words of SPIR-V%s",
              draw.program, translation.call_target, translation.instructions, translation.blocks,
              variant.spirv.size(), translation.reads_textures ? ", reads textures (as zero)" : "");
    if (Config::Get().shader_dump) {
        DumpShader("vs", draw.program, translation.call_target, variant.spirv);
    }
    if (Config::Get().translator_check) {
        CompareWithInterpreter(s, draw, z_minus_w_to_w);
    }
    return &variant;
}

u64 Mix(u64 hash, u64 value) { return (hash ^ value) * 0x100000001B3ull; }

// The translation of the pixel program the registers name, for the state they hold, with the
// textures and samplers it uses put on the card. Null when the stand-in has to do.
const PixelVariant* PixelFor(State& s, const VertexVariant& vertex, Gcn::ShaderConstants* constants) {
    const u64 address = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                        (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    if (address == 0) {
        return nullptr;
    }
    PixelProgram& program = s.pixel_programs[address];
    if (!program.analysed) {
        program.analysed = true;
        program.info = Gcn::AnalyzePixelProgram(address);
        if (!program.info.ok) {
            LOG_WARN(kLog, "pixel program at %#llx is not translated: %s; the stand-in draws instead",
                     address, program.info.error.c_str());
            ++s.pixel_failed;
        }
    }
    if (!program.info.ok) {
        return nullptr;
    }
    const u32* user_data = &s.sh[Pm4::kShPgmLoPs + 4];
    std::vector<Gcn::TextureWords> textures;
    std::vector<Gcn::SamplerWords> samplers;
    if (!Gcn::ReadPixelResources(program.info.resources, user_data, &textures, &samplers)) {
        return nullptr;
    }
    Gcn::PixelSetup setup{};
    u64 key = 0xCBF29CE484222325ull;
    u32 needed = 0; // vertex parameters the program reads
    for (u32 n = 0; n < 32; ++n) {
        if ((program.info.attributes & (1u << n)) != 0) {
            setup.input_control[n] = s.ctx[0x191 + n] & 0x73F;
            key = Mix(key, setup.input_control[n] | (static_cast<u64>(n) << 32));
            if ((setup.input_control[n] & 0x20) == 0) {
                needed |= 1u << (setup.input_control[n] & 0x1F);
            }
        }
    }
    setup.input_layout = s.ctx[0x1B4] != 0 ? s.ctx[0x1B4] : s.ctx[0x1B3];
    setup.export_formats = s.ctx[0x1C5];
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (s.ctx[0x318 + 15 * n] != 0 && ((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0) {
            setup.targets |= 1u << n;
        }
    }
    key = Mix(Mix(Mix(key, setup.input_layout), setup.export_formats), setup.targets);
    for (size_t i = 0; i < textures.size(); ++i) {
        setup.texture_kind[i] = Textures::Kind(textures[i]);
        key = Mix(key, setup.texture_kind[i]);
    }
    if ((vertex.parameters & needed) != needed) {
        return nullptr; // the vertex program does not provide what this one reads
    }
    auto found = program.variants.find(key);
    if (found == program.variants.end()) {
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        Gcn::Translation translation = Gcn::TranslatePixelProgram(address, setup);
        s.translate_ms += MillisecondsSince(start);
        found = program.variants.emplace(std::piecewise_construct, std::forward_as_tuple(key),
                                         std::forward_as_tuple()).first;
        PixelVariant& variant = found->second;
        variant.ok = translation.ok;
        if (!translation.ok) {
            LOG_WARN(kLog, "pixel program at %#llx is not translated: %s; the stand-in draws instead",
                     address, translation.error.c_str());
            ++s.pixel_failed;
        } else {
            variant.spirv = std::move(translation.spirv);
            variant.targets = translation.targets;
            ++s.pixel_translated;
            LOG_DEBUG(kLog, "pixel program %#llx: %u instructions, %u block(s), %zu words of SPIR-V, "
                            "%zu texture(s), %zu sampler(s), colour targets %#x%s",
                      address, translation.instructions, translation.blocks, variant.spirv.size(),
                      textures.size(), samplers.size(), translation.targets,
                      translation.reads_textures ? ", some texture reads give zero" : "");
            if (Config::Get().shader_dump) {
                DumpShader("ps", address, key, variant.spirv);
            }
        }
    }
    if (!found->second.ok) {
        return nullptr;
    }
    std::memcpy(constants->pixel_user_data, user_data, sizeof(constants->pixel_user_data));
    for (size_t i = 0; i < textures.size(); ++i) {
        if (setup.texture_kind[i] != Gcn::kTextureNone && s.recording && !s.textures.Known(textures[i])) {
            Flush(s); // a new texture is sent to the card on the queue: recorded draws go first
        }
        constants->texture_slot[i] = static_cast<u16>(s.textures.Slot(textures[i]));
    }
    for (size_t i = 0; i < samplers.size(); ++i) {
        constants->sampler_slot[i] = static_cast<u8>(s.textures.SamplerSlot(samplers[i]));
    }
    return &found->second;
}

// The Vulkan format for a colour target's format word (bits 2..6: layout, bits 8..10: number
// type, where 6 is sRGB and 7 float). Layouts not listed draw into 16-bit floats.
VkFormat TargetFormat(u32 info) {
    const u32 layout = (info >> 2) & 0x1F, number = (info >> 8) & 7;
    const bool is_float = number == 7;
    switch (layout) {
    case 1: return VK_FORMAT_R8_UNORM;
    case 2: return is_float ? VK_FORMAT_R16_SFLOAT : VK_FORMAT_R16_UNORM;
    case 3: return VK_FORMAT_R8G8_UNORM;
    case 4: return VK_FORMAT_R32_SFLOAT;
    case 5: return is_float ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16_UNORM;
    case 7: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 8:
    case 9: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 10: return number == 6 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    case 11: return VK_FORMAT_R32G32_SFLOAT;
    case 12: return is_float ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R16G16B16A16_UNORM;
    case 14: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return VK_FORMAT_R16G16B16A16_SFLOAT;
    }
}

// The picture behind colour target `n` of the registers, or null when the draw does not write it.
Target* TargetFor(State& s, u32 n) {
    const u64 address = static_cast<u64>(s.ctx[0x318 + 15 * n]) << 8;
    if (address == 0 || ((s.ctx[0x08E] >> (4 * n)) & 0xF) == 0) {
        return nullptr;
    }
    const VkFormat format = TargetFormat(s.ctx[0x31C + 15 * n]);
    Target& target = s.targets[address ^ (static_cast<u64>(format) << 44)];
    if (target.image == VK_NULL_HANDLE) {
        if (!CreateTarget(s, format,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, &target)) {
            return nullptr;
        }
        LOG_INFO(kLog, "colour target at %#llx (slot %u of a scene pass): format word %#x, drawn as "
                       "Vulkan format %d",
                 address, n, s.ctx[0x31C + 15 * n], static_cast<int>(format));
    }
    return &target;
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
    const VertexVariant* vertex = VertexFor(s, draw, z_minus_w_to_w);
    if (vertex == nullptr || s.broken) {
        ++s.frame_skipped;
        return;
    }
    Gcn::ShaderConstants constants{};
    std::memcpy(constants.vertex_user_data, draw.user_data, sizeof(constants.vertex_user_data));
    constants.memory_base = static_cast<u32>(s.memory_base);
    constants.memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
    const PixelVariant* pixel = Config::Get().gpu_stand_in ? nullptr : PixelFor(s, *vertex, &constants);
    if (s.broken) {
        return;
    }

    // The pictures the draw writes, and the pipeline that goes with them.
    std::array<Target*, kMaxTargets> targets{};
    PipelineKey key;
    key.vertex = vertex;
    key.pixel = pixel;
    key.z_minus_w_to_w = z_minus_w_to_w;
    bool first = true;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        targets[n] = TargetFor(s, n);
        if (targets[n] == nullptr) {
            continue;
        }
        key.formats[n] = targets[n]->format;
        // The stand-in writes one colour: it goes to the first target, the others stay as they are.
        if (pixel != nullptr ? (pixel->targets & (1u << n)) != 0 : first) {
            key.write_mask |= (pixel != nullptr ? (s.ctx[0x08E] >> (4 * n)) & 0xF : 0xFu) << (4 * n);
        }
        first = false;
    }
    if (s.broken) {
        return;
    }
    auto found = s.pipelines.find(key);
    if (found == s.pipelines.end()) {
        found = s.pipelines.emplace(std::piecewise_construct, std::forward_as_tuple(key),
                                    std::forward_as_tuple()).first;
        QueuePipeline(s, Job{&found->second, key});
    }
    const u8 state = found->second.state.load(std::memory_order_acquire);
    if (state != Pipeline::kReady) {
        s.frame_waiting += state == Pipeline::kWaiting ? 1 : 0;
        ++s.frame_skipped;
        return;
    }
    const VkPipeline pipeline = found->second.pipeline.load(std::memory_order_relaxed);

    if (!s.recording) {
        BeginRecording(s);
    }
    if (!s.in_scope || targets != s.scope_targets) {
        BeginScope(s, targets);
    }
    const u32 wanted = Config::Get().gpu_target;
    if (wanted < kMaxTargets && targets[wanted] != nullptr) {
        s.shown = targets[wanted];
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
    Vk::vkCmdPushConstants(s.commands, s.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(constants), &constants);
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
    s.frame_stand_in += pixel == nullptr ? 1 : 0;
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

void Blit(VkCommandBuffer commands, VkImage from, VkImage to, VkExtent2D to_size) {
    VkImageBlit blit{};
    blit.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = VkOffset3D{static_cast<s32>(kWidth), static_cast<s32>(kHeight), 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[1] = VkOffset3D{static_cast<s32>(to_size.width), static_cast<s32>(to_size.height), 1};
    Vk::vkCmdBlitImage(commands, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
}

void Present(State& s) {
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
    Host::Presenter::Target window;
    const bool show = Host::Presenter::AcquireTarget(&window);
    if (!show && !save) {
        return;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    Target* picture = s.shown;
    if (picture == nullptr) { // no scene draws in this frame: a dark picture
        picture = &s.blank;
        MoveTo(s.side, s.blank, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        const VkClearColorValue dark{{0.10f, 0.11f, 0.14f, 1.0f}};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        Vk::vkCmdClearColorImage(s.side, s.blank.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dark, 1,
                                 &whole);
    }
    MoveTo(s.side, *picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (show) {
        ImageBarrier(s.side, window.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        Blit(s.side, picture->image, window.image, window.extent);
        ImageBarrier(s.side, window.image, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    if (save && s.readback != VK_NULL_HANDLE) {
        // Through an 8-bit picture, whatever the format of the one shown.
        MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        Blit(s.side, picture->image, s.capture_picture.image, VkExtent2D{kWidth, kHeight});
        MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = VkExtent3D{kWidth, kHeight, 1};
        Vk::vkCmdCopyImageToBuffer(s.side, s.capture_picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   s.readback, 1, &region);
    }
    Vk::vkEndCommandBuffer(s.side);
    if (!SubmitAndWait(s, s.side, show ? &window : nullptr)) {
        return;
    }
    if (show) {
        Host::Presenter::PresentTarget(window);
    }
    if (save && s.readback != VK_NULL_HANDLE) {
        SavePicture(s);
    }
}

void LogReport() {
    State& s = GetState();
    if (!s.enabled) {
        return;
    }
    LOG_INFO(kLog, "GPU view: %llu frames, %llu draws by the card (%.0f a frame); translated: %u "
                   "vertex and %u pixel programs (not: %u and %u); %u pipelines made, %u refused",
             s.total_frames, s.total_draws,
             s.total_frames != 0 ? static_cast<double>(s.total_draws) / s.total_frames : 0.0,
             s.vertex_translated, s.pixel_translated, s.vertex_failed, s.pixel_failed, s.made.load(),
             s.refused.load());
    LOG_INFO(kLog, "making the programs took %.0f ms of translation and %.0f ms of the graphics "
                   "driver's time, spread over %u helper threads",
             s.translate_ms, static_cast<double>(s.driver_microseconds.load()) / 1000.0, s.helpers);
    if (Config::Get().translator_check) {
        LOG_INFO(kLog, "translator check: %u programs compared with the interpreter over %llu "
                       "vertices: %u agree, %u differ; largest difference %.2g of the position's size",
                 s.checked, s.checked_vertices, s.agreed, s.checked - s.agreed, s.worst);
    }
    s.textures.LogReport();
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
        LOG_INFO(kLog, "frame %llu: %u scene draws by the card (%u with the stand-in pixel program), "
                       "%u left out (%u of them waiting for a pipeline)",
                 s.frame, s.frame_draws, s.frame_stand_in, s.frame_skipped, s.frame_waiting);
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
    s.shown = nullptr;
    s.frame_draws = s.frame_skipped = s.frame_waiting = s.frame_stand_in = 0;
}

} // namespace Gpu::Renderer
