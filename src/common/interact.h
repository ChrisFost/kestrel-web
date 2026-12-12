// Kestrel tap / click to interact: one engine for every game. Our own code.
//
// The engine only knows general ideas: tiles you can stand on, things on the map and what a tap on
// each kind of thing means. Each game has a thin adapter that reads that game's own data (collision,
// tile behaviours, people/objects, signs, hidden items, warps) and says what is where. The adapter
// does its own path finding (games differ: elevation, ledges, surfing) and hands the engine how far
// every tile is; the engine decides where to stand, which way to face and what to do there.
//
// What a tap means, for every game:
//   * plain ground, stairs, doors, warp pads, floor switches  -> walk onto it (the game does the rest)
//   * a person, an item ball, a sign, a PC, a trash can, a statue, a shelf, a machine, a lever,
//     a hidden item spot                                    -> walk next to it, face it, press A
//   * across a counter                                       -> stand at the counter, face, press A
//   * the far half of something two tiles big                -> treated as the near half
//   * a Cut tree, a Rock Smash rock, a Strength boulder, water to Surf, a waterfall, a whirlpool,
//     an exit mat (leave the map)                            -> walk next to it, then "tap again to ..."
//   * anything that can't be reached                         -> the reachable tile closest to it
#pragma once
#include <cstdlib>
#include <functional>

namespace interact {

enum class Kind : unsigned char {
    None,       // nothing special: ground, or a wall that does nothing
    Warp,       // stairs, door, warp pad: walk onto it
    Person,     // trainer, shopkeeper, Pokémon on the map
    Item,       // item ball lying on the map
    Sign,       // signpost, notice, map board
    Object,     // PC, TV, shelf, trash can, statue, machine, lever, switch you face, berry tree
    Hidden,     // hidden item spot (no picture): face it and press A
    Cut, Smash, Strength, Surf, Waterfall, Whirlpool, Dive, Exit,
};

enum class Use : unsigned char { Walk, PressA, Offer };

inline Use use_of(Kind k) {
    switch (k) {
    case Kind::Person: case Kind::Item: case Kind::Sign: case Kind::Object: case Kind::Hidden: return Use::PressA;
    case Kind::Cut: case Kind::Smash: case Kind::Strength: case Kind::Surf: case Kind::Waterfall:
    case Kind::Whirlpool: case Kind::Dive: case Kind::Exit: return Use::Offer;
    default: return Use::Walk;
    }
}
inline bool faced(Kind k) { return k != Kind::None && k != Kind::Warp && k != Kind::Exit; }

// What the adapter tells the engine about the map right now.
struct Map {
    int w = 0, h = 0;
    std::function<int(int x, int y)> dist;        // steps to stand there, -1 = can't
    std::function<bool(int x, int y)> solid;      // can't be stood on (wall, person, object, water...)
    std::function<bool(int x, int y)> counter;    // a counter you can talk across
    std::function<Kind(int x, int y)> what;       // the thing on that tile (Kind::None = nothing)
    std::function<bool(int x, int y, int dx, int dy)> face_ok;   // optional: may it be used facing (dx,dy)? (signs read from the front only)
    bool in(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h; }
};

struct Plan {
    bool ok = false;
    int sx = -1, sy = -1;      // where to stand
    int tx = -1, ty = -1;      // the tile faced (when kind is faced)
    int dx = 0, dy = 0;        // face this way at the end (0,0 = no turn)
    Kind kind = Kind::None;
    Use use = Use::Walk;
};

inline const int kDX[4] = {0, 0, -1, 1}, kDY[4] = {-1, 1, 0, 0};

// The stand tile next to (or across a counter from) target (tx,ty) with the fewest steps.
inline bool stand_next_to(const Map& m, int tx, int ty, Plan& p) {
    int best = -1;
    for (int d = 0; d < 4; d++) {
        for (int reach = 1; reach <= 2; reach++) {
            int sx = tx - kDX[d] * reach, sy = ty - kDY[d] * reach;
            if (!m.in(sx, sy)) break;
            if (reach == 2 && !(m.counter && m.counter(tx - kDX[d], ty - kDY[d]))) break;
            if (m.face_ok && !m.face_ok(tx, ty, kDX[d], kDY[d])) break;
            int ds = m.dist(sx, sy);
            if (ds >= 0 && (best < 0 || ds < best)) { best = ds; p.sx = sx; p.sy = sy; p.dx = kDX[d]; p.dy = kDY[d]; }
        }
    }
    if (best < 0) return false;
    p.tx = tx; p.ty = ty; p.ok = true;
    return true;
}

// Decide what a tap on tile (gx,gy) means. The adapter then walks to (sx,sy) and does `use`.
inline Plan resolve(const Map& m, int gx, int gy) {
    Plan p;
    Kind k = m.in(gx, gy) && m.what ? m.what(gx, gy) : Kind::None;
    bool solid = !m.in(gx, gy) || m.solid(gx, gy);
    if (faced(k) && (solid || k == Kind::Hidden)) {
        if (stand_next_to(m, gx, gy, p)) { p.kind = k; p.use = use_of(k); return p; }
        if (k == Kind::Surf || k == Kind::Whirlpool || k == Kind::Dive) {
            // out in the water: the reachable shore spot next to the same water closest to the tap
            int bs = 1 << 30;
            for (int y = 0; y < m.h; y++) for (int x = 0; x < m.w; x++) {
                if (m.what(x, y) != k) continue;
                Plan q; if (!stand_next_to(m, x, y, q)) continue;
                int sc = (std::abs(x - gx) + std::abs(y - gy)) * 4096 + m.dist(q.sx, q.sy);
                if (sc < bs) { bs = sc; p = q; p.kind = k; p.use = use_of(k); }
            }
            if (p.ok) return p;
        }
    }
    if (!solid && m.dist(gx, gy) >= 0) {      // ground, stairs, doors: walk onto it
        p.ok = true; p.sx = gx; p.sy = gy; p.kind = k == Kind::Warp || k == Kind::Exit ? k : Kind::None;
        p.use = k == Kind::Exit ? Use::Offer : Use::Walk;
        return p;
    }
    if (solid && m.in(gx, gy)) {
        // a wall with nothing known on it (PC, shelf, machine): walk up and press A
        if (stand_next_to(m, gx, gy, p)) { p.kind = k != Kind::None ? k : Kind::Object; p.use = use_of(p.kind); return p; }
        // the far half of something two tiles big: the near half (if that's a solid thing too)
        for (int d = 0; d < 4; d++) {
            int nx = gx + kDX[d], ny = gy + kDY[d];
            if (!m.in(nx, ny) || !m.solid(nx, ny)) continue;
            Plan q;
            if (!stand_next_to(m, nx, ny, q)) continue;
            // only straight on: standing tile, near half and tapped tile in one line
            if (q.sx + q.dx * 2 != gx || q.sy + q.dy * 2 != gy) continue;
            if (!p.ok || m.dist(q.sx, q.sy) < m.dist(p.sx, p.sy)) {
                Kind nk = m.what ? m.what(nx, ny) : Kind::None;
                p = q; p.kind = faced(nk) ? nk : faced(k) ? k : Kind::Object; p.use = use_of(p.kind);
            }
        }
        if (p.ok) return p;
    }
    // can't get there: the reachable tile closest to the tap (fewest steps on a tie)
    int bd = 1 << 30, bs = 1 << 30;
    for (int y = 0; y < m.h; y++) for (int x = 0; x < m.w; x++) {
        int ds = m.dist(x, y); if (ds < 0) continue;
        int md = std::abs(x - gx) + std::abs(y - gy);
        if (md < bd || (md == bd && ds < bs)) { bd = md; bs = ds; p.sx = x; p.sy = y; }
    }
    p.ok = bd < (1 << 30);
    return p;
}

} // namespace interact
