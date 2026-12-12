// Kestrel tap/click-to-walk for the Gen 3 Pokémon games (Ruby/Sapphire, FireRed/LeafGreen, Emerald; US
// releases). Everything is read live from the running game: the player and NPCs from gObjectEvents,
// collision/elevation from the game's own map grid (gBackupMapLayout), tile behaviours (ledges, one-way
// walls) from the tileset tables in the user's ROM, warps from the map header. Nothing from the games is
// bundled here, only RAM addresses (from the pret symbol files) and behaviour numbers.
//
// Use: attach(mem) after loading a ROM; start(mem, sx, sy) on a tap (pixel on the 240x160 screen);
// every frame buttons = keys(mem, user_keys). Any button the user presses cancels the walk.
// M is anything with uint8_t peek8(uint32_t) (gba::GBA, or a test fake).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "../common/interact.h"

namespace gen3 {

class Walk {
public:
    // GBA KEYINPUT bits
    enum { kA = 1, kB = 2, kRight = 16, kLeft = 32, kUp = 64, kDown = 128 };

    template <class M> bool attach(M& m) {
        ok_ = false; active_ = false; status = ""; pend_ = Pend{}; F = Fns{};
        char code[5] = {0};
        for (int i = 0; i < 4; i++) code[i] = (char)m.peek8(0x080000AC + i);
        const Addr* found = nullptr;
        for (const Addr& a : kAddrs) if (!memcmp(a.code, code, 4)) found = &a;
        if (!found) return false;
        A = *found; ok_ = true;
        int rev = m.peek8(0x080000BC);
        for (const Fns& f : kFns) if (!memcmp(f.code, code, 4) && f.rev == rev) F = f;
        U = nullptr;
        for (const Ui& u : kUi) if (!memcmp(u.code, code, 4) && u.rev == rev && F.ovw) U = &u;
        return true;
    }

    // One tap on the game screen (pixel sx, sy on the 240x160 screen). On the map it walks there, or
    // does the "tap again" action that the last walk offered (leave, Cut, Surf...). In a menu, a battle
    // or the Fly map it moves the game's own cursor to the option tapped and presses A. In text it
    // presses A. Returns "" when something started, else a short message for the player.
    template <class M> std::string tap(M& m, int sx, int sy) {
        if (!ok_) return start(m, sx, sy);
        uint32_t cb2 = r32(m, A.main + 4) & ~1u;
        if (F.fly && cb2 == F.fly && A.regmap) return fly_tap(m, sx, sy);
        if (F.battle && cb2 == F.battle) return battle_tap(m, sx, sy);
        if (U && cb2 == U->cb2_bag) return bag_tap(m, sx, sy);
        if (U && cb2 == U->cb2_party) return party_tap(m, sx, sy);
        if ((m.peek8(A.main + A.in_battle_off) >> 1) & 1) return "Use the buttons on this screen";
        if (F.ovw && cb2 != F.ovw) return "Use the buttons on this screen";
        if (m.peek8(A.lock)) return field_menu_tap(m, sx, sy);
        return start(m, sx, sy);
    }
    // Bag toss (long press / right-click), Emerald and FireRed/LeafGreen: the item under (sx, sy) if it can be thrown away, else "".
    template <class M> std::string toss_name(M& m, int sx, int sy) {
        int idx, pocket; if (!toss_target(m, sx, sy, idx, pocket)) return "";
        uint32_t sb = r32(m, U->sb1ptr); if (sb < 0x02000000 || sb >= 0x02040000) return "";
        int id = r16(m, sb + U->pockets[pocket].off + idx * 4);
        if (id <= 0 || id >= 377) return "";
        return gen3_text(m, U->items + id * 0x2C, 14);
    }
    template <class M> std::string toss(M& m, int sx, int sy) {
        int idx, pocket; if (!toss_target(m, sx, sy, idx, pocket)) return "Long-press an item in the bag to toss it";
        if (active_) cancel("");
        active_ = true; status.clear(); mode_ = TOSS; mframe_ = 0; pre_face_ = 0;
        t_ph_ = 0; t_target_ = idx; t_pos_ = U->pockets[pocket].toss; t_wait_ = 0; t_hold_ = 0; t_presses_ = 0; t_calm_ = 0;
        return "";
    }
    bool supported() const { return ok_; }
    bool active() const { return active_; }
    bool walking_path() const { return active_ && mode_ == WALK; }
    void cancel(const char* why = "") { if (active_) status = why; active_ = false; }
    std::string status;          // why the last walk ended (empty = arrived)
    int target_x = -1, target_y = -1; // target cell on screen (top-left pixel), for a marker

    // Returns "" when a walk started, else a short reason.
    template <class M> std::string start(M& m, int sx, int sy) {
        if (!ok_) return "Tap to walk needs Pokémon Ruby, Sapphire, Emerald, FireRed or LeafGreen (US)";
        if (!free_to_walk(m)) return "Close the menu or text first";
        Snap s; if (!snap(m, s)) return "Not on the map right now";
        int pxs, pys; player_screen(m, s, pxs, pys);
        // Mid-step the player is drawn between two cells: work in map pixels. The camera follows the
        // player and its scroll (gTotalCameraPixelOffset) is a multiple of 16 whenever he stands still.
        int wx, wy; drawn_world(m, s, wx, wy);
        gx_ = floordiv(wx + sx - pxs, 16); gy_ = floordiv(wy + sy - pys, 16); layout_ = s.layout;
        bool still = s.px == s.qx && s.py == s.qy;
        // second tap: do what the hint offered
        if (pend_.act && still && pend_.layout == s.layout && pend_.px == s.px && pend_.py == s.py) {
            for (int i = 0; i < pend_.n; i++) if (pend_.cx[i] == gx_ && pend_.cy[i] == gy_) return run_pending(m, s);
        }
        pend_ = Pend{};
        if (gx_ == s.px && gy_ == s.py && still) {
            act_ = 0; act_x_ = act_y_ = -1;
            if (offer(m, s)) return status;
            return "That's where you are";
        }
        active_ = true; mode_ = WALK; status.clear(); stuck_ = 0; settle_ = 0; overshoot_ = 0; was_at_end_ = false; last_x_ = -1; last_y_ = -1; plan_.clear(); face_ = 0; face_frames_ = 0; fails_ = 0;
        if (!plan(m, s)) { active_ = false; return status.empty() ? "Can't get there from here" : status; }
        if (end_x_ == s.px && end_y_ == s.py && !face_after_) {
            active_ = false;
            if (offer(m, s)) return status;
            return "Can't get any closer from here";
        }
        return "";
    }

    template <class M> uint16_t keys(M& m, uint16_t user) {
        if (!active_) return user;
        if (user) { cancel("Stopped: you pressed a button"); return user; }
        if (mode_ != WALK) return macro_keys(m);
        if (!free_to_walk(m)) { cancel("Stopped for a menu, text or battle"); return 0; }
        Snap s;
        if (!snap(m, s) || s.layout != layout_) { cancel(""); return 0; } // walked through a door / onto the next map
        { int pxs, pys, wx, wy; player_screen(m, s, pxs, pys); drawn_world(m, s, wx, wy); target_x = pxs + gx_ * 16 - wx; target_y = pys + gy_ * 16 - wy; }
        if (face_) { // standing next to the thing tapped: turn to it
            // tap the direction (a short press turns without stepping, even toward a free tile with a hidden
            // item), then look; the game ignores it for a few frames after a step, so try a few times
            int f = face_frames_++;
            if ((f % 8 == 7 && s.facing == face_dir_) || f > 48) { active_ = false; status.clear(); Snap t; if (snap(m, t)) arrived(m, t); return 0; }
            return f % 8 < 2 ? face_ : 0;
        }
        if (s.px != last_x_ || s.py != last_y_) { last_x_ = s.px; last_y_ = s.py; stuck_ = 0; if (!plan(m, s)) { active_ = false; return 0; } }
        else if (++stuck_ > 45) { // held a direction for 3/4 s without moving: something's in the way
            stuck_ = 0;
            if (++fails_ > 2 || !plan(m, s)) { cancel("Blocked"); return 0; }
        }
        if (s.px == end_x_ && s.py == end_y_) {
            // release, then wait until the player has really stopped there (a fast bike keeps rolling)
            was_at_end_ = true;
            if (++settle_ < 8) return 0;
            if (face_after_) { face_ = face_after_; face_dir_ = face_dir_after_; face_frames_ = 0; return face_; }
            active_ = false; status.clear(); arrived(m, s); return 0;
        }
        settle_ = 0;
        if (was_at_end_) { was_at_end_ = false; if (++overshoot_ > 3) { cancel("Overshot the spot"); return 0; } }
        if (plan_.size() < 2) { cancel("Blocked"); return 0; }
        int nx = plan_[1] % W_, ny = plan_[1] / W_;
        int ddx = (nx > s.px) - (nx < s.px), ddy = (ny > s.py) - (ny < s.py);
        if (ddx > 0) return kRight; if (ddx < 0) return kLeft; if (ddy > 0) return kDown; if (ddy < 0) return kUp;
        return 0;
    }

    // test/diagnostic: one line about the live state ("" when not on the map)
    template <class M> std::string debug(M& m) {
        Snap s; if (!ok_ || !snap(m, s)) return "";
        int x, y; player_screen(m, s, x, y);
        uint32_t sp = A.sprites + (s.sprite & 63) * 0x44;
        char b[240]; snprintf(b, sizeof b, "pos %d,%d elev %d face %d map %dx%d surf %d screen %d,%d free %d sprite %d oam %04x %04x", s.px - kOff, s.py - kOff, s.elev, s.facing, s.mw, s.mh, (int)s.surfing, x, y, (int)free_to_walk(m), s.sprite, r16(m, sp), r16(m, sp + 2));
        return b;
    }
    template <class M> bool ready(M& m) { Snap s; return ok_ && free_to_walk(m) && snap(m, s); }
    template <class M> bool pos(M& m, int& x, int& y) { Snap s; if (!ok_ || !snap(m, s)) return false; x = s.px - kOff; y = s.py - kOff; return true; }

private:
    struct Addr {
        char code[5];
        uint32_t objs, avatar, vmap, header, main, lock, sprites, camy, camx;
        int in_battle_off; bool frlg;
        // battle cursors + controller funcs, menu.c sMenu + sYesNoWindowId, gWindows, sRegionMap (Emerald)
        uint32_t actcur, movcur, ctrl, smenu, windows, regmap;
    };
    // ROM functions differ per revision: main callbacks and the player's battle input handlers
    struct Fns { char code[5]; int rev; uint32_t ovw, battle, fly, act, mov; };
    static constexpr Fns kFns[11] = {
        {"BPEE", 0, 0x08085E5C, 0x08038420, 0x081248D4, 0x08057588, 0x08057BFC},
        {"BPRE", 0, 0x080565B4, 0x08011100, 0, 0x0802E438, 0x0802EA10},
        {"BPRE", 1, 0x080565C8, 0x08011114, 0, 0x0802E44C, 0x0802EA24},
        {"BPGE", 0, 0x080565B4, 0x08011100, 0, 0x0802E438, 0x0802EA10},
        {"BPGE", 1, 0x080565C8, 0x08011114, 0, 0x0802E44C, 0x0802EA24},
        {"AXVE", 0, 0x080543A4, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
        {"AXVE", 1, 0x080543C4, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
        {"AXVE", 2, 0x080543C4, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
        {"AXPE", 0, 0x080543A8, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
        {"AXPE", 1, 0x080543C8, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
        {"AXPE", 2, 0x080543C8, 0x0800F808, 0, 0x0802C098, 0x0802C68C},
    };
    // US releases (all revisions share these RAM addresses). From pret pokeruby/pokefirered/pokeemerald symbols.
    static constexpr Addr kAddrs[5] = {
        {"BPEE", 0x02037350, 0x02037590, 0x03005DC0, 0x02037318, 0x030022C0, 0x03000F2C, 0x02020630, 0x03005DE8, 0x03005DEC, 0x439, false, 0x020244AC, 0x020244B0, 0x03005D60, 0x0203CD90, 0x02020004, 0x0203A144},
        {"BPRE", 0x02036E38, 0x02037078, 0x03005040, 0x02036DFC, 0x030030F0, 0x03000F9C, 0x0202063C, 0x03005068, 0x0300506C, 0x439, true, 0x02023FF8, 0x02023FFC, 0x03004FE0, 0x0203ADE4, 0x020204B4, 0},
        {"BPGE", 0x02036E38, 0x02037078, 0x03005040, 0x02036DFC, 0x030030F0, 0x03000F9C, 0x0202063C, 0x03005068, 0x0300506C, 0x439, true, 0x02023FF8, 0x02023FFC, 0x03004FE0, 0x0203ADE4, 0x020204B4, 0},
        {"AXVE", 0x030048A0, 0x0202E858, 0x03004870, 0x0202E828, 0x03001770, 0x030006A4, 0x02020004, 0x03004898, 0x0300489C, 0x43D, false, 0x02024E60, 0x02024E64, 0x03004330, 0, 0, 0},
        {"AXPE", 0x030048A0, 0x0202E858, 0x03004870, 0x0202E828, 0x03001770, 0x030006A4, 0x02020004, 0x03004898, 0x0300489C, 0x43D, false, 0x02024E60, 0x02024E64, 0x03004330, 0, 0, 0},
    };
    enum { DIR_S = 1, DIR_N = 2, DIR_W = 3, DIR_E = 4 };
    static constexpr int kOff = 7; // MAP_OFFSET: the grid has a 7-cell border around the map

    struct Snap {
        uint32_t layout = 0, grid = 0;
        int w = 0, h = 0, mw = 0, mh = 0; // grid size (with border) and map size
        int px = 0, py = 0, qx = 0, qy = 0, elev = 0, facing = 0, sprite = 0;
        bool surfing = false;
        bool conn[5] = {false, false, false, false, false}; // by direction 1 S, 2 N, 3 W, 4 E
    };

    Addr A{};
    bool ok_ = false, active_ = false;
    int gx_ = 0, gy_ = 0, W_ = 0, end_x_ = -1, end_y_ = -1;
    uint32_t layout_ = 0;
    int last_x_ = -1, last_y_ = -1, stuck_ = 0, fails_ = 0, settle_ = 0, overshoot_ = 0; bool was_at_end_ = false;
    uint16_t face_ = 0, face_after_ = 0; int face_dir_ = 0, face_dir_after_ = 0, face_frames_ = 0;
    std::vector<int> plan_;

    // ---- "tap again" actions, menus, battles ----
    enum Act { NONE = 0, EXIT, CUT, SMASH, STRENGTH, SURF, WATERFALL, DIVE, SURFACE, TALK, READ, PICKUP };
    enum Mode { WALK, PRESS, HOLD, AHOLD, SETTLE, CURSOR, TOSS };
    struct Pend { int act = 0, dir = 0, n = 0, px = -1, py = -1; uint32_t layout = 0; int cx[3] = {0, 0, 0}, cy[3] = {0, 0, 0}; };
    Fns F{};
    Pend pend_;
    int act_ = 0, act_x_ = -1, act_y_ = -1;           // what the walk is heading for (set by plan)
    Mode mode_ = WALK;
    int mframe_ = 0, press_left_ = 0, mpress_ = 0, munlock_ = 0, wait_ = 0, hold_act_ = 0, hold_max_ = 0;
    uint16_t pre_face_ = 0, hold_ = 0, key_ = 0, first_ = 0;
    bool after_strength_ = false;
    uint32_t strength_layout_ = 0;
    int push_obj_ = -1, push_x_ = 0, push_y_ = 0, settle_n_ = 0;
    // closed-loop cursor: one byte (list/grid with cols) or two u16 (x, y)
    bool cur_xy_ = false, cur_finish_a_ = true, cur_fallback_a_ = false;
    uint32_t cur_a_ = 0, cur_b_ = 0;
    int cur_t_ = 0, cur_ty_ = 0, cur_cols_ = 1, cur_phase_ = 0, cur_frames_ = 0, cur_presses_ = 0, cur_last_ = 0, cur_last_y_ = 0;
    bool cur_bx_ = false, cur_by_ = false; uint16_t cur_key_ = 0; std::string cur_hint_;

    static uint16_t dkey(int d) { return d == DIR_E ? kRight : d == DIR_W ? kLeft : d == DIR_S ? kDown : d == DIR_N ? kUp : 0; }
    static int arrow_dir(int b) { return b == 0x62 ? DIR_E : b == 0x63 ? DIR_W : b == 0x64 ? DIR_N : (b == 0x65 || b == 0x6D) ? DIR_S : 0; }
    bool surfable(int b) const {
        if (b >= 0x50 && b <= 0x53) return true;
        if (A.frlg) return b == 0x10 || b == 0x11 || b == 0x12 || b == 0x13 || b == 0x15 || b == 0x16 || b == 0x1B;
        return (b >= 0x10 && b <= 0x15) || b == 0x19 || b == 0x22 || b == 0x2A || b == 0x6C || b == 0x6D;
    }
    bool diveable(int b) const { return !A.frlg && (b == 0x11 || b == 0x12 || b == 0x14); }
    static const char* verb(int a, bool pushed) {
        switch (a) {
        case EXIT: return "Tap again to leave";
        case CUT: return "Tap again to use Cut";
        case SMASH: return "Tap again to use Rock Smash";
        case STRENGTH: return pushed ? "Tap again to push" : "Tap again to use Strength";
        case SURF: return "Tap again to Surf";
        case WATERFALL: return "Tap again to use Waterfall";
        case DIVE: return "Tap again to Dive";
        case SURFACE: return "Tap again to surface";
        case TALK: return "Tap again to talk";
        case READ: return "Tap again to read";
        case PICKUP: return "Tap again to pick it up";
        }
        return "";
    }
    template <class M> int behav_at(M& m, const Snap& s, int x, int y) const {
        if (x < 0 || y < 0 || x >= s.w || y >= s.h) return 0;
        int id = r16(m, s.grid + (y * s.w + x) * 2) & 0x3FF;
        if (id == 0x3FF) return 0;
        const int prim = A.frlg ? 640 : 512; int k = id < prim ? 0 : 1, j = id < prim ? id : id - prim;
        uint32_t ts = r32(m, s.layout + 16 + k * 4); if (!rom_ptr(ts)) return 0;
        uint32_t at = r32(m, ts + (A.frlg ? 0x14 : 0x10)); if (!rom_ptr(at)) return 0;
        return A.frlg ? (int)(r32(m, at + j * 4) & 0x1FF) : (r16(m, at + j * 2) & 0xFF);
    }
    template <class M> bool warp_at(M& m, int x, int y) const {
        uint32_t ev = r32(m, A.header + 4); if (!rom_ptr(ev)) return false;
        int nw = m.peek8(ev + 1); uint32_t wl = r32(m, ev + 8);
        if (nw >= 64 || !rom_ptr(wl)) return false;
        for (int i = 0; i < nw; i++) if ((int16_t)r16(m, wl + i * 8) + kOff == x && (int16_t)r16(m, wl + i * 8 + 2) + kOff == y) return true;
        return false;
    }
    template <class M> int obj_at(M& m, int x, int y) const {
        int me = m.peek8(A.avatar + 5);
        for (int k = 0; k < 16; k++) {
            if (k == me) continue;
            uint32_t o = A.objs + k * 0x24;
            if ((m.peek8(o) & 1) && (int16_t)r16(m, o + 0x10) == x && (int16_t)r16(m, o + 0x12) == y) return k;
        }
        return -1;
    }
    // a person, item ball, tree, rock or boulder on that cell, or a sign (hidden items are never shown)
    template <class M> int thing_at(M& m, const Snap& s, int x, int y) const {
        (void)s;
        int k = obj_at(m, x, y);
        if (k >= 0) {
            int gfx = m.peek8(A.objs + k * 0x24 + 5);
            int tree = A.frlg ? 95 : 82, rock = A.frlg ? 96 : 86, boulder = A.frlg ? 97 : 87, ball = A.frlg ? 92 : 59;
            return gfx == tree ? CUT : gfx == rock ? SMASH : gfx == boulder ? STRENGTH : gfx == ball ? PICKUP : TALK;
        }
        uint32_t ev = r32(m, A.header + 4); if (!rom_ptr(ev)) return 0;
        int nb = m.peek8(ev + 3); uint32_t bl = r32(m, ev + 0x10);
        if (nb >= 128 || !rom_ptr(bl)) return 0;
        for (int i = 0; i < nb; i++) {
            uint32_t b = bl + i * 12;
            if ((int16_t)r16(m, b) + kOff == x && (int16_t)r16(m, b + 2) + kOff == y && m.peek8(b + 5) < 5) return READ;
        }
        return 0;
    }
    // After a walk (or a tap on the player): if there's something to do right here, remember it and say so.
    template <class M> bool offer(M& m, const Snap& s) {
        pend_ = Pend{};
        int act = act_, tx = act_x_, ty = act_y_, dir = 0;
        if (act) {
            int ddx = tx - s.px, ddy = ty - s.py, md = std::abs(ddx) + std::abs(ddy);
            dir = ddx > 0 ? DIR_E : ddx < 0 ? DIR_W : ddy > 0 ? DIR_S : DIR_N;
            bool counter = md == 2 && (ddx == 0 || ddy == 0) && behav_at(m, s, s.px + ddx / 2, s.py + ddy / 2) == 0x80;
            if (!(md == 1 || counter)) act = 0;
        }
        if (!act) {
            int b = behav_at(m, s, s.px, s.py);
            if (warp_at(m, s.px, s.py)) { act = EXIT; dir = arrow_dir(b); if (!dir) dir = DIR_S; }
            else if (s.surfing && diveable(b)) { act = DIVE; }
            else if (gx_ == s.px && gy_ == s.py && m.peek8(A.header + 0x17) == 5 && !A.frlg) { act = SURFACE; }
            static const int DXs[5] = {0, 0, 0, -1, 1}, DYs[5] = {0, 1, -1, 0, 0};
            tx = s.px + DXs[dir]; ty = s.py + DYs[dir];
        }
        if (!act) return false;
        pend_.act = act; pend_.dir = dir; pend_.layout = s.layout; pend_.px = s.px; pend_.py = s.py;
        auto add = [&](int x, int y) { for (int i = 0; i < pend_.n; i++) if (pend_.cx[i] == x && pend_.cy[i] == y) return; if (pend_.n < 3) { pend_.cx[pend_.n] = x; pend_.cy[pend_.n] = y; pend_.n++; } };
        add(gx_, gy_); add(tx, ty); add(s.px, s.py);
        status = verb(act, strength_layout_ == s.layout);
        return true;
    }
    // end of a walk: people, signs, PCs and item balls straight away (that's what tapping them means);
    // doors and field moves wait for the second tap
    template <class M> void arrived(M& m, const Snap& s) {
        if (offer(m, s) && (pend_.act == TALK || pend_.act == READ || pend_.act == PICKUP)) { status.clear(); run_pending(m, s); }
    }
    template <class M> std::string run_pending(M& m, const Snap& s) {
        Pend p = pend_; pend_ = Pend{};
        active_ = true; status.clear(); mframe_ = 0; press_left_ = 0; mpress_ = 0; munlock_ = 0; wait_ = 0; after_strength_ = false;
        layout_ = s.layout;
        uint16_t dk = dkey(p.dir);
        pre_face_ = (p.dir && p.act != EXIT && s.facing != p.dir) ? dk : 0;
        switch (p.act) {
        case EXIT: mode_ = HOLD; hold_ = dk; hold_act_ = EXIT; hold_max_ = 60; break;
        case STRENGTH: {
            static const int DXs[5] = {0, 0, 0, -1, 1}, DYs[5] = {0, 1, -1, 0, 0};
            push_x_ = s.px + DXs[p.dir]; push_y_ = s.py + DYs[p.dir]; push_obj_ = obj_at(m, push_x_, push_y_);
            mode_ = HOLD; hold_ = dk; hold_act_ = STRENGTH; hold_max_ = 24; pre_face_ = 0; break; }
        case SURFACE: mode_ = AHOLD; first_ = kB; break;
        case TALK: case READ: case PICKUP: mode_ = PRESS; key_ = kA; break;
        default: mode_ = AHOLD; first_ = kA; break;
        }
        return "";
    }
    void begin_cursor(uint32_t a, int cols, int t, bool finish_a, bool fallback_a) {
        active_ = true; status.clear(); mode_ = CURSOR; pre_face_ = 0; mframe_ = 0;
        cur_xy_ = false; cur_a_ = a; cur_cols_ = cols < 1 ? 1 : cols; cur_t_ = t; cur_finish_a_ = finish_a; cur_fallback_a_ = fallback_a;
        cur_phase_ = 0; cur_frames_ = 0; cur_presses_ = 0; cur_hint_.clear(); cur_bx_ = cur_by_ = false; cur_sum_ = false;
    }
    void press_now(uint16_t k) { active_ = true; status.clear(); mode_ = PRESS; key_ = k; mframe_ = 0; pre_face_ = 0; }
    template <class M> uint16_t macro_keys(M& m) {
        mframe_++;
        if (pre_face_) { if (mframe_ <= 2) return pre_face_; if (mframe_ <= 8) return 0; pre_face_ = 0; mframe_ = 1; }
        switch (mode_) {
        case PRESS:
            if (mframe_ <= 3) return key_;
            active_ = false; return 0;
        case HOLD: {
            Snap s; bool ok = snap(m, s);
            if (hold_act_ == EXIT) {
                if (!ok || s.layout != layout_) { active_ = false; status.clear(); return 0; }
                if (mframe_ > hold_max_) { cancel("Can't leave this way"); return 0; }
                return hold_;
            }
            if (push_obj_ >= 0) {
                uint32_t o = A.objs + push_obj_ * 0x24;
                if ((int16_t)r16(m, o + 0x10) != push_x_ || (int16_t)r16(m, o + 0x12) != push_y_) {
                    strength_layout_ = layout_; push_x_ = (int16_t)r16(m, o + 0x10); push_y_ = (int16_t)r16(m, o + 0x12);
                    mode_ = SETTLE; mframe_ = 0; settle_n_ = 0; return 0;
                }
            }
            if (mframe_ > hold_max_) { mode_ = AHOLD; first_ = kA; mframe_ = 0; mpress_ = 0; after_strength_ = true; return 0; }
            return hold_;
        }
        case SETTLE: { // wait for the boulder push to finish, then offer the next push
            Snap s;
            if (snap(m, s) && free_to_walk(m) && s.px == s.qx && s.py == s.qy) { if (++settle_n_ > 6) {
                active_ = false; act_ = STRENGTH; act_x_ = push_x_; act_y_ = push_y_; gx_ = push_x_; gy_ = push_y_;
                if (!offer(m, s)) status.clear();
                return 0; } }
            else settle_n_ = 0;
            if (mframe_ > 120) { active_ = false; status.clear(); }
            return 0;
        }
        case AHOLD: {
            if (press_left_ > 0) { press_left_--; return key_; }
            if (mpress_ == 0) { mpress_ = 1; key_ = first_; press_left_ = 2; wait_ = 0; munlock_ = 0; return key_; }
            wait_++;
            if (!m.peek8(A.lock)) {
                if (++munlock_ > 24) {
                    active_ = false; status.clear();
                    if (after_strength_) { // Strength is on now: offer the push
                        strength_layout_ = layout_; Snap s;
                        if (snap(m, s) && push_obj_ >= 0) { act_ = STRENGTH; act_x_ = push_x_; act_y_ = push_y_; gx_ = push_x_; gy_ = push_y_; offer(m, s); }
                    }
                }
                return 0;
            }
            munlock_ = 0;
            // text and the Yes/No (YES is the default) both take A
            if (wait_ >= 30 && mpress_ < 8) { mpress_++; key_ = kA; press_left_ = 2; wait_ = 0; return key_; }
            if (mframe_ > 900) { active_ = false; status.clear(); }
            return 0;
        }
        case CURSOR: return cursor_keys(m);
        case TOSS: return toss_keys(m);
        default: active_ = false; return 0;
        }
    }
    template <class M> uint16_t cursor_keys(M& m) {
        int v = cur_xy_ ? r16(m, cur_a_) : cur_sum_ ? r16(m, cur_a_) + r16(m, cur_a_ + cur_sum_off_) : (int8_t)m.peek8(cur_a_), vy = cur_xy_ ? r16(m, cur_b_) : 0;
        if (cur_phase_ == 1) { // pressing
            if (++cur_frames_ <= 2) return cur_key_;
            cur_phase_ = 2; cur_frames_ = 0; return 0;
        }
        if (cur_phase_ == 2) { // waiting for the cursor to move
            ++cur_frames_;
            bool moved = v != cur_last_ || vy != cur_last_y_;
            if (!moved && cur_frames_ < 18) return 0;
            if (moved && cur_frames_ < 3) return 0;
            if (!moved) {
                if (cur_xy_) { if (cur_key_ == kLeft || cur_key_ == kRight) cur_bx_ = true; else cur_by_ = true; }
                else if (cur_fallback_a_) { press_now(kA); return 0; }
                else { cancel("That option isn't there"); return 0; }
            }
            cur_phase_ = 0;
            return 0;
        }
        // decide
        bool there;
        uint16_t k = 0;
        if (cur_xy_) {
            bool okx = v == cur_t_ || cur_bx_, oky = vy == cur_ty_ || cur_by_;
            there = okx && oky;
            if (!oky) k = cur_ty_ > vy ? kDown : kUp; else if (!okx) k = cur_t_ > v ? kRight : kLeft;
        } else {
            int cc = v % cur_cols_, cr = v / cur_cols_, tc = cur_t_ % cur_cols_, tr = cur_t_ / cur_cols_;
            there = v == cur_t_;
            if (cr != tr) k = tr > cr ? kDown : kUp; else k = tc > cc ? kRight : kLeft;
        }
        if (there) {
            if (cur_finish_a_) { press_now(kA); return 0; }
            active_ = false; status = cur_hint_; return 0;
        }
        if (++cur_presses_ > 24) { cancel("Couldn't reach that option"); return 0; }
        cur_key_ = k; cur_phase_ = 1; cur_frames_ = 1; cur_last_ = v; cur_last_y_ = vy;
        return k;
    }
    // Battle: the action menu (FIGHT BAG / POKéMON RUN) and the move menu, else A for the text.
    template <class M> std::string battle_tap(M& m, int sx, int sy) {
        if (active_) cancel("");
        for (int b = 0; b < 4; b += 2) {
            uint32_t f = r32(m, A.ctrl + b * 4) & ~1u;
            if (F.act && f == F.act) {
                if (sx < 128 || sy < 112) return "Tap FIGHT, BAG, POKéMON or RUN";
                begin_cursor(A.actcur + b, 2, (sy < 136 ? 0 : 2) + (sx < 184 ? 0 : 1), true, false); return "";
            }
            if (F.mov && f == F.mov) {
                if (sx >= 160 || sy < 112) return "Tap a move";
                begin_cursor(A.movcur + b, 2, (sy < 136 ? 0 : 2) + (sx < 84 ? 0 : 1), true, false); return "";
            }
        }
        if (sx >= 200 && sy >= 64 && sy < 112) return "Use A and B here"; // a Yes/No box
        press_now(kA); return "";
    }
    // Field: start menu, Yes/No and the other script menus (menu.c sMenu), else A for the text.
    template <class M> std::string field_menu_tap(M& m, int sx, int sy) {
        if (active_) cancel("");
        if (A.smenu) {
            int wid = m.peek8(A.smenu + 5);
            if (wid < 32) {
                uint32_t w = A.windows + wid * 12;
                if (m.peek8(w) != 0xFF && r32(m, w + 8)) {
                    int L = m.peek8(w + 1) * 8, T = m.peek8(w + 2) * 8, Wd = m.peek8(w + 3) * 8, H = m.peek8(w + 4) * 8;
                    int left = m.peek8(A.smenu), top = m.peek8(A.smenu + 1);
                    int mn = (int8_t)m.peek8(A.smenu + 3), mx = (int8_t)m.peek8(A.smenu + 4), cur = (int8_t)m.peek8(A.smenu + 2);
                    int ow = m.peek8(A.smenu + 7), oh = m.peek8(A.smenu + 8), cols = m.peek8(A.smenu + 9);
                    if (cols < 1) cols = 1; if (oh < 8) oh = 16;
                    if (Wd > 0 && H > 0 && mx >= mn && cur >= mn && cur <= mx) {
                        if (sx >= L - 8 && sx < L + Wd + 8 && sy >= T - 8 && sy < T + H + 8) {
                            int row = (sy - T - top) / oh; if (sy - T - top < 0) row = 0;
                            int col = cols > 1 && ow ? (sx - L - left) / ow : 0; col = std::max(0, std::min(cols - 1, col));
                            int t = std::max(mn, std::min(mx, row * cols + col));
                            begin_cursor(A.smenu + 2, cols, t, true, true); return "";
                        }
                        return "Tap an option in the menu";
                    }
                }
            }
        }
        press_now(kA); return "";
    }
    // ---- bag and party screens, per game and revision (pret pokeemerald / pokefirered symbols).
    // Ruby/Sapphire have their own older bag code: not mapped yet, there the buttons work as usual.
    struct Pocket { uint16_t off; uint8_t cap; int8_t toss; };   // SaveBlock1 offset, slots, TOSS row in its menu (-1 = can't)
    struct Ui {
        char code[5]; int rev;
        uint32_t cb2_bag, cb2_party, tasks, t_list, t_ctx1, t_ctx2, t_toss_qty, t_yesno, t_remove, t_choose_mon;
        uint32_t bagpos, partymenu, party_count, sb1ptr, items;
        // bag state layout: pocket byte, list row array, list scroll array (index = row + scroll)
        uint8_t o_pocket, o_row, o_scroll, npockets;
        // the item list on screen: left edge, first row's top, rows shown (16 px each); pocket name box (w, h)
        uint8_t list_x, list_y, list_rows, name_w, name_h;
        Pocket pockets[5];
    };
    static constexpr Pocket kPkE[5] = {{0x560, 30, 2}, {0x650, 16, 2}, {0x690, 64, -1}, {0x790, 46, 4}, {0x5D8, 30, -1}};
    static constexpr Pocket kPkF[5] = {{0x310, 42, 2}, {0x3B8, 30, -1}, {0x430, 13, 1}, {0, 0, -1}, {0, 0, -1}};
#define KUI_E {"BPEE", 0, 0x081AAD5C, 0x081B01B0, 0x03005E00, 0x081ABD28, 0x081ACC04, 0x081ACC78, 0x081AD044, 0x08121FDC, 0x081AD150, 0x081B1370, \
               0x0203CE58, 0x0203CEC8, 0x020244E9, 0x03005D8C, 0x085839A0, 5, 8, 0x12, 5, 104, 16, 8, 104, 48, \
               {kPkE[0], kPkE[1], kPkE[2], kPkE[3], kPkE[4]}}
    // FireRed/LeafGreen: CB2_BagMenuRun, CB2_UpdatePartyMenu, gTasks, Task_BagMenu_HandleInput, Task_FieldItemContextMenuHandleInput (x2),
    // Task_SelectQuantityToToss, Task_CallYesOrNoCallback, Task_WaitAB_RedrawAndReturnToBag, Task_HandleChooseMonInput,
    // gBagMenuState, gPartyMenu, gPlayerPartyCount, gSaveBlock1Ptr, gItems
#define KUI_F(c, r, bag, party, list, ctx, qty, yn, rem, mon, items) {c, r, bag, party, 0x03005090, list, ctx, ctx, qty, yn, rem, mon, \
               0x0203ACFC, 0x0203B0A0, 0x02024029, 0x03005008, items, 6, 8, 0xE, 3, 88, 8, 6, 88, 32, \
               {kPkF[0], kPkF[1], kPkF[2], kPkF[3], kPkF[4]}}
    static constexpr Ui kUi[5] = {
        KUI_E,
        KUI_F("BPRE", 0, 0x08107EE0, 0x0811EBA0, 0x08108F0C, 0x08109BE4, 0x08109DEC, 0x080BF560, 0x08109F44, 0x0811FB28, 0x083DB028),
        KUI_F("BPRE", 1, 0x08107F58, 0x0811EC18, 0x08108F84, 0x08109C5C, 0x08109E64, 0x080BF574, 0x08109FBC, 0x0811FBA0, 0x083DB098),
        KUI_F("BPGE", 0, 0x08107EB8, 0x0811EB78, 0x08108EE4, 0x08109BBC, 0x08109DC4, 0x080BF534, 0x08109F1C, 0x0811FB00, 0x083DAE64),
        KUI_F("BPGE", 1, 0x08107F30, 0x0811EBF0, 0x08108F5C, 0x08109C34, 0x08109E3C, 0x080BF548, 0x08109F94, 0x0811FB78, 0x083DAED4),
    };
#undef KUI_E
#undef KUI_F
    const Ui* U = nullptr;
    template <class M> bool task_on(M& m, uint32_t fn) const {
        if (!U) return false;
        for (int i = 0; i < 16; i++) { uint32_t t = U->tasks + i * 0x28; if (m.peek8(t + 4) && (r32(m, t) & ~1u) == fn) return true; }
        return false;
    }
    // the bag list: 16 px rows; returns the list index under the tap (or -1)
    template <class M> int bag_row(M& m, int sx, int sy, int& pocket) const {
        pocket = m.peek8(U->bagpos + U->o_pocket);
        if (pocket >= U->npockets || sx < U->list_x || sy < U->list_y || sy >= U->list_y + 16 * U->list_rows) return -1;
        int scroll = r16(m, U->bagpos + U->o_scroll + pocket * 2);
        return scroll + (sy - U->list_y) / 16;
    }
    template <class M> int bag_index(M& m, int pocket) const {
        return r16(m, U->bagpos + U->o_row + pocket * 2) + r16(m, U->bagpos + U->o_scroll + pocket * 2);
    }
    template <class M> bool toss_target(M& m, int sx, int sy, int& idx, int& pocket) {
        if (!U || (r32(m, A.main + 4) & ~1u) != U->cb2_bag || !task_on(m, U->t_list)) return false;
        if (m.peek8(U->bagpos + 4) != 0) return false;                  // only the bag from the field
        idx = bag_row(m, sx, sy, pocket);
        if (idx < 0 || U->pockets[pocket].toss < 0) return false;       // TMs and key items can't be tossed
        uint32_t sb = r32(m, U->sb1ptr); if (sb < 0x02000000 || sb >= 0x02040000) return false;
        return idx < U->pockets[pocket].cap && r16(m, sb + U->pockets[pocket].off + idx * 4) != 0;
    }
    template <class M> static std::string gen3_text(M& m, uint32_t a, int n) {
        std::string o;
        for (int i = 0; i < n; i++) {
            int c = m.peek8(a + i);
            if (c == 0xFF) break;
            if (c >= 0xBB && c <= 0xD4) o += char('A' + c - 0xBB); else if (c >= 0xD5 && c <= 0xEE) o += char('a' + c - 0xD5);
            else if (c >= 0xA1 && c <= 0xAA) o += char('0' + c - 0xA1); else if (c == 0) o += ' '; else if (c == 0x1B) o += "\xC3\xA9";
            else if (c == 0xAD) o += '.'; else if (c == 0xAE) o += '-'; else if (c == 0xB4) o += '\'';
        }
        return o;
    }
    template <class M> std::string bag_tap(M& m, int sx, int sy) {
        if (active_) cancel("");
        if (task_on(m, U->t_list)) {
            int pocket, idx = bag_row(m, sx, sy, pocket);
            if (sx < U->name_w && sy < U->name_h) { press_now(sx < U->name_w / 2 ? kLeft : kRight); return ""; } // the pocket name: previous / next pocket
            if (idx < 0) return "Tap an item";
            begin_cursor(U->bagpos + U->o_row + pocket * 2, 1, idx, true, false); cur_sum_ = true; cur_sum_off_ = U->o_scroll - U->o_row; return "";
        }
        return field_menu_tap(m, sx, sy); // USE / GIVE / TOSS, Yes/No; text: A
    }
    template <class M> std::string party_tap(M& m, int sx, int sy) {
        if (active_) cancel("");
        if (task_on(m, U->t_choose_mon)) {
            int n = m.peek8(U->party_count), slot = -1;
            if (sx < 92) { if (sy >= 16 && sy < 96) slot = 0; }
            else if (sy >= 8 && sy < 128) slot = 1 + (sy - 8) / 24;
            if (sy >= 136 && sx >= 160) slot = 7; // Cancel
            if (slot < 0 || (slot < 7 && slot >= n)) return "Tap a Pokémon";
            begin_cursor(U->partymenu + 9, 1, slot, true, false); return "";
        }
        return field_menu_tap(m, sx, sy); // the Pokémon's menu (SUMMARY, ITEM...), Yes/No; text: A
    }
    // toss, all of it: list cursor to the item, A; TOSS in the little menu, A; how many: Down (= all), A; YES; close the message
    template <class M> uint16_t toss_keys(M& m) {
        if (t_hold_ > 0) { t_hold_--; return t_key_; }
        if (t_wait_ > 0) { t_wait_--; return 0; }
        auto press = [&](uint16_t k, int wait) { t_key_ = k; t_hold_ = 2; t_wait_ = wait; return k; };
        auto fail = [&](const char* why) { cancel(why); return (uint16_t)0; };
        if (++t_calm_ > 600) return fail("Couldn't toss it");
        switch (t_ph_) {
        case 0: { // list cursor
            if (!task_on(m, U->t_list)) return fail("Couldn't toss it");
            int pocket = m.peek8(U->bagpos + U->o_pocket), v = bag_index(m, pocket);
            if (v == t_target_) { t_ph_ = 1; t_calm_ = 0; return press(kA, 6); }
            if (++t_presses_ > 60) return fail("Couldn't reach that item");
            return press(t_target_ > v ? kDown : kUp, 8);
        }
        case 1: { // the little menu: ▶ to TOSS (Emerald 2 columns, FireRed/LeafGreen 1)
            if (!task_on(m, U->t_ctx1) && !task_on(m, U->t_ctx2)) { if (t_calm_ > 90) return fail("Couldn't open the item menu"); return 0; }
            int cur = (int8_t)m.peek8(A.smenu + 2), cols = m.peek8(A.smenu + 9);
            if (cols < 1 || cols > 2) cols = 1;
            if (cur == t_pos_) { t_ph_ = 2; t_calm_ = 0; return press(kA, 6); }
            if (++t_presses_ > 80) return fail("Couldn't pick TOSS");
            if (cur / cols != t_pos_ / cols) return press(t_pos_ > cur ? kDown : kUp, 8);
            return press(t_pos_ % cols > cur % cols ? kRight : kLeft, 8);
        }
        case 2: // how many (only if more than one), then the Yes/No
            if (task_on(m, U->t_toss_qty)) { t_ph_ = 3; return press(kDown, 10); }
            if (task_on(m, U->t_yesno)) { t_ph_ = 4; return 0; }
            if (t_calm_ > 120) return fail("Couldn't toss it");
            return 0;
        case 3: t_ph_ = 4; t_calm_ = 0; return press(kA, 10);
        case 4: // YES is already picked
            if (!task_on(m, U->t_yesno)) { if (t_calm_ > 120) return fail("Couldn't toss it"); return 0; }
            t_ph_ = 5; t_calm_ = 0; return press(kA, 10);
        case 5: // "Threw away ...": A once it's shown, back in the list = done
            if (task_on(m, U->t_list) && t_calm_ > 10) { active_ = false; status.clear(); return 0; }
            if (task_on(m, U->t_remove) && t_calm_ > 30 && t_calm_ % 30 == 1) return press(kA, 10);
            return 0;
        }
        return fail("");
    }
    int t_ph_ = 0, t_target_ = 0, t_pos_ = 0, t_wait_ = 0, t_hold_ = 0, t_presses_ = 0, t_calm_ = 0; uint16_t t_key_ = 0;
    bool cur_sum_ = false; int cur_sum_off_ = 10;

    // Fly map (Emerald): first tap moves the cursor there, a tap on the cursor's square flies.
    template <class M> std::string fly_tap(M& m, int sx, int sy) {
        if (active_) cancel("");
        uint32_t rm = r32(m, A.regmap);
        if (rm < 0x02000000 || rm >= 0x02040000) { press_now(kA); return ""; }
        int tx = sx / 8, ty = sy / 8, cx = r16(m, rm + 0x54), cy = r16(m, rm + 0x56);
        if (std::abs(tx - cx) <= 0 && std::abs(ty - cy) <= 0) { press_now(kA); return ""; }
        begin_cursor(rm + 0x54, 1, tx, false, false);
        cur_xy_ = true; cur_b_ = rm + 0x56; cur_ty_ = ty; cur_hint_ = "Tap again to fly here";
        return "";
    }

    static int floordiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
    template <class M> static uint16_t r16(M& m, uint32_t a) { return m.peek8(a) | m.peek8(a + 1) << 8; }
    template <class M> static uint32_t r32(M& m, uint32_t a) { return r16(m, a) | (uint32_t)r16(m, a + 2) << 16; }
    static bool rom_ptr(uint32_t p) { return p >= 0x08000000 && p < 0x0A000000; }

    template <class M> bool free_to_walk(M& m) const {
        if (m.peek8(A.lock)) return false;                       // a script, text box or menu has the controls
        if ((m.peek8(A.main + A.in_battle_off) >> 1) & 1) return false; // gMain.inBattle
        return true;
    }

    template <class M> bool snap(M& m, Snap& s) const {
        s.layout = r32(m, A.header);
        s.w = (int)r32(m, A.vmap); s.h = (int)r32(m, A.vmap + 4); s.grid = r32(m, A.vmap + 8);
        if (!rom_ptr(s.layout) || s.w <= 15 || s.h <= 14 || s.w > 400 || s.h > 400 || s.w * s.h > 0x2800) return false;
        if (s.grid < 0x02000000 || s.grid >= 0x02040000) return false;
        s.mw = (int)r32(m, s.layout); s.mh = (int)r32(m, s.layout + 4);
        if (s.mw + 15 != s.w || s.mh + 14 != s.h) return false;
        int id = m.peek8(A.avatar + 5);
        if (id >= 16) return false;
        uint32_t o = A.objs + id * 0x24;
        if (!(m.peek8(o) & 1)) return false;
        s.px = (int16_t)r16(m, o + 0x10); s.py = (int16_t)r16(m, o + 0x12);
        s.qx = (int16_t)r16(m, o + 0x14); s.qy = (int16_t)r16(m, o + 0x16);
        s.elev = m.peek8(o + 0x0B) & 15;
        s.facing = m.peek8(o + 0x18) & 15;
        s.sprite = m.peek8(o + 4);
        s.surfing = (m.peek8(A.avatar) & 8) != 0; // PLAYER_AVATAR_FLAG_SURFING
        uint32_t cs = r32(m, A.header + 0x0C);
        if (rom_ptr(cs)) {
            int n = (int)r32(m, cs); uint32_t list = r32(m, cs + 4);
            if (n > 0 && n < 16 && rom_ptr(list)) for (int i = 0; i < n; i++) { int d = m.peek8(list + i * 12); if (d >= 1 && d <= 4) s.conn[d] = true; }
        }
        return s.px >= 0 && s.py >= 0 && s.px < s.w && s.py < s.h;
    }

    // where the player is drawn, in map pixels (top-left of a 16 px cell); exact mid-step too
    template <class M> void drawn_world(M& m, const Snap& s, int& x, int& y) const {
        int fx = (-(int)r16(m, A.camx)) & 15, fy = (-(int)r16(m, A.camy)) & 15;
        int bx = fx && s.qx != s.px ? std::min(s.qx, s.px) : s.px, by = fy && s.qy != s.py ? std::min(s.qy, s.py) : s.py;
        x = bx * 16 + (bx == s.px && s.qx == s.px ? 0 : fx); y = by * 16 + (by == s.py && s.qy == s.py ? 0 : fy);
    }
    // top-left pixel of the player's cell on screen: from the player's sprite in OAM when it looks sane
    // (exact even mid-step), else the camera's fixed spot: column 7, row 4.5 (feet at y 88; checked on a
    // real Emerald: player cell x 112..127, y 72..87).
    template <class M> void player_screen(M& m, const Snap& s, int& x, int& y) const {
        x = 7 * 16; y = 72;
        if (s.sprite >= 64) return;
        uint32_t sp = A.sprites + s.sprite * 0x44;
        uint16_t a0 = r16(m, sp), a1 = r16(m, sp + 2);
        static const int dims[3][4][2] = {{{8, 8}, {16, 16}, {32, 32}, {64, 64}}, {{16, 8}, {32, 8}, {32, 16}, {64, 32}}, {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
        int shape = a0 >> 14, size = a1 >> 14;
        if (shape > 2 || (a0 & 0x0300) == 0x0200) return; // bad shape or hidden
        int w = dims[shape][size][0], h = dims[shape][size][1];
        int oy = a0 & 0xFF, ox = a1 & 0x1FF;
        if (oy >= 160) oy -= 256; if (ox >= 240) ox -= 512;
        int cx = ox + w / 2 - 8, cy = oy + h - 16;
        if (std::abs(cx - x) <= 24 && std::abs(cy - y) <= 24) { x = cx; y = cy; }
    }

    // BFS over (cell, elevation, surfing). Fills plan_ with cells from the player to the end cell.
    template <class M> bool plan(M& m, const Snap& s) {
        W_ = s.w;
        int n = s.w * s.h;
        std::vector<uint16_t> g(n);
        for (int i = 0; i < n; i++) g[i] = r16(m, s.grid + i * 2);
        // tile behaviours from the tilesets in ROM
        uint32_t ts[2] = {r32(m, s.layout + 16), r32(m, s.layout + 20)};
        uint32_t attr[2] = {0, 0};
        for (int k = 0; k < 2; k++) if (rom_ptr(ts[k])) { uint32_t a = r32(m, ts[k] + (A.frlg ? 0x14 : 0x10)); if (rom_ptr(a)) attr[k] = a; }
        const int prim = A.frlg ? 640 : 512;
        auto behav = [&](int i) -> int {
            int id = g[i] & 0x3FF; int k = id < prim ? 0 : 1; int j = id < prim ? id : id - prim;
            if (!attr[k] || id == 0x3FF) return 0;
            return A.frlg ? (int)(r32(m, attr[k] + j * 4) & 0x1FF) : (r16(m, attr[k] + j * 2) & 0xFF);
        };
        std::vector<int16_t> bh(n, -1);
        auto B = [&](int i) { if (bh[i] < 0) bh[i] = (int16_t)behav(i); return (int)bh[i]; };
        // NPCs and other objects (both the cell they're on and the one they're leaving)
        std::vector<uint8_t> occ(n, 0), warp(n, 0);
        int me = m.peek8(A.avatar + 5);
        for (int k = 0; k < 16; k++) {
            if (k == me) continue;
            uint32_t o = A.objs + k * 0x24;
            if (!(m.peek8(o) & 1)) continue;
            for (int c = 0; c < 2; c++) { int x = (int16_t)r16(m, o + 0x10 + c * 4), y = (int16_t)r16(m, o + 0x12 + c * 4); if (x >= 0 && y >= 0 && x < s.w && y < s.h) occ[y * s.w + x] = 1; }
        }
        uint32_t ev = r32(m, A.header + 4);
        if (rom_ptr(ev)) {
            int nw = m.peek8(ev + 1); uint32_t wl = r32(m, ev + 8);
            if (nw < 64 && rom_ptr(wl)) for (int i = 0; i < nw; i++) { int x = (int16_t)r16(m, wl + i * 8) + kOff, y = (int16_t)r16(m, wl + i * 8 + 2) + kOff; if (x >= 0 && y >= 0 && x < s.w && y < s.h) warp[y * s.w + x] = 1; }
        }
        int goal = gy_ * s.w + gx_;
        bool goal_in = gx_ >= 0 && gy_ >= 0 && gx_ < s.w && gy_ < s.h;
        if (!goal_in) { status = "That's off the map"; return false; }
        auto inside = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= s.w || y >= s.h) return false;
            bool ox = x < kOff || x >= kOff + s.mw, oy = y < kOff || y >= kOff + s.mh;
            if (ox && oy) return false;
            if (ox) return s.conn[x < kOff ? DIR_W : DIR_E];
            if (oy) return s.conn[y < kOff ? DIR_N : DIR_S];
            return true;
        };
        auto blocked_leaving = [&](int b, int d) { // one-way walls (IsXBlocked on the tile we stand on)
            bool rs_e = !A.frlg;
            switch (d) {
            case DIR_E: return b == 0x30 || b == 0x34 || b == 0x36 || (rs_e && b == 0xC1);
            case DIR_W: return b == 0x31 || b == 0x35 || b == 0x37 || (rs_e && b == 0xC1);
            case DIR_N: return b == 0x32 || b == 0x34 || b == 0x35 || (rs_e && b == 0xC0);
            default:    return b == 0x33 || b == 0x36 || b == 0x37 || (rs_e && b == 0xC0);
            }
        };
        static const int DXs[5] = {0, 0, 0, -1, 1}, DYs[5] = {0, 1, -1, 0, 0}, OPP[5] = {0, 2, 1, 4, 3};
        static const int JUMP[5] = {0, 0x3B, 0x3A, 0x39, 0x38};
        auto elev_ok = [](int e, int te) { return e == 0 || te == 0 || te == 15 || te == e; };
        // state = cell * 32 + elev * 2 + surf
        auto st = [&](int c, int e, int sf) { return c * 32 + e * 2 + sf; };
        std::vector<int> prev(n * 32, -2);
        std::deque<int> q;
        int start = s.py * s.w + s.px;
        int s0 = st(start, s.elev, s.surfing ? 1 : 0);
        prev[s0] = -1; q.push_back(s0);
        // what was tapped: water to Surf on, a waterfall to climb (only while surfing)
        bool want_surf = !s.surfing && surfable(B(goal)) && B(goal) != 0x13;
        bool want_fall = s.surfing && B(goal) == 0x13;
        // Search everything reachable, then go to the tapped tile, or if it can't be stood on (a person,
        // a sign, a roof, a cliff top) to the reachable tile closest to it (fewest steps on a tie).
        std::vector<int> dist(n * 32, -1); dist[s0] = 0;
        int found = -1, best_d = 1 << 30, best_steps = 1 << 30;
        while (!q.empty()) {
            int u = q.front(); q.pop_front();
            int c = u / 32, e = (u / 2) & 15, sf = u & 1;
            bool stop_here = c != start && c != goal && warp[c]; // an exit mat: may end here, never walk on
            {   int md = std::abs(c % s.w - gx_) + std::abs(c / s.w - gy_);
                if (md < best_d || (md == best_d && dist[u] < best_steps)) { best_d = md; best_steps = dist[u]; found = u; } }
            int cx = c % s.w, cy = c / s.w;
            if (stop_here) continue;
            for (int d = 1; d <= 4; d++) {
                int nx = cx + DXs[d], ny = cy + DYs[d];
                if (!inside(nx, ny)) continue;
                int ni = ny * s.w + nx;
                if (blocked_leaving(B(c), d) || blocked_leaving(B(ni), OPP[d])) continue;
                int land = -1, le = e, lsf = sf;
                if (!sf && B(ni) == JUMP[d]) { // ledge: hop over it
                    int jx = nx + DXs[d], jy = ny + DYs[d];
                    if (inside(jx, jy)) { int ji = jy * s.w + jx; if (!(g[ji] & 0x0C00) && !occ[ji]) { land = ji; int te = g[ji] >> 12; if (te != 15) le = te; } }
                } else {
                    if ((g[ni] & 0x0C00) || occ[ni] || (g[ni] & 0x3FF) == 0x3FF) continue;
                    if (warp[ni] && ni != goal && !arrow_dir(B(ni))) continue; // never through doors/stairs on the way
                    if (sf && B(ni) == 0x13) continue;      // can't surf up a waterfall
                    int te = g[ni] >> 12;
                    if (!elev_ok(e, te)) {
                        if (sf && te != 1 && te != 0) { lsf = 0; } // step off the water onto land
                        else continue;
                    }
                    land = ni; if (te != 15) le = te;
                }
                if (land < 0) continue;
                int v = st(land, le, lsf);
                if (prev[v] != -2) continue;
                prev[v] = u; dist[v] = dist[u] + 1; q.push_back(v);
            }
        }
        if (found < 0) { status = "Can't get there from here"; return false; }
        act_ = 0; act_x_ = act_y_ = -1; int act_face = 0;
        if (want_surf || want_fall) {
            // the reachable spot next to the water (or below the waterfall) closest to the tap
            int best = -1, bs = 1 << 30, bd = 0;
            for (int u = 0; u < n * 32; u++) {
                if (dist[u] < 0 || (u & 1) != (want_fall ? 1 : 0)) continue;
                int c = u / 32, cx = c % s.w, cy = c / s.w;
                if (warp[c] && c != start) continue;
                for (int d = 1; d <= 4; d++) {
                    if (want_fall && d != DIR_N) continue;
                    int wx2 = cx + DXs[d], wy2 = cy + DYs[d];
                    if (wx2 < 0 || wy2 < 0 || wx2 >= s.w || wy2 >= s.h) continue;
                    int wi = wy2 * s.w + wx2, b = B(wi);
                    if (want_fall ? b != 0x13 : (!surfable(b) || b == 0x13 || (g[wi] & 0x0C00) || occ[wi])) continue;
                    int sc = (std::abs(wx2 - gx_) + std::abs(wy2 - gy_)) * 4096 + dist[u];
                    if (sc < bs) { bs = sc; best = u; bd = d; act_x_ = wx2; act_y_ = wy2; }
                }
            }
            if (best >= 0) { found = best; act_ = want_fall ? WATERFALL : SURF; act_face = bd; }
        }
        if (!act_) {
            // everything else: the shared tap engine decides; this game only says what is where
            auto best_state = [&](int c) { int bu = -1; for (int k = 0; k < 32; k++) { int u = c * 32 + k; if (dist[u] >= 0 && (bu < 0 || dist[u] < dist[bu])) bu = u; } return bu; };
            uint32_t ev = r32(m, A.header + 4);
            int nbg = 0; uint32_t bgl = 0;
            if (rom_ptr(ev)) { nbg = m.peek8(ev + 3); bgl = r32(m, ev + 0x10); if (nbg >= 128 || !rom_ptr(bgl)) nbg = 0; }
            interact::Map IM; IM.w = s.w; IM.h = s.h;
            IM.dist = [&](int x, int y) { int u = best_state(y * s.w + x); return u < 0 ? -1 : dist[u]; };
            IM.solid = [&](int x, int y) {
                int i = y * s.w + x;
                if ((g[i] & 0x0C00) || occ[i] || (g[i] & 0x3FF) == 0x3FF) return true;
                return !s.surfing && surfable(B(i));
            };
            IM.counter = [&](int x, int y) { return B(y * s.w + x) == 0x80; };
            IM.what = [&](int x, int y) {
                using K = interact::Kind;
                int k = obj_at(m, x, y);
                if (k >= 0) {
                    int gfx = m.peek8(A.objs + k * 0x24 + 5);
                    int tree = A.frlg ? 95 : 82, rock = A.frlg ? 96 : 86, boulder = A.frlg ? 97 : 87, ball = A.frlg ? 92 : 59;
                    return gfx == tree ? K::Cut : gfx == rock ? K::Smash : gfx == boulder ? K::Strength : gfx == ball ? K::Item : K::Person;
                }
                for (int i = 0; i < nbg; i++) {     // signs, hidden items, secret bases (the map's background events)
                    uint32_t b = bgl + i * 12;
                    if ((int16_t)r16(m, b) + kOff != x || (int16_t)r16(m, b + 2) + kOff != y) continue;
                    int kind = m.peek8(b + 5);
                    return kind < 5 ? K::Sign : kind == 7 ? K::Hidden : K::Object;
                }
                int i = y * s.w + x;
                if (!s.surfing && surfable(B(i)) && B(i) != 0x13) return K::Surf;
                if (warp[i]) return arrow_dir(B(i)) ? K::Exit : K::Warp;
                return K::None;
            };
            IM.face_ok = [&](int x, int y, int dx, int dy) {   // a sign that only reads facing one way (gym statues: from below)
                for (int i = 0; i < nbg; i++) {
                    uint32_t b = bgl + i * 12;
                    if ((int16_t)r16(m, b) + kOff != x || (int16_t)r16(m, b + 2) + kOff != y) continue;
                    int kind = m.peek8(b + 5);
                    if (kind == 1) return dy < 0; if (kind == 2) return dy > 0; if (kind == 3) return dx > 0; if (kind == 4) return dx < 0;
                }
                return true;
            };
            interact::Plan P = interact::resolve(IM, gx_, gy_);
#ifdef KTAPDBG
            fprintf(stderr, "tap %d,%d me %d,%d -> ok %d stand %d,%d target %d,%d face %d,%d kind %d use %d (what at tap %d)\n", gx_, gy_, s.px, s.py, P.ok, P.sx, P.sy, P.tx, P.ty, P.dx, P.dy, (int)P.kind, (int)P.use, (int)IM.what(gx_, gy_));
#endif
            if (!P.ok) { status = "Can't get there from here"; return false; }
            int u = best_state(P.sy * s.w + P.sx);
            if (u >= 0) found = u;
            if (P.use != interact::Use::Walk && interact::faced(P.kind)) {
                using K = interact::Kind;
                switch (P.kind) {
                case K::Cut: act_ = CUT; break; case K::Smash: act_ = SMASH; break; case K::Strength: act_ = STRENGTH; break;
                case K::Surf: act_ = SURF; break; case K::Item: case K::Hidden: act_ = PICKUP; break; case K::Sign: act_ = READ; break;
                default: act_ = TALK; break;
                }
                act_x_ = P.tx; act_y_ = P.ty;
                act_face = P.dx > 0 ? DIR_E : P.dx < 0 ? DIR_W : P.dy > 0 ? DIR_S : DIR_N;
            }
        }
        plan_.clear();
        for (int u = found; u != -1; u = prev[u]) plan_.push_back(u / 32);
        std::reverse(plan_.begin(), plan_.end());
        end_x_ = plan_.back() % s.w; end_y_ = plan_.back() / s.w;
        face_after_ = 0;
        auto set_face = [&](int d) { face_dir_after_ = d; face_after_ = d == DIR_E ? kRight : d == DIR_W ? kLeft : d == DIR_S ? kDown : kUp; };
        if (act_) set_face(act_face);
        return true;
    }
};

} // namespace gen3
