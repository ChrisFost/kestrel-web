// Kestrel Gen 1 assist. See gen1_assist.h.
#include "gen1_assist.h"
#include "gb.h"
#include "../common/interact.h"
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <map>
#include <queue>
#include <set>

namespace gen1 {
#include "gen1_data.inc"
using namespace gen1data;

namespace {

// ---------------------------------------------------------------- colours
const uint32_t C_TEXT = 0xe6e8ef, C_DIM = 0x9aa3b5, C_GOOD = 0x6ee07a, C_BAD = 0xff6b6b, C_WARN = 0xffc94d,
               C_HEAD = 0xffffff, C_ACC = 0x6aa0ff, C_PATH = 0xffd84a;

uint32_t type_color(const std::string& t) {
    static const std::map<std::string, uint32_t> m = {
        {"Normal", 0xa8a878}, {"Fighting", 0xc03028}, {"Flying", 0xa890f0}, {"Poison", 0xa040a0},
        {"Ground", 0xe0c068}, {"Rock", 0xb8a038}, {"Bug", 0xa8b820}, {"Ghost", 0x705898},
        {"Fire", 0xf08030}, {"Water", 0x6890f0}, {"Grass", 0x78c850}, {"Electric", 0xf8d030},
        {"Psychic", 0xf85888}, {"Ice", 0x98d8d8}, {"Dragon", 0x7038f8}, {"Crystal", 0x88e0f0},
        {"Magma", 0xd05020}, {"Tri", 0xc0a0ff}, {"Floating", 0x90b0e0}, {"Bonemerang", 0xd0b080}};
    auto it = m.find(t);
    return it == m.end() ? 0xb0b0b0 : it->second;
}

std::string tname(int t) { const char* s = (t >= 0 && t < 32) ? kTypes[t] : ""; return s && *s ? s : "???"; }
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}
std::string pad(std::string s, size_t n) { if (s.size() > n) s.resize(n); while (s.size() < n) s += ' '; return s; }

// Gen 1 text encoding -> ASCII (enough for names)
std::string decode(gb::GameBoy& g, uint16_t a, int max) {
    std::string s;
    for (int i = 0; i < max; i++) {
        uint8_t c = g.peek(a + i);
        if (c == 0x50) break;
        if (c >= 0x80 && c <= 0x99) s += char('A' + c - 0x80);
        else if (c >= 0xA0 && c <= 0xB9) s += char('a' + c - 0xA0);
        else if (c >= 0xF6 && c <= 0xFF) s += char('0' + c - 0xF6);
        else if (c == 0x7F) s += ' ';
        else if (c == 0xBA) s += "\xC3\xA9"; // é
        else if (c == 0xE3) s += '-';
        else if (c == 0xE6) s += '?';
        else if (c == 0xE7) s += '!';
        else if (c == 0xE8 || c == 0xF2) s += '.';
        else if (c == 0xEF) s += 'M';
        else if (c == 0xF5) s += 'F';
        else if (c == 0xE0) s += '\'';
        else if (c == 0xF4) s += ',';
        else if (c == 0xF3) s += '/';
        else if (c == 0x9A) s += '(';
        else if (c == 0x9B) s += ')';
        else if (c == 0x9C) s += ':';
    }
    return s;
}

enum Dir { UP, DOWN, LEFT, RIGHT };
const int DX[4] = {0, 0, -1, 1}, DY[4] = {-1, 1, 0, 0};

struct Warp { int x, y, dest_warp, dest_map; };
struct Obj { int sprite, x, y, flags, item; };
struct MapInfo {
    bool valid = false;
    int tileset = 0, w = 0, h = 0, bank = 0;
    uint16_t blocks = 0;
    std::vector<Warp> warps;
    std::vector<Obj> objs;
    int conn[4] = {-1, -1, -1, -1}; // N S W E
};
struct Tileset { int bank = 0; uint16_t blocks = 0, gfx = 0, coll = 0; std::vector<uint8_t> passable; uint8_t talk_over[3] = {0xFF, 0xFF, 0xFF}; bool valid = false; };

// One map laid out as a step grid (2x2 tiles per step)
struct Grid {
    int w = 0, h = 0, tileset = 0, map = -1; // in steps
    std::vector<uint8_t> bl, br;     // bottom-left / bottom-right tile of each step
    std::vector<uint8_t> block;      // 0 passable, 1 wall, 2 water, 3 cut tree, 4 sprite, 5 boulder
    std::vector<int> warp_at;        // warp index or -1
    std::vector<Warp> warps;
    int idx(int x, int y) const { return y * w + x; }
    bool in(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h; }
};

struct Rules { bool water = false, cut = false, sprites_block = true, boulders_block = true, gates = false; };
enum Need { N_SURF = 1, N_CUT = 2, N_BOULDER = 4, N_NPC = 8, N_GATE = 16 };

} // namespace

struct Assist::Impl {
    std::vector<uint8_t> rom;
    MapInfo maps[256];
    Tileset ts[32];
    std::vector<std::array<uint8_t, 4>> ledges; // dir(sprite facing), standing, ledge tile, input
    std::vector<std::array<uint8_t, 3>> pairs;  // tileset, t1, t2
    std::map<int, std::vector<std::pair<int, int>>> hidden;   // map -> hidden event spots (x, y): PCs, trash cans, hidden items...
    void find_hidden_events();
    void load_names();
    int type_eff[32][32];
    struct Mon { int dex = 0, hp = 0, atk = 0, def = 0, spd = 0, spc = 0, t1 = 0, t2 = 0, catchr = 0, growth = 0, l1[4] = {0, 0, 0, 0}; } mons[256];
    struct Move { int power = 0, type = 0, acc = 0, pp = 0, effect = 0; } moves[256];

    // static warp graph: node = map*40 + k (k < 32 warp, 36..39 edge N,S,W,E)
    struct Edge { int to, cost; };
    std::map<int, std::vector<Edge>> graph;
    bool graph_built = false;

    // live snapshot
    int cur_map = -1, tileset = 0, w = 0, h = 0, x = 0, y = 0, last_map = 0;
    std::vector<uint8_t> live_blocks;
    Grid grid;
    std::vector<uint8_t> bag;  // item ids in bag
    std::set<int> party_moves;
    std::vector<uint8_t> events;
    int frame = 0, last_path_frame = -100;
    int manual = 0; // 0 = suggested target, n = n-th candidate
    struct Cand { std::string label; int tx, ty; int kind; }; // kind 0 cell, 1 edge dir
    std::vector<Cand> cands;
    std::vector<std::string> guide_text, needs_text, route_text;
    std::string status;
    int needs_found = 0;
    int anchor_cam_x = 0, anchor_cam_y = 0, anchor_scx = 0, anchor_scy = 0, anchor_map = -1;
    bool anchored = false;
    std::vector<std::pair<int, int>> path;
    // tap to walk
    struct Walk { int gx = 0, gy = 0, map = -1, last_x = -1, last_y = -1, stuck = 0, fails = 0, end_x = -1, end_y = -1;
                  int face = 0, face_dir = -1, face_frames = 0, paused = 0; bool facing = false; std::vector<int> plan;
                  int act = 0, ax = -1, ay = -1; } wk;
    // "tap again" offer and the button macros that carry it (or a menu pick) out
    struct Pend { int act = 0, dir = 0, map = -1, px = -1, py = -1, n = 0; int cx[3] = {0, 0, 0}, cy[3] = {0, 0, 0}; } pend;
    struct Mac {
        int mode = 0, frame = 0, key = 0, left = 0, presses = 0, calm = 0, wait = 0, act = 0, dir = 0, map = -1;
        // menu script: steps of {kind, arg}: 1 press Start, 2 pick row with word, 3 pick row number
        std::vector<std::pair<int, std::string>> steps; size_t step = 0; int sphase = 0;
        // ▶ cursor loop
        int tx = 0, ty = 0, cphase = 0, cframes = 0, ckey = 0, lrow = 0, lcol = 0, cpress = 0; bool vdone = false, hdone = false, back = false;
    } mac;
    mutable std::vector<std::vector<int>> trail; // intermediate cells of slides / jumps (last bfs)
    // panels snapshot strings
    Panel battle, party, route, dex, card;

    uint8_t r8(int bank, uint16_t a) const {
        size_t o = a < 0x4000 ? a : (size_t)bank * 0x4000 + (a - 0x4000);
        return o < rom.size() ? rom[o] : 0xFF;
    }
    uint16_t r16(int bank, uint16_t a) const { return r8(bank, a) | (r8(bank, a + 1) << 8); }
    uint8_t rl(uint32_t lab, int off = 0) const { return r8(lab >> 16, (uint16_t)((lab & 0xFFFF) + off)); }

    void load_static();
    bool build_grid(int map, Grid& g, gb::GameBoy* live);
    int bfs(const Grid& g, const std::vector<int>& starts, const Rules& r, std::vector<int>& dist, std::vector<int>& prev, int goal = -1) const;
    void build_graph();
    int tile_at(const MapInfo& m, const Tileset& t, const uint8_t* blocks, int tx, int ty) const;
};

namespace {
bool has_item(const std::vector<uint8_t>& bag, int id) { return std::find(bag.begin(), bag.end(), id) != bag.end(); }
} // namespace

// The game's hidden event table (found by its shape, so it works in hacks too): a list of map ids
// ending in 0xFF, then one pointer per map (same bank) to entries of y, x, arg, bank, function (6 bytes)
// ending in 0xFF. Those are the things you face and press A on that have no picture: PCs, trash cans,
// statues, posters, hidden items on the floor.
void Assist::Impl::find_hidden_events() {
    hidden.clear();
    const size_t n = rom.size();
    int best_f = -1, best_n = 0;
    auto list_ok = [&](size_t a) {
        for (int e = 0; e < 120; e++) {
            if (a + 6 * e + 6 > n) return false;
            if (rom[a + 6 * e] == 0xFF) return true;
            if (rom[a + 6 * e + 3] >= 0x80) return false;
        }
        return false;
    };
    for (size_t f = 0x4000; f + 512 < n; f++) {
        if (rom[f] != 0xFF) continue;
        int len = 0; bool seen[256] = {};
        while (f > (size_t)len && rom[f - len - 1] < 0xF8 && !seen[rom[f - len - 1]] && len < 255) { seen[rom[f - len - 1]] = true; len++; }
        if (len < 40 || len <= best_n) continue;
        size_t bank = f / 0x4000; int ok = 0;
        for (int k = 0; k < len; k++) {
            unsigned ptr = rom[f + 1 + 2 * k] | rom[f + 2 + 2 * k] << 8;
            if (ptr < 0x4000 || ptr >= 0x8000 || !list_ok(bank * 0x4000 + ptr - 0x4000)) break;
            ok++;
        }
        if (ok >= 40 && ok > best_n) { best_n = ok; best_f = (int)f; }
    }
    if (best_f < 0) return;
    size_t bank = best_f / 0x4000;
    for (int k = 0; k < best_n; k++) {
        int map = rom[best_f - best_n + k];
        size_t a = bank * 0x4000 + (rom[best_f + 1 + 2 * k] | rom[best_f + 2 + 2 * k] << 8) - 0x4000;
        for (int e = 0; rom[a + 6 * e] != 0xFF; e++) hidden[map].push_back({rom[a + 6 * e + 1], rom[a + 6 * e]});
    }
}

// names: PureRGB tables, or the game's own name lists (original Red/Blue/Yellow)
static std::string g1_title(const std::string& up) {   // "NIDORAN♂" style upper case -> "Nidoran M"
    std::string o; bool start = true;
    for (char c : up) { if (c >= 'A' && c <= 'Z') { o += start ? c : char(c - 'A' + 'a'); start = false; } else { o += c; start = c == ' ' || c == '-' || c == '.'; } }
    return o;
}
void Assist::Impl::load_names() {
    static std::vector<std::string> store; store.clear(); store.reserve(3 * 256);
    for (int i = 0; i < 256; i++) { kSpecies[i] = kSpeciesPure[i]; kMoves[i] = kMovesPure[i]; kItems[i] = kItemsPure[i]; }
    if (!kRMonsterNames) return;
    auto txt = [&](int bank, uint16_t a, int max, uint16_t* end) {
        std::string s; int i = 0;
        for (; i < max; i++) {
            uint8_t c = r8(bank, (uint16_t)(a + i)); if (c == 0x50) { i++; break; }
            if (c >= 0x80 && c <= 0x99) s += char('A' + c - 0x80); else if (c >= 0xA0 && c <= 0xB9) s += char('a' + c - 0xA0);
            else if (c >= 0xF6) s += char('0' + c - 0xF6); else if (c == 0x7F) s += ' '; else if (c == 0xBA) s += "\xC3\xA9";
            else if (c == 0xE3) s += '-'; else if (c == 0xE8 || c == 0xF2) s += '.'; else if (c == 0xEF) s += " M"; else if (c == 0xF5) s += " F"; else if (c == 0xE0) s += '\'';
        }
        if (end) *end = (uint16_t)(a + i);
        return g1_title(s);
    };
    for (int i = 1; i < 191; i++) { store.push_back(txt(kRMonsterNames >> 16, (uint16_t)((kRMonsterNames & 0xFFFF) + (i - 1) * 10), 10, nullptr)); kSpecies[i] = store.back().c_str(); }
    for (int i = 191; i < 256; i++) kSpecies[i] = "";
    uint16_t a = kRMoveNames & 0xFFFF;
    for (int i = 1; i < 166; i++) { store.push_back(txt(kRMoveNames >> 16, a, 20, &a)); kMoves[i] = store.back().c_str(); }
    for (int i = 166; i < 256; i++) kMoves[i] = "";
    a = kRItemNames & 0xFFFF;
    for (int i = 1; i < 0x54; i++) { store.push_back(txt(kRItemNames >> 16, a, 20, &a)); kItems[i] = store.back().c_str(); }
}

void Assist::Impl::load_static() {
    load_names();
    find_hidden_events();
    // maps
    for (int m = 0; m < 248; m++) {
        MapInfo& mi = maps[m];
        int bank = rl(kRMapHeaderBanks, m);
        uint16_t hp = r16(kRMapHeaderPointers >> 16, (uint16_t)((kRMapHeaderPointers & 0xFFFF) + 2 * m));
        if (bank == 0 || bank > 0x7F || hp < 0x4000 || hp >= 0x8000) continue;
        mi.bank = bank;
        mi.tileset = r8(bank, hp);
        mi.h = r8(bank, hp + 1); mi.w = r8(bank, hp + 2);
        mi.blocks = r16(bank, hp + 3);
        int flags = r8(bank, hp + 9);
        uint16_t p = hp + 10;
        const int bits[4] = {8, 4, 2, 1};
        for (int k = 0; k < 4; k++) if (flags & bits[k]) { mi.conn[k] = r8(bank, p); p += 11; }
        uint16_t op = r16(bank, p);
        if (mi.tileset > 28 || mi.w == 0 || mi.h == 0 || mi.w > 60 || mi.h > 60 || op < 0x4000) continue;
        int q = op + 1;
        int nw = r8(bank, q++);
        if (nw > 32) continue;
        for (int i = 0; i < nw; i++) { Warp wp; wp.y = r8(bank, q); wp.x = r8(bank, q + 1); wp.dest_warp = r8(bank, q + 2); wp.dest_map = r8(bank, q + 3); q += 4; mi.warps.push_back(wp); }
        int nb = r8(bank, q++); q += nb * 3;
        int no = r8(bank, q++);
        if (no > 16) continue;
        for (int i = 0; i < no; i++) {
            Obj o; o.sprite = r8(bank, q); o.y = r8(bank, q + 1) - 4; o.x = r8(bank, q + 2) - 4; o.flags = r8(bank, q + 5); o.item = 0;
            q += 6;
            if (o.flags & 0x40) q += 2;
            else if (o.flags & 0x80) { o.item = r8(bank, q); q += 1; }
            mi.objs.push_back(o);
        }
        mi.valid = true;
    }
    // tilesets
    for (int t = 0; t < 29; t++) {
        uint16_t a = (uint16_t)((kRTilesets & 0xFFFF) + 12 * t);
        int b = kRTilesets >> 16;
        Tileset& s = ts[t];
        s.bank = r8(b, a); s.blocks = r16(b, a + 1); s.gfx = r16(b, a + 3); s.coll = r16(b, a + 5);
        for (int k = 0; k < 3; k++) s.talk_over[k] = r8(b, a + 7 + k);   // counter tiles you can talk across
        int cb = kRCheckTilePassable >> 16;
        for (int i = 0; i < 256; i++) { uint8_t v = r8(cb, s.coll + i); if (v == 0xFF) break; s.passable.push_back(v); }
        s.valid = s.bank && s.blocks >= 0x4000 && !s.passable.empty();
    }
    // ledges / tile pair collisions
    for (int i = 0; i < 32; i++) {
        uint8_t d = rl(kRLedgeTiles, i * 4); if (d == 0xFF) break;
        ledges.push_back({d, rl(kRLedgeTiles, i * 4 + 1), rl(kRLedgeTiles, i * 4 + 2), rl(kRLedgeTiles, i * 4 + 3)});
    }
    for (int i = 0; i < 64; i++) {
        uint8_t t = rl(kRTilePairCollisionsLand, i * 3); if (t == 0xFF) break;
        pairs.push_back({t, rl(kRTilePairCollisionsLand, i * 3 + 1), rl(kRTilePairCollisionsLand, i * 3 + 2)});
    }
    // type chart
    for (auto& r : type_eff) for (int& v : r) v = 10;
    for (int i = 0; i < 200; i++) {
        uint8_t a = rl(kRTypeEffects, i * 3); if (a == 0xFF) break;
        uint8_t dd = rl(kRTypeEffects, i * 3 + 1), m = rl(kRTypeEffects, i * 3 + 2);
        if (a < 32 && dd < 32) type_eff[a][dd] = m;
    }
    // species
    for (int s = 1; s < 256; s++) {
        int dex = rl(kRPokedexOrder, s - 1);
        if (dex < 1 || dex > 151) continue;
        uint32_t base = dex == 151 && S1.mew_base_stats ? S1.mew_base_stats : kRBaseStats + (uint32_t)(dex - 1) * S1.base_stats_size;
        if (rl(base) != dex) continue;
        Mon& m = mons[s]; m.dex = dex;
        m.hp = rl(base, 1); m.atk = rl(base, 2); m.def = rl(base, 3); m.spd = rl(base, 4); m.spc = rl(base, 5);
        m.t1 = rl(base, 6); m.t2 = rl(base, 7); m.catchr = rl(base, 8);
        for (int k = 0; k < 4; k++) m.l1[k] = rl(base, 15 + k);
        m.growth = rl(base, 19) % 6;
    }
    for (int i = 1; i < 256; i++) {
        uint32_t a = kRMoves + (uint32_t)(i - 1) * 6;
        Move& mv = moves[i]; mv.effect = rl(a, 1); mv.power = rl(a, 2); mv.type = rl(a, 3); mv.acc = (rl(a, 4) * 100 + 127) / 255; mv.pp = rl(a, 5);
    }
}

int Assist::Impl::tile_at(const MapInfo& m, const Tileset& t, const uint8_t* blocks, int tx, int ty) const {
    int bx = tx / 4, by = ty / 4;
    if (bx < 0 || by < 0 || bx >= m.w || by >= m.h) return -1;
    int blk = blocks[by * m.w + bx];
    return r8(t.bank, (uint16_t)(t.blocks + blk * 16 + (ty % 4) * 4 + (tx % 4)));
}

bool Assist::Impl::build_grid(int map, Grid& g, gb::GameBoy* live) {
    const MapInfo& m = maps[map];
    if (!m.valid || !ts[m.tileset].valid) return false;
    const Tileset& t = ts[m.tileset];
    std::vector<uint8_t> blocks(m.w * m.h);
    if (live) {
        int stride = m.w + 6;
        for (int by = 0; by < m.h; by++) for (int bx = 0; bx < m.w; bx++)
            blocks[by * m.w + bx] = live->peek((uint16_t)(kwOverworldMap + (by + 3) * stride + bx + 3));
    } else {
        for (int i = 0; i < m.w * m.h; i++) blocks[i] = r8(m.bank, (uint16_t)(m.blocks + i));
    }
    if (live) live_blocks = blocks;
    std::vector<std::pair<int, int>> closed_gates;
    for (auto& gt : kGates) if (gt.map == map && gt.bx < m.w && gt.by < m.h) {
        // the table holds the CLOSED gate block: the map script puts it in on load while the door is locked
        if (live && blocks[gt.by * m.w + gt.bx] == gt.open) closed_gates.push_back({gt.bx, gt.by});
    }
    g.w = m.w * 2; g.h = m.h * 2; g.tileset = m.tileset; g.map = map;
    g.bl.assign(g.w * g.h, 0); g.br.assign(g.w * g.h, 0); g.block.assign(g.w * g.h, 1); g.warp_at.assign(g.w * g.h, -1);
    g.warps = m.warps;
    auto passable = [&](int tile) { return std::find(t.passable.begin(), t.passable.end(), (uint8_t)tile) != t.passable.end(); };
    bool water_ts = m.tileset == 0 || m.tileset == 3 || m.tileset == 5 || m.tileset == 7 || m.tileset == 13 || m.tileset == 14 ||
                    m.tileset == 17 || m.tileset == 22 || m.tileset == 23 || m.tileset == 27 || m.tileset == 28;
    for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++) {
        int bl = tile_at(m, t, blocks.data(), x * 2, y * 2 + 1), br = tile_at(m, t, blocks.data(), x * 2 + 1, y * 2 + 1);
        int i = g.idx(x, y);
        g.bl[i] = (uint8_t)bl; g.br[i] = (uint8_t)br;
        if (passable(bl)) g.block[i] = 0;
        else if (water_ts && (bl == 0x14 || bl == 0x32 || bl == 0x48)) g.block[i] = 2;
        else if ((m.tileset == 0 && bl == 0x3D) || (m.tileset == 7 && bl == 0x50)) g.block[i] = 3;
    }
    for (size_t k = 0; k < m.warps.size(); k++) {
        const Warp& wp = m.warps[k];
        if (g.in(wp.x, wp.y)) { int i = g.idx(wp.x, wp.y); g.warp_at[i] = (int)k; if (g.block[i] == 1) g.block[i] = 0; }
    }
    for (auto& cg : closed_gates) for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
        int i = g.idx(cg.first * 2 + dx, cg.second * 2 + dy); if (g.block[i] == 1) g.block[i] = 6;
    }
    // spinner tiles are walkable
    if (m.tileset == 22 || m.tileset == 7) {
        for (int i = 0; i < g.w * g.h; i++) {
            uint8_t a = g.bl[i], b = g.br[i];
            bool sp = m.tileset == 22 ? ((a == 0x30 && b == 0x30) || (a == 0x20 && b == 0x20) || (a == 0x21 && b == 0x31) || (a == 0x20 && b == 0x30) || a == 0x5E)
                                      : ((a == 0x4D && b == 0x4D) || (a == 0x4C && b == 0x4C) || (a == 0x3C && b == 0x3D) || (a == 0x4C && b == 0x4D) || a == 0x3F);
            if (sp && g.block[i] == 1) g.block[i] = 0;
        }
    }
    return true;
}

namespace {
int spinner_dir(int tileset, uint8_t a, uint8_t b) {
    if (tileset == 22) {
        if (a == 0x30 && b == 0x30) return RIGHT; if (a == 0x20 && b == 0x20) return LEFT;
        if (a == 0x21 && b == 0x31) return UP; if (a == 0x20 && b == 0x30) return DOWN;
    } else if (tileset == 7) {
        if (a == 0x4D && b == 0x4D) return RIGHT; if (a == 0x4C && b == 0x4C) return LEFT;
        if (a == 0x3C && b == 0x3D) return UP; if (a == 0x4C && b == 0x4D) return DOWN;
    }
    return -1;
}
} // namespace

// BFS over steps. dist/prev sized w*h. Returns the goal distance (or -1). prev holds the cell we came
// from (for slides/jumps/teleports, the jump origin), so a path is a list of landing cells.
int Assist::Impl::bfs(const Grid& g, const std::vector<int>& starts, const Rules& r, std::vector<int>& dist, std::vector<int>& prev, int goal) const {
    int n = g.w * g.h;
    dist.assign(n, -1); prev.assign(n, -1);
    trail.assign(n, std::vector<int>());
    std::deque<int> q;
    for (int s : starts) if (s >= 0 && s < n && dist[s] < 0) { dist[s] = 0; q.push_back(s); }
    bool spin_map = std::find(std::begin(kSpinnerMaps), std::end(kSpinnerMaps), g.map) != std::end(kSpinnerMaps);
    bool facility = spin_map && g.tileset == 22, gym = spin_map && g.tileset == 7;
    auto ok = [&](int i) {
        if (i == goal) return true;
        int b = g.block[i];
        if (b == 0) return true;
        if (b == 2) return r.water;
        if (b == 3) return r.cut;
        if (b == 4) return !r.sprites_block;
        if (b == 5) return !r.boulders_block;
        if (b == 6) return r.gates;
        return false;
    };
    auto pair_blocked = [&](int a, int b) {
        for (auto& p : pairs) if (p[0] == g.tileset && ((p[1] == g.bl[a] && p[2] == g.bl[b]) || (p[2] == g.bl[a] && p[1] == g.bl[b]))) return true;
        return false;
    };
    while (!q.empty()) {
        int c = q.front(); q.pop_front();
        if (c == goal) return dist[c];
        int cx = c % g.w, cy = c / g.w;
        // standing on a same-map warp pad that we arrived on by walking: it teleports (handled on entry)
        for (int d = 0; d < 4; d++) {
            int nx = cx + DX[d], ny = cy + DY[d];
            if (!g.in(nx, ny)) continue;
            int ni = g.idx(nx, ny);
            int land = -1;
            std::vector<int> tr;
            if (ok(ni) && !pair_blocked(c, ni)) land = ni;
            else if (g.tileset == 0) { // ledge?
                static const int face[4] = {4, 0, 8, 12}; // SPRITE_FACING_UP/DOWN/LEFT/RIGHT
                for (auto& l : ledges) if (l[0] == face[d] && l[1] == g.bl[c] && l[2] == g.bl[ni]) {
                    int jx = cx + 2 * DX[d], jy = cy + 2 * DY[d];
                    if (g.in(jx, jy) && ok(g.idx(jx, jy))) { land = g.idx(jx, jy); tr = {ni}; }
                }
            }
            if (land < 0) continue;
            // spinners
            if ((facility || gym) && land != goal) {
                int sd = spinner_dir(g.tileset, g.bl[land], g.br[land]);
                int guard = 0;
                while (sd >= 0 && guard++ < 80) {
                    int lx = land % g.w, ly = land / g.w;
                    int mx = lx + DX[sd], my = ly + DY[sd];
                    if (!g.in(mx, my) || g.block[g.idx(mx, my)] != 0) break;
                    tr.push_back(land);
                    land = g.idx(mx, my);
                    uint8_t stop = facility ? 0x5E : 0x3F;
                    if (g.bl[land] == stop) break;
                    int nd = spinner_dir(g.tileset, g.bl[land], g.br[land]);
                    if (nd >= 0) sd = nd;
                }
            }
            // same-map warp (teleport pads)
            int wk = g.warp_at[land];
            if (wk >= 0 && land != goal) {
                const Warp& wp = g.warps[wk];
                if (wp.dest_map == g.map && wp.dest_warp < (int)g.warps.size()) {
                    const Warp& to = g.warps[wp.dest_warp];
                    if (g.in(to.x, to.y)) {
                        int ti = g.idx(to.x, to.y);
                        if (dist[land] < 0) { dist[land] = dist[c] + 1; prev[land] = c; trail[land] = tr; }
                        if (dist[ti] < 0) { dist[ti] = dist[c] + 2; prev[ti] = land; q.push_back(ti); }
                        continue;
                    }
                }
            }
            if (dist[land] >= 0) continue;
            dist[land] = dist[c] + 1; prev[land] = c; trail[land] = tr; q.push_back(land);
        }
    }
    return goal >= 0 ? -1 : 0;
}

namespace {
int node(int map, int k) { return map * 40 + k; }
const int OPP[4] = {1, 0, 3, 2};
std::vector<int> boundary(const Grid& g, int side) {
    std::vector<int> v;
    if (side == 0 || side == 1) { int y = side == 0 ? 0 : g.h - 1; for (int x = 0; x < g.w; x++) if (g.block[g.idx(x, y)] == 0) v.push_back(g.idx(x, y)); }
    else { int x = side == 2 ? 0 : g.w - 1; for (int y = 0; y < g.h; y++) if (g.block[g.idx(x, y)] == 0) v.push_back(g.idx(x, y)); }
    return v;
}
} // namespace

void Assist::Impl::build_graph() {
    graph.clear();
    std::map<int, std::vector<int>> parents; // map -> maps that warp into it
    for (int m = 0; m < 248; m++) if (maps[m].valid) for (auto& w : maps[m].warps) if (w.dest_map != 0xFF && w.dest_map != m) parents[w.dest_map].push_back(m);
    for (auto& p : parents) { std::sort(p.second.begin(), p.second.end()); p.second.erase(std::unique(p.second.begin(), p.second.end()), p.second.end()); }
    Rules r; r.water = true; r.cut = false; r.sprites_block = false; r.boulders_block = false; // no CUT shortcuts in routing
    std::vector<int> dist, prev;
    for (int m = 0; m < 248; m++) {
        if (!maps[m].valid) continue;
        Grid g;
        if (!build_grid(m, g, nullptr)) continue;
        std::vector<std::pair<int, std::vector<int>>> starts; // node k, start cells
        for (size_t k = 0; k < g.warps.size(); k++) if (g.in(g.warps[k].x, g.warps[k].y)) starts.push_back({(int)k, {g.idx(g.warps[k].x, g.warps[k].y)}});
        for (int d = 0; d < 4; d++) if (maps[m].conn[d] >= 0) starts.push_back({36 + d, boundary(g, d)});
        for (auto& st : starts) {
            bfs(g, st.second, r, dist, prev);
            auto& out = graph[node(m, st.first)];
            for (size_t j = 0; j < g.warps.size(); j++) {
                const Warp& w = g.warps[j];
                if ((int)j == st.first || !g.in(w.x, w.y)) continue;
                int dd = dist[g.idx(w.x, w.y)];
                if (dd < 0 || w.dest_map == m) continue;
                if (w.dest_map == 0xFF) { for (int p : parents[m]) out.push_back({node(p, w.dest_warp), dd + 1}); }
                else if (w.dest_map < 248) out.push_back({node(w.dest_map, w.dest_warp), dd + 1});
            }
            for (int d = 0; d < 4; d++) {
                int nm = maps[m].conn[d];
                if (nm < 0 || nm >= 248 || st.first == 36 + d) continue;
                int best = -1;
                for (int c : boundary(g, d)) if (dist[c] >= 0 && (best < 0 || dist[c] < best)) best = dist[c];
                if (best >= 0) out.push_back({node(nm, 36 + OPP[d]), best + 1});
            }
        }
    }
    graph_built = true;
}

Assist::Assist() : d_(new Impl) {}
Assist::~Assist() { delete d_; }

bool Assist::attach(gb::GameBoy& g) {
    ok_ = false;
    const auto& rom = g.cart.rom();
    std::string t;
    for (int i = 0x134; i < 0x144 && i < (int)rom.size(); i++) { char c = (char)rom[i]; if (!c) break; if (c >= 32 && c < 127) t += c; }
    while (!t.empty() && t.back() == ' ') t.pop_back();
    char b[8]; snprintf(b, sizeof b, "%02x%02x", rom.size() > 0x14F ? rom[0x14E] : 0, rom.size() > 0x14F ? rom[0x14F] : 0);
    std::string key = t + "-" + b;
    int var = -1;
    for (auto& k : kKeys) if (key == k.key) var = k.variant;
    S1 = kSyms_pure;
    if (var < 0) {   // the original games: same code, their own addresses (pret disassembly symbols)
        if (t == "POKEMON RED") S1 = kSyms_red; else if (t == "POKEMON BLUE") S1 = kSyms_blue; else if (t == "POKEMON YELLOW") S1 = kSyms_yellow; else return false;
        // sanity: the map header table must look right, or this is a hack we don't know
        auto r8 = [&](uint32_t lab, int off) { size_t o = (lab >> 16) * 0x4000 + ((lab & 0xFFFF) - ((lab >> 16) ? 0x4000 : 0)) + off; return o < rom.size() ? rom[o] : 0xFF; };
        if (r8(kRMapHeaderBanks, 0) == 0 || r8(kRMapHeaderBanks, 0) > 0x7F || r8(kRTilesets, 0) == 0) return false;
        var = 2;
    }
    delete d_; d_ = new Impl;
    d_->rom = rom;
    d_->load_static();
    d_->build_graph();
    variant_ = var;
    ok_ = true;
    map_serial_++;
    return true;
}

void Assist::cycle_target(int dir) {
    if (!ok_) return;
    int n = (int)d_->cands.size() + 1;
    if (dir == 0) d_->manual = 0; else d_->manual = ((d_->manual + dir) % n + n) % n;
    d_->last_path_frame = -100;
}

namespace {
bool event_set(const std::vector<uint8_t>& ev, int i) { return i / 8 < (int)ev.size() && (ev[i / 8] >> (i % 8) & 1); }
int popcount_bytes(gb::GameBoy& g, uint16_t a, int n, int maxbits) {
    int c = 0;
    for (int i = 0; i < n; i++) { uint8_t v = g.peek(a + i); for (int bt = 0; bt < 8; bt++) if ((i * 8 + bt) < maxbits && (v >> bt & 1)) c++; }
    return c;
}
std::string mult_str(int tenths) {
    if (tenths == 0) return "0x"; if (tenths == 5) return "1/2"; if (tenths == 25) return "1/4"; if (tenths == 10) return "1x";
    if (tenths == 20) return "2x"; if (tenths == 40) return "4x"; return fmt("%d.%dx", tenths / 10, tenths % 10);
}
} // namespace

void Assist::update(gb::GameBoy& g) {
    if (!ok_) return;
    Impl& D = *d_;
    D.frame++;
    battle_ = g.peek(kwIsInBattle) != 0;
    int map = g.peek(kwCurMap);
    // ---------------- panels (every 6 frames)
    if (D.frame % 6 == 0) {
        auto species_name = [&](int s) { const char* n = kSpecies[s & 0xFF]; return std::string(n && *n ? n : "???"); };
        auto mv_name = [&](int m) { const char* n = kMoves[m & 0xFF]; return std::string(n && *n ? n : "-"); };
        auto eff = [&](int atk, int t1, int t2) { int e = D.type_eff[atk & 31][t1 & 31]; if (t2 != t1) e = e * D.type_eff[atk & 31][t2 & 31] / 10; return e; };
        auto is_special = [&](int m) { return variant_ == 1 ? kSplitSpecial[m & 0xFF] : D.moves[m & 0xFF].type >= kClassicSpecialFromType; };
        auto st16 = [&](uint16_t a) { return g.peek(a) << 8 | g.peek(a + 1); };
        // Gen 1 damage range of move m used by the mon at battle struct A on the one at Dd (min, max, crit max)
        auto damage = [&](int m, uint16_t A, uint16_t Dd, bool player_attacks, int& lo, int& hi, int& chi) -> bool {
            const auto& mv = D.moves[m & 0xFF];
            lo = hi = chi = 0;
            if (!mv.power || mv.effect == 0x29 /* fixed damage */) return false;
            bool sp = is_special(m);
            int a = sp ? st16(A + 23) : st16(A + 17), d = sp ? st16(Dd + 23) : st16(Dd + 19);
            // Reflect / Light Screen on the defender
            int scr = g.peek(player_attacks ? kwEnemyBattleStatus3 : kwPlayerBattleStatus3);
            int dd_screen = d * (((!sp && (scr & 4)) || (sp && (scr & 2))) ? 2 : 1);
            int lv = g.peek(A + 14);
            int at1 = g.peek(A + 5), at2 = g.peek(A + 6), dt1 = g.peek(Dd + 5), dt2 = g.peek(Dd + 6);
            auto calc = [&](int L, int aa, int dd, int r) {
                if (aa > 255 || dd > 255) { aa = std::max(1, aa / 4); dd = std::max(1, dd / 4); }
                if (dd == 0) dd = 1;
                int dmg = ((2 * L / 5 + 2) * mv.power * aa / dd) / 50;
                if (dmg > 997) dmg = 997;
                dmg += 2;
                if (mv.type == at1 || mv.type == at2) dmg += dmg / 2;
                int e1 = D.type_eff[mv.type & 31][dt1 & 31]; dmg = dmg * e1 / 10;
                if (dt2 != dt1) { int e2 = D.type_eff[mv.type & 31][dt2 & 31]; dmg = dmg * e2 / 10; }
                if (dmg == 0) return 0;
                dmg = dmg * r / 255;
                return std::max(1, dmg);
            };
            lo = calc(lv, a, dd_screen, 217); hi = calc(lv, a, dd_screen, 255); chi = calc(lv * 2, a, d, 255);
            return true;
        };
        // battle
        Panel& bp = D.battle; bp = Panel(); bp.title = "Battle"; bp.accent = 0xff8a5c;
        if (battle_) {
            uint16_t B = kwBattleMon, E = kwEnemyMon;
            int et1 = g.peek(E + 5), et2 = g.peek(E + 6), mt1 = g.peek(B + 5), mt2 = g.peek(B + 6);
            int hp = g.peek(B + 1) << 8 | g.peek(B + 2), mhp = g.peek(B + 15) << 8 | g.peek(B + 16);
            std::string nick = decode(g, kwBattleMonNick, 11);
            Line l; l.segs = {{nick, C_HEAD}, {fmt("  Lv%d", g.peek(B + 14)), C_DIM}}; bp.lines.push_back(l);
            Line hl; hl.segs = {{fmt("HP %d/%d", hp, mhp), C_TEXT}}; hl.bar = mhp ? (float)hp / mhp : 0; hl.barc = hl.bar > .5f ? C_GOOD : hl.bar > .2f ? C_WARN : C_BAD; bp.lines.push_back(hl);
            // which move is the in-game cursor on? (move menu shows a "TYPE/" box)
            int sel = -1;
            for (int i = 20 * 7; i < 20 * 12 - 4; i++)
                if (g.peek(kwTileMap + i) == 0x93 && g.peek(kwTileMap + i + 1) == 0x98 && g.peek(kwTileMap + i + 2) == 0x8F && g.peek(kwTileMap + i + 3) == 0x84) {
                    sel = (int)g.peek(kwCurrentMenuItem) - 1; // move menu item 0 is a hidden header row
                    for (int r = 13; r <= 16; r++) for (int c = 0; c < 20; c++) if (g.peek(kwTileMap + r * 20 + c) == 0xED) { sel = r - 13; r = 99; break; }
                    break; }
            size_t card_from = bp.lines.size();
            if (sel >= 0 && sel < 4 && g.peek(B + 8 + sel)) {
                int m = g.peek(B + 8 + sel); const auto& mv = D.moves[m]; std::string tn = tname(mv.type);
                int e = eff(mv.type, et1, et2);
                Line a; a.segs = {{mv_name(m), C_HEAD}, {"  " + tn, type_color(tn)}}; bp.lines.push_back(a);
                Line b2;
                if (mv.power) b2.segs = {{fmt("Power %d  Acc %d%%  ", mv.power, mv.acc), C_TEXT}, {is_special(m) ? "Special" : "Physical", is_special(m) ? 0x9ab8ffu : 0xffb27au}};
                else b2.segs = {{fmt("Status move  Acc %d%%", mv.acc), C_TEXT}};
                bp.lines.push_back(b2);
                Line c; int pp = g.peek(B + 25 + sel) & 0x3F;
                c.segs = {{fmt("PP %d/%d   ", pp, mv.pp + (mv.pp / 5) * (g.peek(B + 25 + sel) >> 6)), pp ? C_TEXT : C_BAD}};
                if (mv.power) c.segs.push_back({e == 0 ? "No effect!" : e >= 20 ? (e >= 40 ? "4x super effective!" : "Super effective!") : e < 10 ? (e <= 2 ? "Barely works (1/4)" : "Not very effective") : "Normal damage",
                                                e == 0 ? C_DIM : e > 10 ? C_GOOD : e < 10 ? C_BAD : C_TEXT});
                if (mv.power && (mv.type == mt1 || mv.type == mt2)) c.segs.push_back({"  STAB x1.5", C_WARN});
                bp.lines.push_back(c);
                int lo, hi, chi;
                if (damage(m, B, E, true, lo, hi, chi)) {
                    int ehp = g.peek(E + 1) << 8 | g.peek(E + 2);
                    Line dl; dl.segs = {{fmt("Damage %d-%d HP", lo, hi), C_HEAD}, {fmt("  (crit up to %d)", chi), C_DIM}};
                    if (lo >= ehp && ehp > 0) dl.segs.push_back({"  KO", C_GOOD}); else if (hi >= ehp && ehp > 0) dl.segs.push_back({"  may KO", C_WARN});
                    bp.lines.push_back(dl);
                }
                const char* et = kEffects[mv.effect & 0xFF];
                if (et && *et) { Line d; d.segs = {{et, C_DIM}}; bp.lines.push_back(d); }
                D.card = Panel(); D.card.title = "Move"; D.card.accent = 0xff8a5c;
                D.card.lines.assign(bp.lines.begin() + card_from, bp.lines.end());
                bp.lines.push_back(Line());
            } else D.card = Panel();
            Line th; th.segs = {{"Move", C_DIM}}; bp.lines.push_back(th);
            for (int i = 0; i < 4; i++) {
                int m = g.peek(B + 8 + i); if (!m) continue;
                int pp = g.peek(B + 25 + i) & 0x3F;
                const auto& mv = D.moves[m];
                Line ml; std::string tn = tname(mv.type);
                ml.segs.push_back({(i == sel ? ">" : " ") + pad(mv_name(m), 12) + " ", i == sel ? C_PATH : C_TEXT});
                ml.segs.push_back({pad(tn.substr(0, 3), 4), type_color(tn)});
                int lo, hi, chi;
                if (mv.power && damage(m, B, E, true, lo, hi, chi)) {
                    ml.segs.push_back({pad(fmt("%d-%d", lo, hi), 8), C_HEAD});
                    ml.segs.push_back({is_special(m) ? "Sp " : "Ph ", is_special(m) ? 0x9ab8ffu : 0xffb27au});
                    int e = eff(mv.type, et1, et2);
                    uint32_t ec = e == 0 ? C_DIM : e > 10 ? C_GOOD : e < 10 ? C_BAD : C_TEXT;
                    ml.segs.push_back({pad(mult_str(e), 4), ec});
                } else if (mv.power) {
                    ml.segs.push_back({fmt("%3d %3d%% ", mv.power, mv.acc), C_TEXT});
                    ml.segs.push_back({is_special(m) ? "Sp " : "Ph ", is_special(m) ? 0x9ab8ffu : 0xffb27au});
                    int e = eff(mv.type, et1, et2);
                    uint32_t ec = e == 0 ? C_DIM : e > 10 ? C_GOOD : e < 10 ? C_BAD : C_TEXT;
                    ml.segs.push_back({pad(mult_str(e), 4), ec});
                    if (mv.type == mt1 || mv.type == mt2) ml.segs.push_back({"STAB ", C_WARN});
                } else ml.segs.push_back({fmt("  - %3d%% St ", mv.acc), C_DIM});
                ml.segs.push_back({fmt("PP%d", pp), pp == 0 ? C_BAD : C_DIM});
                bp.lines.push_back(ml);
            }
            bp.lines.push_back(Line());
            int es = g.peek(E), ehp = g.peek(E + 1) << 8 | g.peek(E + 2), emhp = g.peek(E + 15) << 8 | g.peek(E + 16);
            Line fl; fl.segs = {{"Foe ", C_DIM}, {species_name(es), C_HEAD}, {fmt("  Lv%d", g.peek(E + 14)), C_DIM}}; bp.lines.push_back(fl);
            Line fh; fh.segs = {{fmt("HP %d/%d", ehp, emhp), C_TEXT}}; fh.bar = emhp ? (float)ehp / emhp : 0; fh.barc = fh.bar > .5f ? C_GOOD : fh.bar > .2f ? C_WARN : C_BAD; bp.lines.push_back(fh);
            Line ft; ft.segs = {{"Type ", C_DIM}, {tname(et1), type_color(tname(et1))}};
            if (et2 != et1) { ft.segs.push_back({" / ", C_DIM}); ft.segs.push_back({tname(et2), type_color(tname(et2))}); }
            bp.lines.push_back(ft);
            const auto& mon = D.mons[es];
            if (mon.dex) { Line sl; sl.segs = {{fmt("Base HP%d At%d Df%d Sp%d Sc%d", mon.hp, mon.atk, mon.def, mon.spd, mon.spc), C_DIM}}; bp.lines.push_back(sl);
                           Line cl; cl.segs = {{fmt("Catch rate %d", mon.catchr), C_DIM}}; bp.lines.push_back(cl); }
            std::vector<std::string> by[5]; // 4x 2x 1/2 1/4 0
            for (int t = 0; t < 32; t++) {
                const char* n = kTypes[t]; if (!n || !*n || t == 6) continue;
                int e = eff(t, et1, et2);
                int k = e >= 40 ? 0 : e >= 20 ? 1 : e == 5 ? 2 : (e > 0 && e < 5) ? 3 : e == 0 ? 4 : -1;
                if (k >= 0) by[k].push_back(n);
            }
            const char* lab[5] = {"4x  ", "2x  ", "1/2 ", "1/4 ", "0x  "};
            const uint32_t col[5] = {C_GOOD, C_GOOD, C_BAD, C_BAD, C_DIM};
            for (int k = 0; k < 5; k++) if (!by[k].empty()) {
                Line wl; wl.segs.push_back({lab[k], col[k]});
                for (size_t i = 0; i < by[k].size(); i++) { if (i) wl.segs.push_back({" ", C_DIM}); wl.segs.push_back({by[k][i].substr(0, 4), type_color(by[k][i])}); }
                bp.lines.push_back(wl);
            }
        }
        if (battle_) {
            uint16_t B = kwBattleMon, E = kwEnemyMon;
            // catch odds (wild battles)
            if (g.peek(kwIsInBattle) == 1) {
                int es = g.peek(E), C = D.mons[es].catchr;
                int hp = st16(E + 1), mhp = st16(E + 15), status = g.peek(E + 4);
                int S = status == 0 ? 0 : (status & 0x27) ? 25 : 12; // sleep/freeze 25, others 12
                if (status & 0x07 || status & 0x20) S = 25; else if (status) S = 12;
                auto odds = [&](int N, int F) {
                    int W = (mhp * 255 / F) / std::max(1, hp / 4);
                    double q = W > 255 ? 1.0 : (W + 1) / 256.0;
                    int below = std::min(S, N + 1);
                    int ok = 0; for (int r = S; r <= N; r++) if (r - S <= C) ok++;
                    return 100.0 * (below + ok * q) / (N + 1);
                };
                bool fixed_ultra = true; // Kestrel's PureBlue builds give the Ultra Ball the Great Ball HP bonus
                Line cl; cl.segs = {{"Catch  ", C_DIM}, {fmt("Poke %.0f%%  ", odds(255, 12)), C_TEXT}, {fmt("Great %.0f%%  ", odds(200, 8)), C_TEXT}, {fmt("Ultra %.0f%%", odds(150, fixed_ultra ? 8 : 12)), C_TEXT}};
                bp.lines.push_back(cl);
            }
            // what the foe can do to you (its known moves)
            Line hdr; hdr.segs = {{"Foe's moves vs you", C_DIM}}; bp.lines.push_back(hdr);
            for (int i = 0; i < 4; i++) {
                int m = g.peek(E + 8 + i); if (!m) continue;
                int lo, hi, chi; const auto& mv = D.moves[m]; std::string tn = tname(mv.type);
                Line l; l.segs = {{" " + pad(mv_name(m), 12) + " ", C_TEXT}, {pad(tn.substr(0, 3), 4), type_color(tn)}};
                if (damage(m, E, B, false, lo, hi, chi)) { int myhp = st16(B + 1); l.segs.push_back({fmt("%d-%d", lo, hi), hi >= myhp ? C_BAD : C_TEXT}); }
                else l.segs.push_back({"status", C_DIM});
                bp.lines.push_back(l);
            }
        }
        // party
        Panel& pp = D.party; pp = Panel(); pp.title = "Party"; pp.accent = 0x6ee07a;
        int pc = std::min<int>(6, g.peek(kwPartyCount));
        for (int i = 0; i < pc; i++) {
            uint16_t P = kwPartyMons + i * 44;
            int sp = g.peek(P), hp = g.peek(P + 1) << 8 | g.peek(P + 2), mhp = g.peek(P + 34) << 8 | g.peek(P + 35);
            int lv = g.peek(P + 33), st = g.peek(P + 4);
            int b27 = g.peek(P + 27), b28 = g.peek(P + 28);
            int da = b27 >> 4, dd = b27 & 15, ds = b28 >> 4, dc = b28 & 15, dh = (da & 1) << 3 | (dd & 1) << 2 | (ds & 1) << 1 | (dc & 1);
            std::string nick = decode(g, kwPartyMonNicks + i * 11, 11);
            Line l; l.segs = {{pad(nick, 11), C_HEAD}, {fmt("Lv%-3d", lv), C_DIM}, {fmt("%d/%d", hp, mhp), hp == 0 ? C_BAD : C_TEXT}};
            if (st) l.segs.push_back({(st & 7) ? " SLP" : (st & 8) ? " PSN" : (st & 16) ? " BRN" : (st & 32) ? " FRZ" : " PAR", C_WARN});
            l.bar = mhp ? (float)hp / mhp : 0; l.barc = l.bar > .5f ? C_GOOD : l.bar > .2f ? C_WARN : C_BAD;
            pp.lines.push_back(l);
            Line s; s.segs = {{fmt(" %-10s", species_name(sp).c_str()), C_DIM},
                              {fmt("At%d Df%d Sp%d Sc%d", g.peek(P + 36) << 8 | g.peek(P + 37), g.peek(P + 38) << 8 | g.peek(P + 39),
                                   g.peek(P + 40) << 8 | g.peek(P + 41), g.peek(P + 42) << 8 | g.peek(P + 43)), C_TEXT}};
            pp.lines.push_back(s);
            auto dvc = [](int v) { return v >= 13 ? C_GOOD : v <= 4 ? C_BAD : C_TEXT; };
            Line dl; dl.segs = {{" DV ", C_DIM}, {fmt("HP%-2d ", dh), dvc(dh)}, {fmt("At%-2d ", da), dvc(da)}, {fmt("Df%-2d ", dd), dvc(dd)}, {fmt("Sp%-2d ", ds), dvc(ds)}, {fmt("Sc%-2d", dc), dvc(dc)}};
            pp.lines.push_back(dl);
        }
        if (!pc) { Line l; l.segs = {{"No Pokemon yet", C_DIM}}; pp.lines.push_back(l); }
        // route
        Panel& rp = D.route; rp = Panel(); rp.title = "Area"; rp.accent = 0xc79bff;
        { Line l; const char* mn = kMaps[map & 0xFF]; l.segs = {{mn && *mn ? mn : fmt("Map %d", map), C_HEAD}}; rp.lines.push_back(l); }
        auto enc = [&](uint16_t rate_a, uint16_t mons_a, const char* label) {
            int rate = g.peek(rate_a);
            if (!rate) return;
            std::map<int, std::array<int, 3>> agg; std::vector<int> order; // species -> pct, minlv, maxlv
            for (int i = 0; i < 10; i++) {
                int lv = g.peek(mons_a + i * 2), s = g.peek(mons_a + i * 2 + 1);
                if (!s) continue;
                if (!agg.count(s)) { agg[s] = {0, lv, lv}; order.push_back(s); }
                auto& a = agg[s]; a[0] += kSlotPct[i]; a[1] = std::min(a[1], lv); a[2] = std::max(a[2], lv);
            }
            Line h; h.segs = {{fmt("%s (rate %d)", label, rate), C_DIM}}; rp.lines.push_back(h);
            std::sort(order.begin(), order.end(), [&](int a, int b) { return agg[a][0] > agg[b][0]; });
            for (int s : order) {
                auto& a = agg[s];
                Line l; bool owned = false;
                int dex = D.mons[s].dex;
                if (dex) owned = g.peek(kwPokedexOwned + (dex - 1) / 8) >> ((dex - 1) % 8) & 1;
                l.segs = {{owned ? "  " : "* ", owned ? C_DIM : C_WARN}, {pad(species_name(s), 11), owned ? C_TEXT : C_HEAD},
                          {fmt("%3d%%  ", a[0]), C_TEXT}, {a[1] == a[2] ? fmt("Lv%d", a[1]) : fmt("Lv%d-%d", a[1], a[2]), C_DIM}};
                rp.lines.push_back(l);
            }
        };
        enc(kwGrassRate, kwGrassMons, "Grass / cave");
        enc(kwWaterRate, kwWaterMons, "Surfing");
        int owned = popcount_bytes(g, kwPokedexOwned, 19, 151), seen = popcount_bytes(g, kwPokedexSeen, 19, 151);
        int money = 0; for (int i = 0; i < 3; i++) { int v = g.peek(kwPlayerMoney + i); money = money * 100 + (v >> 4) * 10 + (v & 15); }
        int badges = popcount_bytes(g, kwObtainedBadges, 1, 8);
        { Line l; l.segs = {{fmt("Dex %d owned, %d seen", owned, seen), C_TEXT}}; rp.lines.push_back(l); }
        { Line l; l.segs = {{fmt("$%d   Badges %d/8", money, badges), C_TEXT}}; rp.lines.push_back(l); }
        { Line l; l.segs = {{"* = not caught yet", C_DIM}}; rp.lines.push_back(l); }
    }

    // ---------------- living dex (party + current box + every PC box in the save)
    if (D.frame % 120 == 1) {
        std::vector<int> have(152, 0);
        int dex_of[256] = {0}; std::string name_of[152];
        for (int sp = 1; sp < 256; sp++) if (D.mons[sp].dex) { dex_of[sp] = D.mons[sp].dex; if (name_of[D.mons[sp].dex].empty()) { const char* n = kSpecies[sp]; name_of[D.mons[sp].dex] = n ? n : "?"; } }
        auto add = [&](int sp) { if (dex_of[sp & 0xFF]) have[dex_of[sp & 0xFF]]++; };
        int pc = std::min<int>(g.peek(kwPartyCount), 6); for (int i = 0; i < pc; i++) add(g.peek(kwPartySpecies + i));
        int bc = std::min<int>(g.peek(kwBoxCount), 20); for (int i = 0; i < bc; i++) add(g.peek(kwBoxSpecies + i));
        int cur = g.peek(kwCurrentBoxNum) & 0x7F;
        std::vector<uint8_t> sram = g.cart.save_data();
        for (int b = 0; b < 12; b++) {
            if (b == cur) continue; // that box lives in WRAM while you play
            size_t off = (size_t)(2 + b / 6) * 0x2000 + (size_t)(b % 6) * 0x462;
            if (off + 21 >= sram.size()) break;
            int n = sram[off]; if (n > 20) continue;
            for (int i = 0; i < n; i++) add(sram[off + 1 + i]);
        }
        int got = 0; for (int d = 1; d <= 151; d++) got += have[d] > 0;
        Panel& xp = D.dex; xp = Panel(); xp.title = "Living dex"; xp.accent = 0x5ad1c8;
        { Line l; l.segs = {{fmt("%d / 151 stored", got), C_HEAD}}; l.bar = got / 151.f; l.barc = 0x5ad1c8; xp.lines.push_back(l); }
        { Line l; l.segs = {{"Counts your party, current box and all PC boxes (boxes update when you save).", C_DIM}}; xp.lines.push_back(l); }
        std::string miss_own, miss_new; int n_own = 0, n_new = 0;
        for (int d = 1; d <= 151; d++) if (!have[d]) {
            bool owned = g.peek(kwPokedexOwned + (d - 1) / 8) >> ((d - 1) % 8) & 1;
            std::string& t = owned ? miss_own : miss_new; (owned ? n_own : n_new)++;
            if (!t.empty()) t += ", "; t += name_of[d];
        }
        if (n_own) { Line h; h.segs = {{fmt("Caught before but not stored (%d):", n_own), C_WARN}}; xp.lines.push_back(h); Line l; l.segs = {{miss_own, C_TEXT}}; xp.lines.push_back(l); }
        if (n_new) { Line h; h.segs = {{fmt("Never caught (%d):", n_new), C_BAD}}; xp.lines.push_back(h); Line l; l.segs = {{miss_new, C_TEXT}}; xp.lines.push_back(l); }
        if (!n_own && !n_new) { Line l; l.segs = {{"Complete living dex!", C_GOOD}}; xp.lines.push_back(l); }
    }

    // ---------------- guide state
    if (battle_) { overlay_ok_ = false; return; }
    int mw = g.peek(kwCurMapWidth), mh = g.peek(kwCurMapHeight);
    D.x = g.peek(kwXCoord); D.y = g.peek(kwYCoord);
    px_ = D.x; py_ = D.y;
    bool map_changed = map != D.cur_map;
    if (map_changed || D.frame % 30 == 0) {
        if (map < 248 && D.maps[map].valid && D.maps[map].w == mw && D.maps[map].h == mh) {
            std::vector<uint8_t> old = D.live_blocks;
            D.cur_map = map;
            D.build_grid(map, D.grid, &g);
            if (map_changed || old != D.live_blocks) {
                // render the mini-map from the ROM's tileset graphics
                const MapInfo& m = D.maps[map]; const Tileset& t = D.ts[m.tileset];
                map_w_ = m.w; map_h_ = m.h;
                map_px_.assign(m.w * 32 * m.h * 32, 0xFF202020);
                static const uint32_t shade[4] = {0xFFF4F6EC, 0xFFB4C0A8, 0xFF6A7860, 0xFF20281C};
                int W = m.w * 32;
                for (int ty = 0; ty < m.h * 4; ty++) for (int tx = 0; tx < m.w * 4; tx++) {
                    int tile = D.tile_at(m, t, D.live_blocks.data(), tx, ty);
                    for (int r = 0; r < 8; r++) {
                        uint8_t lo = 0, hi = 0;
                        if (tile >= 0 && tile < 0x60) { lo = D.r8(t.bank, (uint16_t)(t.gfx + tile * 16 + r * 2)); hi = D.r8(t.bank, (uint16_t)(t.gfx + tile * 16 + r * 2 + 1)); }
                        for (int c = 0; c < 8; c++) {
                            int v = ((lo >> (7 - c)) & 1) | (((hi >> (7 - c)) & 1) << 1);
                            map_px_[(ty * 8 + r) * W + tx * 8 + c] = shade[v];
                        }
                    }
                }
                map_serial_++;
                D.anchored = false;
                D.manual = map_changed ? 0 : D.manual;
            }
        }
    }
    if (D.cur_map != map || D.grid.w == 0) { overlay_ok_ = false; path_.clear(); return; }

    // live sprites as obstacles
    Grid& G = D.grid;
    for (auto& b : G.block) if (b == 4 || b == 5) b = 0;
    const MapInfo& M = D.maps[map];
    int ns = std::min<int>(15, g.peek(kwNumSprites));
    std::vector<std::array<int, 4>> live_objs; // slot, x, y, picture
    bool extra = kEventExtraToggleable >= 0 && ((g.peek(kwEventFlags + kEventExtraToggleable / 8) >> (kEventExtraToggleable % 8)) & 1);
    for (int n = 1; n <= ns; n++) {
        int pic = g.peek(kwSpriteStateData1 + n * 16);
        if (!pic) continue;
        int ti = 0xFF;
        if (!S1.toggle_pairs) ti = g.peek(kwSpriteToggleableObjectIndices + n);
        else for (int k = 0; k < 17; k++) {   // (sprite slot, toggle id) pairs ending in 0xFF
            int sl = g.peek(kwSpriteToggleableObjectIndices + 2 * k); if (sl == 0xFF) break;
            if (sl == n) { ti = g.peek(kwSpriteToggleableObjectIndices + 2 * k + 1); break; }
        }
        if (ti != 0xFF) {
            uint16_t fa = extra ? kwExtraToggleableObjectFlags : kwToggleableObjectFlags;
            if ((g.peek(fa + ti / 8) >> (ti % 8)) & 1) continue; // hidden
        }
        int sy = g.peek(kwSpriteStateData2 + n * 16 + 4) - 4, sx = g.peek(kwSpriteStateData2 + n * 16 + 5) - 4;
        if (!G.in(sx, sy)) continue;
        if (n - 1 < (int)M.objs.size()) pic = M.objs[n - 1].sprite; // RAM holds a remapped picture id
        live_objs.push_back({n, sx, sy, pic});
        int i = G.idx(sx, sy);
        if (G.block[i] == 0) G.block[i] = pic == kSpriteBoulder ? 5 : 4;
    }
    // bag, events, party moves
    D.bag.clear();
    int nb = std::min<int>(30, g.peek(kwNumBagItems));
    for (int i = 0; i < nb; i++) D.bag.push_back(g.peek(kwBagItems + i * 2));
    D.events.resize(320);
    for (int i = 0; i < 320; i++) D.events[i] = g.peek(kwEventFlags + i);
    D.party_moves.clear();
    std::map<int, std::string> move_owner;
    int pc = std::min<int>(6, g.peek(kwPartyCount));
    for (int i = 0; i < pc; i++) for (int k = 0; k < 4; k++) {
        int mv = g.peek(kwPartyMons + i * 44 + 8 + k);
        if (mv) { D.party_moves.insert(mv); if (!move_owner.count(mv)) move_owner[mv] = decode(g, kwPartyMonNicks + i * 11, 11); }
    }
    bool surfing = g.peek(kwWalkBikeSurfState) == 2;

    // ---------------- path (every 8 frames)
    if (D.frame - D.last_path_frame >= 8) {
        D.last_path_frame = D.frame;
        auto cond_ok = [&](const std::string& c) {
            size_t p = 0;
            while (p < c.size()) {
                size_t e = c.find(' ', p); if (e == std::string::npos) e = c.size();
                std::string tok = c.substr(p, e - p); p = e + 1;
                if (tok.empty()) continue;
                bool neg = tok[0] == '!'; if (neg) tok = tok.substr(1);
                int v = atoi(tok.c_str() + 1); bool r = false;
                if (tok[0] == 'i') r = has_item(D.bag, v);
                else if (tok[0] == 'e') r = event_set(D.events, v);
                else if (tok[0] == 'm') r = D.party_moves.count(v) > 0;
                if (r == neg) return false;
            }
            return true;
        };
        // which guide blocks apply
        const GuideBlockC* common = nullptr; const GuideBlockC* chosen = nullptr;
        int section = -1;
        for (auto& gm : kGuideMaps) if (gm.map == map) { section = gm.section; break; }
        if (section >= 0) for (auto& b : kGuideBlocks) {
            if (b.section != section) continue;
            if (b.common) { common = &b; if (cond_ok(b.cond) && *b.targets) chosen = &b; continue; }
            if (cond_ok(b.cond)) { chosen = &b; break; }
        }
        D.guide_text.clear(); D.needs_text.clear(); D.route_text.clear(); marks_.clear();
        auto add_text = [&](const char* t) { // paragraphs split on blank lines; single newlines join (the UI wraps)
            std::string s = t; size_t p = 0;
            while (p <= s.size()) { size_t e = s.find("\n\n", p); if (e == std::string::npos) e = s.size(); std::string para = s.substr(p, e - p);
                for (auto& ch : para) if (ch == '\n') ch = ' ';
                if (!para.empty()) D.guide_text.push_back(para); p = e + 2; } };
        std::string needs, marks;
        if (common) { add_text(common->text); needs += common->needs; marks += common->marks; }
        if (chosen && chosen != common) { add_text(chosen->text); needs += std::string(" ") + chosen->needs; if (*chosen->marks) marks += std::string(marks.empty() ? "" : "|") + chosen->marks; }
        // needs
        { size_t p = 0; while (p < needs.size()) { size_t e = needs.find(' ', p); if (e == std::string::npos) e = needs.size(); std::string tok = needs.substr(p, e - p); p = e + 1; if (tok.size() < 2) continue;
            int v = atoi(tok.c_str() + 1);
            if (tok[0] == 'm') {
                std::string mn = kMoves[v]; bool have = D.party_moves.count(v) > 0;
                std::string where; for (auto& hw : kHmWhere) if (mn == hw[0]) where = hw[1];
                D.needs_text.push_back(have ? "OK " + mn + " (" + move_owner[v] + ")" : "NEED " + mn + ": " + where);
            } else {
                bool have = has_item(D.bag, v);
                D.needs_text.push_back(std::string(have ? "OK " : "NEED ") + kItems[v]);
            } } }
        { size_t p = 0; while (p < marks.size()) { size_t e = marks.find('|', p); if (e == std::string::npos) e = marks.size(); std::string tok = marks.substr(p, e - p); p = e + 1;
            int mx, my; char lab[64] = {0}; if (sscanf(tok.c_str(), "%d,%d,%63[^\n]", &mx, &my, lab) == 3) marks_.push_back({mx, my, lab, 0xffff6bd0}); } }

        // live BFS from the player
        Rules strict; strict.water = surfing; strict.gates = has_item(D.bag, 0x30);
        std::vector<int> dist, prev;
        int start = G.idx(std::min(D.x, G.w - 1), std::min(D.y, G.h - 1));
        D.bfs(G, {start}, strict, dist, prev);
        // candidate targets: warps, edges, visible item balls
        D.cands.clear();
        for (size_t k = 0; k < G.warps.size(); k++) {
            const Warp& w = G.warps[k];
            if (!G.in(w.x, w.y) || (w.x == D.x && w.y == D.y)) continue;
            int dm = w.dest_map == 0xFF ? g.peek(kwLastMap) : w.dest_map;
            if (dm == map) continue;
            const char* n = kMaps[dm & 0xFF];
            std::string lab = std::string("Exit to ") + (n && *n ? n : "?");
            bool dup = false; for (auto& c : D.cands) if (c.label == lab && std::abs(c.tx - w.x) + std::abs(c.ty - w.y) <= 2) dup = true;
            if (!dup) D.cands.push_back({lab, w.x, w.y, 0});
        }
        const char* dname[4] = {"north", "south", "west", "east"};
        for (int d = 0; d < 4; d++) if (M.conn[d] >= 0) { const char* n = kMaps[M.conn[d] & 0xFF]; D.cands.push_back({fmt("%s (%s)", n && *n ? n : "?", dname[d]), -1, d, 1}); }
        for (auto& o : live_objs) {
            int slot = o[0];
            if (slot - 1 < (int)M.objs.size() && (M.objs[slot - 1].flags & 0x80)) {
                int it = M.objs[slot - 1].item; const char* n = kItems[it & 0xFF];
                D.cands.push_back({std::string("Item: ") + (n && *n ? n : "?"), o[1], o[2], 0});
            }
        }
        // resolve a target spec into a local goal cell (or edge) + route text
        auto local_goal_for_cell = [&](int tx, int ty) -> int { return G.in(tx, ty) ? G.idx(tx, ty) : -1; };
        int goal = -1; std::string goal_label; std::vector<std::string> route;
        auto try_route = [&](int tmap, int kind, int a, int b) -> bool {
            // kind: 0 any arrival in map, 1 arrive at warp a, 2 reach cell (a,b) in tmap
            if (tmap == map) {
                if (kind != 2) return false;
                int gc = local_goal_for_cell(a, b);
                if (gc < 0) return false;
                std::vector<int> d4, p4; Rules rr; rr.water = true; rr.cut = true; rr.sprites_block = false; rr.boulders_block = false; rr.gates = true;
                if (D.bfs(G, {start}, rr, d4, p4, gc) >= 0) { goal = gc; return true; }
                // not reachable from this part of the map: route out and back in through other floors
            }
            // goal costs per node of tmap
            std::map<int, int> gcost;
            if (kind == 0) { for (size_t k = 0; k < 32; k++) gcost[node(tmap, (int)k)] = 0; for (int d = 0; d < 4; d++) gcost[node(tmap, 36 + d)] = 0; }
            else if (kind == 1) gcost[node(tmap, a)] = 0;
            else {
                Grid tg; if (!D.build_grid(tmap, tg, nullptr) || !tg.in(a, b)) return false;
                Rules rr; rr.water = true; rr.cut = true; rr.sprites_block = false; rr.boulders_block = false; rr.gates = true;
                std::vector<int> d2, p2; int gi = tg.idx(a, b);
                for (size_t k = 0; k < tg.warps.size(); k++) if (tg.in(tg.warps[k].x, tg.warps[k].y)) {
                    int r = D.bfs(tg, {tg.idx(tg.warps[k].x, tg.warps[k].y)}, rr, d2, p2, gi); if (r >= 0) gcost[node(tmap, (int)k)] = r; }
                for (int d = 0; d < 4; d++) if (D.maps[tmap].conn[d] >= 0) { int r = D.bfs(tg, boundary(tg, d), rr, d2, p2, gi); if (r >= 0) gcost[node(tmap, 36 + d)] = r; }
            }
            if (gcost.empty()) return false;
            // sources: exits reachable from the player right now
            std::map<int, int> best; std::map<int, int> from; std::map<int, int> src_cell; // node -> local exit cell (or -2-d for edge)
            typedef std::pair<int, int> PI;
            std::priority_queue<PI, std::vector<PI>, std::greater<PI>> pq;
            auto push_src = [&](int nd, int cost, int cell) { if (!best.count(nd) || cost < best[nd]) { best[nd] = cost; from[nd] = -1; src_cell[nd] = cell; pq.push({cost, nd}); } };
            for (size_t k = 0; k < G.warps.size(); k++) {
                const Warp& w = G.warps[k]; if (!G.in(w.x, w.y) || w.dest_map == map) continue;
                int c = G.idx(w.x, w.y); if (dist[c] < 0) continue;
                int dm = w.dest_map == 0xFF ? g.peek(kwLastMap) : w.dest_map;
                push_src(node(dm, w.dest_warp), c == start ? 3 : dist[c] + 1, c); // standing on it: step off and back on
            }
            for (int d = 0; d < 4; d++) if (M.conn[d] >= 0) {
                int bc = -1; for (int c : boundary(G, d)) if (dist[c] >= 0 && (bc < 0 || dist[c] < dist[bc])) bc = c;
                if (bc >= 0) push_src(node(M.conn[d], 36 + OPP[d]), dist[bc] + 1, bc);
            }
            int best_total = -1, best_node = -1;
            while (!pq.empty()) {
                auto [c, nd] = pq.top(); pq.pop();
                if (c != best[nd]) continue;
                if (best_total >= 0 && c >= best_total) break;
                auto gi = gcost.find(nd);
                if (gi != gcost.end() && (best_total < 0 || c + gi->second < best_total)) { best_total = c + gi->second; best_node = nd; }
                auto it = D.graph.find(nd); if (it == D.graph.end()) continue;
                for (auto& e : it->second) {
                    int nc = c + e.cost;
                    if (!best.count(e.to) || nc < best[e.to]) { best[e.to] = nc; from[e.to] = nd; src_cell[e.to] = src_cell[nd]; pq.push({nc, e.to}); }
                }
            }
            if (getenv("GDBG")) fprintf(stderr, "try_route map %d kind %d (%d,%d): gcost %d, sources %d, best %d\n", tmap, kind, a, b, (int)gcost.size(), (int)src_cell.size(), best_node);
            if (best_node < 0) return false;
            goal = src_cell[best_node];
            for (int nd = best_node; nd >= 0; nd = from.count(nd) ? from[nd] : -1) { const char* n = kMaps[(nd / 40) & 0xFF]; route.push_back(n && *n ? n : "?"); if (from[nd] < 0) break; }
            std::reverse(route.begin(), route.end());
            route.erase(std::unique(route.begin(), route.end()), route.end());
            return true;
        };
        auto resolve = [&](const std::string& tok) -> bool {
            if (tok.empty()) return false;
            int at = map; std::string body = tok; size_t ap = tok.find('@');
            if (ap != std::string::npos) { at = atoi(tok.c_str() + ap + 1); body = tok.substr(0, ap); }
            char k = body[0]; const char* v = body.c_str() + 1;
            if (k == 'M') { int tm = atoi(v); goal_label = std::string("Go to ") + kMaps[tm]; return try_route(tm, 0, 0, 0); }
            if (k == 'W') { int tm, wi; sscanf(v, "%d,%d", &tm, &wi); goal_label = std::string("Go to ") + kMaps[tm]; return try_route(tm, 1, wi, 0); }
            if (k == 'X') { int a, b; sscanf(v, "%d,%d", &a, &b); goal_label = "Go to the marked spot"; return try_route(at, 2, a, b); }
            if (k == 'I' || k == 'S') {
                int id = atoi(v);
                std::string who = k == 'I' ? std::string("Get the ") + kItems[id] : std::string("Go to ") + (*kSpriteNames[id] ? kSpriteNames[id] : "them");
                if (at == map) {
                    for (auto& o : live_objs) {
                        int slot = o[0]; bool match = false;
                        if (k == 'S') match = o[3] == id;
                        else match = slot - 1 < (int)M.objs.size() && (M.objs[slot - 1].flags & 0x80) && M.objs[slot - 1].item == id;
                        if (!match) continue;
                        route.clear(); goal = -1;
                        goal_label = who; if (try_route(map, 2, o[1], o[2])) return true;
                    }
                    return false;
                }
                for (auto& o : D.maps[at].objs) {
                    bool match = k == 'S' ? o.sprite == id : ((o.flags & 0x80) && o.item == id);
                    if (!match) continue;
                    route.clear(); goal = -1;
                    goal_label = who + " (" + kMaps[at] + ")";
                    if (try_route(at, 2, o.x, o.y)) return true;
                }
                return false;
            }
            return false;
        };
        bool found = false;
        if (D.manual > 0 && D.manual <= (int)D.cands.size()) {
            auto& c = D.cands[D.manual - 1];
            goal_label = c.label;
            if (c.kind == 0) { goal = G.idx(c.tx, c.ty); found = true; }
            else { int bc = -1; for (int cc : boundary(G, c.ty)) if (dist[cc] >= 0 && (bc < 0 || dist[cc] < dist[bc])) bc = cc; if (bc < 0) { auto bb = boundary(G, c.ty); if (!bb.empty()) bc = bb[bb.size() / 2]; } goal = bc; found = bc >= 0; }
        } else if (chosen) {
            std::string tg = chosen->targets; size_t p = 0;
            if (getenv("GDBG")) fprintf(stderr, "chosen targets '%s' cands %d objs %d\n", chosen->targets, (int)D.cands.size(), (int)live_objs.size());
            while (p < tg.size() && !found) { size_t e = tg.find(' ', p); if (e == std::string::npos) e = tg.size(); route.clear(); goal = -1; found = resolve(tg.substr(p, e - p)); p = e + 1; }
        }
        D.route_text = route;
        target_label_ = found ? goal_label : (section >= 0 ? "" : "No guide target here (T cycles exits/items)");
        // final local path
        path_.clear(); D.needs_found = 0; D.status.clear();
        if (found && goal >= 0) {
            std::vector<int> d2, p2;
            int r = D.bfs(G, {start}, strict, d2, p2, goal);
            if (r < 0) {
                Rules relaxed; relaxed.water = true; relaxed.cut = true; relaxed.sprites_block = false; relaxed.boulders_block = false; relaxed.gates = true;
                r = D.bfs(G, {start}, relaxed, d2, p2, goal);
                if (r >= 0) {
                    for (int c = goal; c >= 0 && c != start; c = p2[c]) {
                        int b = G.block[c];
                        if (b == 2 && !surfing) D.needs_found |= N_SURF;
                        if (b == 3) D.needs_found |= N_CUT;
                        if (b == 5) D.needs_found |= N_BOULDER;
                        if (b == 4 && c != goal) D.needs_found |= N_NPC;
                        if (b == 6) D.needs_found |= N_GATE;
                    }
                    if (!D.needs_found) D.status = "Blocked: a gate or switch may be closed";
                }
                else D.status = "No path from here (blocked gate, switch or missing HM)";
            }
            if (r >= 0) {
                std::vector<int> cells;
                for (int c = goal; c >= 0; c = p2[c]) { cells.push_back(c); if (c == start) break; for (auto it = D.trail[c].rbegin(); it != D.trail[c].rend(); ++it) cells.push_back(*it); }
                std::reverse(cells.begin(), cells.end());
                for (int c : cells) { path_.push_back({c % G.w, c / G.w}); if (G.block[c] == 6) D.needs_found |= N_GATE; }
            }
            overlay_target_x = goal % G.w; overlay_target_y = goal / G.w;
        } else { overlay_target_x = overlay_target_y = -1; }
        D.path = path_;
    }

    // ---------------- overlay camera
    overlay_.clear(); overlay_ok_ = false;
    int walk = g.peek(kwWalkCounter);
    int scx = g.peek(0xFF43), scy = g.peek(0xFF42);
    if (walk == 0 || !D.anchored || D.anchor_map != map) {
        if (walk == 0) { D.anchor_cam_x = (D.x - 4) * 16; D.anchor_cam_y = (D.y - 4) * 16; D.anchor_scx = scx; D.anchor_scy = scy; D.anchor_map = map; D.anchored = true; }
        else return;
    }
    if (!guide_on) return;
    // hide while a text box or menu is open
    for (int i = 0; i < 360; i++) { uint8_t t = g.peek(kwTileMap + i); if (t >= 0x79 && t <= 0x7E) return; }
    int camx = D.anchor_cam_x + (int8_t)(uint8_t)(scx - D.anchor_scx), camy = D.anchor_cam_y + (int8_t)(uint8_t)(scy - D.anchor_scy);
    for (size_t i = 1; i < path_.size(); i++) {
        int sx = path_[i].first * 16 - camx + 8, sy = path_[i].second * 16 - camy + 8;
        if (sx >= -8 && sy >= -8 && sx < 168 && sy < 152) overlay_.push_back({sx, sy});
    }
    overlay_ok_ = true;
    if (overlay_target_x >= 0) { overlay_target_px = overlay_target_x * 16 - camx + 8; overlay_target_py = overlay_target_y * 16 - camy + 8; }
}

void Assist::battle_panel(Panel& p) const { p = d_->battle; }
void Assist::party_panel(Panel& p) const { p = d_->party; }
void Assist::route_panel(Panel& p) const { p = d_->route; }
void Assist::dex_panel(Panel& p) const { p = d_->dex; }

void Assist::cheats_panel(Panel& p) const {
    p = Panel(); p.title = "Quick cheats"; p.accent = 0xffc94d;
    for (size_t i = 0; i < quick_names.size(); i++) {
        Line l; bool on = i < quick_on.size() && quick_on[i];
        l.segs = {{on ? "[x] " : "[ ] ", on ? C_GOOD : C_DIM}, {quick_names[i], on ? C_HEAD : C_TEXT}};
        l.action = (int)i; l.on = on;
        p.lines.push_back(l);
    }
    if (quick_names.empty()) { Line l; l.segs = {{"No cheats pinned (Shift+F4)", C_DIM}}; p.lines.push_back(l); }
}

void Assist::guide_panel(Panel& p) const {
    const Impl& D = *d_;
    p = Panel(); p.title = "Guide"; p.accent = C_PATH;
    if (!target_label_.empty()) { Line l; l.segs = {{target_label_, C_PATH}}; p.lines.push_back(l); }
    if (D.route_text.size() > 0) {
        Line l; l.segs.push_back({"Route: ", C_DIM});
        for (size_t i = 0; i < D.route_text.size(); i++) { if (i > 0) l.segs.push_back({" > ", C_DIM}); l.segs.push_back({D.route_text[i], C_TEXT}); }
        p.lines.push_back(l);
    }
    if (path_.size() == 1 && !D.route_text.empty()) { Line l; l.segs = {{"Step off and back onto the stairs/ladder you're on", C_PATH}}; p.lines.push_back(l); }
    else if (!path_.empty()) { Line l; l.segs = {{fmt("%d steps on this floor", (int)path_.size() - 1), C_DIM}}; p.lines.push_back(l); }
    if (D.needs_found & N_SURF) { Line l; l.segs = {{"Path needs SURF here", C_BAD}}; p.lines.push_back(l); }
    if (D.needs_found & N_CUT) { Line l; l.segs = {{"Path needs CUT (small tree)", C_BAD}}; p.lines.push_back(l); }
    if (D.needs_found & N_BOULDER) { Line l; l.segs = {{"A boulder is in the way (STRENGTH)", C_BAD}}; p.lines.push_back(l); }
    if (D.needs_found & N_GATE) { Line l; bool ck = std::find(D.bag.begin(), D.bag.end(), 0x30) != D.bag.end(); l.segs = {{ck ? "Locked gate on the path: face it and press A (CARD KEY)" : "A locked gate is in the way: you need the CARD KEY (Silph Co 5F)", ck ? C_WARN : C_BAD}}; p.lines.push_back(l); }
    if (D.needs_found & N_NPC) { Line l; l.segs = {{"Someone is standing in the way", C_WARN}}; p.lines.push_back(l); }
    if (!D.status.empty()) { Line l; l.segs = {{D.status, C_WARN}}; p.lines.push_back(l); }
    for (auto& n : D.needs_text) { Line l; bool ok = n.rfind("OK ", 0) == 0; l.segs = {{ok ? n : n, ok ? C_GOOD : C_BAD}}; p.lines.push_back(l); }
    for (auto& t : D.guide_text) { Line l; l.segs = {{t, C_TEXT}}; p.lines.push_back(l); }
    Line h; h.segs = {{"G: path on/off  T: next target  Shift+T: suggested", C_DIM}}; p.lines.push_back(h);
}

namespace {
std::string jesc(const std::string& s) {
    std::string o; for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; o += c; } else if ((unsigned char)c < 32) o += ' '; else o += c; } return o;
}
} // namespace

std::string panel_json(const Panel& p) {
    std::string o = "{\"title\":\"" + jesc(p.title) + "\",\"accent\":" + std::to_string(p.accent) + ",\"lines\":[";
    for (size_t i = 0; i < p.lines.size(); i++) {
        const Line& l = p.lines[i];
        if (i) o += ",";
        o += "{\"s\":[";
        for (size_t k = 0; k < l.segs.size(); k++) { if (k) o += ","; o += "[\"" + jesc(l.segs[k].t) + "\"," + std::to_string(l.segs[k].c) + "]"; }
        o += "]";
        if (l.action >= 0) o += ",\"a\":" + std::to_string(l.action) + ",\"on\":" + (l.on ? "true" : "false");
        if (l.bar >= 0) o += fmt(",\"bar\":%.3f,\"barc\":%u", l.bar, l.barc);
        o += "}";
    }
    return o + "]}";
}

std::string Assist::json() const {
    if (!ok_) return "{\"ok\":false}";
    Panel a, b, c, q, gd;
    battle_panel(a); party_panel(b); route_panel(c); cheats_panel(q); guide_panel(gd);
    std::string o = "{\"ok\":true,\"battle\":" + std::string(battle_ ? "true" : "false");
    o += ",\"panels\":{\"battle\":" + panel_json(a) + ",\"party\":" + panel_json(b) + ",\"area\":" + panel_json(c) + ",\"cheats\":" + panel_json(q) + ",\"guide\":" + panel_json(gd) + ",\"dex\":" + panel_json(d_->dex) + ",\"card\":" + panel_json(battle_ ? d_->card : Panel()) + "}";
    o += fmt(",\"map\":{\"serial\":%d,\"w\":%d,\"h\":%d,\"px\":%d,\"py\":%d}", map_serial_, map_px_w(), map_px_h(), px_, py_);
    o += ",\"path\":["; for (size_t i = 0; i < path_.size(); i++) o += (i ? "," : "") + fmt("[%d,%d]", path_[i].first, path_[i].second); o += "]";
    o += ",\"marks\":["; for (size_t i = 0; i < marks_.size(); i++) o += (i ? "," : "") + fmt("[%d,%d,\"%s\"]", marks_[i].x, marks_[i].y, jesc(marks_[i].label).c_str()); o += "]";
    o += std::string(",\"overlay_ok\":") + (overlay_ok_ ? "true" : "false") + ",\"overlay\":[";
    for (size_t i = 0; i < overlay_.size(); i++) o += (i ? "," : "") + fmt("[%d,%d]", overlay_[i].first, overlay_[i].second);
    o += "]" + fmt(",\"target\":[%d,%d]", overlay_target_px, overlay_target_py) + "}";
    return o;
}

// ---------------- live editor bridge (PKHeX-style editor works on a save image) ----------------
// The game's own SaveGame copies these WRAM blocks to SRAM; we do the same to build a save image
// of the game as it is right now, and copy edited blocks back.
namespace {
struct Block { uint32_t sram; uint16_t wram; uint16_t len; bool back; };
#define kBlocks live_blocks()
std::array<Block, 5> live_blocks() { return {{
    {0x2598, kwPlayerName, 11, true},         // sPlayerName  <- wPlayerName
    {0x25A3, kwMainDataStart, 0x789, true},   // sMainData    <- wMainDataStart..wMainDataEnd
    {0x2D2C, kwSpriteStateData1, 0x200, false}, // sSpriteData <- wSpriteDataStart (image only)
    {0x2F2C, kwPartyDataStart, 0x194, true},  // sPartyData   <- wPartyDataStart..wPartyDataEnd
    {0x30C0, kwBoxDataStart, 0x462, true},    // sCurBoxData  <- wBoxDataStart..wBoxDataEnd
}}; }
}

std::vector<uint8_t> Assist::live_image(gb::GameBoy& g) const {
    std::vector<uint8_t> img = g.cart.ram();
    if (img.size() < 0x8000) img.resize(0x8000, 0xFF);
    img.resize(0x8000);
    for (auto& b : kBlocks) for (int i = 0; i < b.len; i++) img[b.sram + i] = g.peek((uint16_t)(b.wram + i));
    // main-data checksum so editors see a valid save
    unsigned sum = 0; for (uint32_t i = 0x2598; i < 0x3523; i++) sum += img[i];
    img[0x3523] = (uint8_t)~sum;
    return img;
}

std::string Assist::live_apply(gb::GameBoy& g, const std::vector<uint8_t>& img) {
    if (!ok_) return "This game is not supported by the editor.";
    if (img.size() < 0x8000) return "Bad editor data.";
    if (g.peek(kwIsInBattle)) return "Finish the battle first, then apply.";
    for (auto& b : kBlocks) if (b.back) for (int i = 0; i < b.len; i++) g.poke((uint16_t)(b.wram + i), img[b.sram + i]);
    auto& ram = g.cart.ram();
    // PC boxes 1-12 live in SRAM banks 2 and 3 (with their checksums)
    for (size_t i = 0x4000; i < 0x8000 && i < ram.size(); i++) if (ram[i] != img[i]) { ram[i] = img[i]; g.cart.ram_dirty = true; }
    return "";
}

std::string Assist::editor_data_json() const {
    const Impl& D = *d_;
    auto up = [](std::string t) {
        if (t == "Nidoran F") return std::string("NIDORAN\u2640");
        if (t == "Nidoran M") return std::string("NIDORAN\u2642");
        for (auto& c : t) c = (char)toupper((unsigned char)c);
        return jesc(t);
    };
    std::string o = "{\"species\":{";
    bool first = true;
    for (int sp = 1; sp < 256; sp++) {
        const auto& m = D.mons[sp]; if (!m.dex || !kSpecies[sp] || !*kSpecies[sp]) continue;
        o += (first ? "" : ",") + fmt("\"%d\":{\"name\":\"", sp) + up(kSpecies[sp]) + fmt("\",\"dex\":%d,\"stats\":[%d,%d,%d,%d,%d],\"types\":[%d,%d],\"growth\":%d,\"catch\":%d,\"l1\":[%d,%d,%d,%d]}",
            m.dex, m.hp, m.atk, m.def, m.spd, m.spc, m.t1, m.t2, m.growth, m.catchr, m.l1[0], m.l1[1], m.l1[2], m.l1[3]);
        first = false;
    }
    o += "},\"moves\":{"; first = true;
    for (int i = 1; i < 256; i++) {
        if (!kMoves[i] || !*kMoves[i] || !D.moves[i].pp) continue;
        const auto& mv = D.moves[i];
        const char* tn = kTypes[mv.type & 0x1F];
        o += (first ? "" : ",") + fmt("\"%d\":{\"name\":\"", i) + up(kMoves[i]) + fmt("\",\"power\":%d,\"type\":\"%s\",\"acc\":%d,\"pp\":%d}", mv.power, tn ? jesc(up(tn)).c_str() : "", mv.acc, mv.pp);
        first = false;
    }
    o += "},\"items\":{"; first = true;
    for (int i = 1; i < 256; i++) { if (!kItems[i] || !*kItems[i]) continue; o += (first ? "" : ",") + fmt("\"%d\":\"", i) + up(kItems[i]) + "\""; first = false; }
    o += "},\"types\":{"; first = true;
    for (int i = 0; i < 32; i++) { if (!kTypes[i] || !*kTypes[i]) continue; o += (first ? "" : ",") + fmt("\"%d\":\"", i) + up(kTypes[i]) + "\""; first = false; }
    o += "},\"game\":\"" + jesc(std::string(variant_ == 1 ? "Kestrel Blue" : variant_ == 0 ? "PureBlue" : S1.f_kRMapHeaderPointers == kSyms_yellow.f_kRMapHeaderPointers ? "Pokemon Yellow" : "Pokemon Red/Blue")) + "\"}";
    return o;
}

} // namespace gen1
namespace gen1 {
std::string assist_debug(const Assist::Impl& D, int m) {
    const auto& mi = D.maps[m];
    char b[256]; snprintf(b, sizeof b, "map %d valid %d ts %d w %d h %d bank %02x blocks %04x warps %d objs %d", m, mi.valid, mi.tileset, mi.w, mi.h, mi.bank, mi.blocks, (int)mi.warps.size(), (int)mi.objs.size());
    return b;
}
std::string Assist::debug(int m) const {
    std::string o = assist_debug(*d_, m);
    if (getenv("GRID")) { Grid g; d_->build_grid(m, g, nullptr); for (int y = 0; y < g.h; y++) { o += "\n"; for (int x = 0; x < g.w; x++) { int i = g.idx(x, y); o += g.warp_at[i] >= 0 ? 'W' : ".#~TSBG"[g.block[i]]; } }
        Rules r; r.water = true; r.cut = true; r.sprites_block = false; r.boulders_block = false; std::vector<int> dist, prev;
        d_->bfs(g, {g.idx(g.warps[0].x, g.warps[0].y)}, r, dist, prev);
        o += "\n"; for (int y = 0; y < g.h; y++) { o += "\n"; for (int x = 0; x < g.w; x++) o += dist[g.idx(x, y)] >= 0 ? '+' : ' '; } }
    for (int k = 0; k < 40; k++) { auto it = d_->graph.find(m * 40 + k); if (it == d_->graph.end()) continue; o += "\n  node " + std::to_string(k) + " ->"; for (auto& e : it->second) o += " " + std::to_string(e.to / 40) + ":" + std::to_string(e.to % 40) + "(" + std::to_string(e.cost) + ")"; }
    return o;
}
}

// ---------------------------------------------------------------- tap / click to walk
namespace gen1 {
namespace {
const uint8_t kBtnRight = 0x01, kBtnLeft = 0x02, kBtnUp = 0x04, kBtnDown = 0x08; // gb::Btn* d-pad bits
const int kDX4[4] = {0, 0, -1, 1}, kDY4[4] = {1, -1, 0, 0};
bool text_or_menu(gb::GameBoy& g) {
    for (int i = 0; i < 360; i++) { uint8_t t = g.peek(kwTileMap + i); if (t >= 0x79 && t <= 0x7E) return true; }
    return false;
}
} // namespace

// camera (map pixel of the screen's top-left), exact also mid-step
bool Assist::walk_cam(gb::GameBoy& g, int& camx, int& camy) {
    Impl& D = *d_;
    int map = g.peek(kwCurMap);
    int scx = g.peek(0xFF43), scy = g.peek(0xFF42);
    if (g.peek(kwWalkCounter) == 0) { camx = (g.peek(kwXCoord) - 4) * 16; camy = (g.peek(kwYCoord) - 4) * 16; return true; }
    if (!D.anchored || D.anchor_map != map) return false;
    camx = D.anchor_cam_x + (int8_t)(uint8_t)(scx - D.anchor_scx); camy = D.anchor_cam_y + (int8_t)(uint8_t)(scy - D.anchor_scy);
    return true;
}

std::string Assist::walk_to(gb::GameBoy& g, int sx, int sy) {
    if (!ok_) return "Tap to walk works in Pokémon Red/Blue based games";
    Impl& D = *d_;
    if (battle_) return "Not during a battle";
    if (text_or_menu(g) || g.peek(kwJoyIgnore) || (g.peek(kwStatusFlags5) & 0x80)) return "Close the menu or text first";
    int map = g.peek(kwCurMap);
    if (D.cur_map != map || D.grid.w == 0) return "Not on the map right now";
    int camx, camy;
    if (!walk_cam(g, camx, camy)) return "Wait for the step to finish";
    int gx = (camx + sx) >> 4, gy = (camy + sy) >> 4;
    if ((camx + sx) < 0) gx = -1; if ((camy + sy) < 0) gy = -1;
    int px = g.peek(kwXCoord), py = g.peek(kwYCoord);
    bool still = g.peek(kwWalkCounter) == 0;
    // second tap: do what the hint offered
    if (D.pend.act && still && D.pend.map == map && D.pend.px == px && D.pend.py == py)
        for (int i = 0; i < D.pend.n; i++) if (D.pend.cx[i] == gx && D.pend.cy[i] == gy) return run_pending(g);
    D.pend = Impl::Pend();
    if (!D.grid.in(gx, gy)) { // just past the edge, next to an exit mat: that mat
        int cx = std::max(0, std::min(D.grid.w - 1, gx)), cy = std::max(0, std::min(D.grid.h - 1, gy));
        if (std::abs(cx - gx) + std::abs(cy - gy) == 1 && D.grid.warp_at[D.grid.idx(cx, cy)] >= 0) { gx = cx; gy = cy; }
        else return "That's off the map";
    }
    D.wk = Impl::Walk(); D.wk.gx = gx; D.wk.gy = gy; D.wk.map = map;
    walk_status.clear();
    if (gx == px && gy == py) { if (offer(g)) return walk_status; return "That's where you are"; }
    walk_on_ = true; D.mac.mode = 0;
    if (!walk_plan(g)) { walk_on_ = false; return walk_status; }
    if (D.wk.end_x == px && D.wk.end_y == py && !D.wk.face) { walk_on_ = false; if (offer(g)) return walk_status; return "Can't get any closer from here"; }
    D.wk.last_x = px; D.wk.last_y = py;
    return "";
}

namespace {
const uint8_t kBtnA = 16, kBtnB = 32, kBtnStart = 128;
const uint8_t kMoveCut = 0x0F, kMoveSurf = 0x39;
int dir_key(int d) { return d == 0 ? kBtnDown : d == 1 ? kBtnUp : d == 2 ? kBtnLeft : d == 3 ? kBtnRight : 0; } // 0 S 1 N 2 W 3 E
int face_of(int d) { return d == 0 ? 0 : d == 1 ? 4 : d == 2 ? 8 : 0xC; }
const int kDX[4] = {0, 0, -1, 1}, kDY[4] = {1, -1, 0, 0};
enum { A_NONE, A_EXIT, A_CUT, A_STRENGTH, A_SURF, A_TALK };
const char* verb1(int a) {
    switch (a) { case A_EXIT: return "Tap again to leave"; case A_CUT: return "Tap again to use Cut"; case A_STRENGTH: return "Tap again to use Strength";
    case A_SURF: return "Tap again to Surf"; case A_TALK: return "Tap again to talk"; }
    return "";
}
bool find_cursor(gb::GameBoy& g, int& col, int& row) {
    for (int i = 0; i < 360; i++) if (g.peek(kwTileMap + i) == 0xED) { col = i % 20; row = i / 20; return true; }
    return false;
}
// a Gen 1 word in the tile map right of column c0: returns its row or -1
int find_word(gb::GameBoy& g, const std::string& w, int c0) {
    std::vector<uint8_t> t;
    for (unsigned char ch : w) t.push_back(ch == 0xE9 ? 0xBA : ch == ' ' ? 0x7F : (uint8_t)(0x80 + (ch - 'A')));
    for (int r = 0; r < 18; r++) for (int c = std::max(0, c0); c + (int)t.size() <= 20; c++) {
        bool ok = true;
        for (size_t k = 0; k < t.size() && ok; k++) ok = g.peek(kwTileMap + r * 20 + c + k) == t[k];
        if (!ok) continue;
        int after = c + (int)t.size() < 20 ? g.peek(kwTileMap + r * 20 + c + t.size()) : 0x7F;
        if (after == 0x7F || (after >= 0x79 && after <= 0x7E)) return r;
    }
    return -1;
}
int party_with_move(gb::GameBoy& g, int move) {
    int pc = std::min<int>(6, g.peek(kwPartyCount));
    for (int i = 0; i < pc; i++) for (int k = 0; k < 4; k++) if (g.peek(kwPartyMons + i * 0x2C + 8 + k) == move) return i;
    return -1;
}
} // namespace

// After a walk or a tap on the player: if there's something to do here, remember it and say so.
bool Assist::offer(gb::GameBoy& g) {
    Impl& D = *d_; auto& W = D.wk;
    D.pend = Impl::Pend();
    int x = g.peek(kwXCoord), y = g.peek(kwYCoord), map = g.peek(kwCurMap);
    if (!D.grid.in(x, y)) return false;
    int act = W.act, dir = 0, tx = W.ax, ty = W.ay;
    if (act) {
        int ddx = tx - x, ddy = ty - y, md = std::abs(ddx) + std::abs(ddy);
        dir = ddx > 0 ? 3 : ddx < 0 ? 2 : ddy > 0 ? 0 : 1;
        if (!(md == 1 || (md == 2 && act == A_TALK && (ddx == 0 || ddy == 0)))) act = 0;
    }
    if (!act && D.grid.warp_at[D.grid.idx(x, y)] >= 0) {
        act = A_EXIT;
        dir = y == D.grid.h - 1 ? 0 : x == 0 ? 2 : x == D.grid.w - 1 ? 3 : y == 0 ? 1 : 0;
        tx = x + kDX[dir]; ty = y + kDY[dir];
    }
    if (!act) return false;
    if (act == A_CUT && party_with_move(g, kMoveCut) < 0) { walk_status = "No Pokémon in your party knows Cut"; return false; }
    if (act == A_SURF && party_with_move(g, kMoveSurf) < 0) { walk_status = "No Pokémon in your party knows Surf"; return false; }
    auto& P = D.pend; P.act = act; P.dir = dir; P.map = map; P.px = x; P.py = y;
    auto add = [&](int ax, int ay) { for (int i = 0; i < P.n; i++) if (P.cx[i] == ax && P.cy[i] == ay) return; if (P.n < 3) { P.cx[P.n] = ax; P.cy[P.n] = ay; P.n++; } };
    add(W.gx, W.gy); add(tx, ty); add(x, y);
    walk_status = verb1(act);
    return true;
}

// End of a walk: people, PCs and signs are talked to / read straight away (harmless, and what a tap on them
// means); doors and HMs wait for the second tap.
void Assist::arrived(gb::GameBoy& g) {
    if (offer(g) && d_->pend.act == A_TALK) run_pending(g);
}

std::string Assist::run_pending(gb::GameBoy& g) {
    Impl& D = *d_; Impl::Pend P = D.pend; D.pend = Impl::Pend();
    auto& M = D.mac; M = Impl::Mac();
    M.act = P.act; M.dir = P.dir; M.map = g.peek(kwCurMap);
    walk_status.clear(); walk_on_ = true; walk_marker_x = walk_marker_y = -999;
    bool facing_ok = g.peek(kwPlayerFacing) == face_of(P.dir);
    switch (P.act) {
    case A_EXIT: M.mode = 2; break;
    case A_TALK: M.mode = 1; M.key = kBtnA; break;
    case A_STRENGTH: M.mode = 3; break; // A (Kestrel Blue turns Strength on), text, then push
    case A_CUT: case A_SURF: {
        int i = party_with_move(g, P.act == A_CUT ? kMoveCut : kMoveSurf);
        M.mode = 5;
        M.steps = {{1, ""}, {2, "POK\xE9MON"}, {3, std::to_string(1 + 2 * i)}, {2, P.act == A_CUT ? "CUT" : "SURF"}};
        break; }
    }
    if (!facing_ok && P.act != A_EXIT) { M.key = dir_key(P.dir); M.left = 2; M.wait = 8; } // turn first
    return "";
}

// One tap: on the map walk (or do the offered action); in a menu or battle move the ▶ to the option
// tapped and press A; in plain text press A.
std::string Assist::tap(gb::GameBoy& g, int sx, int sy) {
    if (!ok_) return "Tap to walk works in Pokémon Red/Blue based games";
    Impl& D = *d_;
    bool busy = battle_ || text_or_menu(g);
    if (!busy) return walk_to(g, sx, sy);
    if (g.peek(kwWalkCounter)) return "";
    walk_status.clear(); walk_on_ = true; D.mac = Impl::Mac(); walk_marker_x = walk_marker_y = -999;
    int c, r;
    if (find_cursor(g, c, r)) {
        D.mac.mode = 6; D.mac.tx = sx / 8; D.mac.ty = sy / 8;
        int& ty = D.mac.ty;
        // two-row entries: the party list has the ▶ on each Pokémon's HP row (name above it), item lists (bag, PC,
        // shops) on the item's name row (amount below it). A tap anywhere on an entry picks that entry.
        if (c == 0 && (r & 1) && r <= 11 && ty <= 11) ty |= 1;
        else if (c == 5 && !(r & 1) && r >= 4 && r <= 10 && ty >= 4 && ty <= 11) ty &= ~1;
    }
    else { D.mac.mode = 1; D.mac.key = kBtnA; }
    return "";
}

// Long press / right-click on an item in the bag: its name if it can be tossed from here, else "".
std::string Assist::toss_name(gb::GameBoy& g, int sx, int sy) {
    if (!ok_ || battle_ || !text_or_menu(g)) return "";
    int c, r;
    if (!find_cursor(g, c, r) || c != 5 || (r & 1) || r < 4 || r > 10) return "";
    int ty = (sy / 8) & ~1;
    if (ty < 4 || ty > 10) return "";
    std::string n = decode(g, kwTileMap + ty * 20 + 6, 13);
    while (!n.empty() && n.back() == ' ') n.pop_back();
    if (n.empty() || n == "CANCEL") return "";
    return n;
}

// Toss that item, all of it: ▶ to it, A, TOSS, how many = all, YES, close the message.
std::string Assist::toss(gb::GameBoy& g, int sx, int sy) {
    std::string n = toss_name(g, sx, sy);
    if (n.empty()) return "Long-press an item in the bag to toss it";
    Impl& D = *d_; auto& M = D.mac; M = Impl::Mac();
    M.mode = 5; M.act = 99;
    M.steps = {{3, std::to_string((sy / 8) & ~1)}, {2, "TOSS"}, {5, ""}, {6, ""}, {2, "YES"}};
    walk_status.clear(); walk_on_ = true; walk_marker_x = walk_marker_y = -999;
    return "";
}

// ▶ closed loop toward (M.tx, M.ty). Returns a key to hold, 0 = wait, sets done (1 reached, -1 failed).
static uint8_t cursor_step(gb::GameBoy& g, Assist::Impl::Mac& M, int& done) {
    done = 0;
    int c, r;
    if (M.cphase == 1) { if (++M.cframes <= 2) return (uint8_t)M.ckey; M.cphase = 2; M.cframes = 0; return 0; }
    bool have = find_cursor(g, c, r);
    if (M.cphase == 2) {
        ++M.cframes;
        bool moved = have && (c != M.lcol || r != M.lrow);
        if (!moved && M.cframes < 16) return 0;
        if (moved && M.cframes < 3) return 0;
        M.cphase = 0;
        bool vert = M.ckey == kBtnUp || M.ckey == kBtnDown;
        if (M.back) { M.back = false; M.vdone = true; }
        else if (!moved) { if (vert) M.vdone = true; else M.hdone = true; }
        else if (vert) {
            int od = M.ty - M.lrow, nd = M.ty - r;
            if (nd == 0 || (od > 0) != (nd > 0)) M.vdone = true;
            else if (std::abs(nd) > std::abs(od)) { M.back = true; M.ckey = M.ckey == kBtnUp ? kBtnDown : kBtnUp; M.cphase = 1; M.cframes = 1; M.lcol = c; M.lrow = r; return (uint8_t)M.ckey; } // wrapped: go back
        }
        return 0;
    }
    if (!have) { if (++M.cframes > 40) done = -1; return 0; }
    M.cframes = 0;
    uint8_t k = 0;
    if (!M.vdone && r != M.ty) k = M.ty > r ? kBtnDown : kBtnUp;
    else { M.vdone = true; if (!M.hdone) { if (M.tx < c) k = kBtnLeft; else if (M.tx > c + 5) k = kBtnRight; else M.hdone = true; } }
    if (!k) { done = 1; return 0; }
    if (++M.cpress > 24) { done = -1; return 0; }
    M.ckey = k; M.cphase = 1; M.cframes = 1; M.lcol = c; M.lrow = r;
    return k;
}

uint8_t Assist::mac_buttons(gb::GameBoy& g) {
    Impl& D = *d_; auto& M = D.mac;
    M.frame++;
    if (M.left > 0) { M.left--; return (uint8_t)M.key; }
    if (M.wait > 0) { M.wait--; if (M.wait == 0) M.key = 0; return 0; }
    auto finish = [&](const char* why) { walk_on_ = false; walk_status = why; M.mode = 0; };
    switch (M.mode) {
    case 1: // press one key
        if (M.presses++ == 0) { M.left = 3; return (uint8_t)M.key; }
        finish(""); return 0;
    case 2: // hold toward the exit until the map changes
        if (g.peek(kwCurMap) != M.map) { finish(""); return 0; }
        if (M.frame > 60) { finish("Can't leave this way"); return 0; }
        return (uint8_t)dir_key(M.dir);
    case 3: case 4: { // A, A through the text; then (Strength) push
        bool busy = text_or_menu(g) || g.peek(kwJoyIgnore);
        if (M.presses == 0) { M.presses = 1; M.key = kBtnA; M.left = 3; M.calm = 0; M.wait = 0; return kBtnA; }
        if (M.mode == 4) { // pushing
            if (++M.calm > 24) { finish(""); D.wk.act = A_STRENGTH; D.wk.ax = g.peek(kwXCoord) + kDX[M.dir]; D.wk.ay = g.peek(kwYCoord) + kDY[M.dir]; D.wk.gx = D.wk.ax; D.wk.gy = D.wk.ay; if (D.grid.in(D.wk.ax, D.wk.ay) && D.grid.block[D.grid.idx(D.wk.ax, D.wk.ay)] == 5 && offer(g)) walk_status = "Tap again to push"; return 0; }
            return (uint8_t)dir_key(M.dir);
        }
        if (!busy) { if (++M.calm > 20) { if (M.act == A_STRENGTH) { M.mode = 4; M.calm = 0; } else finish(""); } return 0; }
        M.calm = 0;
        if (++M.presses > 10) { finish(""); return 0; }
        M.key = kBtnA; M.left = 2; M.wait = 24; return kBtnA;
    }
    case 5: { // menu script
        if (M.step >= M.steps.size() && M.act == 99) { // tossed: close "Threw away ..." and stay in the bag
            ++M.calm;
            if (M.presses == 0 && M.calm >= 8 && (g.peek(kwTileMap + 16 * 20 + 18) == 0xEE || M.calm > 300)) { M.presses = 1; M.calm = 0; M.key = kBtnA; M.left = 3; return kBtnA; }
            if (M.presses && M.calm > 15) finish("");
            return 0;
        }
        if (M.step >= M.steps.size()) { // wait for the menus to close and the move to play
            if (!text_or_menu(g) && !g.peek(kwJoyIgnore)) { if (++M.calm > 30) finish(""); } else { M.calm = 0; if (M.frame > 900) finish(""); }
            return 0;
        }
        auto& st = M.steps[M.step];
        if (st.first == 6) { // text waiting for A (▼): let it print (any text speed), then A
            ++M.calm;
            bool prompt = g.peek(kwTileMap + 16 * 20 + 18) == 0xEE;   // the ▼ in the text box corner
            int c, r; bool yes_up = find_cursor(g, c, r) && find_word(g, "YES", c + 1) >= 0;
            if (yes_up) { M.step++; M.sphase = 0; M.calm = 0; return 0; }   // no prompt in this version: on to YES
            if ((!prompt || M.calm < 8) && M.calm < 300) return 0;
            M.step++; M.sphase = 0; M.calm = 0; M.key = kBtnA; M.left = 3; M.wait = 12; return kBtnA;
        }
        if (st.first == 5) { // "how many?": Down from 1 wraps to all of them, then A
            if (M.sphase == 0) { if (++M.calm < 30) return 0; M.sphase = 1; M.key = kBtnDown; M.left = 3; M.wait = 12; return kBtnDown; }
            M.step++; M.sphase = 0; M.calm = 0; M.key = kBtnA; M.left = 3; M.wait = 12; return kBtnA;
        }
        if (st.first == 1) { M.step++; M.key = kBtnStart; M.left = 3; M.sphase = 0; M.calm = 0; return kBtnStart; }
        if (M.sphase == 0) { // wait for the menu (▶ and the word) to show
            int c, r;
            bool ready = find_cursor(g, c, r) && (st.first == 3 || find_word(g, st.second, c + 1) >= 0);
            if (!ready) { if (++M.calm > 120) { finish("Couldn't open the menu"); M.mode = 0; } return 0; }
            if (++M.sphase, true) { M.tx = c + 1; M.ty = st.first == 3 ? std::atoi(st.second.c_str()) : find_word(g, st.second, c + 1); M.cphase = 0; M.cframes = 0; M.cpress = 0; M.vdone = M.hdone = false; M.back = false; M.hdone = true; }
            return 0;
        }
        int done; uint8_t k = cursor_step(g, M, done);
        if (done < 0) { finish("Couldn't use the move from the menu"); return 0; }
        if (done > 0) { M.step++; M.sphase = 0; M.calm = 0; M.key = kBtnA; M.left = 3; M.wait = 6; return kBtnA; }
        return k;
    }
    case 6: { // tap in a menu: ▶ to the tapped option, then A
        int done; uint8_t k = cursor_step(g, M, done);
        if (done < 0) { finish(""); return 0; }
        if (done > 0) { M.mode = 1; M.key = kBtnA; M.presses = 0; return 0; }
        return k;
    }
    }
    finish(""); return 0;
}

bool Assist::walk_plan(gb::GameBoy& g) {
    Impl& D = *d_; auto& W = D.wk;
    Grid G = D.grid; // has the live NPCs as obstacles
    int goal = G.idx(W.gx, W.gy);
    for (int i = 0; i < G.w * G.h; i++) if (G.warp_at[i] >= 0 && i != goal) G.block[i] = 1; // don't walk through doors on the way
    Rules r; r.water = g.peek(kwWalkBikeSurfState) == 2;
    int x = g.peek(kwXCoord), y = g.peek(kwYCoord);
    if (!G.in(x, y)) { walk_status = "Not on the map right now"; return false; }
    int start = G.idx(x, y);
    std::vector<int> dist, prev;
    D.bfs(G, {start}, r, dist, prev);
    // the shared tap engine decides where to stand and what to do; this game only says what is where
    const Grid& L = D.grid;    // live grid: people, boulders; doors as themselves
    auto hid = D.hidden.find(D.cur_map);
    interact::Map M;
    M.w = G.w; M.h = G.h;
    M.dist = [&](int x2, int y2) { return dist[G.idx(x2, y2)]; };
    M.solid = [&](int x2, int y2) { int bb = L.block[L.idx(x2, y2)]; return bb != 0 && !(bb == 2 && r.water); };
    M.counter = [&](int x2, int y2) {
        if (!L.in(x2, y2) || L.block[L.idx(x2, y2)] != 1 || L.tileset < 0 || L.tileset >= 32) return false;
        uint8_t t = L.bl[L.idx(x2, y2)]; const auto& to = D.ts[L.tileset].talk_over;
        return t == to[0] || t == to[1] || t == to[2];
    };
    M.what = [&](int x2, int y2) {
        int i = L.idx(x2, y2), bb = L.block[i];
        if (hid != D.hidden.end()) for (auto& h : hid->second) if (h.first == x2 && h.second == y2) return bb == 0 ? interact::Kind::Hidden : interact::Kind::Object;
        switch (bb) {
        case 2: return r.water ? interact::Kind::None : interact::Kind::Surf;
        case 3: return interact::Kind::Cut;
        case 4: return interact::Kind::Person;     // people and item balls: both are sprites, both want A
        case 5: return interact::Kind::Strength;
        default: return L.warp_at[i] >= 0 ? interact::Kind::Warp : interact::Kind::None;
        }
    };
    interact::Plan P = interact::resolve(M, W.gx, W.gy);
    if (getenv("KTAPDBG")) {
        if (hid != D.hidden.end()) for (auto& h : hid->second) fprintf(stderr, "hidden %d,%d\n", h.first, h.second);
        fprintf(stderr, "map %d hidden maps %d ", D.cur_map, (int)D.hidden.size());
        fprintf(stderr, "tap %d,%d me %d,%d -> ok %d stand %d,%d face %d,%d kind %d use %d\n", W.gx, W.gy, x, y, P.ok, P.sx, P.sy, P.dx, P.dy, (int)P.kind, (int)P.use);
        for (int yy = 0; yy < G.h; yy++) { std::string row; for (int xx = 0; xx < G.w; xx++) { int i = G.idx(xx, yy); row += xx == W.gx && yy == W.gy ? '*' : xx == x && yy == y ? '@' : dist[i] >= 0 ? '.' : (char)("_#~TSBG"[L.block[i]]); } fprintf(stderr, "%s\n", row.c_str()); }
    }
    int end = P.ok ? G.idx(P.sx, P.sy) : -1;
    W.face = 0; W.act = 0; W.ax = W.ay = -1;
    if (P.ok && P.use != interact::Use::Walk && interact::faced(P.kind)) {
        switch (P.kind) {
        case interact::Kind::Cut: W.act = A_CUT; break;
        case interact::Kind::Strength: W.act = A_STRENGTH; break;
        case interact::Kind::Surf: W.act = A_SURF; break;
        default: W.act = A_TALK; break;
        }
        W.ax = P.tx; W.ay = P.ty;
        W.face = P.dx > 0 ? kBtnRight : P.dx < 0 ? kBtnLeft : P.dy > 0 ? kBtnDown : kBtnUp;   // facing values: down 0, up 4, left 8, right 0xC
        W.face_dir = P.dx > 0 ? 0xC : P.dx < 0 ? 8 : P.dy > 0 ? 0 : 4;
    }
    if (end < 0) { walk_status = "Can't get there from here"; return false; }
    W.plan.clear();
    for (int c = end; c != -1 && W.plan.size() < 4096; c = prev[c]) { W.plan.push_back(c); if (c == start) break; }
    std::reverse(W.plan.begin(), W.plan.end());
    if (W.plan.empty() || W.plan.front() != start) { walk_status = "Can't get there from here"; return false; }
    W.end_x = end % G.w; W.end_y = end / G.w;
    return true;
}

uint8_t Assist::walk_buttons(gb::GameBoy& g, uint8_t user) {
    if (!walk_on_) return user;
    Impl& D = *d_; auto& W = D.wk;
    if (user) { walk_cancel("Stopped: you pressed a button"); D.mac.mode = 0; return user; }
    if (D.mac.mode) return mac_buttons(g);
    if (g.peek(kwIsInBattle)) { walk_cancel("Stopped for a battle"); return 0; }
    int map = g.peek(kwCurMap);
    if (map != W.map) { walk_cancel(""); return 0; } // went through a door / onto the next route: done
    int moving = g.peek(kwWalkCounter);
    if (!moving && text_or_menu(g)) { walk_cancel("Stopped for text or a menu"); return 0; }
    if (g.peek(kwJoyIgnore) || (g.peek(kwStatusFlags5) & 0x80)) { // the game is moving you (ledge hop, script): wait
        if (++W.paused > 240) walk_cancel("Stopped: the game took over");
        return 0;
    }
    W.paused = 0;
    int camx, camy;
    if (walk_cam(g, camx, camy)) { walk_marker_x = W.gx * 16 - camx; walk_marker_y = W.gy * 16 - camy; }
    int x = g.peek(kwXCoord), y = g.peek(kwYCoord);
    if (W.facing) {
        if (++W.face_frames > 6 || (!moving && g.peek(kwPlayerFacing) == W.face_dir && W.face_frames > 1)) { walk_on_ = false; walk_status.clear(); arrived(g); return 0; }
        return (uint8_t)W.face;
    }
    if (moving) { // input is only read when the step ends: hold the direction of the step after this one
        size_t k = 0; int here = D.grid.idx(x, y);
        while (k < W.plan.size() && W.plan[k] != here) k++;
        if (k + 2 >= W.plan.size()) return 0;
        int ax = W.plan[k + 1] % D.grid.w, ay = W.plan[k + 1] / D.grid.w, bx = W.plan[k + 2] % D.grid.w, by = W.plan[k + 2] / D.grid.w;
        if (bx > ax) return kBtnRight; if (bx < ax) return kBtnLeft; if (by > ay) return kBtnDown; if (by < ay) return kBtnUp;
        return 0;
    }
    if (x != W.last_x || y != W.last_y) { W.last_x = x; W.last_y = y; W.stuck = 0; if (!walk_plan(g)) { walk_on_ = false; return 0; } }
    else if (++W.stuck > 40) { W.stuck = 0; if (++W.fails > 2 || !walk_plan(g)) { walk_cancel("Blocked"); return 0; } }
    if (x == W.end_x && y == W.end_y) {
        if (W.face) { W.facing = true; W.face_frames = 0; return (uint8_t)W.face; }
        walk_on_ = false; walk_status.clear(); arrived(g); return 0;
    }
    // first plan step from where we are
    size_t k = 0; int here = D.grid.idx(x, y);
    while (k < W.plan.size() && W.plan[k] != here) k++;
    if (k + 1 >= W.plan.size()) { if (!walk_plan(g)) { walk_on_ = false; return 0; } k = 0; if (W.plan.size() < 2) { walk_cancel("Blocked"); return 0; } }
    int nx = W.plan[k + 1] % D.grid.w, ny = W.plan[k + 1] / D.grid.w;
    if (nx > x) return kBtnRight; if (nx < x) return kBtnLeft; if (ny > y) return kBtnDown; if (ny < y) return kBtnUp;
    return 0;
}

} // namespace gen1
