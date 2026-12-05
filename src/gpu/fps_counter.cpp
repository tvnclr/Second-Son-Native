// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/fps_counter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "gpu/present_blit.h"
#include "gpu/spirv.h"
#include "host/presenter.h"

namespace Gpu {
namespace {

// The look (owner's company standard, the launcher's colours, launcher\SecondSonLauncher\Themes\
// Theme.xaml): a pill of the cards' colour, a little see-through, with the cards' outline; the
// number in the text colour and "FPS" in the quieter one.
constexpr float kFill[3] = {0x19 / 255.0f, 0x1C / 255.0f, 0x22 / 255.0f};   // CardBrush
constexpr float kFillAlpha = 0.86f;
constexpr float kBorder[3] = {0x2B / 255.0f, 0x30 / 255.0f, 0x38 / 255.0f}; // BorderBrush
constexpr float kText[3] = {0xEC / 255.0f, 0xED / 255.0f, 0xEF / 255.0f};   // TextBrush
constexpr float kLabel[3] = {0x95 / 255.0f, 0x9B / 255.0f, 0xA4 / 255.0f};  // SubTextBrush
constexpr float kDivider[3] = {0x4A / 255.0f, 0x50 / 255.0f, 0x5A / 255.0f}; // the line between two numbers
constexpr const wchar_t* kFace = L"Bahnschrift SemiBold";                   // the launcher's display font
constexpr u32 kMostSizes = 16; // glyph rows kept (one per size the window has asked for)

struct Push {
    float plate_width, plate_height; // the pill, in pixels (the viewport is the pill)
    float text_x, text_y;            // where the first digit's cell and the glyphs' row start in it
    float cell, gap;                 // a digit's cell; the room between the number and "FPS"
    float label_x, label_width;      // "FPS" in the glyph row
    float row_width, row_height;     // the glyph row
    u32 count;                       // digits shown
    u32 digits[4];                   // left to right
    u32 plate;                       // 1: the pill is drawn; 0: only the glyphs (a second number in it)
    float divider_x;                 // a thin vertical line at this x in the pill; below 0: none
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

// uv runs from 0 to 1 over the pill (the viewport is the pill). The pill's edge and outline are
// smoothed over a pixel; the glyphs are read from the row (one byte of coverage a pixel), each
// pixel of the pill on a pixel of the row. The colour written is premultiplied by its alpha.
std::vector<u32> Fragment() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_uint = m.Uint(), t_bool = m.Bool();
    const Id t_vec2 = m.Vector(t_float, 2), t_vec3 = m.Vector(t_float, 3), t_vec4 = m.Vector(t_float, 4);
    const Id t_image = m.Type(spv::OpTypeImage, {t_float, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown});
    const Id t_sampler = m.Type(spv::OpTypeSampledImage, {t_image});
    const Id glyphs = m.Global(t_sampler, spv::StorageClassUniformConstant);
    m.Decorate(glyphs, spv::DecorationDescriptorSet, {0});
    m.Decorate(glyphs, spv::DecorationBinding, {0});
    const Id uv_in = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv_in, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float,
                                t_float, t_uint, t_uint, t_uint, t_uint, t_uint, t_uint, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 member = 0; member < 17; ++member) {
        m.MemberDecorate(t_push, member, spv::DecorationOffset, {4 * member});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);

    const Id main = m.BeginFunction(m.Void());
    const auto pushed = [&](u32 member, Id type) {
        return m.Load(type, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, type),
                                 {push, m.ConstU(member)}));
    };
    const auto f = [&](spv::Op op, Id a, Id b) { return m.Op(op, t_float, {a, b}); };
    const auto clamp01 = [&](Id value) { return m.Ext(GLSLstd450NClamp, t_float, {value, m.ConstF(0.0f), m.ConstF(1.0f)}); };
    const auto vec3 = [&](const float (&c)[3]) {
        return m.ConstComposite(t_vec3, {m.ConstF(c[0]), m.ConstF(c[1]), m.ConstF(c[2])});
    };
    const auto splat = [&](Id value) { return m.Op(spv::OpCompositeConstruct, t_vec3, {value, value, value}); };

    const Id uv = m.Load(t_vec2, uv_in);
    const Id plate_width = pushed(0, t_float), plate_height = pushed(1, t_float);
    const Id px = f(spv::OpFMul, m.Op(spv::OpCompositeExtract, t_float, {uv, 0}), plate_width);
    const Id py = f(spv::OpFMul, m.Op(spv::OpCompositeExtract, t_float, {uv, 1}), plate_height);
    // The pill: the distance to a horizontal segment of radius half its height (below 0 inside).
    const Id radius = f(spv::OpFMul, plate_height, m.ConstF(0.5f));
    const Id nearest_x = m.Ext(GLSLstd450NClamp, t_float, {px, radius, f(spv::OpFSub, plate_width, radius)});
    const Id away = m.Op(spv::OpCompositeConstruct, t_vec2, {f(spv::OpFSub, px, nearest_x), f(spv::OpFSub, py, radius)});
    const Id distance = f(spv::OpFSub, m.Ext(GLSLstd450Length, t_float, {away}), radius);
    const Id outer = clamp01(f(spv::OpFSub, m.ConstF(0.5f), distance));
    const Id inner = clamp01(f(spv::OpFSub, m.ConstF(-0.5f), distance)); // one pixel in: the outline
    const Id plate_rgb = m.Ext(GLSLstd450FMix, t_vec3, {vec3(kBorder), vec3(kFill), splat(inner)});
    const Id plate_on = m.Op(spv::OpConvertUToF, t_float, {pushed(15, t_uint)}); // 0: a second number, no pill
    const Id plate_alpha = f(spv::OpFMul, plate_on,
                             f(spv::OpFMul, outer, m.Ext(GLSLstd450FMix, t_float, {m.ConstF(1.0f), m.ConstF(kFillAlpha), inner})));

    // The glyphs.
    const Id tx = f(spv::OpFSub, px, pushed(2, t_float)), ty = f(spv::OpFSub, py, pushed(3, t_float));
    const Id cell = pushed(4, t_float), gap = pushed(5, t_float);
    const Id label_x = pushed(6, t_float), label_width = pushed(7, t_float);
    const Id row_width = pushed(8, t_float), row_height = pushed(9, t_float);
    const Id count = pushed(10, t_uint);
    const Id digits_width = f(spv::OpFMul, m.Op(spv::OpConvertUToF, t_float, {count}), cell);
    const auto between = [&](Id value, Id low, Id high) {
        return m.Op(spv::OpLogicalAnd, t_bool, {m.Op(spv::OpFOrdGreaterThanEqual, t_bool, {value, low}),
                                                m.Op(spv::OpFOrdLessThan, t_bool, {value, high})});
    };
    const Id zero = m.ConstF(0.0f);
    const Id in_row = between(ty, zero, row_height);
    const Id in_digits = between(tx, zero, digits_width);
    const Id lx = f(spv::OpFSub, f(spv::OpFSub, tx, digits_width), gap);
    const Id in_label = between(lx, zero, label_width);
    const Id slot = m.Ext(GLSLstd450UMin, t_uint, {m.Op(spv::OpConvertFToU, t_uint,
                                                        {f(spv::OpFDiv, m.Ext(GLSLstd450NMax, t_float, {tx, zero}), cell)}),
                                                   m.ConstU(3)});
    Id glyph = pushed(11, t_uint);
    for (u32 i = 1; i < 4; ++i) {
        glyph = m.Op(spv::OpSelect, t_uint, {m.Op(spv::OpIEqual, t_bool, {slot, m.ConstU(i)}), pushed(11 + i, t_uint), glyph});
    }
    const Id digit_x = f(spv::OpFAdd, f(spv::OpFMul, m.Op(spv::OpConvertUToF, t_float, {glyph}), cell),
                         f(spv::OpFSub, tx, f(spv::OpFMul, m.Op(spv::OpConvertUToF, t_float, {slot}), cell)));
    const Id row_x = m.Op(spv::OpSelect, t_float, {in_digits, digit_x, f(spv::OpFAdd, label_x, lx)});
    const Id at = m.Op(spv::OpCompositeConstruct, t_vec2, {f(spv::OpFDiv, row_x, row_width), f(spv::OpFDiv, ty, row_height)});
    const Id read = m.Op(spv::OpImageSampleImplicitLod, t_vec4, {m.Load(t_sampler, glyphs), at});
    const Id shown = m.Op(spv::OpLogicalAnd, t_bool, {in_row, m.Op(spv::OpLogicalOr, t_bool, {in_digits, in_label})});
    const Id glyph_ink = m.Op(spv::OpSelect, t_float, {shown, m.Op(spv::OpCompositeExtract, t_float, {read, 0}), zero});
    const Id glyph_rgb = m.Ext(GLSLstd450FMix, t_vec3, {vec3(kLabel), vec3(kText),
                                                       splat(m.Op(spv::OpSelect, t_float, {in_digits, m.ConstF(1.0f), zero}))});
    // The line between two numbers in one pill: a pixel wide, as tall as the glyphs.
    const Id divider_x = pushed(16, t_float);
    const Id line = f(spv::OpFMul,
                      clamp01(f(spv::OpFSub, m.ConstF(1.0f), m.Ext(GLSLstd450FAbs, t_float, {f(spv::OpFSub, px, divider_x)}))),
                      m.Op(spv::OpSelect, t_float,
                           {m.Op(spv::OpLogicalAnd, t_bool, {in_row, m.Op(spv::OpFOrdGreaterThanEqual, t_bool, {divider_x, zero})}),
                            m.ConstF(1.0f), zero}));
    const Id line_wins = m.Op(spv::OpFOrdGreaterThan, t_bool, {line, glyph_ink});
    const Id ink = m.Ext(GLSLstd450NMax, t_float, {glyph_ink, line});
    const Id ink_rgb = m.Ext(GLSLstd450FMix, t_vec3, {glyph_rgb, vec3(kDivider),
                                                     splat(m.Op(spv::OpSelect, t_float, {line_wins, m.ConstF(1.0f), zero}))});
    // Premultiplied: the plate under the glyph, the glyph over it.
    const Id under = f(spv::OpFMul, plate_alpha, f(spv::OpFSub, m.ConstF(1.0f), ink));
    const Id alpha = f(spv::OpFAdd, under, ink);
    const Id rgb = m.Op(spv::OpFAdd, t_vec3, {m.Op(spv::OpVectorTimesScalar, t_vec3, {plate_rgb, under}),
                                              m.Op(spv::OpVectorTimesScalar, t_vec3, {ink_rgb, ink})});
    m.Store(output, m.Op(spv::OpCompositeConstruct, t_vec4,
                         {m.Op(spv::OpCompositeExtract, t_float, {rgb, 0}), m.Op(spv::OpCompositeExtract, t_float, {rgb, 1}),
                          m.Op(spv::OpCompositeExtract, t_float, {rgb, 2}), alpha}));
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

u32 MemoryType(u32 allowed, VkMemoryPropertyFlags wanted) {
    const Host::Presenter::Graphics* g = Host::Presenter::GetGraphics();
    if (g == nullptr) {
        return ~0u;
    }
    for (u32 i = 0; i < g->memory.memoryTypeCount; ++i) {
        if (((allowed >> i) & 1) != 0 && (g->memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return i;
        }
    }
    return ~0u;
}

bool Allocate(VkDevice device, const VkMemoryRequirements& needs, VkMemoryPropertyFlags wanted,
              VkMemoryPropertyFlags fallback, VkDeviceMemory* memory) {
    u32 type = MemoryType(needs.memoryTypeBits, wanted);
    if (type == ~0u) {
        type = MemoryType(needs.memoryTypeBits, fallback);
    }
    if (type == ~0u) {
        return false;
    }
    const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, needs.size, type};
    return Check(Vk::vkAllocateMemory(device, &info, nullptr, memory), "memory");
}

// The glyph row at `size` pixels (the font's em) drawn by Windows: white on black, kept as one
// byte of coverage a pixel, cut to the rows the glyphs use (so the pill centres what is seen).
struct Row {
    std::vector<u8> coverage;
    u32 width = 0, height = 0, cell = 0, label_x = 0, label_width = 0;
    u32 fg_x = 0, fg_width = 0; // "FG" (frame generation: the pictures shown), after "FPS"
};

bool DrawRow(u32 size, Row* row) {
    const HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr) {
        return false;
    }
    const auto font = [](int pixels) {
        return CreateFontW(-pixels, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, kFace);
    };
    const HFONT digits = font(static_cast<int>(size));
    const HFONT label = font(std::max(8, static_cast<int>(std::lround(size * 0.62))));
    const HGDIOBJ before = SelectObject(dc, digits);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    LONG cell = 1;
    LONG widths[10] = {};
    for (int i = 0; i < 10; ++i) {
        const wchar_t c = static_cast<wchar_t>(L'0' + i);
        SIZE extent{};
        GetTextExtentPoint32W(dc, &c, 1, &extent);
        widths[i] = extent.cx;
        cell = std::max(cell, extent.cx);
    }
    SelectObject(dc, label);
    SIZE label_size{};
    GetTextExtentPoint32W(dc, L"FPS", 3, &label_size);
    SIZE fg_size{};
    GetTextExtentPoint32W(dc, L"FG", 2, &fg_size);
    constexpr LONG kPad = 2;
    const LONG fg_x = 10 * cell + kPad + label_size.cx + 2 * kPad;
    const LONG width = fg_x + fg_size.cx + kPad, height = metrics.tmHeight + 2 * kPad;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height; // rows from the top
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const HBITMAP picture = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool made = false;
    if (picture != nullptr && bits != nullptr) {
        const HGDIOBJ old_picture = SelectObject(dc, picture);
        std::memset(bits, 0, 4ull * width * height);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        SetTextAlign(dc, TA_BASELINE | TA_LEFT);
        const int baseline = kPad + metrics.tmAscent;
        SelectObject(dc, digits);
        for (int i = 0; i < 10; ++i) {
            const wchar_t c = static_cast<wchar_t>(L'0' + i);
            TextOutW(dc, i * cell + (cell - widths[i]) / 2, baseline, &c, 1);
        }
        SelectObject(dc, label);
        TextOutW(dc, 10 * cell + kPad, baseline, L"FPS", 3);
        TextOutW(dc, fg_x, baseline, L"FG", 2);
        GdiFlush();
        const u32* pixels = static_cast<const u32*>(bits);
        LONG top = height, bottom = -1;
        for (LONG y = 0; y < height; ++y) {
            for (LONG x = 0; x < width; ++x) {
                if ((pixels[y * width + x] & 0xFFFFFF) != 0) {
                    top = std::min(top, y);
                    bottom = std::max(bottom, y);
                    break;
                }
            }
        }
        if (bottom >= top) {
            row->width = static_cast<u32>(width);
            row->height = static_cast<u32>(bottom - top + 1);
            row->cell = static_cast<u32>(cell);
            row->label_x = static_cast<u32>(10 * cell + kPad);
            row->label_width = static_cast<u32>(label_size.cx);
            row->fg_x = static_cast<u32>(fg_x);
            row->fg_width = static_cast<u32>(fg_size.cx);
            row->coverage.resize(static_cast<size_t>(row->width) * row->height);
            for (u32 y = 0; y < row->height; ++y) {
                for (u32 x = 0; x < row->width; ++x) {
                    const u32 pixel = pixels[(top + y) * width + x];
                    row->coverage[y * row->width + x] = static_cast<u8>(
                        std::max({pixel & 0xFF, (pixel >> 8) & 0xFF, (pixel >> 16) & 0xFF}));
                }
            }
            made = true;
        }
        SelectObject(dc, old_picture);
    }
    SelectObject(dc, before);
    if (picture != nullptr) {
        DeleteObject(picture);
    }
    DeleteObject(label);
    DeleteObject(digits);
    DeleteDC(dc);
    return made;
}

} // namespace

FpsCounter::~FpsCounter() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    for (const auto& [format, pipeline] : pipelines_) {
        Vk::vkDestroyPipeline(device_, pipeline, nullptr);
    }
    for (const auto& [size, g] : glyphs_) {
        Vk::vkDestroyImageView(device_, g.view, nullptr);
        Vk::vkDestroyImage(device_, g.image, nullptr);
        Vk::vkFreeMemory(device_, g.memory, nullptr);
        Vk::vkDestroyBuffer(device_, g.staging, nullptr);
        Vk::vkFreeMemory(device_, g.staging_memory, nullptr);
    }
    Vk::vkDestroyDescriptorPool(device_, pool_, nullptr);
    Vk::vkDestroySampler(device_, sampler_, nullptr);
    Vk::vkDestroyPipelineLayout(device_, layout_, nullptr);
    Vk::vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

bool FpsCounter::Init(VkDevice device) {
    device_ = device;
    constexpr VkDescriptorType kType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding binding{0, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1,
                                                    &binding};
    const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    const VkDescriptorPoolSize count{kType, kMostSizes};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, kMostSizes, 1,
                                                &count};
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR; // read at the texels' centres
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!Check(Vk::vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout_), "descriptor layout") ||
        !Check(Vk::vkCreateDescriptorPool(device, &pool_info, nullptr, &pool_), "descriptor pool") ||
        !Check(Vk::vkCreateSampler(device, &sampler_info, nullptr, &sampler_), "sampler")) {
        return false;
    }
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1,
                                                  &set_layout_, 1, &push};
    return Check(Vk::vkCreatePipelineLayout(device, &layout_info, nullptr, &layout_), "pipeline layout");
}

VkPipeline FpsCounter::Pipeline(VkDevice device, VkFormat format) {
    if (failed_) {
        return VK_NULL_HANDLE;
    }
    auto [entry, inserted] = pipelines_.try_emplace(format, VK_NULL_HANDLE);
    if (!inserted) {
        return entry->second;
    }
    if (layout_ == VK_NULL_HANDLE && !Init(device)) {
        failed_ = true;
        return VK_NULL_HANDLE;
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
        attachment.blendEnable = VK_TRUE; // the colour comes premultiplied by its alpha
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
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

// The glyphs at `size`, made the first time that size is asked for: drawn by Windows, copied to
// the card by commands recorded into `commands` before the counter's own draw. Past kMostSizes
// sizes (a window dragged through many), the nearest one made is used.
const FpsCounter::Glyphs* FpsCounter::GlyphsFor(VkDevice device, VkCommandBuffer commands, u32 size) {
    if (const auto found = glyphs_.find(size); found != glyphs_.end()) {
        return found->second.set != VK_NULL_HANDLE ? &found->second : nullptr;
    }
    if (glyphs_.size() >= kMostSizes) {
        const Glyphs* nearest = nullptr;
        u32 nearest_size = 0;
        for (const auto& [made, g] : glyphs_) {
            if (g.set != VK_NULL_HANDLE &&
                (nearest == nullptr || (made > size ? made - size : size - made) <
                                           (nearest_size > size ? nearest_size - size : size - nearest_size))) {
                nearest = &g;
                nearest_size = made;
            }
        }
        return nearest;
    }
    Glyphs& g = glyphs_[size]; // stays empty (no set) when it cannot be made: not tried again
    Row row;
    if (!DrawRow(size, &row)) {
        LOG_WARN("gpu.render", "frame-rate counter: the digits could not be drawn at %u pixels", size);
        return nullptr;
    }
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8_UNORM;
    image.extent = VkExtent3D{row.width, row.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = row.coverage.size();
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(Vk::vkCreateImage(device, &image, nullptr, &g.image), "glyph image") ||
        !Check(Vk::vkCreateBuffer(device, &buffer, nullptr, &g.staging), "glyph buffer")) {
        return nullptr;
    }
    VkMemoryRequirements image_needs{}, buffer_needs{};
    Vk::vkGetImageMemoryRequirements(device, g.image, &image_needs);
    Vk::vkGetBufferMemoryRequirements(device, g.staging, &buffer_needs);
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    void* mapped = nullptr;
    if (!Allocate(device, image_needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g.memory) ||
        !Check(Vk::vkBindImageMemory(device, g.image, g.memory, 0), "glyph image memory") ||
        !Allocate(device, buffer_needs, kHost, kHost, &g.staging_memory) ||
        !Check(Vk::vkBindBufferMemory(device, g.staging, g.staging_memory, 0), "glyph buffer memory") ||
        !Check(Vk::vkMapMemory(device, g.staging_memory, 0, VK_WHOLE_SIZE, 0, &mapped), "glyph buffer map")) {
        return nullptr;
    }
    std::memcpy(mapped, row.coverage.data(), row.coverage.size()); // stays mapped until freed
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = g.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8_UNORM;
    view.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool_, 1,
                                                &set_layout_};
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!Check(Vk::vkCreateImageView(device, &view, nullptr, &g.view), "glyph view") ||
        !Check(Vk::vkAllocateDescriptorSets(device, &allocate, &set), "glyph descriptor set")) {
        return nullptr;
    }
    const VkDescriptorImageInfo read{sampler_, g.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
                                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &read};
    Vk::vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = g.image;
    barrier.subresourceRange = view.subresourceRange;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = image.extent;
    Vk::vkCmdCopyBufferToImage(commands, g.staging, g.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &barrier);
    g.width = row.width;
    g.height = row.height;
    g.cell = row.cell;
    g.label_x = row.label_x;
    g.label_width = row.label_width;
    g.fg_x = row.fg_x;
    g.fg_width = row.fg_width;
    g.set = set;
    LOG_INFO("gpu.render", "frame-rate counter: digits drawn at %u pixels (%ux%u)", size, row.width, row.height);
    return &g;
}

void FpsCounter::Draw(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format, VkExtent2D extent,
                      u32 number, u32 row) {
    const VkPipeline pipeline = Pipeline(device, format);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    // In the top right corner of the game's picture (16:9, with bars in a window of another shape):
    // the font 20 pixels at 1080 lines, the pill 16 pixels from the corner.
    const VkRect2D picture = FitRect(VkExtent2D{16, 9}, extent);
    const u32 size = std::clamp<u32>((picture.extent.height * 20 + 540) / 1080, 12, 48);
    const Glyphs* g = GlyphsFor(device, commands, size);
    if (g == nullptr) {
        return;
    }
    Push push{};
    number = std::min<u32>(number, 9999);
    u32 digits[4] = {};
    u32 count = 0;
    do {
        digits[count++] = number % 10;
        number /= 10;
    } while (number != 0 && count < 4);
    for (u32 i = 0; i < count; ++i) {
        push.digits[i] = digits[count - 1 - i];
    }
    const u32 pad_x = std::max<u32>(4, (size * 11 + 10) / 20), pad_y = std::max<u32>(3, (size * 7 + 10) / 20);
    const u32 gap = std::max<u32>(2, (size * 6 + 10) / 20), margin = (size * 16 + 10) / 20;
    const u32 height = g->height + 2 * pad_y;
    const u32 width = pad_x + count * g->cell + gap + g->label_width + pad_x;
    const u32 below = row * (height + margin / 2); // a second pill under the first
    if (picture.extent.width < width + 2 * margin || picture.extent.height < height + 2 * margin + below) {
        return;
    }
    push.plate_width = static_cast<float>(width);
    push.plate_height = static_cast<float>(height);
    push.text_x = static_cast<float>(pad_x);
    push.text_y = static_cast<float>(pad_y);
    push.cell = static_cast<float>(g->cell);
    push.gap = static_cast<float>(gap);
    push.label_x = static_cast<float>(g->label_x);
    push.label_width = static_cast<float>(g->label_width);
    push.row_width = static_cast<float>(g->width);
    push.row_height = static_cast<float>(g->height);
    push.count = count;
    push.plate = 1;
    push.divider_x = -1.0f;
    const VkRect2D plate{{picture.offset.x + static_cast<s32>(picture.extent.width - margin - width),
                          picture.offset.y + static_cast<s32>(margin + below)},
                         {width, height}};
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
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &g->set, 0, nullptr);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &plate);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

void FpsCounter::DrawPair(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format,
                          VkExtent2D extent, u32 game, u32 shown) {
    const VkPipeline pipeline = Pipeline(device, format);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    // Sizes as in Draw: one pill in the top right corner of the game's picture.
    const VkRect2D picture = FitRect(VkExtent2D{16, 9}, extent);
    const u32 size = std::clamp<u32>((picture.extent.height * 20 + 540) / 1080, 12, 48);
    const Glyphs* g = GlyphsFor(device, commands, size);
    if (g == nullptr || g->fg_width == 0) {
        return;
    }
    const auto split = [](u32 number, Push* push) {
        number = std::min<u32>(number, 9999);
        u32 digits[4] = {};
        u32 count = 0;
        do {
            digits[count++] = number % 10;
            number /= 10;
        } while (number != 0 && count < 4);
        for (u32 i = 0; i < count; ++i) {
            push->digits[i] = digits[count - 1 - i];
        }
        push->count = count;
    };
    Push first{}, second{};
    split(game, &first);
    split(shown, &second);
    const u32 pad_x = std::max<u32>(4, (size * 11 + 10) / 20), pad_y = std::max<u32>(3, (size * 7 + 10) / 20);
    const u32 gap = std::max<u32>(2, (size * 6 + 10) / 20), margin = (size * 16 + 10) / 20;
    const u32 around = std::max<u32>(4, (size * 9 + 10) / 20); // room on each side of the line
    const u32 height = g->height + 2 * pad_y;
    const u32 left = first.count * g->cell + gap + g->label_width;
    const u32 right = second.count * g->cell + gap + g->fg_width;
    const u32 width = pad_x + left + around + 1 + around + right + pad_x;
    if (picture.extent.width < width + 2 * margin || picture.extent.height < height + 2 * margin) {
        return;
    }
    for (Push* push : {&first, &second}) {
        push->plate_width = static_cast<float>(width);
        push->plate_height = static_cast<float>(height);
        push->text_y = static_cast<float>(pad_y);
        push->cell = static_cast<float>(g->cell);
        push->gap = static_cast<float>(gap);
        push->row_width = static_cast<float>(g->width);
        push->row_height = static_cast<float>(g->height);
    }
    // First the pill, the game's frames and "FPS", and the line; then the pictures shown and "FG".
    first.text_x = static_cast<float>(pad_x);
    first.label_x = static_cast<float>(g->label_x);
    first.label_width = static_cast<float>(g->label_width);
    first.plate = 1;
    first.divider_x = static_cast<float>(pad_x + left + around) + 0.5f;
    second.text_x = static_cast<float>(pad_x + left + around + 1 + around);
    second.label_x = static_cast<float>(g->fg_x);
    second.label_width = static_cast<float>(g->fg_width);
    second.plate = 0;
    second.divider_x = -1.0f;
    const VkRect2D plate{{picture.offset.x + static_cast<s32>(picture.extent.width - margin - width),
                          picture.offset.y + static_cast<s32>(margin)},
                         {width, height}};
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
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &g->set, 0, nullptr);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &plate);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(first), &first);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    // The second draw blends over the first inside the same pass: the pixels it writes are glyphs
    // only (the pill's alpha is 0 there), so the order of the two in the pass is all that matters.
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(second), &second);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

} // namespace Gpu
