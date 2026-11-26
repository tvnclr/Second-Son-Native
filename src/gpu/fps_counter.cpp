// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/fps_counter.h"

#include <algorithm>
#include <vector>

#include "base/log.h"
#include "gpu/spirv.h"

namespace Gpu {
namespace {

// The digits, 3 dots wide and 5 high; bit (row * 3 + column) is set where a dot is, row 0 at the
// top and column 0 at the left.
constexpr u32 Glyph(u32 r0, u32 r1, u32 r2, u32 r3, u32 r4) {
    const auto row = [](u32 bits) { return ((bits >> 2) & 1) | (((bits >> 1) & 1) << 1) | ((bits & 1) << 2); };
    return row(r0) | (row(r1) << 3) | (row(r2) << 6) | (row(r3) << 9) | (row(r4) << 12);
}
constexpr u32 kDigits[10] = {
    Glyph(0b111, 0b101, 0b101, 0b101, 0b111), Glyph(0b010, 0b110, 0b010, 0b010, 0b111),
    Glyph(0b111, 0b001, 0b111, 0b100, 0b111), Glyph(0b111, 0b001, 0b111, 0b001, 0b111),
    Glyph(0b101, 0b101, 0b111, 0b001, 0b001), Glyph(0b111, 0b100, 0b111, 0b001, 0b111),
    Glyph(0b111, 0b100, 0b111, 0b101, 0b111), Glyph(0b111, 0b001, 0b001, 0b001, 0b001),
    Glyph(0b111, 0b101, 0b111, 0b101, 0b111), Glyph(0b111, 0b101, 0b111, 0b001, 0b111),
};

// The plate: four cells side by side, each 4 dots wide (3 of the digit and 1 of space) and 7 high
// (1 of margin, 5 of the digit, 1 of margin).
constexpr u32 kCells = 4, kCellDots = 4, kRowDots = 7;

struct Push {
    u32 glyphs[kCells]; // left to right; 0: an empty cell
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

// uv runs from 0 to 1 over the plate (the viewport is the plate). White where a dot of a digit is,
// a dark see-through plate elsewhere (the pipeline blends by the alpha written here).
std::vector<u32> Fragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_uint = m.Uint(), t_bool = m.Bool();
    const Id t_vec2 = m.Vector(t_float, 2), t_vec4 = m.Vector(t_float, 4);
    const Id uv_in = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv_in, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id t_push = m.Struct({t_uint, t_uint, t_uint, t_uint});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < kCells; ++i) {
        m.MemberDecorate(t_push, i, spv::DecorationOffset, {4 * i});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);

    const Id main = m.BeginFunction(m.Void());
    const Id uv = m.Load(t_vec2, uv_in);
    const Id u = m.Op(spv::OpCompositeExtract, t_float, {uv, 0});
    const Id v = m.Op(spv::OpCompositeExtract, t_float, {uv, 1});
    // The dot this pixel is in: column 0 to 15 across the four cells, row 0 to 6.
    const Id across = m.Op(spv::OpConvertFToU, t_uint,
                           {m.Op(spv::OpFMul, t_float, {u, m.ConstF(static_cast<float>(kCells * kCellDots))})});
    const Id down = m.Op(spv::OpConvertFToU, t_uint,
                         {m.Op(spv::OpFMul, t_float, {v, m.ConstF(static_cast<float>(kRowDots))})});
    const Id cell = m.Op(spv::OpUDiv, t_uint, {across, m.ConstU(kCellDots)});
    const Id column = m.Op(spv::OpUMod, t_uint, {across, m.ConstU(kCellDots)});
    Id glyph = m.ConstU(0);
    for (u32 i = 0; i < kCells; ++i) {
        const Id member = m.Load(t_uint, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_uint),
                                              {push, m.ConstU(i)}));
        glyph = m.Op(spv::OpSelect, t_uint, {m.Op(spv::OpIEqual, t_bool, {cell, m.ConstU(i)}), member, glyph});
    }
    // Inside the digit: columns 0 to 2 of the cell, rows 1 to 5 of the plate.
    const Id row = m.Op(spv::OpISub, t_uint, {down, m.ConstU(1)}); // row 0 wraps to a large number
    const Id inside = m.Op(spv::OpLogicalAnd, t_bool,
                           {m.Op(spv::OpULessThan, t_bool, {column, m.ConstU(3)}),
                            m.Op(spv::OpULessThan, t_bool, {row, m.ConstU(5)})});
    const Id bit = m.Op(spv::OpIAdd, t_uint, {m.Op(spv::OpIMul, t_uint, {row, m.ConstU(3)}), column});
    // A shift by 32 or more is undefined: the bit number is only used where it is under 15.
    const Id safe_bit = m.Op(spv::OpSelect, t_uint, {inside, bit, m.ConstU(31)});
    const Id set = m.Op(spv::OpINotEqual, t_bool,
                        {m.Op(spv::OpBitwiseAnd, t_uint,
                              {m.Op(spv::OpShiftRightLogical, t_uint, {glyph, safe_bit}), m.ConstU(1)}),
                         m.ConstU(0)});
    const Id lit = m.Op(spv::OpLogicalAnd, t_bool, {inside, set});
    const Id white = m.ConstComposite(t_vec4, {m.ConstF(1.0f), m.ConstF(1.0f), m.ConstF(1.0f), m.ConstF(1.0f)});
    const Id plate = m.ConstComposite(t_vec4, {m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.55f)});
    const Id lits = m.Op(spv::OpCompositeConstruct, m.Vector(t_bool, 4), {lit, lit, lit, lit});
    m.Store(output, m.Op(spv::OpSelect, t_vec4, {lits, white, plate}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

bool Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        LOG_WARN("gpu.render", "frame-rate counter: %s failed (%s); it is not drawn", operation, Vk::ResultName(result));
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

FpsCounter::~FpsCounter() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    for (const auto& [format, pipeline] : pipelines_) {
        Vk::vkDestroyPipeline(device_, pipeline, nullptr);
    }
    Vk::vkDestroyPipelineLayout(device_, layout_, nullptr);
}

VkPipeline FpsCounter::Pipeline(VkDevice device, VkFormat format) {
    if (failed_) {
        return VK_NULL_HANDLE;
    }
    auto [entry, inserted] = pipelines_.try_emplace(format, VK_NULL_HANDLE);
    if (!inserted) {
        return entry->second;
    }
    device_ = device;
    if (layout_ == VK_NULL_HANDLE) {
        const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 0,
                                                      nullptr, 1, &push};
        if (!Check(Vk::vkCreatePipelineLayout(device, &layout_info, nullptr, &layout_), "pipeline layout")) {
            failed_ = true;
            return VK_NULL_HANDLE;
        }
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
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_MAX;
        attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                    VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &attachment;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                        2, states};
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
    failed_ = entry->second == VK_NULL_HANDLE;
    return entry->second;
}

void FpsCounter::Draw(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format, VkExtent2D extent,
                      u32 number) {
    const VkPipeline pipeline = Pipeline(device, format);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    // Right-aligned: 7 gives "   7", 144 gives " 144".
    Push push{};
    number = std::min<u32>(number, 9999);
    for (u32 cell = kCells; cell-- > 0;) {
        push.glyphs[cell] = kDigits[number % 10];
        number /= 10;
        if (number == 0) {
            break;
        }
    }
    // A dot is 4 pixels at 1080 lines, and the plate sits 16 pixels from the top and the right.
    const u32 dot = std::max<u32>(2, extent.height / 270);
    const u32 width = kCells * kCellDots * dot, height = kRowDots * dot, margin = 4 * dot;
    if (extent.width < width + 2 * margin || extent.height < height + 2 * margin) {
        return;
    }
    const VkRect2D plate{{static_cast<s32>(extent.width - margin - width), static_cast<s32>(margin)}, {width, height}};
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = to;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = plate;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    const VkViewport viewport{static_cast<float>(plate.offset.x), static_cast<float>(plate.offset.y),
                              static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &plate);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

} // namespace Gpu
