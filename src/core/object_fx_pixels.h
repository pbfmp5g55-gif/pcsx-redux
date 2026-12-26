/***************************************************************************
 *   Object effects, the part which works on pixels: only the lines of a face,
 *   colors which come apart, and other colors for textures.
 *
 *   The renderer draws one primitive, opaque, and says which pixels it touched.
 *   compose() puts it over what was there before the way the effects want it.
 *   The many functions which fill faces do not have to know about any of this.
 *
 *   This file only depends on the standard library, so that it can be tested
 *   on its own (tests/objectfx/objectfx.cc).
 ***************************************************************************/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "core/object_fx.h"

namespace PCSX {

class ObjectFxPixels {
  public:
    enum Blend { HALF = 0, ADD = 1, SUBTRACT = 2, ADD_QUARTER = 3 };  // as in the texture page
    static constexpr uint16_t c_touched = 0x8000;

    struct Primitive {
        // The outline, in the coordinates of the picture. Lines have none, as they are lines already.
        const int *x = nullptr, *y = nullptr;
        size_t corners = 0;
        bool semi = false;      // may be blended
        bool textured = false;  // if so, only where `blends` says so
        Blend blend = HALF;
        bool checkMask = false;  // leave alone what has its mask bit set
        uint16_t setMask = 0;    // the mask bit to set, or 0
    };

    // All of these are `w` x `h`, without gaps.
    std::vector<uint16_t> behind;  // what was there before
    std::vector<uint16_t> front;   // the primitive, where c_touched is set
    std::vector<uint8_t> blends;   // where a textured primitive is to be blended
    int x0 = 0, y0 = 0, w = 0, h = 0;

    void resize(int x, int y, int width, int height) {
        x0 = x;
        y0 = y;
        w = width;
        h = height;
        const size_t size = static_cast<size_t>(w) * h;
        if (behind.size() < size) {
            behind.resize(size);
            front.resize(size);
            blends.resize(size);
            m_layer.resize(size);
            m_edge.resize(size);
        }
    }

    // `picture` is where the pixel at x0, y0 is, and the next row is `pitch` pixels further.
    void compose(const ObjectFx::Pixels &fx, const Primitive &prim, uint16_t *picture, size_t pitch) {
        const size_t size = static_cast<size_t>(w) * h;
        const bool wire = fx.wire && prim.corners > 2;
        if (wire) {
            std::fill_n(m_edge.begin(), size, 0);
            for (size_t i = 0; i < prim.corners; i++) {
                const size_t next = (i + 1) % prim.corners;
                edge(prim.x[i] - x0, prim.y[i] - y0, prim.x[next] - x0, prim.y[next] - y0, fx.width);
            }
        }
        remember(fx);
        for (size_t i = 0; i < size; i++) {
            Dot &dot = m_layer[i];
            dot.alpha = 0;
            if (!(front[i] & c_touched) || (prim.checkMask && (behind[i] & 0x8000))) continue;
            dot.alpha = 255;
            const bool semi = prim.semi && (!prim.textured || blends[i]);
            const bool light = semi && prim.blend != HALF;
            dot.how = !semi ? COVER : prim.blend == HALF ? AVERAGE : prim.blend == SUBTRACT ? MINUS : PLUS;
            dot.color = front[i] & 0x7fff;
            if (fx.recolors) dot.color = light ? recolorLight(fx, dot) : recolor(fx, dot.color);
            if (light && prim.blend == ADD_QUARTER) dot.color = (dot.color >> 2) & 0x1ce7;
            if (!wire || light) continue;  // lights would only leave a mess of lines
            if (m_edge[i]) {
                dot.color = brighten(dot.color, fx.level, fx.wire);
            } else {
                dot.alpha = 255 - fx.wire;
            }
        }
        const bool split = fx.splitX || fx.splitY;
        for (int y = 0; y < h; y++, picture += pitch) {
            for (int x = 0; x < w; x++) {
                const size_t i = static_cast<size_t>(y) * w + x;
                const uint16_t was = behind[i];
                const Dot &own = m_layer[i];
                uint16_t color;
                if (split) {
                    const Dot &r = at(x - fx.splitX, y - fx.splitY, own), &b = at(x + fx.splitX, y + fx.splitY, own);
                    if (!(own.alpha | r.alpha | b.alpha) || (prim.checkMask && (was & 0x8000))) {
                        picture[x] = was;
                        continue;
                    }
                    color = put(was, r, 0) | put(was, own, 5) | put(was, b, 10);
                } else {
                    if (!own.alpha) {
                        picture[x] = was;
                        continue;
                    }
                    color = own.alpha == 255 && own.how == COVER
                                ? own.color
                                : put(was, own, 0) | put(was, own, 5) | put(was, own, 10);
                }
                picture[x] = color | prim.setMask | (own.alpha && prim.textured && prim.semi && blends[i] ? 0x8000 : 0);
            }
        }
    }

  private:
    enum How : uint8_t { COVER, AVERAGE, PLUS, MINUS };
    struct Dot {
        uint16_t color;
        uint8_t alpha;  // 0: nothing there
        How how;
    };

    const Dot &at(int x, int y, const Dot &otherwise) const {
        if (x < 0 || y < 0 || x >= w || y >= h) return otherwise;  // nobody knows what is outside of the screen
        return m_layer[static_cast<size_t>(y) * w + x];
    }
    // One of the three colors of a pixel.
    static uint16_t put(uint16_t was, const Dot &dot, unsigned shift) {
        const int from = (was >> shift) & 31, color = (dot.color >> shift) & 31;
        int to = color;
        switch (dot.how) {
            case COVER:
                break;
            case AVERAGE:
                to = (from >> 1) + (color >> 1);
                break;
            case PLUS:
                to = std::min(from + color, 31);
                break;
            case MINUS:
                to = std::max(from - color, 0);
                break;
        }
        if (dot.alpha != 255) to = from + (to - from) * dot.alpha / 255;
        return to << shift;
    }

    static uint32_t expand(uint16_t color) {
        uint32_t ret = 0;
        for (unsigned n = 0; n < 3; n++) {
            const uint32_t c = (color >> (5 * n)) & 31;
            ret |= (c << 3 | c >> 2) << (8 * n);
        }
        return ret;
    }
    static uint16_t reduce(uint32_t color) {
        return ((color >> 3) & 31) | ((color >> 11) & 31) << 5 | ((color >> 19) & 31) << 10;
    }
    // A texture only has a few colors, so what each one becomes is kept for as long as the effects are the same.
    void remember(const ObjectFx::Pixels &fx) {
        uint64_t key = fx.recolors;
        for (unsigned i = 0; i < fx.recolors; i++) key = key << 12 | fx.recolor[i].how << 8 | fx.recolor[i].strength;
        if (!fx.recolors || (key == m_key && !m_known.empty())) return;
        m_key = key;
        m_known.assign(0x8000, 0);
    }
    uint16_t recolor(const ObjectFx::Pixels &fx, uint16_t color) {
        uint16_t &known = m_known[color];
        if (known) return known & 0x7fff;
        uint32_t c = expand(color);
        for (unsigned i = 0; i < fx.recolors; i++) c = ObjectFx::mix(c, fx.recolor[i].how, fx.recolor[i].strength);
        known = reduce(c) | 0x8000;
        return known & 0x7fff;
    }
    // Same as ObjectFx::recolor()
    static uint16_t recolorLight(const ObjectFx::Pixels &fx, Dot &dot) {
        uint32_t c = expand(dot.color);
        for (unsigned i = 0; i < fx.recolors; i++) {
            const int s = fx.recolor[i].strength;
            if (fx.recolor[i].how == ObjectFx::INVERT) {
                c = ObjectFx::dim(c, s);
                if (s > 127) dot.how = dot.how == PLUS ? MINUS : PLUS;
            } else {
                c = ObjectFx::mix(c, fx.recolor[i].how, s);
            }
        }
        return reduce(c);
    }
    // Keeps the hue, and makes its brightest part at least `level`. Black becomes gray.
    static uint16_t brighten(uint16_t color, int level, int strength) {
        int c[3], most = 0;
        for (unsigned n = 0; n < 3; n++) most = std::max(most, c[n] = (color >> (5 * n)) & 31);
        if (most >= level) return color;
        uint16_t ret = 0;
        for (unsigned n = 0; n < 3; n++) {
            const int to = (c[n] + 1) * level / (most + 1);
            ret |= (c[n] + (to - c[n]) * strength / 255) << (5 * n);
        }
        return ret;
    }
    // Marks what is next to the line on both sides. Only the inner side is part of the face.
    void edge(int ax, int ay, int bx, int by, int width) {
        const bool steep = std::abs(by - ay) > std::abs(bx - ax);
        if (steep) {
            std::swap(ax, ay);
            std::swap(bx, by);
        }
        if (ax > bx) {
            std::swap(ax, bx);
            std::swap(ay, by);
        }
        if (ax == bx) return;
        const float slope = static_cast<float>(by - ay) / (bx - ax), reach = width - 0.25f;
        const int last = std::min(bx, (steep ? h : w) - 1), most = (steep ? w : h) - 1;
        for (int i = std::max(ax, 0); i <= last; i++) {
            const float middle = ay + (i + 0.5f - ax) * slope - 0.5f;
            const int from = std::max(static_cast<int>(std::ceil(middle - reach)), 0);
            const int to = std::min(static_cast<int>(std::floor(middle + reach)), most);
            for (int j = from; j <= to; j++) {
                m_edge[steep ? static_cast<size_t>(i) * w + j : static_cast<size_t>(j) * w + i] = 1;
            }
        }
    }

    std::vector<Dot> m_layer;
    std::vector<uint8_t> m_edge;
    std::vector<uint16_t> m_known;
    uint64_t m_key = 0;
};

}  // namespace PCSX
