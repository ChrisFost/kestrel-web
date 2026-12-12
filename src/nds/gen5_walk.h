// Kestrel tap-to-walk for Pokémon Black 2 / White 2 (Gen 5, DS). Our own code, worked out from the
// running game's RAM (research runs on his White 2 save): nothing from the game is bundled here.
//
// What it reads, all found by shape, not by fixed address (the game keeps them on its heap):
//  * field objects: 0x100-byte records; at +0x20 tile x (u16), +0x24 tile z (u16), +0x28/+0x2C/+0x30
//    position x/y/z in 20.12 fixed point (x = (tile*16 + 8) << 12). The player's record has -1 at +0x10.
//  * the field camera: eye x,y,z, up (0, 1.0, 0), target x,y,z (9 words in a row). Lens is 40 degrees
//    (sin/cos of 20 degrees sit near the camera as 1398/3850, aspect 4:3).
// The game's own collision map is not read yet: the walker learns walls as it bumps into them, plans
// around them (BFS) and gives up after a few bumps. Tapping a person, sign, tree or rock walks next to it
// and presses A (so Cut/Strength ask their question, and the next tap - text on screen - answers A =
// Yes). Tapping the spot you stand on steps on in the direction you face (doors, mats, cave exits).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace gen5 {

class Walk {
public:
    enum { kA = 1, kB = 2, kRight = 16, kLeft = 32, kUp = 64, kDown = 128 };

    // ram = 4 MB main RAM (0x02000000), top = upper screen 256x192 0xRRGGBB (last drawn frame)
    std::string tap(const uint8_t* ram, const uint32_t* top, int sx, int sy) {
        ram_ = ram;
        if (textbox(top)) {
            // a YES/NO box above the message, on the right: tap NO = B (the game's "no"), else A
            if (sx >= 150 && sy < 146) {
                auto dk = [&](int x, int y) { uint32_t c = top[y * 256 + x]; return ((c >> 16) & 255) < 110 && ((c >> 8) & 255) < 110 && (c & 255) < 110; };
                int t = -1;
                for (int y = sy; y > std::max(0, sy - 50); y--) if (dk(sx, y)) { t = y; break; }
                if (t >= 0 && sy - t >= 18) { start_macro(kB); return ""; }
            }
            start_macro(kA); return "";
        }
        if (!find_player() || !find_camera()) return "Use the buttons on this screen";
        Obj p = obj(player_);
        last_x_ = p.tx; last_z_ = p.tz; start_y_ = p.y;
        int tx, tz;
        if (!unproject(sx, sy, fx(p.y), tx, tz)) return "Tap the ground";
        if (tx == p.tx && tz == p.tz) {               // your own spot: step on the way you face (exits)
            mode_ = EXIT; dir_ = facing_key(); frames_ = 0; start_x_ = p.tx; start_z_ = p.tz; active_ = true; status = "";
            tgt_x_ = tx; tgt_z_ = tz;
            return "";
        }
        if (std::abs(tx - p.tx) > 40 || std::abs(tz - p.tz) > 40) return "Tap closer";
        tgt_x_ = tx; tgt_z_ = tz; person_ = false;
        for (uint32_t a : objects(p)) { Obj o = obj(a); if (o.tx == tx && o.tz == tz) person_ = true; }
        if (map_key_ != map_sig(p)) { blocked_.clear(); map_key_ = map_sig(p); }
        mode_ = WALK; fails_ = 0; frames_ = 0; steps_ = 0; active_ = true; status = "";
        if (!plan(p)) { active_ = false; return "Can't find a way there"; }
        return "";
    }

    // every emulated frame: buttons to press (user = buttons the player holds; any of them cancels)
    uint16_t keys(const uint8_t* ram, const uint32_t* top, uint16_t user) {
        ram_ = ram;
        if (!active_) return user;
        if (user) { cancel("Stopped: you pressed a button"); return user; }
        if (mode_ == MACRO) {
            int f = frames_++;
            if (f < 3) return macro_key_;
            if (f > 5) active_ = false;
            return 0;
        }
        if (!live(player_)) { cancel(""); return 0; }   // map changed (door, warp)
        Obj p = obj(player_);
        // a jump of more than one tile, or a change of floor height = a warp, stairs or a new map: stop there
        if (std::abs(p.tx - last_x_) + std::abs(p.tz - last_z_) > 1 || std::abs(p.y - start_y_) > (12 << 12)) { cancel(""); return 0; }
        last_x_ = p.tx; last_z_ = p.tz;
        if (++frames_ > 1 && (frames_ & 7) == 0 && textbox(top)) { cancel(""); return 0; }
        if (mode_ == EXIT) {
            if (p.tx != start_x_ || p.tz != start_z_ || frames_ > 50) { active_ = false; status = frames_ > 50 ? "Can't go that way" : ""; return 0; }
            return dir_;
        }
        if (mode_ == FACE_A) {                           // turn toward the target, then A
            int f = frames_;
            if (f < 4) return dir_;
            if (f < 10) return 0;
            if (f < 13) return kA;
            active_ = false; return 0;
        }
        // WALK
        if (p.tx == tgt_x_ && p.tz == tgt_z_) { active_ = false; status = ""; return 0; }
        if (path_.empty()) { cancel("Blocked"); return 0; }
        auto nx = path_.front();
        if (p.tx == nx.first && p.tz == nx.second) {     // reached the next tile
            path_.pop_front(); frames_ = 0; ++steps_;
            if (path_.empty()) {
                if (p.tx == tgt_x_ && p.tz == tgt_z_) { active_ = false; status = ""; return 0; }
                if (adjacent(p, tgt_x_, tgt_z_)) { start_face(p, tgt_x_, tgt_z_); return dir_; }
                if (!plan(p)) { cancel("Blocked"); return 0; }
            }
            nx = path_.front();
        }
        if (std::abs(nx.first - p.tx) + std::abs(nx.second - p.tz) != 1) {   // knocked off the path
            if (!plan(p)) { cancel("Blocked"); return 0; }
            nx = path_.front();
        }
        uint16_t d = nx.first > p.tx ? kRight : nx.first < p.tx ? kLeft : nx.second > p.tz ? kDown : kUp;
        if (frames_ > 20) {                               // bumped: that tile is a wall
            frames_ = 0;
            int fk = facing(p);
            if (fk && fk != d) { cancel(steps_ == 0 ? "Use the buttons on this screen" : "Stopped"); return 0; }  // not free to walk
            if (nx.first == tgt_x_ && nx.second == tgt_z_) { start_face(p, tgt_x_, tgt_z_); return dir_; }
            // the near half of something two tiles big (statue, machine, shelf) with the tapped half behind it:
            // same rule as every other game (src/common/interact.h): face the near half and press A
            if (2 * nx.first - p.tx == tgt_x_ && 2 * nx.second - p.tz == tgt_z_) { start_face(p, nx.first, nx.second); return dir_; }
            blocked_.insert(nx);
            if (++fails_ > 4 || steps_ + fails_ > 120 || !plan(p)) { cancel("Can't find a way there"); return 0; }
            return 0;
        }
        last_dir_ = d;
        return (uint16_t)(d | kB);                        // B = run
    }

    bool active() const { return active_; }
    bool walking() const { return active_ && (mode_ == WALK || mode_ == EXIT); }
    void cancel(const char* why = "") { if (active_) status = why; active_ = false; }
    std::string status;

    // target tile's centre on the upper screen (for the marker), false if not visible
    bool marker(const uint8_t* ram, int& x, int& y) {
        ram_ = ram;
        if (!walking() || !live(player_) || !have_cam_) return false;
        Obj p = obj(player_);
        float X = tgt_x_ * 16 + 8, Z = tgt_z_ * 16 + 8, sx, sy;
        refresh_camera();
        if (!project(X, fx(p.y), Z, sx, sy)) return false;
        x = (int)sx; y = (int)sy;
        return x > -16 && x < 272 && y > -16 && y < 208;
    }

private:
    enum Mode { WALK, EXIT, FACE_A, MACRO };
    struct Obj { int tx, tz; int32_t x, y, z; };
    const uint8_t* ram_ = nullptr;
    bool active_ = false, person_ = false, have_cam_ = false;
    Mode mode_ = WALK;
    uint32_t player_ = 0, cam_ = 0;
    int last_x_ = 0, last_z_ = 0; int32_t start_y_ = 0;
    int tgt_x_ = 0, tgt_z_ = 0, start_x_ = 0, start_z_ = 0, frames_ = 0, fails_ = 0, steps_ = 0;
    uint16_t dir_ = 0, macro_key_ = 0;
    uint32_t map_key_ = 0;
    std::deque<std::pair<int, int>> path_;
    std::set<std::pair<int, int>> blocked_;
    float eye_[3], tgt_[3], sinh_ = 1398 / 4096.f, cosh_ = 3850 / 4096.f;

    static constexpr uint32_t kSize = 0x400000;
    int32_t w(uint32_t off) const { int32_t v; memcpy(&v, ram_ + (off & (kSize - 1)), 4); return v; }
    static float fx(int32_t v) { return v / 4096.f; }

    // record at 'a' = address of the tile-x word (+0x20 in the 0x100-byte object)
    bool sig(uint32_t a) const {
        if (a < 0x10 || a + 0x14 > kSize) return false;
        int32_t x = w(a) & 0xFFFF, z = w(a + 4) & 0xFFFF;
        if (x > 4000 || z > 4000) return false;
        return w(a + 8) == ((x * 16 + 8) << 12) && w(a + 16) == ((z * 16 + 8) << 12);
    }
    bool valid(uint32_t a) const { return a && sig(a) && w(a - 0x10) == -1; }
    // while a step is under way the position is between tiles: only ask that it is within a tile of the
    // tile numbers (the tile numbers switch at the start of a step)
    bool live(uint32_t a) const {
        if (!a || a < 0x10 || a + 0x14 > kSize || w(a - 0x10) != -1) return false;
        int32_t x = w(a) & 0xFFFF, z = w(a + 4) & 0xFFFF;
        if (x > 4000 || z > 4000) return false;
        return std::abs(w(a + 8) - ((x * 16 + 8) << 12)) <= (16 << 12) && std::abs(w(a + 16) - ((z * 16 + 8) << 12)) <= (16 << 12);
    }
    Obj obj(uint32_t a) const { return Obj{w(a) & 0xFFFF, w(a + 4) & 0xFFFF, w(a + 8), w(a + 12), w(a + 16)}; }

    bool find_player() {
        if (live(player_)) return true;
        player_ = 0;
        for (uint32_t a = 0x10; a + 0x14 < kSize; a += 4)
            if (w(a - 0x10) == -1 && sig(a)) { player_ = a; return true; }
        return false;
    }
    // other field objects on the player's floor (same 0x100 stride, nearby in memory)
    std::vector<uint32_t> objects(const Obj& p) const {
        std::vector<uint32_t> v;
        for (int k = -64; k <= 64; k++) {
            if (!k) continue;
            int64_t a = (int64_t)player_ + k * 0x100;
            if (a < 0x10 || a + 0x14 >= kSize || !sig((uint32_t)a)) continue;
            Obj o = obj((uint32_t)a);
            if (std::abs(o.y - p.y) <= (8 << 12) && (o.tx != p.tx || o.tz != p.tz)) v.push_back((uint32_t)a);
        }
        return v;
    }
    uint32_t map_sig(const Obj&) const { return player_; }

    bool cam_sig(uint32_t a) const {
        return a + 36 <= kSize && w(a + 12) == 0 && w(a + 16) == 4096 && w(a + 20) == 0 &&
               w(a + 4) > w(a + 28) && w(a) != 0 && std::abs(w(a) - w(a + 24)) < (64 << 12) &&
               std::abs(w(a + 8) - w(a + 32)) > (16 << 12) && std::abs(w(a + 8) - w(a + 32)) < (2048 << 12);
    }
    bool find_camera() {
        Obj p = obj(player_);
        if (have_cam_ && cam_sig(cam_)) { refresh_camera(); return true; }
        have_cam_ = false;
        int64_t best = INT64_MAX;
        for (uint32_t a = 0; a + 36 <= kSize; a += 4) {
            if (w(a + 16) != 4096 || !cam_sig(a)) continue;
            int64_t d = std::llabs((int64_t)w(a + 24) - p.x) + std::llabs((int64_t)w(a + 32) - p.z);
            if (d < best) { best = d; cam_ = a; have_cam_ = true; }
        }
        if (have_cam_) refresh_camera();
        return have_cam_;
    }
    void refresh_camera() {
        for (int i = 0; i < 3; i++) { eye_[i] = fx(w(cam_ + 4 * i)); tgt_[i] = fx(w(cam_ + 24 + 4 * i)); }
    }
    void basis(float f[3], float r[3], float u[3]) const {
        for (int i = 0; i < 3; i++) f[i] = tgt_[i] - eye_[i];
        float n = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]); for (int i = 0; i < 3; i++) f[i] /= n;
        r[0] = -f[2]; r[1] = 0; r[2] = f[0];             // f x up(0,1,0)
        n = std::sqrt(r[0] * r[0] + r[2] * r[2]); r[0] /= n; r[2] /= n;
        u[0] = r[1] * f[2] - r[2] * f[1]; u[1] = r[2] * f[0] - r[0] * f[2]; u[2] = r[0] * f[1] - r[1] * f[0];
    }
    bool unproject(int sx, int sy, float py, int& tx, int& tz) const {
        float f[3], r[3], u[3]; basis(f, r, u);
        float t = sinh_ / cosh_;
        float a = (sx + 0.5f - 128) / 128 * t * 4 / 3, b = (96 - sy - 0.5f) / 96 * t, d[3];
        for (int i = 0; i < 3; i++) d[i] = f[i] + r[i] * a + u[i] * b;
        if (d[1] > -1e-4f) return false;
        float k = (py - eye_[1]) / d[1];
        float X = eye_[0] + d[0] * k, Z = eye_[2] + d[2] * k;
        tx = (int)std::floor(X / 16); tz = (int)std::floor(Z / 16);
        return true;
    }
    bool project(float X, float Y, float Z, float& sx, float& sy) const {
        float f[3], r[3], u[3]; basis(f, r, u);
        float d[3] = {X - eye_[0], Y - eye_[1], Z - eye_[2]};
        float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
        if (z < 1) return false;
        float t = sinh_ / cosh_;
        sx = 128 + (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / (z * t * 4 / 3) * 128;
        sy = 96 - (d[0] * u[0] + d[1] * u[1] + d[2] * u[2]) / (z * t) * 96;
        return true;
    }

    // BFS over a window around the player: learned walls + other people block; unknown = open.
    bool plan(const Obj& p) {
        std::set<std::pair<int, int>> occ = blocked_;
        for (uint32_t a : objects(p)) { Obj o = obj(a); occ.insert({o.tx, o.tz}); }
        bool goal_blocked = occ.count({tgt_x_, tgt_z_}) > 0;
        const int R = 48, N = 2 * R + 1;
        auto in = [&](int x, int z) { return std::abs(x - p.tx) <= R && std::abs(z - p.tz) <= R; };
        std::vector<int> prev(N * N, -2);
        auto id = [&](int x, int z) { return (z - p.tz + R) * N + (x - p.tx + R); };
        std::deque<std::pair<int, int>> q; q.push_back({p.tx, p.tz}); prev[id(p.tx, p.tz)] = -1;
        int found = -1;
        static const int DX[4] = {0, 0, -1, 1}, DZ[4] = {1, -1, 0, 0};
        while (!q.empty()) {
            auto c = q.front(); q.pop_front();
            bool goal = goal_blocked ? (std::abs(c.first - tgt_x_) + std::abs(c.second - tgt_z_) == 1)
                                     : (c.first == tgt_x_ && c.second == tgt_z_);
            if (goal) { found = id(c.first, c.second); break; }
            for (int k = 0; k < 4; k++) {
                int x = c.first + DX[k], z = c.second + DZ[k];
                if (!in(x, z) || prev[id(x, z)] != -2 || occ.count({x, z})) continue;
                prev[id(x, z)] = id(c.first, c.second); q.push_back({x, z});
            }
        }
        if (found < 0) return false;
        path_.clear();
        for (int c = found; prev[c] != -1; c = prev[c]) path_.push_front({c % N - R + p.tx, c / N - R + p.tz});
        if (path_.empty()) {                              // already next to a blocked goal
            if (goal_blocked && adjacent(p, tgt_x_, tgt_z_)) { start_face(p, tgt_x_, tgt_z_); return true; }
            return false;
        }
        return true;
    }
    static bool adjacent(const Obj& p, int x, int z) { return std::abs(x - p.tx) + std::abs(z - p.tz) == 1; }
    void start_face(const Obj& p, int x, int z) {
        mode_ = FACE_A; frames_ = 0;
        dir_ = x > p.tx ? kRight : x < p.tx ? kLeft : z > p.tz ? kDown : kUp;
    }
    void start_macro(uint16_t k) { mode_ = MACRO; macro_key_ = k; frames_ = 0; active_ = true; status = ""; }
    // the player's model record: x, y, z (same values as the object), then the turn angle at +0x14
    // (0 up, 0x4000 left, 0x8000 down, 0xC000 right) and 0xFFFF at +0x18
    uint32_t face_ = 0;
    bool face_ok(uint32_t a, const Obj& p) const {
        return a + 0x1C <= kSize && w(a) == p.x && w(a + 4) == p.y && w(a + 8) == p.z && (w(a + 0x18) & 0xFFFF) == 0xFFFF &&
               ((w(a + 0x14) & 0x3FFF) == 0);
    }
    int facing(const Obj& p) {                          // key bit, 0 = unknown
        if (!face_ok(face_, p)) {
            face_ = 0;
            for (uint32_t a = 0; a + 0x1C <= kSize; a += 4) if (w(a) == p.x && face_ok(a, p)) { face_ = a; break; }
            if (!face_) return 0;
        }
        static const uint16_t K[4] = {kUp, kLeft, kDown, kRight};
        return K[(w(face_ + 0x14) >> 14) & 3];
    }
    uint16_t facing_key() {
        int f = facing(obj(player_));
        return f ? (uint16_t)f : last_dir_ ? last_dir_ : kDown;
    }
public:
    uint16_t last_dir_ = 0;
    // White box with a dark frame across the bottom of the upper screen = the game's message window
    static bool textbox(const uint32_t* top) {
        if (!top) return false;
        int white = 0, total = 0, dark = 0;
        for (int y = 150; y < 180; y += 2)
            for (int x = 12; x < 244; x += 4) { uint32_t c = top[y * 256 + x]; total++; if (((c >> 16) & 255) > 225 && ((c >> 8) & 255) > 225 && (c & 255) > 225) white++; }
        for (int y = 150; y < 180; y += 2) for (int x = 0; x < 6; x++) { uint32_t c = top[y * 256 + x]; if (((c >> 16) & 255) < 110 && ((c >> 8) & 255) < 110 && (c & 255) < 110) { dark++; break; } }
        return white * 10 > total * 6 && dark >= 10;
    }
};

} // namespace gen5
