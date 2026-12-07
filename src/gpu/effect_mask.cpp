// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/effect_mask.h"

#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "gpu/spirv.h"

namespace Gpu {
namespace {

struct Push {
    float low, high, step_x, step_y;
};

std::vector<u32> Triangle() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_int = m.Int();
    const Id t_vec2 = m.Vector(t_float, 2), t_vec4 = m.Vector(t_float, 4);
    const Id index = m.Global(t_int, spv::StorageClassInput);
    m.Decorate(index, spv::DecorationBuiltIn, {spv::BuiltInVertexIndex});
    const Id position = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(position, spv::DecorationBuiltIn, {spv::BuiltInPosition});
    const Id uv = m.Global(t_vec2, spv::StorageClassOutput);
    m.Decorate(uv, spv::DecorationLocation, {0});
    const Id main = m.BeginFunction(m.Void());
    const Id vertex = m.Load(t_int, index);
    const Id x = m.Op(spv::OpSelect, t_float, {m.Op(spv::OpIEqual, m.Bool(), {vertex, m.ConstI(1)}),
                                              m.ConstF(2.0f), m.ConstF(0.0f)});
    const Id y = m.Op(spv::OpSelect, t_float, {m.Op(spv::OpIEqual, m.Bool(), {vertex, m.ConstI(2)}),
                                              m.ConstF(2.0f), m.ConstF(0.0f)});
    const Id clip_x = m.Op(spv::OpFSub, t_float, {m.Op(spv::OpFMul, t_float, {x, m.ConstF(2.0f)}), m.ConstF(1.0f)});
    const Id clip_y = m.Op(spv::OpFSub, t_float, {m.Op(spv::OpFMul, t_float, {y, m.ConstF(2.0f)}), m.ConstF(1.0f)});
    m.Store(position, m.Op(spv::OpCompositeConstruct, t_vec4, {clip_x, clip_y, m.ConstF(0.0f), m.ConstF(1.0f)}));
    m.Store(uv, m.Op(spv::OpCompositeConstruct, t_vec2, {x, y}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelVertex, main, "main");
    return m.Assemble();
}

// mask = smoothstep(low, high, max(now - before, 0).max / (now.max + 0.02))
std::vector<u32> Fragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_vec2 = m.Vector(t_float, 2), t_vec4 = m.Vector(t_float, 4);
    const Id t_image = m.Type(spv::OpTypeImage, {t_float, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown});
    const Id t_sampler = m.Type(spv::OpTypeSampledImage, {t_image});
    Id sources[2];
    for (u32 i = 0; i < 2; ++i) {
        sources[i] = m.Global(t_sampler, spv::StorageClassUniformConstant);
        m.Decorate(sources[i], spv::DecorationDescriptorSet, {0});
        m.Decorate(sources[i], spv::DecorationBinding, {i});
    }
    const Id uv_in = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv_in, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < 4; ++i) {
        m.MemberDecorate(t_push, i, spv::DecorationOffset, {4 * i});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);

    const Id main = m.BeginFunction(m.Void());
    const auto pushed = [&](u32 member) {
        return m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                    {push, m.ConstU(member)}));
    };
    const Id uv = m.Load(t_vec2, uv_in);
    const Id none = m.ConstComposite(t_vec4, {m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f)});
    const auto largest = [&](Id v) {
        const Id r = m.Op(spv::OpCompositeExtract, t_float, {v, 0});
        const Id g = m.Op(spv::OpCompositeExtract, t_float, {v, 1});
        const Id b = m.Op(spv::OpCompositeExtract, t_float, {v, 2});
        return m.Ext(GLSLstd450NMax, t_float, {r, m.Ext(GLSLstd450NMax, t_float, {g, b})});
    };
    // The part one place added; the largest of the pixel and its four neighbours a pixel away (an
    // ember is smaller than a pixel of the small scene, and DLSS's history of it spreads a little).
    const auto part_at = [&](Id at) {
        const Id before = m.Op(spv::OpImageSampleExplicitLod, t_vec4,
                               {m.Load(t_sampler, sources[0]), at, spv::ImageOperandsLodMask, m.ConstF(0.0f)});
        const Id now = m.Op(spv::OpImageSampleExplicitLod, t_vec4,
                            {m.Load(t_sampler, sources[1]), at, spv::ImageOperandsLodMask, m.ConstF(0.0f)});
        const Id added = m.Ext(GLSLstd450NMax, t_vec4, {m.Op(spv::OpFSub, t_vec4, {now, before}), none});
        const Id whole = m.Op(spv::OpFAdd, t_float, {m.Ext(GLSLstd450NMax, t_float, {largest(now), m.ConstF(0.0f)}),
                                                    m.ConstF(0.02f)});
        return m.Op(spv::OpFDiv, t_float, {largest(added), whole});
    };
    const Id step_x = pushed(2), step_y = pushed(3);
    Id part = part_at(uv);
    const float kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto& side : kSides) {
        const Id offset = m.Op(spv::OpCompositeConstruct, t_vec2,
                               {m.Op(spv::OpFMul, t_float, {step_x, m.ConstF(side[0])}),
                                m.Op(spv::OpFMul, t_float, {step_y, m.ConstF(side[1])})});
        part = m.Ext(GLSLstd450NMax, t_float, {part, part_at(m.Op(spv::OpFAdd, t_vec2, {uv, offset}))});
    }
    const Id step = m.Ext(GLSLstd450SmoothStep, t_float, {pushed(0), pushed(1), part});
    const Id value = m.Ext(GLSLstd450NClamp, t_float, {step, m.ConstF(0.0f), m.ConstF(1.0f)}); // NaN: 0
    m.Store(output, m.Op(spv::OpCompositeConstruct, t_vec4, {value, m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(1.0f)}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

// out = mask >= threshold ? 1 : 0 (binding 0 is the mask).
std::vector<u32> ResolveFragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_vec2 = m.Vector(t_float, 2), t_vec4 = m.Vector(t_float, 4);
    const Id t_image = m.Type(spv::OpTypeImage, {t_float, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown});
    const Id t_sampler = m.Type(spv::OpTypeSampledImage, {t_image});
    const Id source = m.Global(t_sampler, spv::StorageClassUniformConstant);
    m.Decorate(source, spv::DecorationDescriptorSet, {0});
    m.Decorate(source, spv::DecorationBinding, {0});
    const Id uv_in = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv_in, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < 4; ++i) {
        m.MemberDecorate(t_push, i, spv::DecorationOffset, {4 * i});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);
    const Id main = m.BeginFunction(m.Void());
    const Id threshold = m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                              {push, m.ConstU(0)}));
    const Id value = m.Op(spv::OpCompositeExtract, t_float,
                          {m.Op(spv::OpImageSampleExplicitLod, t_vec4,
                                {m.Load(t_sampler, source), m.Load(t_vec2, uv_in), spv::ImageOperandsLodMask,
                                 m.ConstF(0.0f)}),
                           0});
    const Id on = m.Op(spv::OpSelect, t_float, {m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {value, threshold}),
                                                m.ConstF(1.0f), m.ConstF(0.0f)});
    m.Store(output, m.Op(spv::OpCompositeConstruct, t_vec4, {on, m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(1.0f)}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

// The colour (0, 0, 0, keep): blended as mask * keep (the source's alpha times what is there).
std::vector<u32> FadeFragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_vec4 = m.Vector(t_float, 4);
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < 4; ++i) {
        m.MemberDecorate(t_push, i, spv::DecorationOffset, {4 * i});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);
    const Id main = m.BeginFunction(m.Void());
    const Id keep = m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                         {push, m.ConstU(0)}));
    m.Store(output, m.Op(spv::OpCompositeConstruct, t_vec4, {m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f), keep}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

bool Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        LOG_WARN("gpu.render", "effect mask: %s failed (%s); DLSS gets no mask", operation, Vk::ResultName(result));
    }
    return result == VK_SUCCESS;
}

VkShaderModule Shader(VkDevice device, const std::vector<u32>& code) {
    const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                        code.size() * sizeof(u32), code.data()};
    VkShaderModule shader = VK_NULL_HANDLE;
    Check(Vk::vkCreateShaderModule(device, &info, nullptr, &shader), "shader module");
    return shader;
}

} // namespace

EffectMask::~EffectMask() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    Vk::vkDestroyPipeline(device_, pipeline_, nullptr);
    Vk::vkDestroyPipeline(device_, fade_, nullptr);
    Vk::vkDestroyPipeline(device_, resolve_, nullptr);
    Vk::vkDestroyDescriptorPool(device_, pool_, nullptr);
    Vk::vkDestroySampler(device_, sampler_, nullptr);
    Vk::vkDestroyPipelineLayout(device_, layout_, nullptr);
    Vk::vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

bool EffectMask::Ready(VkDevice device) {
    if (tried_) {
        return pipeline_ != VK_NULL_HANDLE;
    }
    tried_ = true;
    device_ = device;
    constexpr VkDescriptorType kType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding bindings[2] = {{0, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {1, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2,
                                                    bindings};
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_NEAREST;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const VkDescriptorPoolSize count{kType, static_cast<u32>(4 * sets_.size())};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                                static_cast<u32>(2 * sets_.size()), 1, &count};
    if (!Check(Vk::vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout_), "descriptor layout")) {
        return false;
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1,
                                                  &set_layout_, 1, &push};
    if (!Check(Vk::vkCreatePipelineLayout(device, &layout_info, nullptr, &layout_), "pipeline layout") ||
        !Check(Vk::vkCreateSampler(device, &sampler_info, nullptr, &sampler_), "sampler") ||
        !Check(Vk::vkCreateDescriptorPool(device, &pool_info, nullptr, &pool_), "descriptor pool")) {
        return false;
    }
    VkDescriptorSetLayout layouts[4];
    for (VkDescriptorSetLayout& layout : layouts) {
        layout = set_layout_;
    }
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool_,
                                                static_cast<u32>(sets_.size()), layouts};
    if (!Check(Vk::vkAllocateDescriptorSets(device, &allocate, sets_.data()), "descriptor sets") ||
        !Check(Vk::vkAllocateDescriptorSets(device, &allocate, resolve_sets_.data()), "descriptor sets")) {
        return false;
    }
    const VkShaderModule vertex = Shader(device, Triangle());
    const VkShaderModule fragment = Shader(device, Fragment());
    if (vertex != VK_NULL_HANDLE && fragment != VK_NULL_HANDLE) {
        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main",
             nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment,
             "main", nullptr},
        };
        const VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.blendEnable = VK_TRUE; // the runs of a frame add up: the largest part of each pixel stays
        attachment.srcColorBlendFactor = attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.colorBlendOp = VK_BLEND_OP_MAX;
        attachment.srcAlphaBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_MAX;
        attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &attachment;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                        2, states};
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        const VkFormat format = VK_FORMAT_R8_UNORM;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &rendering;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertex_input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = layout_;
        Check(Vk::vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_), "graphics pipeline");
        const VkShaderModule fade = Shader(device, FadeFragment());
        if (fade != VK_NULL_HANDLE) {
            VkPipelineShaderStageCreateInfo fade_stages[2] = {stages[0], stages[1]};
            fade_stages[1].module = fade;
            attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            attachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            attachment.colorBlendOp = VK_BLEND_OP_ADD;
            info.pStages = fade_stages;
            Check(Vk::vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &fade_), "fade pipeline");
            Vk::vkDestroyShaderModule(device, fade, nullptr);
        }
        const VkShaderModule resolve = Shader(device, ResolveFragment());
        if (resolve != VK_NULL_HANDLE) {
            VkPipelineShaderStageCreateInfo resolve_stages[2] = {stages[0], stages[1]};
            resolve_stages[1].module = resolve;
            attachment.blendEnable = VK_FALSE;
            info.pStages = resolve_stages;
            Check(Vk::vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &resolve_), "resolve pipeline");
            Vk::vkDestroyShaderModule(device, resolve, nullptr);
        }
    }
    Vk::vkDestroyShaderModule(device, fragment, nullptr);
    Vk::vkDestroyShaderModule(device, vertex, nullptr);
    return pipeline_ != VK_NULL_HANDLE && fade_ != VK_NULL_HANDLE && resolve_ != VK_NULL_HANDLE;
}

void EffectMask::SetSources(u32 slot, VkImageView before, VkImageLayout before_layout, VkImageView now,
                            VkImageLayout now_layout) {
    const VkDescriptorImageInfo images[2] = {{sampler_, before, before_layout}, {sampler_, now, now_layout}};
    VkWriteDescriptorSet writes[2];
    for (u32 i = 0; i < 2; ++i) {
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot], i, 0, 1,
                                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[i]};
    }
    Vk::vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
}

void EffectMask::Draw(VkCommandBuffer commands, u32 slot, VkImageView mask, VkExtent2D extent, float low,
                      float high) const {
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = mask;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f,
                              1.0f};
    const Push push{low, high, 1.0f / static_cast<float>(extent.width), 1.0f / static_cast<float>(extent.height)};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[slot], 0, nullptr);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &rendering.renderArea);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

void EffectMask::Resolve(VkCommandBuffer commands, u32 slot, VkImageView mask, VkImageLayout mask_layout,
                         VkImageView out, VkExtent2D extent, float threshold) {
    const VkDescriptorImageInfo image{sampler_, mask, mask_layout};
    VkWriteDescriptorSet writes[2];
    for (u32 i = 0; i < 2; ++i) {
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, resolve_sets_[slot], i, 0, 1,
                                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image};
    }
    Vk::vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = out;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f,
                              1.0f};
    const Push push{threshold, 0.0f, 0.0f, 0.0f};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, resolve_);
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &resolve_sets_[slot], 0,
                                nullptr);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &rendering.renderArea);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

void EffectMask::Fade(VkCommandBuffer commands, VkImageView mask, VkExtent2D extent, float keep) const {
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = mask;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f,
                              1.0f};
    const Push push{keep, 0.0f, 0.0f, 0.0f};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, fade_); // (reads no picture: no set)
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &rendering.renderArea);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

} // namespace Gpu
