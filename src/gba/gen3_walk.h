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

namespace gen3 {

class Walk {
public:
    // GBA KEYINPUT bits
    enum { kA = 1, kB = 2, kRight = 16, kLeft = 32, kUp = 64, kDown = 128 };

    template <class M> bool attach(M& m) {
        ok_ = false; active_ = false; status = "";
        char code[5] = {0};
        for (int i = 0; i < 4; i++) code[i] = (char)m.peek8(0x080000AC + i);
        const Addr* found = nullptr;
        for (const Addr& a : kAddrs) if (!memcmp(a.code, code, 4)) found = &a;
        if (!found) return false;
        A = *found; ok_ = true;
        return true;
    }
    bool supported() const { return ok_; }
    bool active() const { return active_; }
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
        if (gx_ == s.px && gy_ == s.py && s.px == s.qx && s.py == s.qy) return "That's where you are";
        active_ = true; status.clear(); stuck_ = 0; settle_ = 0; overshoot_ = 0; was_at_end_ = false; last_x_ = -1; last_y_ = -1; plan_.clear(); face_ = 0; face_frames_ = 0; fails_ = 0;
        if (!plan(m, s)) { active_ = false; return status.empty() ? "Can't get there from here" : status; }
        if (end_x_ == s.px && end_y_ == s.py && !face_after_) { active_ = false; return "Can't get any closer from here"; }
        return "";
    }

    template <class M> uint16_t keys(M& m, uint16_t user) {
        if (!active_) return user;
        if (user) { cancel("Stopped: you pressed a button"); return user; }
        if (!free_to_walk(m)) { cancel("Stopped for a menu, text or battle"); return 0; }
        Snap s;
        if (!snap(m, s) || s.layout != layout_) { cancel(""); return 0; } // walked through a door / onto the next map
        { int pxs, pys, wx, wy; player_screen(m, s, pxs, pys); drawn_world(m, s, wx, wy); target_x = pxs + gx_ * 16 - wx; target_y = pys + gy_ * 16 - wy; }
        if (face_) { // standing next to the thing tapped: turn to it
            if (++face_frames_ > 3 || s.facing == face_dir_) { active_ = false; status.clear(); return 0; }
            return face_;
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
            active_ = false; status.clear(); return 0;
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
    };
    // US releases (all revisions share these RAM addresses). From pret pokeruby/pokefirered/pokeemerald symbols.
    static constexpr Addr kAddrs[5] = {
        {"BPEE", 0x02037350, 0x02037590, 0x03005DC0, 0x02037318, 0x030022C0, 0x03000F2C, 0x02020630, 0x03005DE8, 0x03005DEC, 0x439, false},
        {"BPRE", 0x02036E38, 0x02037078, 0x03005040, 0x02036DFC, 0x030030F0, 0x03000F9C, 0x0202063C, 0x03005068, 0x0300506C, 0x439, true},
        {"BPGE", 0x02036E38, 0x02037078, 0x03005040, 0x02036DFC, 0x030030F0, 0x03000F9C, 0x0202063C, 0x03005068, 0x0300506C, 0x439, true},
        {"AXVE", 0x030048A0, 0x0202E858, 0x03004870, 0x0202E828, 0x03001770, 0x030006A4, 0x02020004, 0x03004898, 0x0300489C, 0x43D, false},
        {"AXPE", 0x030048A0, 0x0202E858, 0x03004870, 0x0202E828, 0x03001770, 0x030006A4, 0x02020004, 0x03004898, 0x0300489C, 0x43D, false},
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
        bool goal_free = !(g[goal] & 0x0C00) && !occ[goal] && (g[goal] & 0x3FF) != 0x3FF;
        // Search everything reachable, then go to the tapped tile, or if it can't be stood on (a person,
        // a sign, a roof, a cliff top) to the reachable tile closest to it (fewest steps on a tie).
        std::vector<int> dist(n * 32, -1); dist[s0] = 0;
        int found = -1, best_d = 1 << 30, best_steps = 1 << 30;
        while (!q.empty()) {
            int u = q.front(); q.pop_front();
            int c = u / 32, e = (u / 2) & 15, sf = u & 1;
            {   int md = std::abs(c % s.w - gx_) + std::abs(c / s.w - gy_);
                if (md < best_d || (md == best_d && dist[u] < best_steps)) { best_d = md; best_steps = dist[u]; found = u; } }
            int cx = c % s.w, cy = c / s.w;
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
                    if (warp[ni] && ni != goal) continue;   // don't walk through doors/stairs on the way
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
        plan_.clear();
        for (int u = found; u != -1; u = prev[u]) plan_.push_back(u / 32);
        std::reverse(plan_.begin(), plan_.end());
        end_x_ = plan_.back() % s.w; end_y_ = plan_.back() / s.w;
        face_after_ = 0;
        if (best_d == 1 && !goal_free) { // next to the person/sign tapped: turn to it
            int ddx = gx_ - end_x_, ddy = gy_ - end_y_;
            face_after_ = ddx > 0 ? kRight : ddx < 0 ? kLeft : ddy > 0 ? kDown : kUp;
            face_dir_after_ = ddx > 0 ? DIR_E : ddx < 0 ? DIR_W : ddy > 0 ? DIR_S : DIR_N;
        }
        return true;
    }
};

} // namespace gen3
