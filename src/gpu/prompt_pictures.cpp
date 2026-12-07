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
constexpr double kMouseHeight = 1.2;  // the bare symbol's painted height, of the block's body height (0.72 until 07/12/2026: the owner, "o mouse mais a seta ta minusculo")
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

// `image` scaled to width x height, each new pixel the alpha-weighted mean of the old pixels under
// it (a box filter; nearest when it grows).
Image ScaleTo(const Image& image, u32 width, u32 height) {
    Image out{width, height, std::vector<u8>(4ull * width * height, 0)};
    const double step_x = static_cast<double>(image.width) / width, step_y = static_cast<double>(image.height) / height;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const double x0 = x * step_x, x1 = (x + 1) * step_x, y0 = y * step_y, y1 = (y + 1) * step_y;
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
            u8* o = out.rgba.data() + 4ull * (static_cast<u64>(y) * width + x);
            if (sum[3] > 0 && weight > 0) {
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
// (`layer` is width x height; Lay below for a square one.)
// `keep_alpha`: the colour is blended and the layer's own alpha stays, so a symbol never reaches
// past the shape it is laid on (the coloured prompts; tenth review, N3).
void LayOn(std::vector<u8>& layer, u32 width, u32 height, const Image& symbol, int left, int top,
           bool keep_alpha = false) {
    for (u32 y = 0; y < symbol.height; ++y) {
        for (u32 x = 0; x < symbol.width; ++x) {
            const int lx = left + static_cast<int>(x), ly = top + static_cast<int>(y);
            if (lx < 0 || ly < 0 || lx >= static_cast<int>(width) || ly >= static_cast<int>(height)) {
                continue;
            }
            const u8* s = symbol.rgba.data() + 4ull * (static_cast<u64>(y) * symbol.width + x);
            u8* d = layer.data() + 4ull * (static_cast<u64>(ly) * width + lx);
            const u32 a = s[3], below = d[3] * (255 - a) / 255, out = a + below;
            if (out == 0) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                d[c] = keep_alpha ? static_cast<u8>((s[c] * a + d[c] * (255 - a)) / 255)
                                  : static_cast<u8>((s[c] * a + d[c] * below) / out);
            }
            if (!keep_alpha) {
                d[3] = static_cast<u8>(out);
            }
        }
    }
}

void Lay(std::vector<u8>& layer, u32 side, const Image& symbol, int left, int top) {
    LayOn(layer, side, side, symbol, left, top);
}

} // namespace

u32 ComposeScannerPlate(std::vector<u8>& plate, u32 size, const Image& key, const Image& mouse,
                        std::vector<u8>* mask, bool two_blocks) {
    const bool pair = mouse.width != 0; // no bare symbol: the key block alone, centred (a press of the touch pad)
    if (key.width == 0 || plate.size() != 4ull * size * size) {
        return 0;
    }
    // Upright rows to work in.
    std::vector<u8> px(plate.size());
    for (u32 y = 0; y < size; ++y) {
        std::memcpy(px.data() + 4ull * y * size, plate.data() + 4ull * (size - 1 - y) * size, 4ull * size);
    }
    // The symbols on a layer of the plate's size, at the approved layout.
    const double kq = kKeyScale * size, body_w = kBodyWidth * kq, body_h = kBodyHeight * kq;
    double mbox[4] = {0, 0, 0, 1};
    if (pair) {
        Painted(mouse, mbox);
    }
    // two_blocks: the second picture is a key block too (a prompt for both halves of the touch
    // pad: the left half's key and the right half's), as large as the first, a wider gap between.
    const bool two = pair && two_blocks;
    const double mq = two ? kq : kMouseHeight * body_h / std::max(mbox[3] - mbox[1], 0.01);
    const double mouse_w = two ? body_w : pair ? (mbox[2] - mbox[0]) * mq : 0.0;
    const double gap = two ? 2.2 * kGap * size : pair ? kGap * size : 0.0;
    const double left = kCentreX * size - (body_w + gap + mouse_w) / 2;
    std::vector<u8> layer(px.size(), 0);
    const Image key_scaled = Scale(key, static_cast<u32>(std::lround(kq)));
    Lay(layer, size, key_scaled, static_cast<int>(std::lround(left - kBodyLeft * kq)),
        static_cast<int>(std::lround(kCentreY * size - kBodyMiddle * kq)));
    if (two) {
        const Image second = Scale(mouse, static_cast<u32>(std::lround(kq)));
        Lay(layer, size, second, static_cast<int>(std::lround(left + body_w + gap - kBodyLeft * kq)),
            static_cast<int>(std::lround(kCentreY * size - kBodyMiddle * kq)));
    } else if (pair) {
        const Image mouse_scaled = Scale(mouse, static_cast<u32>(std::lround(mq)));
        Lay(layer, size, mouse_scaled, static_cast<int>(std::lround(left + body_w + gap - mbox[0] * mq)),
            static_cast<int>(std::lround(kCentreY * size - (mbox[1] + mbox[3]) / 2 * mq)));
    }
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

// A number in 0..1 from a place (the same every run: the picture must not change between sends).
double Speck(int x, int y, u32 salt) {
    u32 h = static_cast<u32>(x) * 0x9E3779B1u ^ static_cast<u32>(y) * 0x85EBCA77u ^ salt * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return (h & 0xFFFFFF) / 16777215.0;
}

// The same, smooth over `cell` pixels.
double Cloud(double x, double y, double cell, u32 salt) {
    const double gx = x / cell, gy = y / cell;
    const int x0 = static_cast<int>(std::floor(gx)), y0 = static_cast<int>(std::floor(gy));
    const double fx = gx - x0, fy = gy - y0;
    const double top = Speck(x0, y0, salt) * (1 - fx) + Speck(x0 + 1, y0, salt) * fx;
    const double bottom = Speck(x0, y0 + 1, salt) * (1 - fx) + Speck(x0 + 1, y0 + 1, salt) * fx;
    return top * (1 - fy) + bottom * fy;
}

// A clean symbol made to look sprayed through a stencil by hand, as the game's own triangle and
// square are (owner, 04/12/2026: "deixa eles meio tortinhos e pichados igual ao quadrado, pra
// manter a estetica"): uneven edges, thin places where the paint did not cover, pinholes, and a
// colour that is not quite even.
void SprayLook(Image& symbol, double strength = 1.0) {
    const int w = static_cast<int>(symbol.width), h = static_cast<int>(symbol.height);
    if (w < 4 || h < 4) {
        return;
    }
    std::vector<double> cover(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) { // a soft copy of the coverage: the edge can then move in and out
        for (int x = 0; x < w; ++x) {
            double sum = 0;
            int count = 0;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int xx = x + dx, yy = y + dy;
                    sum += xx >= 0 && yy >= 0 && xx < w && yy < h ? symbol.rgba[4ull * (static_cast<size_t>(yy) * w + xx) + 3] / 255.0 : 0;
                    ++count;
                }
            }
            cover[static_cast<size_t>(y) * w + x] = sum / count;
        }
    }
    const double grain = std::max(2.0, h / 9.0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            u8* p = symbol.rgba.data() + 4ull * (static_cast<size_t>(y) * w + x);
            const double edge = cover[static_cast<size_t>(y) * w + x] + (Cloud(x, y, grain, 1) - 0.5) * 0.55 * strength;
            double alpha = std::clamp((edge - 0.38) / 0.24, 0.0, 1.0);
            const double thin = Cloud(x, y, grain * 1.7, 2); // patches the can passed over quickly
            alpha *= thin < 0.3 * strength ? 0.62 + thin : 1.0;
            alpha *= Speck(x, y, 3) < 0.045 * strength ? 0.25 : 1.0; // pinholes
            const double shade = 0.86 + 0.24 * Cloud(x, y, grain * 0.8, 4);
            for (int c = 0; c < 3; ++c) {
                p[c] = static_cast<u8>(std::clamp(p[c] * shade, 0.0, 255.0));
            }
            p[3] = static_cast<u8>(std::lround(std::clamp(alpha, 0.0, 1.0) * 255.0));
        }
    }
}

// `symbol` turned by `degrees` (clockwise on the screen) about its middle, on a canvas that holds it.
Image Turned(const Image& symbol, double degrees) {
    const double angle = degrees * 3.14159265358979 / 180.0, c = std::cos(angle), s = std::sin(angle);
    const double w = symbol.width, h = symbol.height;
    const u32 out_w = static_cast<u32>(std::ceil(std::abs(w * c) + std::abs(h * s))) + 2;
    const u32 out_h = static_cast<u32>(std::ceil(std::abs(w * s) + std::abs(h * c))) + 2;
    Image out{out_w, out_h, std::vector<u8>(4ull * out_w * out_h, 0)};
    for (u32 y = 0; y < out_h; ++y) {
        for (u32 x = 0; x < out_w; ++x) {
            const double dx = x + 0.5 - out_w / 2.0, dy = y + 0.5 - out_h / 2.0;
            const double sx = c * dx + s * dy + w / 2.0 - 0.5, sy = -s * dx + c * dy + h / 2.0 - 0.5;
            const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
            const double fx = sx - x0, fy = sy - y0;
            double sum[4] = {}, weight = 0;
            for (int k = 0; k < 4; ++k) {
                const int xx = x0 + (k & 1), yy = y0 + (k >> 1);
                if (xx < 0 || yy < 0 || xx >= static_cast<int>(symbol.width) || yy >= static_cast<int>(symbol.height)) {
                    continue;
                }
                const u8* p = symbol.rgba.data() + 4ull * (static_cast<u64>(yy) * symbol.width + xx);
                const double part = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy), a = p[3] / 255.0 * part;
                for (int ch = 0; ch < 3; ++ch) {
                    sum[ch] += p[ch] * a;
                }
                sum[3] += a;
                weight += part;
            }
            (void)weight;
            u8* to = out.rgba.data() + 4ull * (static_cast<u64>(y) * out_w + x);
            for (int ch = 0; ch < 3; ++ch) {
                to[ch] = static_cast<u8>(sum[3] > 0 ? std::clamp(sum[ch] / sum[3], 0.0, 255.0) : 0);
            }
            to[3] = static_cast<u8>(std::lround(std::clamp(sum[3], 0.0, 1.0) * 255.0));
        }
    }
    return out;
}

bool RepaintSymbol(std::vector<u8>& picture, u32 width, u32 height, SymbolKind kind, const Image& glyph,
                   double tilt_degrees) {
    if (glyph.width == 0 || glyph.height == 0 || width == 0 || height == 0 || picture.size() != 4ull * width * height) {
        return false;
    }
    const int w = static_cast<int>(width), h = static_cast<int>(height), n = w * h;
    // Upright rows to work in.
    std::vector<u8> px(picture.size());
    for (int y = 0; y < h; ++y) {
        std::memcpy(px.data() + 4ull * y * w, picture.data() + 4ull * (h - 1 - y) * w, 4ull * w);
    }
    const auto light = [&](int i) {
        const u8* p = px.data() + 4ull * i;
        return 0.3 * p[0] + 0.59 * p[1] + 0.11 * p[2];
    };
    const auto spread = [&](int i) {
        const u8* p = px.data() + 4ull * i;
        return std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]});
    };
    constexpr u8 kOpaque = 200;
    // The shape's own light: the middle one of its opaque pixels.
    std::vector<double> lights;
    for (int i = 0; i < n; ++i) {
        if (px[4ull * i + 3] > kOpaque) {
            lights.push_back(light(i));
        }
    }
    if (lights.empty()) {
        return false;
    }
    std::nth_element(lights.begin(), lights.begin() + lights.size() / 2, lights.end());
    const double shape_light = lights[lights.size() / 2];
    // The shape's middle colour (the opaque pixel of the median lightness), for a pixel of the old
    // symbol with nothing of the shape within reach (tenth review, R3).
    u8 shape_colour[3] = {};
    for (int i = 0; i < n; ++i) {
        if (px[4ull * i + 3] > kOpaque && std::abs(light(i) - shape_light) < 0.5) {
            std::memcpy(shape_colour, px.data() + 4ull * i, 3);
            break;
        }
    }
    std::vector<u8> symbol(n, 0);
    for (int i = 0; i < n; ++i) {
        if (px[4ull * i + 3] > kOpaque &&
            (kind == SymbolKind::kLight ? light(i) > shape_light + 45 && spread(i) < 60 : spread(i) > 70 && light(i) > 45)) {
            symbol[i] = 1;
        }
    }
    // Its pieces (a stencil's letters are cut in several); specks of the spray are left alone.
    std::vector<int> piece(n, -1), sizes, queue;
    for (int start = 0; start < n; ++start) {
        if (!symbol[start] || piece[start] >= 0) {
            continue;
        }
        const int id = static_cast<int>(sizes.size());
        int size = 0;
        queue.assign(1, start);
        piece[start] = id;
        while (!queue.empty()) {
            const int p = queue.back();
            queue.pop_back();
            ++size;
            const int x = p % w;
            for (const int q : {p - 1, p + 1, p - w, p + w}) {
                if (q >= 0 && q < n && std::abs(q % w - x) <= 1 && symbol[q] && piece[q] < 0) {
                    piece[q] = id;
                    queue.push_back(q);
                }
            }
        }
        sizes.push_back(size);
    }
    if (sizes.empty()) {
        return false;
    }
    const int least = std::max(4, *std::max_element(sizes.begin(), sizes.end()) / 40);
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    double tint[3] = {};
    int count = 0;
    for (int i = 0; i < n; ++i) {
        symbol[i] = piece[i] >= 0 && sizes[piece[i]] >= least ? 1 : 0;
        if (symbol[i]) {
            const int x = i % w, y = i / w;
            x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            for (int c = 0; c < 3; ++c) {
                tint[c] += px[4ull * i + c];
            }
            ++count;
        }
    }
    if (count == 0) {
        return false;
    }
    // The symbol grown by two pixels is painted out with the mean of the shape around it.
    constexpr int kGrowBy = 2, kReach = 10;
    std::vector<u8> out_of(n, 0);
    for (int i = 0; i < n; ++i) {
        if (!symbol[i]) {
            continue;
        }
        const int x = i % w, y = i / w;
        for (int dy = -kGrowBy; dy <= kGrowBy; ++dy) {
            for (int dx = -kGrowBy; dx <= kGrowBy; ++dx) {
                if (x + dx >= 0 && y + dy >= 0 && x + dx < w && y + dy < h) {
                    out_of[(y + dy) * w + x + dx] = 1;
                }
            }
        }
    }
    std::vector<u8> filled = px;
    for (int i = 0; i < n; ++i) {
        if (!out_of[i] || px[4ull * i + 3] <= 120) {
            continue;
        }
        const int x = i % w, y = i / w;
        u32 sum[3] = {}, around = 0;
        for (int dy = -kReach; dy <= kReach; dy += 2) {
            for (int dx = -kReach; dx <= kReach; dx += 2) {
                const int xx = x + dx, yy = y + dy;
                if (xx < 0 || yy < 0 || xx >= w || yy >= h) {
                    continue;
                }
                const int q = yy * w + xx;
                if (!out_of[q] && px[4ull * q + 3] > kOpaque) {
                    for (int c = 0; c < 3; ++c) {
                        sum[c] += px[4ull * q + c];
                    }
                    ++around;
                }
            }
        }
        if (around != 0) {
            for (int c = 0; c < 3; ++c) {
                filled[4ull * i + c] = static_cast<u8>(sum[c] / around);
            }
        } else { // inside a stroke wider than the reach: the shape's own middle colour, not the old symbol
            for (int c = 0; c < 3; ++c) {
                filled[4ull * i + c] = shape_colour[c];
            }
        }
    }
    // The new symbol: as high as the old one, no wider than 1.15 times it (or 90% of the picture),
    // centred on it, in its mean colour.
    const double box_w = x1 - x0 + 1, box_h = y1 - y0 + 1;
    double scale = box_h / glyph.height;
    const double widest = std::min(std::max(box_w * 1.15, box_h * 0.9), w * 0.9);
    if (glyph.width * scale > widest) {
        scale = widest / glyph.width;
    }
    const u32 new_w = std::max(1u, static_cast<u32>(std::lround(glyph.width * scale)));
    const u32 new_h = std::max(1u, static_cast<u32>(std::lround(glyph.height * scale)));
    Image tinted = ScaleTo(glyph, new_w, new_h);
    for (size_t p = 0; p < tinted.rgba.size(); p += 4) {
        for (int c = 0; c < 3; ++c) {
            tinted.rgba[p + c] = static_cast<u8>(std::lround(tint[c] / count));
        }
    }
    // Where its middle goes: on the old symbol's (the stencil blocks: the letters sit where the
    // game's did). A circle's symbol goes to the middle of the dark circle instead: the game's
    // square sits a twentieth of the picture right of and below it, which a fat square hides and a
    // thin letter shows (owner, 04/12/2026, of C and X in the Execute circle: "fora de dentro").
    double middle_x = (x0 + x1 + 1) / 2.0, middle_y = (y0 + y1 + 1) / 2.0;
    if (kind == SymbolKind::kSaturated) {
        double sum_x = 0, sum_y = 0;
        int opaque = 0;
        for (int i = 0; i < n; ++i) {
            if (px[4ull * i + 3] > kOpaque) {
                sum_x += i % w + 0.5;
                sum_y += i / w + 0.5;
                ++opaque;
            }
        }
        if (opaque != 0) {
            middle_x = sum_x / opaque;
            middle_y = sum_y / opaque;
        }
    }
    if (kind == SymbolKind::kSaturated) { // the circles: sprayed by hand, as the game's own symbols
        SprayLook(tinted);
        if (tilt_degrees != 0) {
            tinted = Turned(tinted, tilt_degrees);
        }
    }
    LayOn(filled, width, height, tinted, static_cast<int>(std::lround(middle_x - tinted.width / 2.0)),
          static_cast<int>(std::lround(middle_y - tinted.height / 2.0)), true);
    for (int y = 0; y < h; ++y) {
        std::memcpy(picture.data() + 4ull * (h - 1 - y) * w, filled.data() + 4ull * y * w, 4ull * w);
    }
    return true;
}

// An arrow as a glyph (white on transparent): a shaft and a head, pointing up, turned by quarter
// turns (0 up, 1 right, 2 down, 3 left).
Image ArrowGlyph(u32 quarter_turns) {
    constexpr int kSide = 64;
    Image arrow{kSide, kSide, std::vector<u8>(4ull * kSide * kSide, 0)};
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            int ux = x, uy = y; // the place in the arrow pointing up
            for (u32 t = 0; t < (quarter_turns & 3); ++t) {
                const int was_x = ux;
                ux = uy;
                uy = kSide - 1 - was_x;
            }
            const double dx = std::abs(ux + 0.5 - kSide / 2.0);
            const bool head = uy >= 6 && uy < 32 && dx <= (uy - 6) * 0.92 + 1.0;
            const bool shaft = uy >= 30 && uy < 58 && dx <= 7.0;
            if (head || shaft) {
                u8* p = arrow.rgba.data() + 4ull * (static_cast<u64>(y) * kSide + x);
                p[0] = p[1] = p[2] = p[3] = 0xFF;
            }
        }
    }
    return arrow;
}

void PaintArmSymbol(std::vector<u8>& picture, u32 width, u32 height, const Image& glyph_given, u32 centre_x,
                    u32 centre_y, u32 size, int arrow) {
    const Image drawn = arrow >= 0 ? ArrowGlyph(static_cast<u32>(arrow)) : Image{};
    const Image& glyph = arrow >= 0 ? drawn : glyph_given;
    if (glyph.width == 0 || glyph.height == 0 || size == 0 || picture.size() < 4ull * width * height) {
        return;
    }
    // The glyph's own box (its picture may have a margin), fitted in size x size.
    u32 x0 = glyph.width, y0 = glyph.height, x1 = 0, y1 = 0;
    for (u32 y = 0; y < glyph.height; ++y) {
        for (u32 x = 0; x < glyph.width; ++x) {
            if (glyph.rgba[4ull * (static_cast<u64>(y) * glyph.width + x) + 3] > 40) {
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
        }
    }
    if (x1 < x0 || y1 < y0) {
        return;
    }
    Image cut{x1 - x0 + 1, y1 - y0 + 1, {}};
    cut.rgba.resize(4ull * cut.width * cut.height);
    for (u32 y = 0; y < cut.height; ++y) {
        std::memcpy(cut.rgba.data() + 4ull * y * cut.width,
                    glyph.rgba.data() + 4ull * (static_cast<u64>(y0 + y) * glyph.width + x0), 4ull * cut.width);
    }
    const double scale = static_cast<double>(size) / std::max(cut.width, cut.height);
    Image symbol = ScaleTo(cut, std::max(1u, static_cast<u32>(std::lround(cut.width * scale))),
                           std::max(1u, static_cast<u32>(std::lround(cut.height * scale))));
    const int left = static_cast<int>(centre_x) - static_cast<int>(symbol.width / 2);
    const int top = static_cast<int>(centre_y) - static_cast<int>(symbol.height / 2);
    const auto pixel = [&](int x, int y) -> u8* { // rows as the game keeps them: upside down
        return x < 0 || y < 0 || x >= static_cast<int>(width) || y >= static_cast<int>(height)
                   ? nullptr
                   : picture.data() + 4ull * ((static_cast<u64>(height) - 1 - y) * width + x);
    };
    // The arm under it: light (the grey ones) takes dark ink, a coloured one white.
    double light = 0, spread = 0;
    u32 count = 0;
    for (u32 y = 0; y < symbol.height; ++y) {
        for (u32 x = 0; x < symbol.width; ++x) {
            const u8* p = pixel(left + static_cast<int>(x), top + static_cast<int>(y));
            if (p != nullptr && p[3] > 200) {
                light += 0.3 * p[0] + 0.59 * p[1] + 0.11 * p[2];
                spread += std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]});
                ++count;
            }
        }
    }
    const bool coloured = count != 0 && spread / count > 60;
    (void)light;
    const bool dark_ink = !coloured; // a grey arm, lit or dim
    const u8 ink = dark_ink ? 0x12 : 0xFA;
    for (size_t i = 0; i < symbol.rgba.size(); i += 4) {
        symbol.rgba[i] = symbol.rgba[i + 1] = symbol.rgba[i + 2] = ink;
    }
    SprayLook(symbol, 0.45); // small: the edges uneven, hardly a hole
    for (u32 y = 0; y < symbol.height; ++y) {
        for (u32 x = 0; x < symbol.width; ++x) {
            u8* to = pixel(left + static_cast<int>(x), top + static_cast<int>(y));
            const u8* from = symbol.rgba.data() + 4ull * (static_cast<u64>(y) * symbol.width + x);
            if (to == nullptr || from[3] == 0) {
                continue;
            }
            for (u32 c = 0; c < 3; ++c) { // the colour only: the arm's own shape stays
                to[c] = static_cast<u8>((to[c] * (255 - from[3]) + from[c] * from[3]) / 255);
            }
        }
    }
}

void PaintBadge(std::vector<u8>& picture, u32 width, u32 height, const Image& badge, u32 left, u32 top, u32 size) {
    if (badge.width == 0 || badge.height == 0 || size == 0 || picture.size() < 4ull * width * height) {
        return;
    }
    for (u32 y = 0; y < size && top + y < height; ++y) {
        // The badge's rows this one covers (a box of them: the badge is larger than its place).
        const u32 from_y = y * badge.height / size, to_y = std::max(from_y + 1, (y + 1) * badge.height / size);
        u8* row = picture.data() + 4ull * (height - 1 - (top + y)) * width; // the game's rows are upside down
        for (u32 x = 0; x < size && left + x < width; ++x) {
            const u32 from_x = x * badge.width / size, to_x = std::max(from_x + 1, (x + 1) * badge.width / size);
            u32 sum[4] = {};
            u32 count = 0;
            for (u32 by = from_y; by < to_y && by < badge.height; ++by) {
                for (u32 bx = from_x; bx < to_x && bx < badge.width; ++bx) {
                    const u8* b = badge.rgba.data() + 4ull * (static_cast<u64>(by) * badge.width + bx);
                    for (u32 c = 0; c < 3; ++c) {
                        sum[c] += b[c] * b[3]; // colour weighed by alpha
                    }
                    sum[3] += b[3];
                    ++count;
                }
            }
            if (count == 0 || sum[3] == 0) {
                continue;
            }
            const u32 alpha = sum[3] / count; // 0..255
            u8* to = row + 4ull * (left + x);
            for (u32 c = 0; c < 3; ++c) {
                const u32 colour = sum[c] / sum[3];
                to[c] = static_cast<u8>((colour * alpha + to[c] * (255 - alpha) + 127) / 255);
            }
            to[3] = static_cast<u8>(std::max<u32>(to[3], alpha));
        }
    }
}

} // namespace Gpu::Prompts
