// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/prompt_pictures.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Gpu::Prompts {
namespace {

// The approved layout, in fractions of the plate (stage3-sheet-white.png, 26/11/2026).
constexpr double kKeyScale = 0.27;    // the key block's picture, of the plate's side
constexpr double kBodyWidth = 0.76;   // the block's body across its picture (0.12..0.88)
constexpr double kBodyLeft = 0.12;
constexpr double kBodyHeight = 0.64;  // and down it (0.10..0.74; the drips below)
constexpr double kBodyMiddle = 0.42;
constexpr double kMouseHeight = 0.72; // the mouse's painted height, of the block's body height
constexpr double kGap = 0.03;
constexpr double kCentreX = 0.485, kCentreY = 0.435; // the plate's dark box
// Where the touch pad dots are looked for (the box's inside), and what a dot is.
constexpr double kBoxLeft = 0.11, kBoxRight = 0.87, kBoxTop = 0.15, kBoxBottom = 0.66;
constexpr int kDotLight = 120, kDotAlpha = 200, kNear = 8, kGrow = 3, kFillReach = 12;

// `image` scaled to side x side (a square picture), each new pixel the alpha-weighted mean of the
// old pixels under it (a box filter; bilinear when it grows).
Image Scale(const Image& image, u32 side) {
    Image out{side, side, std::vector<u8>(4ull * side * side, 0)};
    const double step = static_cast<double>(image.width) / side;
    for (u32 y = 0; y < side; ++y) {
        for (u32 x = 0; x < side; ++x) {
            const double x0 = x * step, x1 = (x + 1) * step, y0 = y * step, y1 = (y + 1) * step;
            double sum[4] = {}, weight = 0;
            for (u32 sy = static_cast<u32>(y0); sy < std::min<double>(std::ceil(y1), image.height); ++sy) {
                const double wy = std::min<double>(sy + 1, y1) - std::max<double>(sy, y0);
                for (u32 sx = static_cast<u32>(x0); sx < std::min<double>(std::ceil(x1), image.width); ++sx) {
                    const double w = wy * (std::min<double>(sx + 1, x1) - std::max<double>(sx, x0));
                    const u8* p = image.rgba.data() + 4ull * (static_cast<u64>(sy) * image.width + sx);
                    const double a = p[3] / 255.0 * w;
                    for (int c = 0; c < 3; ++c) {
                        sum[c] += p[c] * a;
                    }
                    sum[3] += a;
                    weight += w;
                }
            }
            u8* o = out.rgba.data() + 4ull * (static_cast<u64>(y) * side + x);
            if (sum[3] > 0) {
                for (int c = 0; c < 3; ++c) {
                    o[c] = static_cast<u8>(std::clamp(std::lround(sum[c] / sum[3]), 0L, 255L));
                }
                o[3] = static_cast<u8>(std::clamp(std::lround(sum[3] / weight * 255.0), 0L, 255L));
            }
        }
    }
    return out;
}

// The painted part of a picture (alpha above 120), as fractions: left, top, right, bottom.
void Painted(const Image& image, double box[4]) {
    u32 x0 = image.width, y0 = image.height, x1 = 0, y1 = 0;
    for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
            if (image.rgba[4ull * (static_cast<u64>(y) * image.width + x) + 3] > 120) {
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
        }
    }
    box[0] = static_cast<double>(x0) / image.width, box[1] = static_cast<double>(y0) / image.width;
    box[2] = static_cast<double>(x1) / image.width, box[3] = static_cast<double>(y1) / image.width;
}

constexpr u32 kSolidFrom = 90; // a symbol's pixel at this alpha or above is painted solid

// `symbol` laid over `layer` (side x side) with its top left at (left, top), alpha "over".
void Lay(std::vector<u8>& layer, u32 side, const Image& symbol, int left, int top) {
    for (u32 y = 0; y < symbol.height; ++y) {
        for (u32 x = 0; x < symbol.width; ++x) {
            const int lx = left + static_cast<int>(x), ly = top + static_cast<int>(y);
            if (lx < 0 || ly < 0 || lx >= static_cast<int>(side) || ly >= static_cast<int>(side)) {
                continue;
            }
            const u8* s = symbol.rgba.data() + 4ull * (static_cast<u64>(y) * symbol.width + x);
            u8* d = layer.data() + 4ull * (static_cast<u64>(ly) * side + lx);
            const u32 a = s[3], below = d[3] * (255 - a) / 255, out = a + below;
            if (out == 0) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                d[c] = static_cast<u8>((s[c] * a + d[c] * below) / out);
            }
            d[3] = static_cast<u8>(out);
        }
    }
}

} // namespace

u32 ComposeScannerPlate(std::vector<u8>& plate, u32 size, const Image& key, const Image& mouse,
                        std::vector<u8>* mask) {
    if (key.width == 0 || mouse.width == 0 || plate.size() != 4ull * size * size) {
        return 0;
    }
    // Upright rows to work in.
    std::vector<u8> px(plate.size());
    for (u32 y = 0; y < size; ++y) {
        std::memcpy(px.data() + 4ull * y * size, plate.data() + 4ull * (size - 1 - y) * size, 4ull * size);
    }
    // The symbols on a layer of the plate's size, at the approved layout.
    const double kq = kKeyScale * size, body_w = kBodyWidth * kq, body_h = kBodyHeight * kq;
    double mbox[4];
    Painted(mouse, mbox);
    const double mq = kMouseHeight * body_h / std::max(mbox[3] - mbox[1], 0.01);
    const double mouse_w = (mbox[2] - mbox[0]) * mq, gap = kGap * size;
    const double left = kCentreX * size - (body_w + gap + mouse_w) / 2;
    std::vector<u8> layer(px.size(), 0);
    const Image key_scaled = Scale(key, static_cast<u32>(std::lround(kq)));
    const Image mouse_scaled = Scale(mouse, static_cast<u32>(std::lround(mq)));
    Lay(layer, size, key_scaled, static_cast<int>(std::lround(left - kBodyLeft * kq)),
        static_cast<int>(std::lround(kCentreY * size - kBodyMiddle * kq)));
    Lay(layer, size, mouse_scaled, static_cast<int>(std::lround(left + body_w + gap - mbox[0] * mq)),
        static_cast<int>(std::lround(kCentreY * size - (mbox[1] + mbox[3]) / 2 * mq)));
    // The symbols' footprint grown by kNear pixels: a dot reaching into it is painted over.
    const int n = static_cast<int>(size);
    std::vector<u8> near(static_cast<size_t>(n) * n, 0);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            if (layer[4ull * (y * n + x) + 3] <= 60) {
                continue;
            }
            for (int dy = -kNear; dy <= kNear; ++dy) {
                for (int dx = -kNear; dx <= kNear; ++dx) {
                    if (x + dx >= 0 && y + dy >= 0 && x + dx < n && y + dy < n) {
                        near[(y + dy) * n + x + dx] = 1;
                    }
                }
            }
        }
    }
    // The dots: bright pixels inside the box, joined into blobs.
    std::vector<u8> bright(near.size(), 0), remove(near.size(), 0);
    for (int y = static_cast<int>(n * kBoxTop); y < static_cast<int>(n * kBoxBottom); ++y) {
        for (int x = static_cast<int>(n * kBoxLeft); x < static_cast<int>(n * kBoxRight); ++x) {
            const u8* p = px.data() + 4ull * (y * n + x);
            if (p[3] > kDotAlpha && 0.3 * p[0] + 0.59 * p[1] + 0.11 * p[2] > kDotLight) {
                bright[y * n + x] = 1;
            }
        }
    }
    u32 dots = 0;
    std::vector<u8> seen(near.size(), 0);
    std::vector<int> blob, queue;
    for (int start = 0; start < n * n; ++start) {
        if (!bright[start] || seen[start]) {
            continue;
        }
        blob.clear(), queue.assign(1, start);
        seen[start] = 1;
        bool touches = false;
        while (!queue.empty()) {
            const int p = queue.back();
            queue.pop_back();
            blob.push_back(p);
            touches = touches || near[p];
            const int x = p % n;
            for (const int q : {p - 1, p + 1, p - n, p + n}) {
                if (q >= 0 && q < n * n && std::abs(q % n - x) <= 1 && bright[q] && !seen[q]) {
                    seen[q] = 1;
                    queue.push_back(q);
                }
            }
        }
        if (!touches) {
            continue;
        }
        ++dots;
        for (const int p : blob) {
            const int x = p % n, y = p / n;
            for (int dy = -kGrow; dy <= kGrow; ++dy) {
                for (int dx = -kGrow; dx <= kGrow; ++dx) {
                    if (x + dx >= 0 && y + dy >= 0 && x + dx < n && y + dy < n) {
                        remove[(y + dy) * n + x + dx] = 1;
                    }
                }
            }
        }
    }
    // Each painted-over pixel takes the mean of the dark plate around it (every third pixel within
    // kFillReach that is neither a dot nor painted over).
    std::vector<u8> filled = px;
    for (int p = 0; p < n * n; ++p) {
        if (!remove[p]) {
            continue;
        }
        const int x = p % n, y = p / n;
        u32 sum[3] = {}, count = 0;
        for (int dy = -kFillReach; dy <= kFillReach; dy += 3) {
            for (int dx = -kFillReach; dx <= kFillReach; dx += 3) {
                const int xx = x + dx, yy = y + dy;
                if (xx < 0 || yy < 0 || xx >= n || yy >= n) {
                    continue;
                }
                const int q = yy * n + xx;
                if (!remove[q] && !bright[q] && px[4ull * q + 3] > kDotAlpha) {
                    for (int c = 0; c < 3; ++c) {
                        sum[c] += px[4ull * q + c];
                    }
                    ++count;
                }
            }
        }
        if (count != 0) {
            for (int c = 0; c < 3; ++c) {
                filled[4ull * p + c] = static_cast<u8>(sum[c] / count);
            }
            filled[4ull * p + 3] = 255;
        }
    }
    // The symbols are solid: the sprayed pictures are part see-through, and so is the middle of the
    // game's plate, so the scene showed through the block (owner, 26/11/2026: "tem que estar por
    // cima de tudo"). Only their soft rim stays soft.
    for (size_t p = 0; p < layer.size(); p += 4) {
        const u32 a = layer[p + 3];
        layer[p + 3] = static_cast<u8>(a >= kSolidFrom ? 255 : a * 255 / kSolidFrom);
    }
    // The symbols over the plate, and back to the game's row order.
    Lay(filled, size, Image{size, size, layer}, 0, 0);
    for (u32 y = 0; y < size; ++y) {
        std::memcpy(plate.data() + 4ull * (size - 1 - y) * size, filled.data() + 4ull * y * size, 4ull * size);
    }
    if (mask != nullptr) {
        mask->assign(static_cast<size_t>(size) * size, 0);
        for (u32 y = 0; y < size; ++y) {
            for (u32 x = 0; x < size; ++x) {
                (*mask)[static_cast<size_t>(size - 1 - y) * size + x] = layer[4ull * (y * size + x) + 3];
            }
        }
    }
    return dots;
}

} // namespace Gpu::Prompts
