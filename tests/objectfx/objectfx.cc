// Host test of src/core/object_fx.h: g++ -std=c++20 -fsanitize=address,undefined -Isrc tests/objectfx/objectfx.cc
#include "core/object_fx.h"

#include <cstdio>

using PCSX::ObjectFx;
static int s_bad = 0;
#define CHECK(x) \
    if (!(x)) { s_bad++; std::printf("FAIL line %d: %s\n", __LINE__, #x); }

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

int main() {
    ObjectFx fx;
    CHECK(draw(fx) == 0);
    table(1);
    CHECK(draw(fx) == 0);  // not told about it
    notify(fx);
    CHECK(draw(fx) == 10);
    CHECK(head().replyFrame == 1 && head().replyDropped == 10 && head().replyKept == 20 && head().replyOutside == 2);
    CHECK(draw(fx) == 0);  // good for one list only
    notify(fx);
    CHECK(draw(fx) == 0);  // the same frame again
    table(2);
    notify(fx);
    CHECK(draw(fx, 0x5000) == 0);  // another list goes first
    CHECK(head().replyFrame == 0);
    CHECK(draw(fx) == 10);
    table(3);
    notify(fx);
    fx.setTable(0x0a000000);  // told to stop
    CHECK(draw(fx) == 0);
    table(4);
    notify(fx);
    fx.reset();  // a save state got loaded
    CHECK(draw(fx) == 0);
    table(1);  // the frame goes back with the save state
    notify(fx);
    CHECK(draw(fx) == 10);
    table(5, false);  // strength of 0
    notify(fx);
    CHECK(draw(fx) == 0 && head().replyFrame == 5 && head().replyKept == 30);

    // The edges of a range.
    table(6);
    notify(fx);
    fx.beginList(s_ram.data(), SIZE, LIST);
    CHECK(fx.keep(BASE + 99) && !fx.keep(BASE + 100) && !fx.keep(BASE + 199) && fx.keep(BASE + 200));
    CHECK(!fx.keep(0x80000000 | (BASE + 100)));
    fx.endList(s_ram.data());
    CHECK(fx.keep(BASE + 100));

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
    CHECK(!broken([] {}));
    CHECK(broken([] { head().magic++; }));
    CHECK(broken([] { head().version = 2; }));
    CHECK(broken([] { head().headBytes -= 4; }));
    CHECK(broken([] { head().count = 0; }));
    CHECK(broken([] { head().count = 4; }));  // the last word is not at its place
    CHECK(broken([] { head().count = 0xffffffff; }));
    CHECK(broken([] { head().rows = SIZE - 8; }));
    CHECK(broken([] { head().rows += 2; }));
    CHECK(broken([] { head().frame++; }));
    CHECK(broken([] { rows()[2].start = rows()[1].start; }));
    CHECK(broken([] { rows()[2].start = BASE + 301; }));
    CHECK(broken([] { rows()[0].start = BASE + 150; }));
    fx.setTable(SIZE - 4);
    CHECK(draw(fx) == 0);
    fx.setTable(HEAD + 1);
    CHECK(draw(fx) == 0);
    std::printf(s_bad ? "%d FAILED\n" : "PASS\n", s_bad);
    return s_bad != 0;
}
