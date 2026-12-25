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

    enum Effect : uint8_t { NONE = 0, DISAPPEAR = 1 };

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
            uint8_t effect, flags, speed, seed;
            uint32_t color;
            uint32_t param[2];
        } rule[c_rules];
    };
    struct Row {
        uint32_t start;
        uint32_t key;
        uint16_t rules;        // four 4-bit rule numbers, the lowest bits first
        uint8_t strength[4];   // of each of these four. 0: does not apply
        uint16_t importance;
    };
    static_assert(sizeof(Head) == 64 + 16 * c_rules);
    static_assert(sizeof(Row) == 16);

    void reset() {
        m_pending = 0;
        m_active = false;
        m_hasLastFrame = false;
    }

    // GP1(0Ah). Zero means that there is no table anymore.
    void setTable(uint32_t address) { m_pending = address & 0xffffff; }

    // `size` is the size of the RAM, a power of two.
    void beginList(const uint8_t *ram, uint32_t size, uint32_t list) {
        m_active = false;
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

    // False if the primitive in the packet at `address` must not be drawn.
    bool keep(uint32_t address) {
        if (!m_active) return true;
        address &= m_mask;
        if (address < m_rows.front().start || address >= m_end) {
            m_outside++;
            return true;
        }
        auto next = std::upper_bound(m_rows.begin(), m_rows.end(), address,
                                     [](uint32_t a, const Row &row) { return a < row.start; });
        const Row &row = *(next - 1);
        for (unsigned i = 0; i < 4; i++) {
            if (row.strength[i] == 0) continue;
            if (m_head.rule[(row.rules >> (4 * i)) & 15].effect == DISAPPEAR) {
                m_dropped++;
                return false;
            }
        }
        m_kept++;
        return true;
    }

    void endList(uint8_t *ram) {
        if (!m_active) return;
        m_active = false;
        const uint32_t reply[4] = {m_head.frame, m_dropped, m_kept, m_outside};
        std::memcpy(ram + m_at + offsetof(Head, replyFrame), reply, sizeof(reply));
    }

  private:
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
