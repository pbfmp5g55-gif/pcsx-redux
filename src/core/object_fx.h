/***************************************************************************
 *   Object effects: lets homebrew tell the emulator what each GPU primitive is.
 *
 *   The program lays its packets out linearly in RAM and writes a table of
 *   ranges ("from this address on, it is X, and effects A and B apply"). It
 *   hands the address of the table over with GP1(0Ah). When the linked list the
 *   table was made for is walked, the address of each packet gives its range.
 *
 *   This file only depends on the standard library, so that it can be tested
 *   on its own (tests/objectfx/objectfx.cc).
 ***************************************************************************/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace PCSX {

class ObjectFx {
  public:
    static constexpr uint32_t c_magic = 0x3158464f;  // "OFX1"
    static constexpr uint32_t c_maxRows = 4096;
    static constexpr unsigned c_rules = 16;

    enum Effect : uint8_t {
        NONE = 0,
        DISAPPEAR = 1,
        GLITCH = 2,
        COLOR = 3,
        WARP = 4,
        COLLAPSE = 5,
        WIRE = 6,
        SPLIT = 7
    };
    // The flags of a COLOR rule: what the color becomes.
    enum Recolor : uint8_t { INVERT = 0, GBR = 1, BRG = 2 };
    // The flags of a WARP rule: which way things sway.
    enum Sway : uint8_t { BOTH = 0, SIDEWAYS = 1, UP_AND_DOWN = 2 };

    // How the effects look when the rule says 0. Pixels, unless noted.
    static constexpr int c_warpSize = 6;             // param[0]: how far a wave moves things
    static constexpr int c_warpLength = 64;          // param[1]: from a crest to the next one
    static constexpr int c_warpSpeed = 4;            // speed: 256ths of a wave per frame
    static constexpr int c_warpMost = 64;            // the most param[0] can be
    static constexpr int c_collapseFall = 260;       // param[0]: how far down a piece goes before it is gone
    static constexpr int c_collapseSide = 60;        // param[1]: how far sideways
    static constexpr float c_collapseLate = 0.6f;    // the last piece starts when this much of the strength is reached
    static constexpr float c_collapseTop = 0.5f;     // how much of who goes first is its height, the rest is a draw
    static constexpr float c_collapseSpin = 1.8f;    // the most a piece turns, in radians
    static constexpr int c_collapseSpinSize = 48;    // larger ones turn less
    static constexpr float c_collapseShrink = 0.6f;  // how much of its size a piece loses on its way
    static constexpr int c_wireWidth = 1;            // param[0]
    static constexpr int c_wireLevel = 26;           // param[1]: how bright the lines are at least, out of 31
    static constexpr int c_splitX = 5;               // param[0]: how far red goes to the right, and blue to the left
    static constexpr int c_splitY = 0;               // param[1]: the same, down and up
    static constexpr int c_splitMost = 32;

    // All fields are little endian, as is the host.
    struct Head {
        uint32_t magic;
        uint16_t version, headBytes;  // 1, sizeof(Head)
        uint32_t list;                // first address of the linked list this table is for
        uint32_t end;                 // first address after the last packet
        uint32_t frame;               // increases with each table
        uint32_t rows;                // address of the rows
        uint32_t count;               // rows. The word after the last row holds the frame again.
        uint32_t reserved0;
        // Written by the emulator once the list is drawn.
        uint32_t replyFrame;    // the frame of this table
        uint32_t replyDropped;  // primitives inside of the ranges which were not drawn
        uint32_t replyKept;     // primitives inside of the ranges which were drawn
        uint32_t replyOutside;  // primitives of the list outside of the ranges
        uint32_t reserved1[4];
        struct Rule {
            uint8_t effect, flags, speed, seed;  // GLITCH: speed is for how many frames a shape stays, 0 for 3
            uint32_t color;
            uint32_t param[2];  // GLITCH: the largest shift in pixels, and in texels. Signed. Others: see c_* above.
        } rule[c_rules];
    };
    struct Row {
        uint32_t start;
        uint32_t key;
        uint16_t rules;       // four 4-bit rule numbers, the lowest bits first
        uint8_t strength[4];  // of each of these four. 0: does not apply
        uint16_t importance;
    };
    static_assert(sizeof(Head) == 64 + 16 * c_rules);
    static_assert(sizeof(Row) == 16);

    void reset() {
        m_pending = 0;
        m_row = nullptr;
        m_active = false;
        m_hasLastFrame = false;
    }

    // Is a list with a table being drawn?
    bool active() const { return m_active; }

    // GP1(0Ah). Zero means that there is no table anymore.
    void setTable(uint32_t address) { m_pending = address & 0xffffff; }

    // `size` is the size of the RAM, a power of two.
    void beginList(const uint8_t *ram, uint32_t size, uint32_t list) {
        m_active = false;
        m_row = nullptr;
        if (m_pending == 0) return;
        const uint32_t mask = size - 1;
        const uint32_t at = m_pending & mask;
        if ((at & 3) || at > size - sizeof(Head)) {
            m_pending = 0;
            return;
        }
        std::memcpy(&m_head, ram + at, sizeof(Head));
        if (m_head.magic != c_magic || m_head.version != 1 || m_head.headBytes != sizeof(Head)) {
            m_pending = 0;
            return;
        }
        // Another list, such as a text overlay or the drawing environment: wait for the right one.
        if (((m_head.list ^ list) & mask & ~3u) != 0) return;
        m_pending = 0;  // a table is only good for one list
        if (m_hasLastFrame && m_head.frame == m_lastFrame) return;

        const uint32_t rows = m_head.rows & mask;
        if (m_head.count == 0 || m_head.count > c_maxRows || (rows & 3)) return;
        const uint32_t bytes = m_head.count * sizeof(Row);
        if (rows > size - bytes - 4) return;
        uint32_t tail;
        std::memcpy(&tail, ram + rows + bytes, 4);
        if (tail != m_head.frame) return;
        m_rows.resize(m_head.count);
        std::memcpy(m_rows.data(), ram + rows, bytes);
        m_end = m_head.end & mask;
        uint32_t previous = 0;
        for (size_t i = 0; i < m_rows.size(); i++) {
            m_rows[i].start &= mask;
            if ((i != 0 && m_rows[i].start <= previous) || m_rows[i].start > m_end) return;
            previous = m_rows[i].start;
        }
        m_hasLastFrame = true;
        m_lastFrame = m_head.frame;
        m_mask = mask;
        m_at = at;
        m_dropped = m_kept = m_outside = 0;
        m_active = true;
    }

    // False if the primitive in the packet at `address` must not be drawn. `look` is made from what stays the same
    // about the primitive from frame to frame, such as its texture coordinates, or 0 if there is no such thing. It
    // decides which ones go first when the strength is not full. If true, the functions below are about this primitive.
    bool keep(uint32_t address, uint32_t look = 0) {
        m_row = nullptr;
        if (!m_active) return true;
        address &= m_mask;
        if (address < m_rows.front().start || address >= m_end) {
            m_outside++;
            return true;
        }
        auto next = std::upper_bound(m_rows.begin(), m_rows.end(), address,
                                     [](uint32_t a, const Row &row) { return a < row.start; });
        const Row &row = *(next - 1);
        // Its place in the range is the next best thing: it stays the same for as long as the view does.
        m_look = look ? look : address - row.start + 1;
        for (unsigned i = 0; i < 4; i++) {
            const Head::Rule &rule = ruleOf(row, i);
            if (row.strength[i] == 0 || rule.effect != DISAPPEAR) continue;
            if (random(m_look, rule.seed) % 255 < row.strength[i]) {
                m_dropped++;
                return false;
            }
        }
        m_kept++;
        m_row = &row;
        return true;
    }

    struct Shift {
        int x = 0, u = 0;
    };
    // How far to move the primitive, whose top is at `y`, and its texture coordinates.
    Shift shift(int y) const {
        Shift total;
        if (!m_row) return total;
        for (unsigned i = 0; i < 4; i++) {
            const Head::Rule &rule = ruleOf(*m_row, i);
            if (m_row->strength[i] == 0 || rule.effect != GLITCH) continue;
            const uint32_t shape = m_head.frame / (rule.speed ? rule.speed : 3) * 16 + rule.seed;
            if (random(m_look, shape) % 255 >= m_row->strength[i]) continue;
            // Neighbors go the same way, so that it tears in bands instead of dissolving into dust.
            const uint32_t band = random(static_cast<uint32_t>((y + 1024) >> 4) + 1, shape + 0x5bd1);
            total.x += spread(band, rule.param[0], m_row->strength[i]);
            total.u += spread(band >> 12, rule.param[1], m_row->strength[i]);
        }
        total.x = std::clamp(total.x, -c_maxShift, c_maxShift);
        total.u = std::clamp(total.u, -c_maxShift, c_maxShift);
        return total;
    }

    // What to do with an untextured primitive which gets added to (sign = 1) or subtracted from (-1) what is behind
    // it. The opposite of "behind + color" is "opposite of behind - color", so inverting it is inverting the sign.
    // Returns true if the sign must change. For anything else, sign is 0, and false is returned.
    bool recolor(uint32_t *colors, size_t count, int sign = 0) const {
        bool flip = false;
        if (!m_row) return false;
        for (unsigned i = 0; i < 4; i++) {
            const Head::Rule &rule = ruleOf(*m_row, i);
            const int s = m_row->strength[i];
            if (s == 0 || rule.effect != COLOR || rule.flags > BRG) continue;
            const bool light = sign != 0 && rule.flags == INVERT;
            if (light && s > 127) flip = !flip;
            for (size_t n = 0; n < count; n++) colors[n] = light ? dim(colors[n], s) : mix(colors[n], rule.flags, s);
        }
        return flip;
    }

    // Where things can be seen, in the coordinates of the primitives. x1 and y1 are the last ones.
    struct Area {
        int x0 = 0, y0 = 0, x1 = 319, y1 = 239;
    };
    // Moves the vertices of the primitive: first it falls apart, then it sways. False if it is gone.
    bool move(int *x, int *y, size_t count, const Area &area) {
        if (!m_row) return true;
        for (unsigned i = 0; i < 4; i++) {
            if (m_row->strength[i] == 0 || ruleOf(*m_row, i).effect != COLLAPSE) continue;
            if (collapse(ruleOf(*m_row, i), m_row->strength[i], x, y, count, area)) continue;
            m_kept--;
            m_dropped++;
            m_row = nullptr;
            return false;
        }
        for (unsigned i = 0; i < 4; i++) {
            if (m_row->strength[i] == 0 || ruleOf(*m_row, i).effect != WARP) continue;
            warp(ruleOf(*m_row, i), m_row->strength[i], x, y, count, area);
        }
        return true;
    }

    // What has to be done to the picture of the primitive, once drawn. See object_fx_pixels.h.
    struct Pixels {
        unsigned recolors = 0;
        struct {
            uint8_t how, strength;
        } recolor[4] = {};
        int wire = 0;  // the strength
        int width = 0, level = 0;
        int splitX = 0, splitY = 0;
        bool any() const { return recolors || wire || splitX || splitY; }
    };
    // Untextured primitives got their colors changed by recolor() already.
    Pixels pixels(bool textured) const {
        Pixels ret;
        if (!m_row) return ret;
        for (unsigned i = 0; i < 4; i++) {
            const Head::Rule &rule = ruleOf(*m_row, i);
            const int s = m_row->strength[i], a = static_cast<int32_t>(rule.param[0]),
                      b = static_cast<int32_t>(rule.param[1]);
            if (s == 0) continue;
            if (rule.effect == COLOR && textured && rule.flags <= BRG) {
                ret.recolor[ret.recolors].how = rule.flags;
                ret.recolor[ret.recolors++].strength = s;
            } else if (rule.effect == WIRE && s > ret.wire) {
                ret.wire = s;
                ret.width = std::clamp(a ? a : c_wireWidth, 1, 8);
                ret.level = std::clamp(b ? b : c_wireLevel, 1, 31);
            } else if (rule.effect == SPLIT) {
                const bool usual = a == 0 && b == 0;
                ret.splitX += scale(usual ? c_splitX : std::clamp(a, -c_splitMost, c_splitMost), s);
                ret.splitY += scale(usual ? c_splitY : std::clamp(b, -c_splitMost, c_splitMost), s);
            }
        }
        ret.splitX = std::clamp(ret.splitX, -c_splitMost, c_splitMost);
        ret.splitY = std::clamp(ret.splitY, -c_splitMost, c_splitMost);
        return ret;
    }

    // One color, 0xBBGGRR, going to another one. Both are also used for the pixels.
    static uint32_t mix(uint32_t color, unsigned how, int s) {
        uint32_t ret = color & 0xff000000;
        for (unsigned n = 0; n < 3; n++) {
            const int from = (color >> (8 * n)) & 255;
            const int to = how == INVERT ? 255 - from : (color >> (8 * ((n + (how == GBR ? 1 : 2)) % 3))) & 255;
            ret |= static_cast<uint32_t>((from * (255 - s) + to * s) / 255) << (8 * n);
        }
        return ret;
    }
    static uint32_t dim(uint32_t color, int s) {
        uint32_t ret = color & 0xff000000;
        const int left = s > 127 ? 2 * s - 255 : 255 - 2 * s;
        for (unsigned n = 0; n < 3; n++) ret |= ((color >> (8 * n)) & 255) * left / 255 << (8 * n);
        return ret;
    }

    void endList(uint8_t *ram) {
        m_row = nullptr;
        if (!m_active) return;
        m_active = false;
        const uint32_t reply[4] = {m_head.frame, m_dropped, m_kept, m_outside};
        std::memcpy(ram + m_at + offsetof(Head, replyFrame), reply, sizeof(reply));
    }

  private:
    static constexpr int c_maxShift = 256;

    const Head::Rule &ruleOf(const Row &row, unsigned i) const { return m_head.rule[(row.rules >> (4 * i)) & 15]; }
    static uint32_t random(uint32_t a, uint32_t b) {
        uint32_t h = a * 0x9e3779b1u ^ (b + 1) * 0x85ebca77u;
        h = (h ^ (h >> 15)) * 0x2c1b3c6du;
        h = (h ^ (h >> 12)) * 0x297a2d39u;
        return h ^ (h >> 15);
    }
    // From -most to most, scaled by the strength.
    static int spread(uint32_t random, uint32_t param, int strength) {
        const int most = std::clamp(static_cast<int32_t>(param), -c_maxShift, c_maxShift);
        return (static_cast<int>(random & 0xfff) - 2048) * most / 2048 * strength / 255;
    }
    // To the nearest, at least 1 if there is anything at all.
    static int scale(int most, int strength) {
        const int ret = (std::abs(most) * strength + 254) / 255;
        return most < 0 ? -ret : ret;
    }
    // A random number from -1 to 1.
    float piece(uint32_t what, uint8_t seed) const {
        return (static_cast<int>(random(m_look, what * 256 + seed) & 0xfff) - 2048) / 2048.0f;
    }
    // The strength is how far it all went. Each piece starts at its own time. False if it is gone.
    bool collapse(const Head::Rule &rule, int strength, int *x, int *y, size_t count, const Area &area) const {
        if (strength == 255) return false;
        const auto [left, right] = std::minmax_element(x, x + count);
        const auto [top, bottom] = std::minmax_element(y, y + count);
        const float cx = (*left + *right) / 2.0f, cy = (*top + *bottom) / 2.0f;
        const int w = std::max(area.x1 - area.x0, 1), h = std::max(area.y1 - area.y0, 1);
        const float height = std::clamp((cy - area.y0) / h, 0.0f, 1.0f);
        const float turn = c_collapseTop * height + (1 - c_collapseTop) * (piece(1, rule.seed) + 1) / 2;
        const float t = (strength / 255.0f - turn * c_collapseLate) / (1 - c_collapseLate);
        if (t <= 0) return true;
        if (t >= 1) return false;
        const int fall = rule.param[0] ? static_cast<int32_t>(rule.param[0]) : c_collapseFall;
        const int side = rule.param[1] ? static_cast<int32_t>(rule.param[1]) : c_collapseSide;
        const float outwards = std::clamp((cx - (area.x0 + area.x1) / 2.0f) * 2 / w, -1.0f, 1.0f);
        const float dx = std::clamp(side, -512, 512) * t * (piece(2, rule.seed) + outwards) / 2;
        const float dy = std::clamp(fall, -512, 512) * t * t;
        const float size = static_cast<float>(std::max({*right - *left, *bottom - *top, c_collapseSpinSize}));
        const float angle = piece(3, rule.seed) * c_collapseSpin * t * c_collapseSpinSize / size;
        const float c = std::cos(angle) * (1 - c_collapseShrink * t), s = std::sin(angle) * (1 - c_collapseShrink * t);
        for (size_t i = 0; i < count; i++) {
            const float px = x[i] - cx, py = y[i] - cy;
            x[i] = limit(cx + dx + px * c - py * s);
            y[i] = limit(cy + dy + px * s + py * c);
        }
        return true;
    }
    // Only depends on where the vertex is and on the frame, so that neighbors stay together.
    void warp(const Head::Rule &rule, int strength, int *x, int *y, size_t count, const Area &area) const {
        constexpr double c_turn = 6.283185307179586;
        const int size = rule.param[0] ? static_cast<int32_t>(rule.param[0]) : c_warpSize;
        const int length = std::clamp(rule.param[1] ? static_cast<int32_t>(rule.param[1]) : c_warpLength, 8, 1024);
        const double most = std::clamp(size, -c_warpMost, c_warpMost) * strength / 255.0;
        const uint32_t steps = m_head.frame * (rule.speed ? rule.speed : c_warpSpeed);
        const double phase = (steps & 0xff) / 256.0;
        // Nothing moves at the borders, or what is behind would show there.
        const double border = std::max(16.0, 4 * std::abs(most));
        auto inside = [border](int v, int low, int high) {
            return std::clamp(std::min(v - low, high - v) / border, 0.0, 1.0);
        };
        constexpr size_t c_few = 4;
        int fewX[c_few], fewY[c_few];
        std::vector<int> manyX, manyY;
        int *toX = fewX, *toY = fewY;
        if (count > c_few) {
            manyX.resize(count);
            manyY.resize(count);
            toX = manyX.data();
            toY = manyY.data();
        }
        for (size_t i = 0; i < count; i++) {
            double dx = 0, dy = 0;
            if (rule.flags != UP_AND_DOWN) {
                dx = most * std::sin(c_turn * (static_cast<double>(y[i]) / length + phase));
            }
            if (rule.flags != SIDEWAYS) {
                dy = most * std::sin(c_turn * (static_cast<double>(x[i]) / length + phase));
            }
            toX[i] = limit(x[i] + dx * inside(x[i], area.x0, area.x1));
            toY[i] = limit(y[i] + dy * inside(y[i], area.y0, area.y1));
        }
        // The GPU does not draw what is larger than that.
        const auto [left, right] = std::minmax_element(toX, toX + count);
        const auto [top, bottom] = std::minmax_element(toY, toY + count);
        if (*right - *left > 1023 || *bottom - *top > 511) return;
        std::copy(toX, toX + count, x);
        std::copy(toY, toY + count, y);
    }
    // To what fits in a packet.
    static int limit(double v) { return static_cast<int>(std::lround(std::clamp(v, -1024.0, 1023.0))); }

    const Row *m_row = nullptr;  // of the last primitive kept, for as long as the list goes
    uint32_t m_look = 0;
    uint32_t m_pending = 0;
    bool m_active = false;
    bool m_hasLastFrame = false;
    uint32_t m_lastFrame = 0;
    uint32_t m_mask = 0, m_at = 0, m_end = 0;
    uint32_t m_dropped = 0, m_kept = 0, m_outside = 0;
    Head m_head;
    std::vector<Row> m_rows;
};

}  // namespace PCSX
