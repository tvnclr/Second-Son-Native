// SPDX-License-Identifier: GPL-3.0-or-later
// The limiter of the sound output (host/limiter.h), against the per-sample curve it replaced.
//   .\tools\check.ps1 -Exe out\t\limiter_test.exe src\tests\limiter_test.cpp ; out\t\limiter_test.exe
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include "host/limiter.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* what, double value) {
    std::printf("%s  %s (%.4f)\n", ok ? "ok  " : "FAIL", what, value);
    g_failures += ok ? 0 : 1;
}

// A 440 Hz tone of `amplitude` on both sides, `frames` long.
std::vector<float> Tone(float amplitude, u32 frames) {
    std::vector<float> sound(2ull * frames);
    for (u32 f = 0; f < frames; ++f) {
        const float value = amplitude * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(f) / 48000.0f);
        sound[2ull * f] = sound[2ull * f + 1] = value;
    }
    return sound;
}

// How much of the sound between two frames is not the 440 Hz tone itself (0: a pure tone): the
// part left after the best-fitting sine and cosine of that pitch are taken away, over the whole.
double Distortion(const std::vector<float>& sound, u32 from, u32 to) {
    double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0, xx = 0;
    for (u32 f = from; f < to; ++f) {
        const double phase = 2.0 * 3.14159265358979 * 440.0 * f / 48000.0;
        const double s = std::sin(phase), c = std::cos(phase), x = sound[2ull * f];
        ss += s * s; cc += c * c; sc += s * c; xs += x * s; xc += x * c; xx += x * x;
    }
    const double det = ss * cc - sc * sc;
    const double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    const double fitted = a * xs + b * xc; // the energy of the fitted tone
    return std::sqrt(std::fabs(xx - fitted) / xx);
}

// The curve the port used until 26/11/2026, for comparison.
float OldCurve(float value) {
    const float size = std::fabs(value);
    if (size <= 0.8f) {
        return value;
    }
    const float bent = 0.8f + 0.2f * std::tanh((size - 0.8f) / 0.2f);
    return value < 0.0f ? -bent : bent;
}

} // namespace

int main() {
    constexpr u32 kFrames = 48000;
    // 1. A quiet passage comes out as it went in, 240 frames later.
    {
        std::vector<float> in = Tone(0.3f, kFrames), out = in;
        Host::Limiter limiter;
        limiter.Run(out.data(), kFrames);
        double worst = 0;
        for (u32 f = Host::Limiter::kAhead; f < kFrames; ++f) {
            worst = std::fmax(worst, std::fabs(out[2ull * f] - in[2ull * (f - Host::Limiter::kAhead)]));
        }
        Check(worst < 1e-6, "a quiet tone is unchanged, only late", worst);
    }
    // 2. A tone at 2.2 times full scale (the eight channels folded to two, all loud): under full
    //    scale, close to the ceiling once the volume has settled, and still a tone.
    {
        std::vector<float> out = Tone(2.2f, kFrames);
        Host::Limiter limiter;
        limiter.Run(out.data(), kFrames);
        double peak = 0, settled = 0;
        for (u32 f = 0; f < kFrames; ++f) {
            peak = std::fmax(peak, std::fabs(out[2ull * f]));
            settled = f >= 4800 ? std::fmax(settled, std::fabs(out[2ull * f])) : settled;
        }
        Check(peak <= 0.93, "a loud tone stays near the ceiling from its first wave on", peak);
        Check(settled <= 0.93 && settled >= 0.80, "a loud tone settles near the ceiling", settled);
        const double distortion = Distortion(out, 4800, kFrames);
        Check(distortion < 0.03, "a loud tone stays a tone (distortion under 3 percent)", distortion);
        std::vector<float> old = Tone(2.2f, kFrames);
        for (float& value : old) {
            value = OldCurve(value);
        }
        const double old_distortion = Distortion(old, 4800, kFrames);
        Check(old_distortion > 0.15, "the old curve distorted the same tone (more than 15 percent)", old_distortion);
    }
    // 3. A sudden loud start after silence: the first peak is already held back.
    {
        std::vector<float> out(2ull * kFrames, 0.0f);
        const std::vector<float> burst = Tone(2.2f, kFrames / 2);
        std::copy(burst.begin(), burst.end(), out.begin() + kFrames);
        Host::Limiter limiter;
        limiter.Run(out.data(), kFrames);
        double clipped = 0;
        for (u32 f = 0; f < kFrames; ++f) {
            clipped += std::fabs(out[2ull * f]) >= 0.999f ? 1 : 0;
        }
        Check(clipped <= 48, "a sudden loud start is cut flat for at most a millisecond", clipped);
    }
    // 4. After the loud part the volume comes back.
    {
        std::vector<float> out = Tone(2.2f, kFrames / 2);
        const std::vector<float> quiet = Tone(0.3f, kFrames);
        out.insert(out.end(), quiet.begin(), quiet.end());
        Host::Limiter limiter;
        limiter.Run(out.data(), static_cast<u32>(out.size() / 2));
        double late = 0;
        for (u32 f = kFrames; f < kFrames + kFrames / 2; ++f) {
            late = std::fmax(late, std::fabs(out[2ull * f]));
        }
        Check(late > 0.29, "half a second after the loud part a quiet tone is back at its level", late);
    }
    // 5. A sample that is no number does not silence what follows (it did: review of 26/11/2026).
    {
        std::vector<float> out = Tone(0.3f, kFrames);
        out[2000] = std::numeric_limits<float>::infinity();
        out[2001] = std::numeric_limits<float>::quiet_NaN();
        Host::Limiter limiter;
        limiter.Run(out.data(), kFrames);
        double late = 0;
        bool numbers = true;
        for (u32 f = 0; f < kFrames; ++f) {
            numbers = numbers && std::isfinite(out[2ull * f]) && std::isfinite(out[2ull * f + 1]);
            late = f >= kFrames / 2 ? std::fmax(late, std::fabs(out[2ull * f])) : late;
        }
        Check(numbers, "an infinite and a not-a-number sample come out as numbers", numbers ? 1 : 0);
        Check(late > 0.29, "the tone after them is at its level", late);
    }
    // 6. The same sound in pieces of 256 frames comes out the same as in one piece.
    {
        std::vector<float> whole = Tone(2.2f, kFrames), pieces = whole;
        Host::Limiter one, many;
        one.Run(whole.data(), kFrames);
        for (u32 f = 0; f < kFrames; f += 256) {
            many.Run(pieces.data() + 2ull * f, std::min<u32>(256, kFrames - f));
        }
        double worst = 0;
        for (size_t i = 0; i < whole.size(); ++i) {
            worst = std::fmax(worst, std::fabs(whole[i] - pieces[i]));
        }
        Check(worst == 0.0, "pieces of 256 frames give the same as one piece", worst);
    }
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
