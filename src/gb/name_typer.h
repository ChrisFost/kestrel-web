// Keyboard typing on the Gen 1 Pokémon naming screen (Red/Blue and hacks built on them,
// e.g. PureRGB). Instead of writing the name into memory, it drives the game's own
// keyboard: it places the cursor on the letter and presses A, so the game itself adds it.
// The letter grid is read from the screen, so changed alphabets (PureRGB digits) work too.
#pragma once
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "gb.h"

namespace gb {

class NameTyper {
public:
    bool enabled = false;

    // Turn on for Gen 1 English Red/Blue-based ROMs (title from the cartridge header).
    void configure(const std::string& title) {
        enabled = title.rfind("POKEMON RED", 0) == 0 || title.rfind("POKEMON BLUE", 0) == 0;
        q_.clear();
    }

    bool active(GameBoy& g) const {
        if (!enabled) return false;
        if (g.peek(kTopMenuItemY) != 3 || g.peek(kMaxMenuItem) != 7 || g.peek(kMenuWatchedKeys) != 0xFF) return false;
        uint8_t a = cell(g, 1, 0), b = cell(g, 1, 1);
        return (a == 0x80 && b == 0x81) || (a == 0xA0 && b == 0xA1);
    }

    bool busy() const { return !q_.empty(); }

    void type(char ch) {
        if (q_.size() > 400) return;
        q_.push_back({Step::Letter, 0, 0, ch, 0});
    }
    void backspace() { press(BtnB); }
    void finish() { press(BtnStart); }

    // Call once per emulated frame while busy(); returns the buttons to hold this frame.
    uint8_t tick(GameBoy& g) {
        while (!q_.empty()) {
            Step& s = q_.front();
            if (s.kind == Step::Poke) { g.poke(s.addr, s.val); q_.pop_front(); continue; }
            if (s.kind == Step::Wait) { // until the game has drawn its cursor (it is idle in its input loop)
                if (cursor_drawn(g) || --s.n <= 0) { q_.pop_front(); continue; }
                return 0;
            }
            if (s.kind == Step::WaitCase) { // until the letter grid has been redrawn in the other case
                if (cell(g, 1, 0) != s.val || --s.n <= 0) { q_.pop_front(); continue; }
                return 0;
            }
            if (s.kind == Step::NavRow) {
                // move rows with real Down presses: the game saves/restores the row variable
                // around its animation call, so writing it directly is not reliable
                uint8_t want = s.val; int left = s.n;
                q_.pop_front();
                int cr = -1, cx = 0; cursor_pos(g, cr, cx);
                if (cr != want && left > 0) {
                    std::deque<Step> add;
                    add.push_back({Step::Hold, 0, BtnDown, 0, kHold});
                    add.push_back({Step::Hold, 0, 0, 0, kGap});
                    add.push_back({Step::Wait, 0, 0, 0, 60});
                    add.push_back({Step::NavRow, 0, want, 0, left - 1});
                    q_.insert(q_.begin(), add.begin(), add.end());
                }
                continue;
            }
            if (s.kind == Step::Letter) {
                char ch = s.ch; int tries = s.n;
                q_.pop_front();
                if (!active(g)) { q_.clear(); return 0; }
                // name already full and more letters were typed: stop right here (no case switching,
                // no cursor moves) and don't press ED/Start either, so the player confirms the
                // shortened name themselves. A name that fits still gets finished as asked.
                if (name_full(g)) { q_.clear(); return 0; }
                int r, c;
                if (find(g, ch, r, c)) {
                    // put the cursor one step left of the letter, then press Right so the game
                    // redraws the cursor there, then press A
                    std::deque<Step> add;
                    add.push_back({Step::Wait, 0, 0, 0, 60});
                    add.push_back({Step::NavRow, 0, (uint8_t)r, 0, 8});
                    add.push_back({Step::Poke, kTopMenuItemX, (uint8_t)(c == 0 ? 0x11 : 1 + 2 * (c - 1)), 0, 0});
                    add.push_back({Step::Hold, 0, BtnRight, 0, kHold});
                    add.push_back({Step::Hold, 0, 0, 0, kGap});
                    add.push_back({Step::Wait, 0, 0, 0, 60});
                    add.push_back({Step::Hold, 0, BtnA, 0, kHold});
                    add.push_back({Step::Hold, 0, 0, 0, kGap});
                    q_.insert(q_.begin(), add.begin(), add.end());
                } else if (tries == 0 && can_be_typed(ch)) {
                    // the other letter case may have it: Select switches case, then look again
                    std::deque<Step> add;
                    add.push_back({Step::Wait, 0, 0, 0, 60});
                    add.push_back({Step::Hold, 0, BtnSelect, 0, kHold});
                    add.push_back({Step::WaitCase, 0, cell(g, 1, 0), 0, 90});
                    add.push_back({Step::Hold, 0, 0, 0, kGap});
                    add.push_back({Step::Letter, 0, 0, ch, 1});
                    q_.insert(q_.begin(), add.begin(), add.end());
                }
                continue;
            }
            // Hold
            uint8_t b = s.val;
            if (--s.n <= 0) q_.pop_front();
            return b;
        }
        return 0;
    }

private:
    static constexpr uint16_t kTileMap = 0xC3A0, kTopMenuItemY = 0xCC24, kTopMenuItemX = 0xCC25,
                              kCurrentMenuItem = 0xCC26, kMaxMenuItem = 0xCC28, kMenuWatchedKeys = 0xCC29;
    static constexpr int kHold = 3, kGap = 4;
    struct Step { enum Kind { Poke, Hold, Letter, NavRow, Wait, WaitCase } kind; uint16_t addr; uint8_t val; char ch; int n; }; // n = frames (Hold) or tries (Letter)
    std::deque<Step> q_;

    // wNamingScreenNameLength / wNamingScreenType (same addresses in Red/Blue and PureRGB).
    // (Yellow keeps the type one byte lower: pret pokeyellow symbols)
    static constexpr uint16_t kNameLength = 0xCEE9, kNameTypeRB = 0xD07D, kNameTypeY = 0xD07C;
    static uint16_t name_type_addr(GameBoy& g) { const auto& r = g.cart.rom(); return r.size() > 0x142 && !memcmp(&r[0x134], "POKEMON YELLOW", 14) ? kNameTypeY : kNameTypeRB; }
    static bool name_full(GameBoy& g) {
        uint8_t t = g.peek(name_type_addr(g)), len = g.peek(kNameLength);
        int max = t == 4 ? 5 : t >= 2 ? 10 : 7;   // box (PureRGB) / Pokémon or ball / player or rival
        return len >= max;
    }
    void press(uint8_t b) { q_.push_back({Step::Hold, 0, b, 0, kHold}); q_.push_back({Step::Hold, 0, 0, 0, kGap}); }

    // The row variable is borrowed by the party-icon animation most of the time, so the
    // cursor position is read from the screen (the game draws a '>' tile at it).
    static bool cursor_pos(GameBoy& g, int& row, int& x) {
        for (int r = 1; r <= 6; r++) {
            int y = 3 + 2 * r;
            for (int cx = 1; cx <= 17; cx += 2)
                if (g.peek((uint16_t)(kTileMap + y * 20 + cx)) == 0xED) { row = r; x = cx; return true; }
        }
        return false;
    }
    static bool cursor_drawn(GameBoy& g) { int r, x; return cursor_pos(g, r, x); }
    static uint8_t cell(GameBoy& g, int row, int col) { // row 1..5, col 0..8
        return g.peek((uint16_t)(kTileMap + (5 + 2 * (row - 1)) * 20 + 2 + 2 * col));
    }
    static std::vector<uint8_t> codes(char ch) {
        if (ch >= 'A' && ch <= 'Z') return {(uint8_t)(0x80 + ch - 'A')};
        if (ch >= 'a' && ch <= 'z') return {(uint8_t)(0xA0 + ch - 'a')};
        if (ch >= '1' && ch <= '9') return {(uint8_t)(0xF7 + ch - '1')};
        switch (ch) {
        case '0': return {0xF6};
        case ' ': return {0x7F};
        case '(': return {0x9A}; case ')': return {0x9B}; case ':': return {0x9C}; case ';': return {0x9D};
        case '\'': return {0xE0}; case '-': return {0xE3}; case '?': return {0xE6}; case '!': return {0xE7};
        case '.': return {0xE8, 0xF2}; case '+': return {0xEA}; case '%': return {0xEB};
        case '/': return {0xF3}; case ',': return {0xF4};
        }
        return {};
    }
    static bool can_be_typed(char ch) { return !codes(ch).empty(); }
    static bool find(GameBoy& g, char ch, int& r, int& c) {
        auto cs = codes(ch);
        for (uint8_t code : cs)
            for (int row = 1; row <= 5; row++)
                for (int col = 0; col < 9; col++)
                    if (cell(g, row, col) == code) { r = row; c = col; return true; }
        return false;
    }
};

} // namespace gb
