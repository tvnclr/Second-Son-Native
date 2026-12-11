// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The running mean's ceiling (dlss_steady_ceiling, 11/12/2026), written as a plain function so the rule
// can be tested on made-up series (src/tests/steady_ceiling_test.cpp) before it is a shader
// (steady_blend.cpp). The research's design, the judge's conditions (local\handoff\research and
// local\handoff\judge, "steady without mask", 11/12/2026).
//
// The problem: with DLSS or FSR a far lamp smaller than a pixel of the small scene is drawn only on
// some places of the jitter's round; the running mean keeps it steady. Effects that draw no motion
// (embers, sparks, the hero's neon particles) are kept by the mean at every place they passed: the
// depth of field showed streaks behind them. Only time tells the two apart: a lamp comes back to its
// pixel in every round of the jitter, an effect that passed does not.
//
// The rule, per pixel (values are the mean's squares): the brightest this pixel was in each of the last
// three whole rounds (`oldest`, `older`, `last`) and so far in this round (`now`). The mean's history
// may not be brighter than max(this frame's brightest at the pixel and the four beside it, the middle of
// the three whole rounds, the smaller of this round and the last): a light seen in two of the last three
// rounds, or in this round and the last, is a lamp and keeps its mean; one seen in one round only is
// something that passed, and its old places fall to what is there now.
// - Not two rounds and their smaller (1ecca01): a lamp that misses one visit (rain or a leaf in front of
//   it in that frame) was cut for two rounds (the judge on 32987db).
// - This round counts with the last (the judge on c8fe7bd): a light that comes on is kept from its
//   second visit, not its third (it flashed three times, 24 frames apart, before it stayed). Only with
//   the last round, not as one of four (570327e: the second largest of four kept two embers at one
//   pixel two or three rounds apart as well; the judge on 570327e). The price: two visits a round apart
//   at one pixel are a lamp, and a light that comes on and misses its second visit waits a round more.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Gpu::SteadyCeiling {

struct Pixel {
    float mean = 0.0f;  // the running mean of squares
    float oldest = 0.0f; // the brightest square two rounds before the last
    float older = 0.0f; // the brightest square in the round before the last
    float last = 0.0f;  // in the last whole round
    float now = 0.0f;   // so far in this round
    bool seeded = false;
};

// One frame: `value` is this frame's value at the pixel, `beside` the brightest of it and the four
// beside it, `weight` the new frame's weight in the mean, `round_start` true at the first frame of a
// jitter round. Returns what is shown (the root of the mean). `ceiling_on` false: the mean as before.
inline float Step(Pixel& p, float value, float beside, float weight, bool round_start, bool ceiling_on = true) {
    const float squared = value * value;
    if (!p.seeded) { // a start or a cut: the rounds begin from this frame
        p.mean = p.oldest = p.older = p.last = p.now = squared;
        p.seeded = true;
        return value;
    }
    if (round_start) {
        p.oldest = p.older;
        p.older = p.last;
        p.last = p.now;
        p.now = 0.0f;
    }
    p.now = std::max(p.now, squared);
    float history = p.mean;
    if (ceiling_on) {
        const float middle = std::max(std::min(p.last, p.older), std::min(std::max(p.last, p.older), p.oldest));
        const float ceiling = std::max({beside * beside, middle, std::min(p.now, p.last)});
        history = std::min(history, ceiling);
    }
    p.mean = history + weight * (squared - history);
    return p.mean > 0.0f ? std::sqrt(p.mean) : 0.0f;
}

// The look-up of the rounds where the pixel was a frame ago, as the shader does it: `place` in texels
// (the pixel's centre times the size, minus a half, minus the motion). Nudged by 0.01: at rest the
// place is the pixel itself and only that texel is read; the next one only where the place lies
// between texels. (Reading two always moved a bright value one texel a frame with the camera still:
// the judge on 1ecca01.) Returns the first texel; `both` says whether the next is read too.
inline int Taps(float place, bool* both) {
    const float nudged = place + 0.01f;
    const float first = std::floor(nudged);
    *both = nudged - first > 0.02f;
    return static_cast<int>(first);
}

} // namespace Gpu::SteadyCeiling
