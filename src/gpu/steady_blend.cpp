// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/steady_blend.h"

#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "gpu/spirv.h"

namespace Gpu {
namespace {

constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

struct Push {
    float weight, scale_x, scale_y, width, height, sky_fresh, ghosts, effects, effect_level, ceiling, round_start;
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

// mean = mix(before(uv - motion(uv).xy * scale), min(now(uv), 250) squared, weight); root = sqrt(mean).
// Where the scene's depth is the sky's (0: nothing drawn there), the weight is 1: no light of the
// scene lies there to keep steady, and the smoke and sparks seen against the sky (which draw no
// motion) left the trail of their last 16 places there (the owner, 07/12/2026; push member 5 = 1).
std::vector<u32> Fragment(bool rounds) {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_float = m.Float(), t_vec2 = m.Vector(t_float, 2), t_vec4 = m.Vector(t_float, 4);
    const Id t_image = m.Type(spv::OpTypeImage, {t_float, spv::Dim2D, 0, 0, 0, 1, spv::ImageFormatUnknown});
    const Id t_sampler = m.Type(spv::OpTypeSampledImage, {t_image});
    Id sources[6];
    for (u32 i = 0; i < 6; ++i) {
        sources[i] = m.Global(t_sampler, spv::StorageClassUniformConstant);
        m.Decorate(sources[i], spv::DecorationDescriptorSet, {0});
        m.Decorate(sources[i], spv::DecorationBinding, {i});
    }
    const Id uv_in = m.Global(t_vec2, spv::StorageClassInput);
    m.Decorate(uv_in, spv::DecorationLocation, {0});
    const Id output = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(output, spv::DecorationLocation, {0});
    const Id root = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(root, spv::DecorationLocation, {1});
    Id rounds_out = 0;
    if (rounds) { // dlss_steady_ceiling: a third output only when it is on (the judge, 11/12/2026)
        rounds_out = m.Global(t_vec4, spv::StorageClassOutput);
        m.Decorate(rounds_out, spv::DecorationLocation, {2});
    }
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float,
                                t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < 11; ++i) {
        m.MemberDecorate(t_push, i, spv::DecorationOffset, {4 * i});
    }
    const Id push = m.Global(t_push, spv::StorageClassPushConstant);

    const Id main = m.BeginFunction(m.Void());
    const auto pushed = [&](u32 member) {
        return m.Load(t_float, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassPushConstant, t_float),
                                    {push, m.ConstU(member)}));
    };
    const Id uv = m.Load(t_vec2, uv_in);
    const Id lod = m.ConstF(0.0f);
    const auto sample = [&](u32 source, Id at) {
        return m.Op(spv::OpImageSampleExplicitLod, t_vec4,
                    {m.Load(t_sampler, sources[source]), at, spv::ImageOperandsLodMask, lod});
    };
    const Id now = sample(0, uv);
    const Id moved = sample(2, uv);
    const Id motion = m.Op(spv::OpVectorShuffle, t_vec2, {moved, moved, 0, 1});
    const Id scale = m.Op(spv::OpCompositeConstruct, t_vec2, {pushed(1), pushed(2)});
    const Id was_at = m.Op(spv::OpFSub, t_vec2, {uv, m.Op(spv::OpFMul, t_vec2, {motion, scale})});
    const Id before = sample(1, was_at);
    // The weight of the new frame: `weight` at rest, 1 from two pixels of motion a frame on.
    const Id size = m.Op(spv::OpCompositeConstruct, t_vec2, {pushed(3), pushed(4)});
    const Id speed = m.Ext(GLSLstd450Length, t_float, {m.Op(spv::OpFMul, t_vec2, {motion, size})});
    const Id clamped = m.Ext(GLSLstd450NClamp, t_float,
                             {m.Op(spv::OpFAdd, t_float, {pushed(0), m.Op(spv::OpFMul, t_float, {speed, m.ConstF(0.5f)})}),
                              m.ConstF(0.0f), m.ConstF(1.0f)});
    // Motion that is not a number (or infinite): taken as large motion, the frame as it is (fifth
    // review, R3; NClamp would have turned it into 0, the history kept unchanged).
    const Id speed_bad = m.Op(spv::OpLogicalOr, m.Bool(), {m.Op(spv::OpIsNan, m.Bool(), {speed}),
                                                          m.Op(spv::OpIsInf, m.Bool(), {speed})});
    // The sky: the scene's depth (reversed, the sky at 0) read at this pixel.
    const Id t_int = m.Int(), t_ivec2 = m.Vector(t_int, 2);
    const Id texel = m.Op(spv::OpConvertFToS, t_ivec2,
                          {m.Op(spv::OpFMul, t_vec2, {uv, m.Op(spv::OpCompositeConstruct, t_vec2, {pushed(3), pushed(4)})})});
    // The sky only where this pixel and its eight neighbours all are (the largest depth of the nine
    // is 0): a light or an edge standing against the sky moves by up to half a pixel with DLSS's
    // shift, so its pixels are the sky's in some frames; next to it they stay averaged.
    const Id depth_image = m.Op(spv::OpImage, t_image, {m.Load(t_sampler, sources[3])});
    const Id last = m.Op(spv::OpCompositeConstruct, t_ivec2,
                         {m.Op(spv::OpISub, t_int, {m.Op(spv::OpConvertFToS, t_int, {pushed(3)}), m.ConstI(1)}),
                          m.Op(spv::OpISub, t_int, {m.Op(spv::OpConvertFToS, t_int, {pushed(4)}), m.ConstI(1)})});
    const Id zero2 = m.ConstComposite(t_ivec2, {m.ConstI(0), m.ConstI(0)});
    Id deepest = m.ConstF(0.0f);
    for (s32 dy = -1; dy <= 1; ++dy) {
        for (s32 dx = -1; dx <= 1; ++dx) {
            const Id offset = m.ConstComposite(t_ivec2, {m.ConstI(dx), m.ConstI(dy)});
            const Id at = m.Ext(GLSLstd450SClamp, t_ivec2, {m.Op(spv::OpIAdd, t_ivec2, {texel, offset}), zero2, last});
            const Id value = m.Op(spv::OpCompositeExtract, t_float,
                                  {m.Op(spv::OpImageFetch, t_vec4, {depth_image, at, spv::ImageOperandsLodMask, m.ConstI(0)}), 0u});
            deepest = m.Ext(GLSLstd450NMax, t_float, {deepest, value});
        }
    }
    const Id sky = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(5), m.ConstF(0.5f)}),
                                                      m.Op(spv::OpFOrdLessThanEqual, m.Bool(), {deepest, m.ConstF(0.0f)})});
    // dlss_steady_focus_effects (push 7 on, 8 the level): where DLSS's effect mask says an ember or
    // spark passed in this frame or the last few, the frame as it is. Those draw no motion, so the
    // mean kept every place they passed: the depth of field's copy turned the fire's embers into red
    // dots and streaks over the trees (the judge, 11/12/2026, on the fire's recording).
    const Id effect = m.Op(spv::OpCompositeExtract, t_float, {sample(4, uv), 0u});
    // Not the frame as it is (two tries of 11/12: a far neon edge drawn as an effect blinked with the
    // jitter, 35 and 15 jumps on the rooftop) but the history held within this frame's darkest and
    // brightest around the pixel, as the ghosts' hold below does while the picture moves: an ember's
    // old places have only dark scenery around them now, and a neon edge that is there in this frame
    // or one pixel off keeps its mean.
    const Id effect_here = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(7), m.ConstF(0.5f)}),
                                                              m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {effect, pushed(8)})});
    const Id fresh_here = m.Op(spv::OpLogicalOr, m.Bool(), {speed_bad, sky});
    const Id moving_weight = m.Op(spv::OpSelect, t_float, {fresh_here, m.ConstF(1.0f), clamped});
    const Id t_bvec4 = m.Vector(m.Bool(), 4);
    const Id none = m.ConstComposite(t_vec4, {m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(0.0f)});
    const Id now_bad = m.Op(spv::OpLogicalOr, t_bvec4, {m.Op(spv::OpIsNan, t_bvec4, {now}),
                                                       m.Op(spv::OpIsInf, t_bvec4, {now})});
    const Id current = m.Ext(GLSLstd450NMax, t_vec4, {m.Op(spv::OpSelect, t_vec4, {now_bad, none, now}), none});
    // Keep the squared history within the half-float range, including when it is reset.
    const Id most = m.ConstComposite(t_vec4, {m.ConstF(250.0f), m.ConstF(250.0f), m.ConstF(250.0f), m.ConstF(250.0f)});
    const Id held = m.Ext(GLSLstd450NMin, t_vec4, {current, most});
    const Id squared = m.Op(spv::OpFMul, t_vec4, {held, held});
    // A history value that is not a number or infinite is not kept: it would stay in the mean for
    // good (mix with weight 1 still multiplies it by 0, which gives NaN). Fifth review, R3.
    const Id before_bad = m.Op(spv::OpLogicalOr, t_bvec4, {m.Op(spv::OpIsNan, t_bvec4, {before}),
                                                          m.Op(spv::OpIsInf, t_bvec4, {before})});
    const Id kept = m.Op(spv::OpSelect, t_vec4, {before_bad, squared, before});
    // Lights the mean kept where they no longer are (dlss_steady_ghosts; the owner, 08/12/2026: the
    // neon's, the smoke's and the street lamps' light "ficava nas árvores ... até uma hora ele
    // estabilizar", his video of 11:11). Where the scenery behind a light moves less than the light
    // (a lamp in front of far trees, the hero's own neon and smoke, which draw no motion), the history
    // read from the scenery's last place still holds the light, and the mean kept it for some 30
    // frames. While the picture moves, the history is held within the darkest and brightest of this
    // frame at the pixel and the four pixels beside it (at this picture's own spacing), as every
    // temporal filter does; fully from 0.05 of a pixel a frame on, not at all under 0.01 (far scenery
    // moves about 0.2 of a pixel a frame while the hero runs past it; a first version with the 3x3
    // neighbours and full only from 0.15 still left a faint glow beside the neon, the owner: "Aparece,
    // mas de leve"). Standing still nothing
    // changes: a far lamp the jitter shows one frame in ten is missing from the whole neighbourhood in
    // the other nine, and holding it there made the lamp the owner circled blink (lights test: 64
    // jumps). A first try (08/12 morning) dropped a pixel's mean when it fell under half and had
    // rarely been above twice it: a street lamp's light that had just arrived counted as "often
    // above" and still left trails.
    Id low = 0, high = 0;
    for (s32 dy = -1; dy <= 1; ++dy) {
        for (s32 dx = -1; dx <= 1; ++dx) {
            if (dx != 0 && dy != 0) {
                continue;  // the four beside it only: the corners kept a light one pixel off
            }
            Id value = squared;
            if (dx != 0 || dy != 0) {
                const Id step = m.Op(spv::OpCompositeConstruct, t_vec2,
                                     {m.Op(spv::OpFDiv, t_float, {m.ConstF(static_cast<float>(dx)), pushed(3)}),
                                      m.Op(spv::OpFDiv, t_float, {m.ConstF(static_cast<float>(dy)), pushed(4)})});
                const Id beside = sample(0, m.Op(spv::OpFAdd, t_vec2, {uv, step}));
                const Id beside_bad = m.Op(spv::OpLogicalOr, t_bvec4, {m.Op(spv::OpIsNan, t_bvec4, {beside}),
                                                                    m.Op(spv::OpIsInf, t_bvec4, {beside})});
                const Id beside_held = m.Ext(GLSLstd450NMin, t_vec4,
                                           {m.Ext(GLSLstd450NMax, t_vec4, {m.Op(spv::OpSelect, t_vec4, {beside_bad, none, beside}), none}), most});
                value = m.Op(spv::OpFMul, t_vec4, {beside_held, beside_held});
            }
            low = low ? m.Ext(GLSLstd450NMin, t_vec4, {low, value}) : value;
            high = high ? m.Ext(GLSLstd450NMax, t_vec4, {high, value}) : value;
        }
    }
    const Id held_kept = m.Ext(GLSLstd450NClamp, t_vec4, {kept, low, high});
    const Id hold = m.Ext(GLSLstd450SmoothStep, t_float, {m.ConstF(0.01f), m.ConstF(0.05f), speed});
    const Id hold_on = m.Op(spv::OpLogicalAnd, m.Bool(),
                            {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(6), m.ConstF(0.5f)}),
                             m.Op(spv::OpLogicalNot, m.Bool(), {speed_bad})});
    const Id amount = m.Op(spv::OpSelect, t_float,
                           {effect_here, m.ConstF(1.0f), m.Op(spv::OpSelect, t_float, {hold_on, hold, m.ConstF(0.0f)})});
    const Id held_used = m.Ext(GLSLstd450FMix, t_vec4, {kept, held_kept, m.Op(spv::OpCompositeConstruct, t_vec4, {amount, amount, amount, amount})});
    // dlss_steady_ceiling (push 9 on, 10 the first frame of a jitter round; steady_ceiling.h has the rule
    // as a plain function and its test): the brightest square this pixel had in each of the last three
    // whole rounds and so far in this one (the sixth source, looked up where the pixel was a frame ago:
    // the pixel itself at rest, its neighbours only where that place lies between texels). The history
    // may not be brighter than max(this frame's brightest at the pixel and the four beside it, the middle
    // of the three whole rounds, the smaller of this round and the last): a lamp the jitter shows once a
    // round is in them and keeps its mean, also when it missed one visit; an ember, a spark or a particle
    // that passed was in one round only, and its old places fall to what is there now.
    Id used = held_used;
    if (rounds) {
    const auto largest3 = [&](Id v) {
        return m.Ext(GLSLstd450NMax, t_float,
                     {m.Ext(GLSLstd450NMax, t_float, {m.Op(spv::OpCompositeExtract, t_float, {v, 0u}),
                                                      m.Op(spv::OpCompositeExtract, t_float, {v, 1u})}),
                      m.Op(spv::OpCompositeExtract, t_float, {v, 2u})});
    };
    const Id rounds_image = m.Op(spv::OpImage, t_image, {m.Load(t_sampler, sources[5])});
    // The place a frame ago in texels, nudged by 0.01 (steady_ceiling.h, Taps): at rest it is the pixel
    // itself and only that texel is read; a neighbour only where the place lies between texels. Reading
    // the four always (1ecca01) moved a bright value one texel a frame with the camera still (the judge).
    const Id place = m.Op(spv::OpFAdd, t_vec2,
                          {m.Op(spv::OpFSub, t_vec2, {m.Op(spv::OpFMul, t_vec2, {was_at, size}),
                                                      m.ConstComposite(t_vec2, {m.ConstF(0.5f), m.ConstF(0.5f)})}),
                           m.ConstComposite(t_vec2, {m.ConstF(0.01f), m.ConstF(0.01f)})});
    const Id floored = m.Ext(GLSLstd450Floor, t_vec2, {place});
    const Id corner = m.Op(spv::OpConvertFToS, t_ivec2, {floored});
    const Id part = m.Op(spv::OpFSub, t_vec2, {place, floored});
    const Id between_x = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {m.Op(spv::OpCompositeExtract, t_float, {part, 0u}), m.ConstF(0.02f)});
    const Id between_y = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {m.Op(spv::OpCompositeExtract, t_float, {part, 1u}), m.ConstF(0.02f)});
    Id rounds_before = 0;
    for (s32 dy = 0; dy <= 1; ++dy) {
        for (s32 dx = 0; dx <= 1; ++dx) {
            const Id step = m.Op(spv::OpCompositeConstruct, t_ivec2,
                                 {dx == 0 ? m.ConstI(0) : m.Op(spv::OpSelect, t_int, {between_x, m.ConstI(1), m.ConstI(0)}),
                                  dy == 0 ? m.ConstI(0) : m.Op(spv::OpSelect, t_int, {between_y, m.ConstI(1), m.ConstI(0)})});
            const Id at = m.Ext(GLSLstd450SClamp, t_ivec2, {m.Op(spv::OpIAdd, t_ivec2, {corner, step}), zero2, last});
            const Id value = m.Op(spv::OpImageFetch, t_vec4, {rounds_image, at, spv::ImageOperandsLodMask, m.ConstI(0)});
            rounds_before = rounds_before ? m.Ext(GLSLstd450NMax, t_vec4, {rounds_before, value}) : value;
        }
    }
    const Id start = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(10), m.ConstF(0.5f)});
    const Id was_oldest = m.Op(spv::OpCompositeExtract, t_float, {rounds_before, 0u});
    const Id was_older = m.Op(spv::OpCompositeExtract, t_float, {rounds_before, 1u});
    const Id was_last = m.Op(spv::OpCompositeExtract, t_float, {rounds_before, 2u});
    const Id was_now = m.Op(spv::OpCompositeExtract, t_float, {rounds_before, 3u});
    const Id this_square = largest3(squared);
    // A start or a cut (the weight is 1, no history): the rounds begin from this frame.
    const Id seed = m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {pushed(0), m.ConstF(1.0f)});
    const Id oldest = m.Op(spv::OpSelect, t_float, {seed, this_square, m.Op(spv::OpSelect, t_float, {start, was_older, was_oldest})});
    const Id older = m.Op(spv::OpSelect, t_float, {seed, this_square, m.Op(spv::OpSelect, t_float, {start, was_last, was_older})});
    const Id last_round = m.Op(spv::OpSelect, t_float, {seed, this_square, m.Op(spv::OpSelect, t_float, {start, was_now, was_last})});
    const Id this_round = m.Op(spv::OpSelect, t_float,
                               {seed, this_square,
                                m.Ext(GLSLstd450NMax, t_float,
                                      {m.Op(spv::OpSelect, t_float, {start, m.ConstF(0.0f), was_now}), this_square})});
    m.Store(rounds_out, m.Op(spv::OpCompositeConstruct, t_vec4, {oldest, older, last_round, this_round}));
    // The middle of the last three whole rounds, or the smaller of this round and the last
    // (steady_ceiling.h): a lamp that missed one visit keeps its mean, a light that comes on is kept from
    // its second visit, and two embers at one pixel two or three rounds apart are not taken for a lamp.
    const Id middle = m.Ext(GLSLstd450NMax, t_float,
                            {m.Ext(GLSLstd450NMin, t_float, {last_round, older}),
                             m.Ext(GLSLstd450NMin, t_float, {m.Ext(GLSLstd450NMax, t_float, {last_round, older}), oldest})});
    const Id lately = m.Ext(GLSLstd450NMin, t_float, {this_round, last_round});
    const Id ceiling = m.Ext(GLSLstd450NMax, t_float, {largest3(high), m.Ext(GLSLstd450NMax, t_float, {middle, lately})});
    const Id history_most = largest3(held_used);
    const Id over = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {history_most, ceiling});
    const Id cut = m.Op(spv::OpSelect, t_float,
                        {over, m.Op(spv::OpFDiv, t_float, {ceiling, m.Ext(GLSLstd450NMax, t_float, {history_most, m.ConstF(1e-20f)})}),
                         m.ConstF(1.0f)});
    const Id ceiling_on = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(9), m.ConstF(0.5f)}),
                                                            m.Op(spv::OpLogicalNot, m.Bool(), {speed_bad})});
    const Id cut_used = m.Op(spv::OpFMul, t_vec4, {held_used, m.Op(spv::OpCompositeConstruct, t_vec4, {cut, cut, cut, cut})});
    used = m.Op(spv::OpSelect, t_vec4, {ceiling_on, cut_used, held_used});
    }
    const Id weight = moving_weight;
    const Id weights = m.Op(spv::OpCompositeConstruct, t_vec4, {weight, weight, weight, weight});
    const Id mean = m.Ext(GLSLstd450FMix, t_vec4, {used, squared, weights});
    const Id full_weight = m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {weight, m.ConstF(1.0f)});
    const Id full_weights = m.Op(spv::OpCompositeConstruct, t_bvec4,
                                 {full_weight, full_weight, full_weight, full_weight});
    const Id use_current = m.Op(spv::OpLogicalOr, t_bvec4, {full_weights, before_bad});
    const Id rms = m.Ext(GLSLstd450Sqrt, t_vec4, {m.Ext(GLSLstd450NMax, t_vec4, {mean, none})});
    m.Store(output, mean);
    // The alpha is the frame's own.
    const Id shown = m.Op(spv::OpSelect, t_vec4, {use_current, current, rms});
    m.Store(root, m.Op(spv::OpCompositeInsert, t_vec4,
                       {m.Op(spv::OpCompositeExtract, t_float, {current, 3u}), shown, 3u}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

bool Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        LOG_WARN("gpu.render", "steady bloom: %s failed (%s); the bloom reads the lit scene as it is", operation,
                 Vk::ResultName(result));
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

SteadyBlend::~SteadyBlend() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    Vk::vkDestroyPipeline(device_, pipeline_, nullptr);
    Vk::vkDestroyDescriptorPool(device_, pool_, nullptr);
    Vk::vkDestroySampler(device_, sampler_, nullptr);
    Vk::vkDestroyPipelineLayout(device_, layout_, nullptr);
    Vk::vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

bool SteadyBlend::Ready(VkDevice device, bool rounds) {
    if (tried_) {
        return pipeline_ != VK_NULL_HANDLE;
    }
    tried_ = true;
    device_ = device;
    rounds_ = rounds;
    constexpr VkDescriptorType kType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding bindings[6] = {{0, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {1, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {2, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {3, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {4, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {5, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 6,
                                                    bindings};
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const VkDescriptorPoolSize count{kType, static_cast<u32>(6 * sets_.size())};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                                static_cast<u32>(sets_.size()), 1, &count};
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
    VkDescriptorSetLayout layouts[8];
    for (VkDescriptorSetLayout& layout : layouts) {
        layout = set_layout_;
    }
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool_,
                                                static_cast<u32>(sets_.size()), layouts};
    if (!Check(Vk::vkAllocateDescriptorSets(device, &allocate, sets_.data()), "descriptor sets")) {
        return false;
    }

    const VkShaderModule vertex = Shader(device, Triangle());
    const VkShaderModule fragment = Shader(device, Fragment(rounds));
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
        VkPipelineColorBlendAttachmentState attachments[3]{};
        attachments[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                        VK_COLOR_COMPONENT_A_BIT;
        attachments[1] = attachments[2] = attachments[0];
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = rounds ? 3 : 2;
        blend.pAttachments = attachments;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                        2, states};
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        const VkFormat formats[3] = {kFormat, kFormat, kFormat};
        rendering.colorAttachmentCount = rounds ? 3 : 2;
        rendering.pColorAttachmentFormats = formats;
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
    }
    Vk::vkDestroyShaderModule(device, fragment, nullptr);
    Vk::vkDestroyShaderModule(device, vertex, nullptr);
    return pipeline_ != VK_NULL_HANDLE;
}

void SteadyBlend::SetSources(u32 slot, const VkImageView views[6], const VkImageLayout layouts[6]) {
    const VkDescriptorImageInfo images[6] = {{sampler_, views[0], layouts[0]}, {sampler_, views[1], layouts[1]},
                                             {sampler_, views[2], layouts[2]}, {sampler_, views[3], layouts[3]},
                                             {sampler_, views[4], layouts[4]}, {sampler_, views[5], layouts[5]}};
    VkWriteDescriptorSet writes[6];
    for (u32 i = 0; i < 6; ++i) {
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot], i, 0, 1,
                                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[i]};
    }
    Vk::vkUpdateDescriptorSets(device_, 6, writes, 0, nullptr);
}

void SteadyBlend::Draw(VkCommandBuffer commands, u32 slot, VkImageView mean, VkImageView root, VkImageView rounds,
                       VkExtent2D extent, float weight, float scale_x, float scale_y, bool sky_fresh, bool ghosts,
                       bool effects, float effect_level, bool ceiling, bool round_start) const {
    VkRenderingAttachmentInfo attachments[3]{};
    for (u32 i = 0; i < 3; ++i) {
        attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        attachments[i].imageView = i == 0 ? mean : i == 1 ? root : rounds;
        attachments[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = rounds_ ? 3 : 2;
    rendering.pColorAttachments = attachments;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f,
                              1.0f};
    const Push push{weight, scale_x, scale_y, static_cast<float>(extent.width), static_cast<float>(extent.height),
                    sky_fresh ? 1.0f : 0.0f, ghosts ? 1.0f : 0.0f, effects ? 1.0f : 0.0f, effect_level,
                    ceiling ? 1.0f : 0.0f, round_start ? 1.0f : 0.0f};
    Vk::vkCmdBeginRendering(commands, &rendering);
    Vk::vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[slot], 0, nullptr);
    Vk::vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    Vk::vkCmdSetViewport(commands, 0, 1, &viewport);
    Vk::vkCmdSetScissor(commands, 0, 1, &rendering.renderArea);
    Vk::vkCmdDraw(commands, 3, 1, 0, 0);
    Vk::vkCmdEndRendering(commands);
}

} // namespace Gpu
