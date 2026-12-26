#include "core/object_fx.h"
#include "core/object_fx_pixels.h"
#include "gtest/gtest.h"

using PCSX::ObjectFx;
using PCSX::ObjectFxPixels;

static constexpr uint32_t SIZE = 0x800000, HEAD = 0x1000, ROWS = 0x2000, LIST = 0x3ffc, BASE = 0x10000;
static std::vector<uint8_t> s_ram(SIZE);

// Three ranges: other, target, other. `rule` is applied to the target.
static void table(uint32_t frame, bool drop = true) {
    ObjectFx::Head h{};
    h.magic = ObjectFx::c_magic;
    h.version = 1;
    h.headBytes = sizeof(h);
    h.list = 0x80000000 | LIST;
    h.end = 0x80000000 | (BASE + 300);
    h.frame = frame;
    h.rows = 0x80000000 | ROWS;
    h.count = 3;
    h.rule[5].effect = ObjectFx::DISAPPEAR;
    ObjectFx::Row r[3] = {};
    for (int i = 0; i < 3; i++) r[i].start = 0x80000000 | (BASE + i * 100);
    r[1].rules = 5 << 8;
    r[1].strength[2] = drop ? 255 : 0;
    std::memcpy(&s_ram[HEAD], &h, sizeof(h));
    std::memcpy(&s_ram[ROWS], r, sizeof(r));
    std::memcpy(&s_ram[ROWS + sizeof(r)], &frame, 4);
}
static ObjectFx::Head &head() { return *reinterpret_cast<ObjectFx::Head *>(&s_ram[HEAD]); }
static ObjectFx::Row *rows() { return reinterpret_cast<ObjectFx::Row *>(&s_ram[ROWS]); }
static void notify(ObjectFx &fx) { fx.setTable(0x0a000000 | HEAD); }
// Draws a list, returns the number of dropped packets out of 32: one each 10 bytes, 1 before and 1 after the ranges.
static int draw(ObjectFx &fx, uint32_t list = LIST) {
    int dropped = 0;
    fx.beginList(s_ram.data(), SIZE, list);
    for (int i = -1; i <= 30; i++) dropped += !fx.keep(BASE + i * 10);
    fx.endList(s_ram.data());
    return dropped;
}

TEST(ObjectFx, Table) {
    ObjectFx fx;
    EXPECT_TRUE(draw(fx) == 0);
    table(1);
    EXPECT_TRUE(draw(fx) == 0);  // not told about it
    notify(fx);
    EXPECT_TRUE(draw(fx) == 10);
    EXPECT_TRUE(head().replyFrame == 1 && head().replyDropped == 10 && head().replyKept == 20 &&
                head().replyOutside == 2);
    EXPECT_TRUE(draw(fx) == 0);  // good for one list only
    notify(fx);
    EXPECT_TRUE(draw(fx) == 0);  // the same frame again
    table(2);
    notify(fx);
    EXPECT_TRUE(draw(fx, 0x5000) == 0);  // another list goes first
    EXPECT_TRUE(head().replyFrame == 0);
    EXPECT_TRUE(draw(fx) == 10);
    table(3);
    notify(fx);
    fx.setTable(0x0a000000);  // told to stop
    EXPECT_TRUE(draw(fx) == 0);
    table(4);
    notify(fx);
    fx.reset();  // a save state got loaded
    EXPECT_TRUE(draw(fx) == 0);
    table(1);  // the frame goes back with the save state
    notify(fx);
    EXPECT_TRUE(draw(fx) == 10);
    table(5, false);  // strength of 0
    notify(fx);
    EXPECT_TRUE(draw(fx) == 0 && head().replyFrame == 5 && head().replyKept == 30);

    // The edges of a range.
    table(6);
    notify(fx);
    fx.beginList(s_ram.data(), SIZE, LIST);
    EXPECT_TRUE(fx.keep(BASE + 99) && !fx.keep(BASE + 100) && !fx.keep(BASE + 199) && fx.keep(BASE + 200));
    EXPECT_TRUE(!fx.keep(0x80000000 | (BASE + 100)));
    fx.endList(s_ram.data());
    EXPECT_TRUE(fx.keep(BASE + 100));

    // Broken tables: nothing is dropped, nothing out of the RAM is read.
    uint32_t frame = 10;
    auto broken = [&](auto &&breakIt) {
        table(++frame);
        breakIt();
        notify(fx);
        const int n = draw(fx);
        table(++frame);
        notify(fx);
        return n == 0 && draw(fx) == 10;  // and the next good one works
    };
    EXPECT_TRUE(!broken([] {}));
    EXPECT_TRUE(broken([] { head().magic++; }));
    EXPECT_TRUE(broken([] { head().version = 2; }));
    EXPECT_TRUE(broken([] { head().headBytes -= 4; }));
    EXPECT_TRUE(broken([] { head().count = 0; }));
    EXPECT_TRUE(broken([] { head().count = 4; }));  // the last word is not at its place
    EXPECT_TRUE(broken([] { head().count = 0xffffffff; }));
    EXPECT_TRUE(broken([] { head().rows = SIZE - 8; }));
    EXPECT_TRUE(broken([] { head().rows += 2; }));
    EXPECT_TRUE(broken([] { head().frame++; }));
    EXPECT_TRUE(broken([] { rows()[2].start = rows()[1].start; }));
    EXPECT_TRUE(broken([] { rows()[2].start = BASE + 301; }));
    EXPECT_TRUE(broken([] { rows()[0].start = BASE + 150; }));
    fx.setTable(SIZE - 4);
    EXPECT_TRUE(draw(fx) == 0);
    fx.setTable(HEAD + 1);
    EXPECT_TRUE(draw(fx) == 0);
}

// One rule for the target range, then the primitive at `address`.
static void rule(ObjectFx &fx, uint32_t frame, uint8_t effect, uint8_t strength, uint8_t flags = 0, int x = 0,
                 int u = 0) {
    table(frame);
    head().rule[5].effect = effect;
    head().rule[5].flags = flags;
    head().rule[5].param[0] = x;
    head().rule[5].param[1] = u;
    rows()[1].strength[2] = strength;
    notify(fx);
    fx.beginList(s_ram.data(), SIZE, LIST);
}

TEST(ObjectFx, PartialDisappear) {
    ObjectFx fx;
    uint32_t frame = 0;
    std::vector<bool> previous(1000, false);
    for (int strength : {1, 64, 128, 192, 255}) {
        rule(fx, ++frame, ObjectFx::DISAPPEAR, strength);
        std::vector<bool> gone;
        int count = 0;
        for (uint32_t look = 1; look <= 1000; look++) {
            gone.push_back(!fx.keep(BASE + 100, look));
            count += gone.back();
            EXPECT_TRUE(!previous[look - 1] || gone.back());  // what is gone stays gone as the strength goes up
        }
        EXPECT_NEAR(count, 1000 * strength / 255, 50);
        if (strength == 255) EXPECT_EQ(count, 1000);
        rule(fx, ++frame, ObjectFx::DISAPPEAR, strength);
        for (uint32_t look = 1; look <= 1000; look++) EXPECT_EQ(!fx.keep(BASE + 100, look), gone[look - 1]);
        previous = gone;
    }
}

TEST(ObjectFx, Glitch) {
    ObjectFx fx;
    int moved = 0, most = 0;
    for (uint32_t look = 1; look <= 200; look++) {
        int x[6];
        for (uint32_t frame = 0; frame < 6; frame++) {
            fx.reset();
            rule(fx, 300 + frame, ObjectFx::GLITCH, 255, 0, 40, -8);
            EXPECT_TRUE(fx.keep(BASE + 100, look));
            const auto shift = fx.shift(look * 4 - 300);
            x[frame] = shift.x;
            most = std::max(most, std::abs(shift.x));
            EXPECT_TRUE(std::abs(shift.x) <= 40 && std::abs(shift.u) <= 8);
        }
        EXPECT_TRUE(x[0] == x[1] && x[1] == x[2] && x[3] == x[4] && x[4] == x[5]);  // a shape stays for 3 frames
        moved += x[0] != x[3];
    }
    EXPECT_TRUE(moved > 150 && most > 30);
    EXPECT_TRUE(fx.keep(BASE + 50, 1) && fx.shift(0).x == 0);  // another range
    fx.reset();
    rule(fx, 1, ObjectFx::GLITCH, 255, 0, 0x7fffffff, 0x80000000);
    for (int y = -5000; y < 5000; y++) {
        EXPECT_TRUE(fx.keep(BASE + 100, 1));
        EXPECT_TRUE(std::abs(fx.shift(y).x) <= 256 && std::abs(fx.shift(y).u) <= 256);
    }
    fx.endList(s_ram.data());
    EXPECT_TRUE(fx.shift(0).x == 0);
}

TEST(ObjectFx, Recolor) {
    ObjectFx fx;
    uint32_t frame = 0;
    auto recolor = [&](uint8_t strength, uint8_t flags, uint32_t color, int sign = 0) {
        rule(fx, ++frame, ObjectFx::COLOR, strength, flags);
        EXPECT_TRUE(fx.keep(BASE + 100));
        uint32_t colors[3] = {color, 0, color};
        const bool flip = fx.recolor(colors, 3, sign);
        EXPECT_EQ(colors[0], colors[2]);
        return std::pair(colors[0], flip);
    };
    EXPECT_EQ(recolor(255, ObjectFx::INVERT, 0x3010ff), std::pair(0xcfef00u, false));
    EXPECT_EQ(recolor(255, ObjectFx::GBR, 0x332211), std::pair(0x113322u, false));  // 0xBBGGRR
    EXPECT_EQ(recolor(255, ObjectFx::BRG, 0x332211), std::pair(0x221133u, false));
    EXPECT_EQ(recolor(255, 77, 0x332211), std::pair(0x332211u, false));
    EXPECT_EQ(recolor(0, ObjectFx::INVERT, 0x332211), std::pair(0x332211u, false));
    EXPECT_EQ(recolor(255, ObjectFx::GBR, 0x332211, 1), std::pair(0x113322u, false));
    // Lights: inverting what is behind and the light gives the opposite of the whole, at any strength.
    for (int s = 1; s < 256; s++) {
        const auto [light, flip] = recolor(s, ObjectFx::INVERT, 0x404040, 1);
        const int behind = recolor(s, ObjectFx::INVERT, 0x646464).first & 255, whole = 0x64 + 0x40;
        EXPECT_NEAR(behind + (flip ? -1 : 1) * int(light & 255), (whole * (255 - s) + (255 - whole) * s) / 255, 2);
    }
    EXPECT_TRUE(fx.keep(BASE + 50));
    uint32_t color = 0x332211;
    EXPECT_TRUE(!fx.recolor(&color, 1) && color == 0x332211);  // another range
}

static constexpr ObjectFx::Area AREA{0, 0, 319, 239};

TEST(ObjectFx, Warp) {
    ObjectFx fx;
    uint32_t frame = 0;
    int moved = 0, most = 0;
    for (int flags : {ObjectFx::BOTH, ObjectFx::SIDEWAYS, ObjectFx::UP_AND_DOWN}) {
        for (int n = 0; n < 40; n++) {
            rule(fx, ++frame, ObjectFx::WARP, 255, flags, 8, 40);
            for (int i = 0; i < 100; i++) {
                const int px = i * 37 % 420 - 50, py = i * 53 % 340 - 50;
                // The same vertex goes to the same place, whatever the primitive is.
                int x[4] = {px, 100, 120, 130}, y[4] = {py, 100, 90, 130}, x2[3] = {10, px, 60}, y2[3] = {200, py, 160};
                EXPECT_TRUE(fx.keep(BASE + 100, i + 1) && fx.move(x, y, 4, AREA));
                EXPECT_TRUE(fx.keep(BASE + 190, 0) && fx.move(x2, y2, 3, AREA));
                EXPECT_TRUE(x[0] == x2[1] && y[0] == y2[1]);
                EXPECT_TRUE(std::abs(x[0] - px) <= 8 && std::abs(y[0] - py) <= 8);
                if (flags == ObjectFx::SIDEWAYS) EXPECT_EQ(y[0], py);
                if (flags == ObjectFx::UP_AND_DOWN) EXPECT_EQ(x[0], px);
                if (px <= 0 || px >= 319) EXPECT_EQ(x[0], px);
                if (py <= 0 || py >= 239) EXPECT_EQ(y[0], py);
                moved += x[0] != px || y[0] != py;
                most = std::max({most, std::abs(x[0] - px), std::abs(y[0] - py)});
            }
        }
    }
    EXPECT_TRUE(moved > 5000 && most == 8);
    // Neighbors never change places, even with the largest numbers.
    for (int size : {ObjectFx::c_warpSize, 0x7fffffff, -0x7fffffff}) {
        rule(fx, ++frame, ObjectFx::WARP, 255, ObjectFx::SIDEWAYS, size, 1);
        EXPECT_TRUE(fx.keep(BASE + 100));
        int before = -10000;
        for (int i = -20; i < 340; i++) {
            int x = i, y = 77;
            EXPECT_TRUE(fx.move(&x, &y, 1, AREA));
            EXPECT_GE(x, before);
            before = x;
        }
    }
    // It does not get too large to be drawn.
    for (int i = 0; i < 300; i++) {
        rule(fx, ++frame, ObjectFx::WARP, 255, i % 3, 64, 100);
        EXPECT_TRUE(fx.keep(BASE + 100));
        int x[4] = {-850 + i, 173 + i, -850 + i, 173 + i}, y[4] = {-200, -200, 311, 311};
        EXPECT_TRUE(fx.move(x, y, 4, AREA));
        EXPECT_TRUE(*std::max_element(x, x + 4) - *std::min_element(x, x + 4) <= 1023);
        EXPECT_TRUE(*std::max_element(y, y + 4) - *std::min_element(y, y + 4) <= 511);
    }
    EXPECT_TRUE(fx.keep(BASE + 50));  // another range
    int x = 100, y = 100;
    EXPECT_TRUE(fx.move(&x, &y, 1, AREA) && x == 100 && y == 100);
}

TEST(ObjectFx, Collapse) {
    ObjectFx fx;
    uint32_t frame = 0;
    int lastGone = 0, lastMoved = 0;
    for (int strength : {1, 32, 64, 96, 128, 160, 192, 224, 254, 255}) {
        int gone = 0, moved = 0;
        for (int again = 0; again < 2; again++) {
            rule(fx, ++frame, ObjectFx::COLLAPSE, strength);
            static int first[1000][8];
            for (int i = 0; i < 1000; i++) {
                const int px = i * 37 % 300, py = i * 53 % 220;
                int x[4] = {px, px + 12, px, px + 12}, y[4] = {py, py, py + 9, py + 9};
                EXPECT_TRUE(fx.keep(BASE + 100, i + 1));
                const bool there = fx.move(x, y, 4, AREA);
                if (again == 0) {
                    gone += !there;
                    moved += there && (x[0] != px || y[0] != py);
                    std::copy(x, x + 4, first[i]);
                    std::copy(y, y + 4, first[i] + 4);
                } else {  // the same in each frame
                    EXPECT_TRUE(std::equal(x, x + 4, first[i]) && std::equal(y, y + 4, first[i] + 4));
                }
                // A piece does not get larger, and goes down.
                if (there) {
                    EXPECT_LE(std::hypot(x[3] - x[0], y[3] - y[0]), 16.5);
                    EXPECT_GE(y[0] + y[1] + y[2] + y[3], 4 * py + 18 - 3);
                }
            }
            fx.endList(s_ram.data());
            EXPECT_EQ(static_cast<int>(head().replyDropped), gone);
            EXPECT_EQ(static_cast<int>(head().replyKept), 1000 - gone);
        }
        EXPECT_GE(gone, lastGone);
        EXPECT_GE(gone + moved, lastMoved);
        lastGone = gone;
        lastMoved = gone + moved;
        if (strength == 1) EXPECT_LE(gone + moved, 20);
        if (strength == 128) EXPECT_TRUE(gone > 50 && gone + moved < 950);
        if (strength == 255) EXPECT_EQ(gone, 1000);
    }
    // Large faces and large numbers stay within what the GPU draws.
    for (int i = 0; i < 2000; i++) {
        rule(fx, ++frame, ObjectFx::COLLAPSE, 1 + i % 254, 0, i & 1 ? 0x7fffffff : -30000, i & 2 ? 0x7fffffff : 30000);
        int x[4] = {-500, 500, -500, 500}, y[4] = {100, 100, 250, 250};
        EXPECT_TRUE(fx.keep(BASE + 100, i + 1));
        if (!fx.move(x, y, 4, AREA)) continue;
        EXPECT_TRUE(*std::max_element(x, x + 4) - *std::min_element(x, x + 4) <= 1023);
        EXPECT_TRUE(*std::max_element(y, y + 4) - *std::min_element(y, y + 4) <= 511);
    }
}

TEST(ObjectFx, WhatToDoWithPixels) {
    ObjectFx fx;
    uint32_t frame = 0;
    auto get = [&](uint8_t effect, uint8_t strength, int a = 0, int b = 0, bool textured = true, uint8_t flags = 0) {
        rule(fx, ++frame, effect, strength, flags, a, b);
        EXPECT_TRUE(fx.keep(BASE + 100));
        return fx.pixels(textured);
    };
    EXPECT_TRUE(!get(ObjectFx::DISAPPEAR, 0).any() && !get(ObjectFx::GLITCH, 255, 40, 8).any());
    EXPECT_TRUE(!get(ObjectFx::WARP, 255).any() && !get(ObjectFx::WIRE, 0).any() && !get(ObjectFx::SPLIT, 0).any());
    EXPECT_TRUE(get(ObjectFx::COLOR, 200).recolors == 1 && !get(ObjectFx::COLOR, 200, 0, 0, false).any());
    EXPECT_FALSE(get(ObjectFx::COLOR, 200, 0, 0, true, 77).any());
    auto p = get(ObjectFx::WIRE, 200);
    EXPECT_TRUE(p.wire == 200 && p.width == ObjectFx::c_wireWidth && p.level == ObjectFx::c_wireLevel);
    p = get(ObjectFx::WIRE, 200, 0x7fffffff, -5);
    EXPECT_TRUE(p.width == 8 && p.level == 1);
    p = get(ObjectFx::SPLIT, 255);
    EXPECT_TRUE(p.splitX == ObjectFx::c_splitX && p.splitY == ObjectFx::c_splitY);
    p = get(ObjectFx::SPLIT, 1, -9999, 9999);
    EXPECT_TRUE(p.splitX == -1 && p.splitY == 1);
    p = get(ObjectFx::SPLIT, 255, -9999, 9999);
    EXPECT_TRUE(p.splitX == -32 && p.splitY == 32);
    EXPECT_TRUE(fx.keep(BASE + 50) && !fx.pixels(true).any());  // another range
}

// A picture of 16 x 12, all of it `was`, with a rectangle from 4, 3 to 12, 9 drawn over it.
struct Canvas {
    static constexpr int W = 16, H = 12;
    ObjectFxPixels work;
    ObjectFx::Pixels fx;
    ObjectFxPixels::Primitive prim;
    uint16_t picture[H][W];
    static bool in(int x, int y) { return x >= 4 && x < 12 && y >= 3 && y < 9; }
    int protectedFrom = W;  // what is right of it has its mask bit set
    void draw(uint16_t was, uint16_t color, uint8_t blend = 0) {
        static const int x[4] = {4, 12, 12, 4}, y[4] = {3, 3, 9, 9};
        prim.x = x;
        prim.y = y;
        prim.corners = 4;
        work.resize(0, 0, W, H);
        for (int i = 0; i < W * H; i++) {
            work.behind[i] = was | (i % W >= protectedFrom ? 0x8000 : 0);
            work.front[i] = in(i % W, i / W) ? color | 0x8000 : was & 0x7fff;
            work.blends[i] = in(i % W, i / W) ? blend : 0;
        }
        work.compose(fx, prim, picture[0], W);
    }
};
static constexpr uint16_t rgb(int r, int g, int b) { return r | g << 5 | b << 10; }

TEST(ObjectFxPixels, Recolor) {
    Canvas c;
    c.prim.textured = true;
    c.fx.recolors = 1;
    c.fx.recolor[0].strength = 255;
    for (int v = 0; v < 32; v++) {
        c.draw(0x1234, rgb(v, 31 - v, 7));
        for (int y = 0; y < c.H; y++) {
            for (int x = 0; x < c.W; x++) EXPECT_EQ(c.picture[y][x], c.in(x, y) ? rgb(31 - v, v, 24) : 0x1234);
        }
    }
    c.fx.recolor[0].how = ObjectFx::GBR;
    c.draw(0x1234, rgb(1, 2, 3));
    EXPECT_EQ(c.picture[5][5], rgb(2, 3, 1));
    c.fx.recolor[0].how = ObjectFx::BRG;
    c.draw(0x1234, rgb(1, 2, 3));
    EXPECT_EQ(c.picture[5][5], rgb(3, 1, 2));
    // Lights. The opposite of (behind + light) is (opposite of behind - light).
    c.fx.recolor[0].how = ObjectFx::INVERT;
    c.prim.semi = true;
    for (int behind = 0; behind < 32; behind++) {
        for (int light = 0; light < 32; light++) {
            c.prim.blend = ObjectFxPixels::ADD;
            c.draw(rgb(31 - behind, 0, 0), rgb(light, 0, 0), 1);
            EXPECT_EQ(c.picture[5][5] & 31, 31 - std::min(behind + light, 31));
            c.prim.blend = ObjectFxPixels::SUBTRACT;
            c.draw(rgb(31 - behind, 0, 0), rgb(light, 0, 0), 1);
            EXPECT_EQ(c.picture[5][5] & 31, 31 - std::max(behind - light, 0));
            c.prim.blend = ObjectFxPixels::ADD_QUARTER;
            c.draw(rgb(31 - behind, 0, 0), rgb(light, 0, 0), 1);
            EXPECT_EQ(c.picture[5][5] & 31, 31 - std::min(behind + light / 4, 31));
            c.prim.blend = ObjectFxPixels::HALF;
            c.draw(rgb(31 - behind, 0, 0), rgb(light, 0, 0), 1);
            EXPECT_NEAR(c.picture[5][5] & 31, 31 - (behind + light) / 2.0, 1.1);
            c.draw(rgb(31 - behind, 0, 0), rgb(light, 0, 0), 0);  // this part of the texture is not blended
            EXPECT_EQ(c.picture[5][5] & 31, 31 - light);
        }
    }
}

TEST(ObjectFxPixels, Wire) {
    Canvas c;
    c.fx.wire = 255;
    c.fx.width = 1;
    c.fx.level = 20;
    c.draw(rgb(3, 4, 5), rgb(4, 9, 0));
    for (int y = 0; y < c.H; y++) {
        for (int x = 0; x < c.W; x++) {
            const bool line = c.in(x, y) && (x == 4 || x == 11 || y == 3 || y == 8);
            EXPECT_EQ(c.picture[y][x], line ? rgb(10, 20, 2) : rgb(3, 4, 5)) << x << ' ' << y;
        }
    }
    c.draw(0, 0);
    EXPECT_TRUE(c.picture[3][4] == rgb(20, 20, 20) && c.picture[5][6] == 0);
    c.draw(0, rgb(31, 5, 5));
    EXPECT_EQ(c.picture[3][4], rgb(31, 5, 5));
    // Halfway, the inside is halfway gone.
    c.fx.wire = 128;
    c.draw(rgb(0, 0, 0), rgb(30, 30, 30));
    EXPECT_NEAR(c.picture[5][6] & 31, 15, 1);
    // Lights stay whole.
    c.fx.wire = 255;
    c.prim.semi = true;
    c.prim.blend = ObjectFxPixels::ADD;
    c.draw(rgb(3, 4, 5), rgb(1, 1, 1));
    EXPECT_TRUE(c.picture[5][6] == rgb(4, 5, 6) && c.picture[3][4] == rgb(4, 5, 6));
}

TEST(ObjectFxPixels, Split) {
    Canvas c;
    c.fx.splitX = 2;
    c.fx.splitY = 1;
    c.draw(rgb(1, 2, 3), rgb(10, 20, 30));
    for (int y = 0; y < c.H; y++) {
        for (int x = 0; x < c.W; x++) {
            const uint16_t expected =
                rgb(c.in(x - 2, y - 1) ? 10 : 1, c.in(x, y) ? 20 : 2, c.in(x + 2, y + 1) ? 30 : 3);
            EXPECT_EQ(c.picture[y][x], expected) << x << ' ' << y;
        }
    }
    // The mask bits: what is protected stays, what is drawn gets protected.
    c.prim.checkMask = true;
    c.draw(rgb(1, 2, 3) | 0x8000, rgb(10, 20, 30));
    EXPECT_EQ(c.picture[5][6], rgb(1, 2, 3) | 0x8000);
    c.protectedFrom = 8;
    c.draw(rgb(1, 2, 3), rgb(10, 20, 30));
    EXPECT_TRUE(c.picture[5][8] == (rgb(1, 2, 3) | 0x8000) && c.picture[5][7] == rgb(10, 20, 3));
    c.protectedFrom = c.W;
    c.prim.setMask = 0x8000;
    c.draw(rgb(1, 2, 3), rgb(10, 20, 30));
    EXPECT_TRUE(c.picture[5][6] == (rgb(10, 20, 30) | 0x8000) && c.picture[0][0] == rgb(1, 2, 3));
}
