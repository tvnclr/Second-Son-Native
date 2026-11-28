// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/present_blit.h"

#include <atomic>

#include "base/log.h"
#include "gpu/spirv.h"

namespace Gpu {
namespace {

std::atomic<VkImage> g_window_image{VK_NULL_HANDLE};
std::atomic<VkImageView> g_window_view{VK_NULL_HANDLE};

bool Whole(const VkRect2D& place, VkExtent2D extent) {
    return place.extent.width == extent.width && place.extent.height == extent.height;
}

std::vector<u32> FullScreenTriangle() {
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

std::vector<u32> GammaFragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_vec2 = m.Vector(t_float, 2), t_vec3 = m.Vector(t_float, 3),
             t_vec4 = m.Vector(t_float, 4);
    const Id t_image = m.Type(spv::OpTypeImage, {t_float, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown});
    const Id t_sampler = m.Type(spv::OpTypeSampledImage, {t_image});
    const Id source = m.Global(t_sampler, spv::StorageClassUniformConstant);
    m.Decorate(source, spv::DecorationDescriptorSet, {0});
    m.Decorate(source, spv::DecorationBinding, {0});
    const Id uv = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    // The push constants: the gamma exponent, the sharpening strength (0: none), and the size of a
    // pixel of the source in texture coordinates.
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 member = 0; member < 4; ++member) {
        m.MemberDecorate(t_push, member, spv::DecorationOffset, {4 * member});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);

    const Id main = m.BeginFunction(m.Void());
    const auto pushed = [&](u32 member) {
        return m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                    {push, m.ConstU(member)}));
    };
    const Id here = m.Load(t_vec2, uv);
    const Id color = m.Op(spv::OpImageSampleImplicitLod, t_vec4, {m.Load(t_sampler, source), here});
    const Id centre = m.Op(spv::OpVectorShuffle, t_vec3, {color, color, 0, 1, 2});
    const Id alpha = m.Op(spv::OpCompositeExtract, t_float, {color, 3});
    // Sharpening: the pixel is pushed away from the mean of its four neighbours, by `strength`
    // times their difference, and then kept between the darkest and the lightest of the five, so
    // that an edge gets steeper without a bright or dark line beside it.
    const Id strength = pushed(1), step_x = pushed(2), step_y = pushed(3);
    const auto neighbour = [&](Id dx, Id dy) {
        const Id at = m.Op(spv::OpFAdd, t_vec2, {here, m.Op(spv::OpCompositeConstruct, t_vec2, {dx, dy})});
        const Id read = m.Op(spv::OpImageSampleImplicitLod, t_vec4, {m.Load(t_sampler, source), at});
        return m.Op(spv::OpVectorShuffle, t_vec3, {read, read, 0, 1, 2});
    };
    const Id nothing = m.ConstF(0.0f);
    const Id left = neighbour(m.Op(spv::OpFNegate, t_float, {step_x}), nothing), right = neighbour(step_x, nothing);
    const Id up = neighbour(nothing, m.Op(spv::OpFNegate, t_float, {step_y})), down = neighbour(nothing, step_y);
    const Id sum = m.Op(spv::OpFAdd, t_vec3, {m.Op(spv::OpFAdd, t_vec3, {left, right}), m.Op(spv::OpFAdd, t_vec3, {up, down})});
    const Id mean = m.Op(spv::OpVectorTimesScalar, t_vec3, {sum, m.ConstF(0.25f)});
    const Id pushed_away = m.Op(spv::OpFAdd, t_vec3, {centre, m.Op(spv::OpVectorTimesScalar, t_vec3,
                                                                   {m.Op(spv::OpFSub, t_vec3, {centre, mean}), strength})});
    const Id darkest = m.Ext(GLSLstd450NMin, t_vec3, {centre, m.Ext(GLSLstd450NMin, t_vec3,
                                 {m.Ext(GLSLstd450NMin, t_vec3, {left, right}), m.Ext(GLSLstd450NMin, t_vec3, {up, down})})});
    const Id lightest = m.Ext(GLSLstd450NMax, t_vec3, {centre, m.Ext(GLSLstd450NMax, t_vec3,
                                 {m.Ext(GLSLstd450NMax, t_vec3, {left, right}), m.Ext(GLSLstd450NMax, t_vec3, {up, down})})});
    const Id rgb = m.Ext(GLSLstd450NClamp, t_vec3, {pushed_away, darkest, lightest});
    const Id zero = m.ConstComposite(t_vec3, {m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f)});
    const Id one = m.ConstComposite(t_vec3, {m.ConstF(1.0f), m.ConstF(1.0f), m.ConstF(1.0f)});
    const Id clipped = m.Ext(GLSLstd450NClamp, t_vec3, {rgb, zero, one});
    const Id exponent = m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                              {push, m.ConstU(0)}));
    const Id exponents = m.Op(spv::OpCompositeConstruct, t_vec3, {exponent, exponent, exponent});
    const Id corrected = m.Ext(GLSLstd450Pow, t_vec3, {clipped, exponents});
    m.Store(output, m.Op(spv::OpCompositeConstruct, t_vec4, {corrected, alpha}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

bool Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        LOG_WARN("gpu.render", "VideoOut gamma: %s failed (%s), using the plain copy", operation, Vk::ResultName(result));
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

VkRect2D FitRect(VkExtent2D source, VkExtent2D target) {
    if (source.width == 0 || source.height == 0 || target.width == 0 || target.height == 0) {
        return VkRect2D{{0, 0}, target};
    }
    u64 width = target.width, height = target.height;
    if (width * source.height > height * source.width) { // the target is wider: bars left and right
        width = (height * source.width + source.height / 2) / source.height;
    } else { // taller: bars above and below
        height = (width * source.height + source.width / 2) / source.width;
    }
    if (target.width - width <= 1) {
        width = target.width;
    }
    if (target.height - height <= 1) {
        height = target.height;
    }
    return VkRect2D{{static_cast<s32>((target.width - width) / 2), static_cast<s32>((target.height - height) / 2)},
                    {static_cast<u32>(width), static_cast<u32>(height)}};
}

void MarkWindowImage(VkImage image, VkImageView view) {
    g_window_image.store(image, std::memory_order_relaxed);
    g_window_view.store(view, std::memory_order_relaxed);
}

void Blit(VkCommandBuffer commands, VkImage from, VkExtent2D from_size, VkImage to, VkExtent2D to_size) {
    VkRect2D place{{0, 0}, to_size};
    if (to != VK_NULL_HANDLE && to == g_window_image.load(std::memory_order_relaxed)) {
        place = FitRect(from_size, to_size);
        if (!Whole(place, to_size)) {
            // The bars: the whole image black first, then the picture over its middle.
            const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
            const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            Vk::vkCmdClearColorImage(commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
            VkMemoryBarrier cleared{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            cleared.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            cleared.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                                     &cleared, 0, nullptr, 0, nullptr);
        }
    }
    VkImageBlit blit{};
    blit.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = VkOffset3D{static_cast<s32>(from_size.width), static_cast<s32>(from_size.height), 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[0] = VkOffset3D{place.offset.x, place.offset.y, 0};
    blit.dstOffsets[1] = VkOffset3D{place.offset.x + static_cast<s32>(place.extent.width),
                                    place.offset.y + static_cast<s32>(place.extent.height), 1};
    Vk::vkCmdBlitImage(commands, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
}

GammaBlit::~GammaBlit() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    for (const auto& [format, pipeline] : pipelines_) {
        Vk::vkDestroyPipeline(device_, pipeline, nullptr);
    }
    Vk::vkDestroyDescriptorPool(device_, pool_, nullptr);
    Vk::vkDestroySampler(device_, sampler_, nullptr);
    Vk::vkDestroyPipelineLayout(device_, layout_, nullptr);
    Vk::vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

bool GammaBlit::Init(VkDevice device) {
    device_ = device;
    constexpr VkDescriptorType kType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding binding{0, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                    nullptr, 0, 1, &binding};
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(float)};
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0,
                                                  1, &set_layout_, 1, &push};
    const VkDescriptorPoolSize count{kType, static_cast<u32>(sets_.size())};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                nullptr, 0, count.descriptorCount, 1, &count};
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!Check(Vk::vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout_), "descriptor layout") ||
        !Check(Vk::vkCreatePipelineLayout(device, &layout_info, nullptr, &layout_), "pipeline layout") ||
        !Check(Vk::vkCreateSampler(device, &sampler_info, nullptr, &sampler_), "sampler") ||
        !Check(Vk::vkCreateDescriptorPool(device, &pool_info, nullptr, &pool_), "descriptor pool")) {
        return false;
    }
    const VkDescriptorSetLayout layouts[] = {set_layout_, set_layout_};
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                                pool_, count.descriptorCount, layouts};
    return Check(Vk::vkAllocateDescriptorSets(device, &allocate, sets_.data()), "descriptor sets");
}

VkPipeline GammaBlit::Pipeline(VkDevice device, VkFormat format) {
    auto [entry, inserted] = pipelines_.try_emplace(format, VK_NULL_HANDLE);
    if (!inserted) {
        return entry->second;
    }
    if (device_ == VK_NULL_HANDLE) {
        if (!Init(device)) {
            return VK_NULL_HANDLE;
        }
    }
    if (sets_[0] == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }

    const VkShaderModule vertex = Shader(device, FullScreenTriangle());
    const VkShaderModule fragment = Shader(device, GammaFragment());
    if (vertex != VK_NULL_HANDLE && fragment != VK_NULL_HANDLE) {
        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
             vertex, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
             fragment, "main", nullptr},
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
        attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &attachment;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                        nullptr, 0, 2, states};
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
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
        Check(Vk::vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &entry->second), "graphics pipeline");
    }
    Vk::vkDestroyShaderModule(device, fragment, nullptr);
    Vk::vkDestroyShaderModule(device, vertex, nullptr);
    return entry->second;
}

void GammaBlit::SetSource(VkDevice device, u32 slot, VkImageView view, VkImageLayout layout) {
    const VkDescriptorImageInfo image{sampler_, view, layout};
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot],
                                      0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image};
    Vk::vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

void GammaBlit::Draw(VkCommandBuffer commands, VkPipeline pipeline, u32 slot, VkImageView to,
                     VkExtent2D extent, float gamma, float sharpness, VkExtent2D source) const {
    // Into the window's image: the picture keeps its shape, black around it.
    VkRect2D place{{0, 0}, extent};
    if (to != VK_NULL_HANDLE && to == g_window_view.load(std::memory_order_relaxed)) {
        place = FitRect(source, extent);
    }
    const bool bars = !Whole(place, extent);
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = to;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = bars ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.clearValue.color = VkClearColorValue{{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    const VkViewport viewport{static_cast<float>(place.offset.x), static_cast<float>(place.offset.y),
                              static_cast<float>(place.extent.width), static_cast<float>(place.extent.height), 0.0f,
                              1.0f};
    const float pushed[4] = {kUseReciprocalGamma ? 1.0f / gamma : gamma, sharpness,
                             1.0f / static_cast<float>(source.width), 1.0f / static_cast<float>(source.height)};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[slot], 0, nullptr);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pushed), pushed);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &place);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

} // namespace Gpu
