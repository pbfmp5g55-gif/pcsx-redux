#include "core/object_fx.h"

#include "gtest/gtest.h"

using PCSX::ObjectFx;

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
    EXPECT_TRUE(head().replyFrame == 1 && head().replyDropped == 10 && head().replyKept == 20 && head().replyOutside == 2);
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
static void rule(ObjectFx &fx, uint32_t frame, uint8_t effect, uint8_t strength, uint8_t flags = 0, int x = 0, int u = 0) {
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
