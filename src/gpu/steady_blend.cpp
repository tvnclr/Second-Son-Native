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
    float meter, depth_tag, view, lit_share, places, taps_near, phase, phases;
};
constexpr u32 kPushMembers = 19;
// dlss_steady_depth: the reversed depth in the mean's alpha is kept times this, so that a far hillside's
// depth (about 1e-4) is a normal half-float number and not a denormal one.
constexpr float kDepthScale = 1024.0f;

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
std::vector<u32> Fragment(bool rounds, bool meter, bool counts) {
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
    // dlss_steady_lit_frames (with the ceiling): the lit frames of this round and the last, read (binding 7)
    // and written (a fourth output).
    Id counts_out = 0, counts_source = 0;
    if (counts) {
        counts_out = m.Global(t_vec4, spv::StorageClassOutput);
        m.Decorate(counts_out, spv::DecorationLocation, {3});
        counts_source = m.Global(t_sampler, spv::StorageClassUniformConstant);
        m.Decorate(counts_source, spv::DecorationDescriptorSet, {0});
        m.Decorate(counts_source, spv::DecorationBinding, {7});
    }
    // dlss_trail_meter: counters the pass adds to (binding 6, a storage buffer of kTrailCounters words:
    // the first half pixels whose history is brighter than anything around them now, the second half
    // darker; spread over many words by the pixel's place so that few pixels add to one word).
    Id t_uint = 0, counters = 0;
    if (meter) {
        t_uint = m.Uint();
        const Id t_words = m.Array(t_uint, kTrailCounters);
        m.Decorate(t_words, spv::DecorationArrayStride, {4});
        const Id t_block = m.Struct({t_words});
        m.Decorate(t_block, spv::DecorationBlock);
        m.MemberDecorate(t_block, 0, spv::DecorationOffset, {0});
        counters = m.Global(t_block, spv::StorageClassStorageBuffer);
        m.Decorate(counters, spv::DecorationDescriptorSet, {0});
        m.Decorate(counters, spv::DecorationBinding, {6});
    }
    const Id t_push = m.Struct({t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float,
                                t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float, t_float});
    m.Decorate(t_push, spv::DecorationBlock);
    for (u32 i = 0; i < kPushMembers; ++i) {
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
    // (The reversed depth: `deepest` is the largest of the nine, the nearest; `farthest` the smallest;
    // `depth_here` this pixel's; dlss_steady_depth below uses all three.)
    Id deepest = m.ConstF(0.0f), farthest = 0, depth_here = 0;
    for (s32 dy = -1; dy <= 1; ++dy) {
        for (s32 dx = -1; dx <= 1; ++dx) {
            const Id offset = m.ConstComposite(t_ivec2, {m.ConstI(dx), m.ConstI(dy)});
            const Id at = m.Ext(GLSLstd450SClamp, t_ivec2, {m.Op(spv::OpIAdd, t_ivec2, {texel, offset}), zero2, last});
            const Id value = m.Op(spv::OpCompositeExtract, t_float,
                                  {m.Op(spv::OpImageFetch, t_vec4, {depth_image, at, spv::ImageOperandsLodMask, m.ConstI(0)}), 0u});
            deepest = m.Ext(GLSLstd450NMax, t_float, {deepest, value});
            farthest = farthest ? m.Ext(GLSLstd450NMin, t_float, {farthest, value}) : value;
            if (dx == 0 && dy == 0) {
                depth_here = value;
            }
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
    // dlss_steady_depth (push 12): the mean's alpha carries the depth of what it holds (the reversed
    // depth times kDepthScale, mixed with the same weight as the colour). Where the history's depth is
    // nearer than anything around the pixel now (by a quarter) or farther than everything (by a fifth),
    // the history belongs to something that is no longer there: an antenna, a roof edge or the hero's
    // neon that passed in front of a far hillside left copies of itself on it for some 17 frames, cut
    // at the hillside's edge because the sky takes the frame as it is (the owner's video of 11/12/2026,
    // "carimbos"). Such a history is held within this frame's darkest and brightest around the pixel,
    // like the ghosts' hold. A far lamp the jitter shows now and then has the depth of what is around it
    // and keeps its mean. Not where the nine depths are all the sky's (a lamp against the sky in a frame
    // that missed it: the bloom's chain keeps its mean there).
    const Id depth_on = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(12), m.ConstF(0.5f)});
    const Id depth_scale = m.ConstF(kDepthScale);
    const Id depth_now = m.Op(spv::OpFMul, t_float, {depth_here, depth_scale});
    const Id depth_was = m.Op(spv::OpCompositeExtract, t_float, {before, 3u});
    const Id depth_was_bad = m.Op(spv::OpLogicalOr, m.Bool(), {m.Op(spv::OpIsNan, m.Bool(), {depth_was}),
                                                              m.Op(spv::OpIsInf, m.Bool(), {depth_was})});
    const Id too_near = m.Op(spv::OpFOrdGreaterThan, m.Bool(),
                             {depth_was, m.Op(spv::OpFAdd, t_float, {m.Op(spv::OpFMul, t_float, {deepest, m.ConstF(1.25f * kDepthScale)}),
                                                                     m.ConstF(1e-6f)})});
    const Id too_far = m.Op(spv::OpFOrdLessThan, m.Bool(),
                            {depth_was, m.Op(spv::OpFSub, t_float, {m.Op(spv::OpFMul, t_float, {farthest, m.ConstF(0.8f * kDepthScale)}),
                                                                    m.ConstF(1e-6f)})});
    const Id not_sky_around = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {deepest, m.ConstF(0.0f)});
    const Id other_depth = m.Op(spv::OpLogicalAnd, m.Bool(),
                                {m.Op(spv::OpLogicalAnd, m.Bool(), {depth_on, not_sky_around}),
                                 m.Op(spv::OpLogicalOr, m.Bool(), {m.Op(spv::OpLogicalOr, m.Bool(), {too_near, too_far}), depth_was_bad})});
    const Id amount = m.Op(spv::OpSelect, t_float,
                           {m.Op(spv::OpLogicalOr, m.Bool(), {effect_here, other_depth}), m.ConstF(1.0f),
                            m.Op(spv::OpSelect, t_float, {hold_on, hold, m.ConstF(0.0f)})});
    const Id held_used = m.Ext(GLSLstd450FMix, t_vec4, {kept, held_kept, m.Op(spv::OpCompositeConstruct, t_vec4, {amount, amount, amount, amount})});
    // dlss_steady_ceiling (push 9 on, 10 the first frame of a jitter round; steady_ceiling.h has the rule
    // as a plain function and its test): the brightest square this pixel had in each of the last three
    // whole rounds and so far in this one (the sixth source, looked up where the pixel was a frame ago:
    // the pixel itself at rest, its neighbours only where that place lies between texels). The history
    // may not be brighter than max(this frame's brightest at the pixel and the four beside it, the middle
    // of the three whole rounds, the smaller of this round and the last): a lamp the jitter shows once a
    // round is in them and keeps its mean, also when it missed one visit; an ember, a spark or a particle
    // that passed was in one round only, and its old places fall to what is there now.
    const auto largest3 = [&](Id v) {
        return m.Ext(GLSLstd450NMax, t_float,
                     {m.Ext(GLSLstd450NMax, t_float, {m.Op(spv::OpCompositeExtract, t_float, {v, 0u}),
                                                      m.Op(spv::OpCompositeExtract, t_float, {v, 1u})}),
                      m.Op(spv::OpCompositeExtract, t_float, {v, 2u})});
    };
    Id used = held_used;
    // dlss_trail_meter's split of the brighter pixels by what set the ceiling (0 this frame's neighbours or no
    // ceiling, 1 the middle of the three whole rounds, 2 this round and the last; the judge, 12/12/2026).
    const Id t_uint_term = m.Uint();
    Id ceiling_term = m.ConstU(0);
    if (rounds) {
    const Id rounds_image = m.Op(spv::OpImage, t_image, {m.Load(t_sampler, sources[5])});
    // The place a frame ago in texels, nudged by 0.01 (steady_ceiling.h, Taps): at rest it is the pixel
    // itself and only that texel is read; a neighbour only where the place lies between texels. Reading
    // the four always (1ecca01) moved a bright value one texel a frame with the camera still (the judge).
    const Id place = m.Op(spv::OpFAdd, t_vec2,
                          {m.Op(spv::OpFSub, t_vec2, {m.Op(spv::OpFMul, t_vec2, {was_at, size}),
                                                      m.ConstComposite(t_vec2, {m.ConstF(0.5f), m.ConstF(0.5f)})}),
                           m.ConstComposite(t_vec2, {m.ConstF(0.01f), m.ConstF(0.01f)})});
    const Id floored = m.Ext(GLSLstd450Floor, t_vec2, {place});
    // dlss_steady_taps (push 16, a test): the one texel the place a frame ago falls in, never two (reading
    // the larger of two spreads a bright value by a texel a frame whenever the scenery moves at all).
    const Id near_taps = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(16), m.ConstF(0.5f)});
    const Id corner = m.Op(spv::OpSelect, t_ivec2,
                           {m.Op(spv::OpCompositeConstruct, m.Vector(m.Bool(), 2), {near_taps, near_taps}),
                            m.Op(spv::OpConvertFToS, t_ivec2, {m.Ext(GLSLstd450Floor, t_vec2, {m.Op(spv::OpFMul, t_vec2, {was_at, size})})}),
                            m.Op(spv::OpConvertFToS, t_ivec2, {floored})});
    const Id part = m.Op(spv::OpFSub, t_vec2, {place, floored});
    const Id between_x = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpLogicalNot, m.Bool(), {near_taps}),
                              m.Op(spv::OpFOrdGreaterThan, m.Bool(), {m.Op(spv::OpCompositeExtract, t_float, {part, 0u}), m.ConstF(0.02f)})});
    const Id between_y = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpLogicalNot, m.Bool(), {near_taps}),
                              m.Op(spv::OpFOrdGreaterThan, m.Bool(), {m.Op(spv::OpCompositeExtract, t_float, {part, 1u}), m.ConstF(0.02f)})});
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
    // dlss_steady_lit_frames' picture, read here (its last two channels carry the phases below).
    Id counts_early = 0;
    Id p_this = 0, p_last = 0, p_older = 0, p_oldest = 0;
    const auto matched = [&](Id a, Id b) { // two phases of the round within one frame of each other, round the circle
        const Id d = m.Ext(GLSLstd450FAbs, t_float, {m.Op(spv::OpFSub, t_float, {a, b})});
        const Id around = m.Ext(GLSLstd450NMin, t_float, {d, m.Op(spv::OpFSub, t_float, {pushed(15), d})});
        return m.Op(spv::OpFOrdLessThanEqual, m.Bool(), {around, m.ConstF(1.5f)});
    };
    if (counts) {
        const Id counts_image = m.Op(spv::OpImage, t_image, {m.Load(t_sampler, counts_source)});
        for (s32 dy = 0; dy <= 1; ++dy) {
            for (s32 dx = 0; dx <= 1; ++dx) {
                const Id step = m.Op(spv::OpCompositeConstruct, t_ivec2,
                                     {dx == 0 ? m.ConstI(0) : m.Op(spv::OpSelect, t_int, {between_x, m.ConstI(1), m.ConstI(0)}),
                                      dy == 0 ? m.ConstI(0) : m.Op(spv::OpSelect, t_int, {between_y, m.ConstI(1), m.ConstI(0)})});
                const Id at = m.Ext(GLSLstd450SClamp, t_ivec2, {m.Op(spv::OpIAdd, t_ivec2, {corner, step}), zero2, last});
                const Id value = m.Op(spv::OpImageFetch, t_vec4, {counts_image, at, spv::ImageOperandsLodMask, m.ConstI(0)});
                // The first tap only for the phases (a phase is not a quantity that a larger value makes safer).
                counts_early = counts_early ? m.Ext(GLSLstd450NMax, t_vec4, {counts_early, value}) : value;
                if (dx == 0 && dy == 0) {
                    const Id z = m.Op(spv::OpCompositeExtract, t_float, {value, 2u});
                    const Id w = m.Op(spv::OpCompositeExtract, t_float, {value, 3u});
                    const Id z_hi = m.Ext(GLSLstd450Floor, t_float, {m.Op(spv::OpFDiv, t_float, {m.Op(spv::OpFAdd, t_float, {z, m.ConstF(0.5f)}), pushed(15)})});
                    const Id w_hi = m.Ext(GLSLstd450Floor, t_float, {m.Op(spv::OpFDiv, t_float, {m.Op(spv::OpFAdd, t_float, {w, m.ConstF(0.5f)}), pushed(15)})});
                    const Id was_p_this = m.Op(spv::OpFSub, t_float, {z, m.Op(spv::OpFMul, t_float, {z_hi, pushed(15)})});
                    const Id was_p_older = m.Op(spv::OpFSub, t_float, {w, m.Op(spv::OpFMul, t_float, {w_hi, pushed(15)})});
                    // dlss_steady_phases: the frame of the round where each round's brightest square fell.
                    const Id phase = pushed(17);
                    const Id fresh = m.Op(spv::OpLogicalOr, m.Bool(), {seed, start});
                    p_this = m.Op(spv::OpSelect, t_float,
                                  {m.Op(spv::OpLogicalOr, m.Bool(), {fresh, m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {this_square, was_now})}),
                                   phase, was_p_this});
                    p_last = m.Op(spv::OpSelect, t_float, {seed, phase, m.Op(spv::OpSelect, t_float, {start, was_p_this, z_hi})});
                    p_older = m.Op(spv::OpSelect, t_float, {seed, phase, m.Op(spv::OpSelect, t_float, {start, z_hi, was_p_older})});
                    p_oldest = m.Op(spv::OpSelect, t_float, {seed, phase, m.Op(spv::OpSelect, t_float, {start, was_p_older, w_hi})});
                }
            }
        }
    }    // The middle of the last three whole rounds, or the smaller of this round and the last
    // (steady_ceiling.h): a lamp that missed one visit keeps its mean, a light that comes on is kept from
    // its second visit, and two embers at one pixel two or three rounds apart are not taken for a lamp.
    Id middle = m.Ext(GLSLstd450NMax, t_float,
                            {m.Ext(GLSLstd450NMin, t_float, {last_round, older}),
                             m.Ext(GLSLstd450NMin, t_float, {m.Ext(GLSLstd450NMax, t_float, {last_round, older}), oldest})});
    Id lately = m.Ext(GLSLstd450NMin, t_float, {this_round, last_round});
    // dlss_steady_phases (push 18; with the lit frames): a round counts with another only where their brightest
    // squares fell at the same frame of the round, give or take one. A far lamp the jitter shows comes back at
    // the same frame every round; the neon's ribbons, a burst's swirl and sparks light a pixel at no fixed
    // frame, and the "two rounds of three" let them stay for two or three rounds (the judge and the research,
    // 12/12/2026: "a lamp has a phase, an effect has none").
    if (counts) {
        const Id phases_on = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(18), m.ConstF(0.5f)});
        const auto pair = [&](Id a, Id pa, Id b, Id pb) {
            return m.Op(spv::OpSelect, t_float, {matched(pa, pb), m.Ext(GLSLstd450NMin, t_float, {a, b}), m.ConstF(0.0f)});
        };
        const Id middle_p = m.Ext(GLSLstd450NMax, t_float,
                                  {pair(last_round, p_last, older, p_older),
                                   m.Ext(GLSLstd450NMax, t_float, {pair(last_round, p_last, oldest, p_oldest), pair(older, p_older, oldest, p_oldest)})});
        middle = m.Op(spv::OpSelect, t_float, {phases_on, middle_p, middle});
        lately = m.Op(spv::OpSelect, t_float, {phases_on, pair(this_round, p_this, last_round, p_last), lately});
    }
    const Id ceiling = m.Ext(GLSLstd450NMax, t_float, {largest3(high), m.Ext(GLSLstd450NMax, t_float, {middle, lately})});
    ceiling_term = m.Op(spv::OpSelect, t_uint_term,
                        {m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {largest3(high), m.Ext(GLSLstd450NMax, t_float, {middle, lately})}),
                         m.ConstU(0), m.Op(spv::OpSelect, t_uint_term, {m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {middle, lately}), m.ConstU(1), m.ConstU(2)})});
    const Id history_most = largest3(held_used);
    const Id over = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {history_most, ceiling});
    const Id cut = m.Op(spv::OpSelect, t_float,
                        {over, m.Op(spv::OpFDiv, t_float, {ceiling, m.Ext(GLSLstd450NMax, t_float, {history_most, m.ConstF(1e-20f)})}),
                         m.ConstF(1.0f)});
    const Id ceiling_on = m.Op(spv::OpLogicalAnd, m.Bool(), {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(9), m.ConstF(0.5f)}),
                                                            m.Op(spv::OpLogicalNot, m.Bool(), {speed_bad})});
    const Id cut_used = m.Op(spv::OpFMul, t_vec4, {held_used, m.Op(spv::OpCompositeConstruct, t_vec4, {cut, cut, cut, cut})});
    used = m.Op(spv::OpSelect, t_vec4, {ceiling_on, cut_used, held_used});
    // dlss_steady_lit_frames (push 14 the share of a round, 15 the round's frames; the eighth source and the
    // fourth output): how many frames of this round and of the last the pixel was lit (this frame's
    // square at least half its history's), looked up like the rounds. A far lamp the jitter shows is lit
    // in one or two frames a round, the same places every round; a shot's burst, a dash's ribbons or a
    // neon-lit antenna that covered the pixel were lit in most frames of a round. Where the pixel was lit
    // in at least that share of this round or the last and is now darker than half its history at the
    // pixel and the four beside it, the thing has gone: its history is held within this frame's darkest
    // and brightest there. The ceiling let such a light stay for two or three rounds (a 400 ms shot is two
    // rounds, so "seen in two rounds" took it for a lamp; the judge and the research, 12/12/2026, each
    // on their own: "a lamp has a phase, an effect has none").
    if (counts) {
        const Id counts_before = counts_early; // looked up with the rounds, above
        const Id was_this_lit = m.Op(spv::OpCompositeExtract, t_float, {counts_before, 0u});
        const Id was_last_lit = m.Op(spv::OpCompositeExtract, t_float, {counts_before, 1u});
        const Id lit = m.Op(spv::OpSelect, t_float,
                            {m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(),
                                  {this_square, m.Op(spv::OpFMul, t_float, {largest3(kept), m.ConstF(0.5f)})}),
                             m.ConstF(1.0f), m.ConstF(0.0f)});
        const Id this_lit = m.Op(spv::OpSelect, t_float,
                                 {m.Op(spv::OpLogicalOr, m.Bool(), {seed, start}), lit, m.Op(spv::OpFAdd, t_float, {was_this_lit, lit})});
        const Id last_lit = m.Op(spv::OpSelect, t_float,
                                 {seed, m.ConstF(0.0f), m.Op(spv::OpSelect, t_float, {start, was_this_lit, was_last_lit})});
        // The phases, two to a channel, with the round's own length as the base (a half float holds whole
        // numbers to 2048: 45 x 44 + 44 at most, so rounds up to 45 frames: Quality 18, Balanced 24,
        // Performance 33; the judge on 0.5.3).
        const Id packed_this = m.Op(spv::OpFAdd, t_float, {p_this, m.Op(spv::OpFMul, t_float, {p_last, pushed(15)})});
        const Id packed_older = m.Op(spv::OpFAdd, t_float, {p_older, m.Op(spv::OpFMul, t_float, {p_oldest, pushed(15)})});
        m.Store(counts_out, m.Op(spv::OpCompositeConstruct, t_vec4, {this_lit, last_lit, packed_this, packed_older}));
        const Id share = m.Op(spv::OpFMul, t_float, {pushed(14), pushed(15)});
        const Id lit_long = m.Op(spv::OpLogicalAnd, m.Bool(),
                                 {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(14), m.ConstF(0.0f)}),
                                  m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(),
                                       {m.Ext(GLSLstd450NMax, t_float, {this_lit, last_lit}), share})});
        const Id dark_now = m.Op(spv::OpFOrdLessThan, m.Bool(),
                                 {largest3(high), m.Op(spv::OpFMul, t_float, {largest3(used), m.ConstF(0.5f)})});
        const Id gone = m.Op(spv::OpLogicalAnd, m.Bool(),
                             {m.Op(spv::OpLogicalAnd, m.Bool(), {lit_long, dark_now}), m.Op(spv::OpLogicalNot, m.Bool(), {speed_bad})});
        used = m.Op(spv::OpSelect, t_vec4,
                    {m.Op(spv::OpCompositeConstruct, t_bvec4, {gone, gone, gone, gone}), m.Ext(GLSLstd450NClamp, t_vec4, {used, low, high}),
                     used});
    }
    }
    const Id weight = moving_weight;
    const Id weights = m.Op(spv::OpCompositeConstruct, t_vec4, {weight, weight, weight, weight});
    const Id mean = m.Ext(GLSLstd450FMix, t_vec4, {used, squared, weights});
    const Id full_weight = m.Op(spv::OpFOrdGreaterThanEqual, m.Bool(), {weight, m.ConstF(1.0f)});
    const Id full_weights = m.Op(spv::OpCompositeConstruct, t_bvec4,
                                 {full_weight, full_weight, full_weight, full_weight});
    const Id use_current = m.Op(spv::OpLogicalOr, t_bvec4, {full_weights, before_bad});
    const Id rms = m.Ext(GLSLstd450Sqrt, t_vec4, {m.Ext(GLSLstd450NMax, t_vec4, {mean, none})});
    // dlss_steady_depth: the alpha of the mean is the depth of what it holds (a history of another
    // depth, or none, starts again from this frame's).
    const Id depth_kept = m.Op(spv::OpSelect, t_float,
                               {m.Op(spv::OpLogicalOr, m.Bool(), {other_depth, depth_was_bad}), depth_now, depth_was});
    const Id depth_mean = m.Ext(GLSLstd450FMix, t_float, {depth_kept, depth_now, weight});
    m.Store(output, m.Op(spv::OpSelect, t_vec4,
                         {m.Op(spv::OpCompositeConstruct, t_bvec4, {depth_on, depth_on, depth_on, depth_on}),
                          m.Op(spv::OpCompositeInsert, t_vec4, {depth_mean, mean, 3u}), mean}));
    // The alpha is the frame's own.
    const Id shown = m.Op(spv::OpSelect, t_vec4, {use_current, current, rms});
    // dlss_trail_view (push 13, a test): instead of the root, the frame dimmed and how far the root is from
    // the frame made bright, both as square roots (the window shows the scene's light without the game's
    // tone mapping, and the plain values were all but black), so that what the mean keeps of things no
    // longer there shows bright over a dim scene.
    const Id view_on = m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(13), m.ConstF(0.5f)});
    const Id trail = m.Op(spv::OpFAdd, t_vec4,
                          {m.Op(spv::OpVectorTimesScalar, t_vec4, {m.Ext(GLSLstd450Sqrt, t_vec4, {current}), m.ConstF(0.35f)}),
                           m.Op(spv::OpVectorTimesScalar, t_vec4,
                                {m.Ext(GLSLstd450Sqrt, t_vec4, {m.Ext(GLSLstd450FAbs, t_vec4, {m.Op(spv::OpFSub, t_vec4, {shown, current})})}),
                                 m.ConstF(2.0f)})});
    // dlss_trail_meter's test (below) and the trail picture's red: what the history holds after every rule is
    // over a tenth brighter than the brightest of this frame at the pixel and the four beside it (or darker).
    const Id history_top = largest3(used);
    const Id over = m.Op(spv::OpFOrdGreaterThan, m.Bool(),
                         {history_top, m.Op(spv::OpFAdd, t_float, {m.Op(spv::OpFMul, t_float, {largest3(high), m.ConstF(1.21f)}),
                                                                   m.ConstF(1e-4f)})});
    const Id under = m.Op(spv::OpFOrdLessThan, m.Bool(),
                          {history_top, m.Op(spv::OpFSub, t_float, {m.Op(spv::OpFMul, t_float, {largest3(low), m.ConstF(0.81f)}),
                                                                    m.ConstF(1e-4f)})});
    const Id counted = m.Op(spv::OpLogicalAnd, m.Bool(),
                            {m.Op(spv::OpLogicalAnd, m.Bool(),
                                  {m.Op(spv::OpFOrdGreaterThan, m.Bool(), {pushed(11), m.ConstF(0.5f)}),
                                   m.Op(spv::OpFOrdLessThan, m.Bool(), {weight, m.ConstF(1.0f)})}),
                             m.Op(spv::OpLogicalAnd, m.Bool(),
                                  {m.Op(spv::OpLogicalNot, m.Bool(), {speed_bad}),
                                   m.Op(spv::OpLogicalOr, m.Bool(), {over, under})})});
    // In the trail picture the pixels the meter counts as brighter are red.
    const Id counted_over = m.Op(spv::OpLogicalAnd, m.Bool(), {counted, over});
    const Id red = m.ConstComposite(t_vec4, {m.ConstF(1.5f), m.ConstF(0.0f), m.ConstF(0.0f), m.ConstF(1.0f)});
    const Id trail_marked = m.Op(spv::OpSelect, t_vec4,
                                 {m.Op(spv::OpCompositeConstruct, t_bvec4, {counted_over, counted_over, counted_over, counted_over}), red, trail});
    const Id shown_or_trail = m.Op(spv::OpSelect, t_vec4,
                                   {m.Op(spv::OpCompositeConstruct, t_bvec4, {view_on, view_on, view_on, view_on}), trail_marked, shown});
    m.Store(root, m.Op(spv::OpCompositeInsert, t_vec4,
                       {m.Op(spv::OpCompositeExtract, t_float, {current, 3u}), shown_or_trail, 3u}));
    // dlss_trail_meter (push 11): where the history is used (the weight under 1), one count when what the
    // history holds after every rule above is brighter than the brightest of this frame at the pixel and
    // the four beside it by over a tenth (a square over 1.21 times), or darker than the darkest by over a
    // tenth. Standing still the count is the far lamps' (the base); something that passed and is kept
    // raises it until the mean lets it go.
    if (meter) {
        // The word: the pixel's place spread over half the words, plus half for "darker".
        const Id spread = m.Op(spv::OpBitcast, t_uint,
                               {m.Op(spv::OpIAdd, t_int, {m.Op(spv::OpCompositeExtract, t_int, {texel, 0u}),
                                                          m.Op(spv::OpIMul, t_int, {m.Op(spv::OpCompositeExtract, t_int, {texel, 1u}),
                                                                                    m.ConstI(7)})})});
        // Four groups of a quarter of the words: brighter by the ceiling's term 0, 1, 2; darker.
        const Id group = m.Op(spv::OpSelect, t_uint, {over, ceiling_term, m.ConstU(3)});
        const Id word = m.Op(spv::OpIAdd, t_uint,
                             {m.Op(spv::OpBitwiseAnd, t_uint, {spread, m.ConstU(kTrailCounters / 4 - 1)}),
                              m.Op(spv::OpIMul, t_uint, {group, m.ConstU(kTrailCounters / 4)})});
        const Id add = m.NewId(), done = m.NewId();
        m.Do(spv::OpSelectionMerge, {done, spv::SelectionControlMaskNone});
        m.Do(spv::OpBranchConditional, {counted, add, done});
        m.Label(add);
        const Id pointer = m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassStorageBuffer, t_uint),
                                {counters, m.ConstU(0), word});
        m.Op(spv::OpAtomicIAdd, t_uint, {pointer, m.ConstU(spv::ScopeDevice), m.ConstU(0), m.ConstU(1)});
        m.Do(spv::OpBranch, {done});
        m.Label(done);
    }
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

bool SteadyBlend::Ready(VkDevice device, bool rounds, bool meter, bool counts) {
    if (tried_) {
        return pipeline_ != VK_NULL_HANDLE;
    }
    tried_ = true;
    device_ = device;
    rounds_ = rounds;
    meter_ = meter;
    counts = counts && rounds; // the lit frames ride on the ceiling's rounds
    counts_ = counts;
    constexpr VkDescriptorType kType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    VkDescriptorSetLayoutBinding bindings[8] = {{0, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {1, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {2, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {3, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {4, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {5, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                      {7, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    u32 binding_count = 6;
    if (meter) {
        ++binding_count;
    }
    if (counts) {
        bindings[binding_count++] = {7, kType, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    }
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, binding_count,
                                                    bindings};
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const VkDescriptorPoolSize sizes[2] = {{kType, static_cast<u32>(7 * sets_.size())},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, static_cast<u32>(sets_.size())}};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                                static_cast<u32>(sets_.size()), meter ? 2u : 1u, sizes};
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
    const VkShaderModule fragment = Shader(device, Fragment(rounds, meter, counts));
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
        VkPipelineColorBlendAttachmentState attachments[4]{};
        attachments[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                        VK_COLOR_COMPONENT_A_BIT;
        attachments[1] = attachments[2] = attachments[3] = attachments[0];
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        const u32 outputs = 2 + (rounds ? 1 : 0) + (counts ? 1 : 0);
        blend.attachmentCount = outputs;
        blend.pAttachments = attachments;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0,
                                                        2, states};
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        const VkFormat formats[4] = {kFormat, kFormat, kFormat, kFormat};
        rendering.colorAttachmentCount = outputs;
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

void SteadyBlend::SetSources(u32 slot, const VkImageView views[6], const VkImageLayout layouts[6], VkBuffer counters,
                             VkDeviceSize offset, VkImageView lit_frames, VkImageLayout lit_frames_layout) {
    const VkDescriptorImageInfo images[6] = {{sampler_, views[0], layouts[0]}, {sampler_, views[1], layouts[1]},
                                             {sampler_, views[2], layouts[2]}, {sampler_, views[3], layouts[3]},
                                             {sampler_, views[4], layouts[4]}, {sampler_, views[5], layouts[5]}};
    VkWriteDescriptorSet writes[6];
    for (u32 i = 0; i < 6; ++i) {
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot], i, 0, 1,
                                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[i]};
    }
    Vk::vkUpdateDescriptorSets(device_, 6, writes, 0, nullptr);
    if (meter_ && counters != VK_NULL_HANDLE) {
        const VkDescriptorBufferInfo buffer{counters, offset, kTrailSlotBytes};
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot], 6, 0, 1,
                                         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer};
        Vk::vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }
    if (counts_ && lit_frames != VK_NULL_HANDLE) {
        const VkDescriptorImageInfo image{sampler_, lit_frames, lit_frames_layout};
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets_[slot], 7, 0, 1,
                                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image};
        Vk::vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }
}

void SteadyBlend::Draw(VkCommandBuffer commands, u32 slot, VkImageView mean, VkImageView root, VkImageView rounds, VkImageView lit_frames,
                       VkExtent2D extent, float weight, float scale_x, float scale_y, bool sky_fresh, bool ghosts,
                       bool effects, float effect_level, bool ceiling, bool round_start, bool meter, bool depth_tag,
                       bool view, float lit_share, u32 places, bool taps_near, u32 phase, bool phases) const {
    VkRenderingAttachmentInfo attachments[4]{};
    for (u32 i = 0; i < 4; ++i) {
        attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        attachments[i].imageView = i == 0 ? mean : i == 1 ? root : i == 2 ? rounds : lit_frames;
        attachments[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = extent;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 2 + (rounds_ ? 1 : 0) + (counts_ ? 1 : 0);
    rendering.pColorAttachments = attachments;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f,
                              1.0f};
    const Push push{weight, scale_x, scale_y, static_cast<float>(extent.width), static_cast<float>(extent.height),
                    sky_fresh ? 1.0f : 0.0f, ghosts ? 1.0f : 0.0f, effects ? 1.0f : 0.0f, effect_level,
                    ceiling ? 1.0f : 0.0f, round_start ? 1.0f : 0.0f, meter && meter_ ? 1.0f : 0.0f,
                    depth_tag ? 1.0f : 0.0f, view ? 1.0f : 0.0f, counts_ ? lit_share : 0.0f, static_cast<float>(places),
                    taps_near ? 1.0f : 0.0f, static_cast<float>(phase), phases && counts_ ? 1.0f : 0.0f};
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
