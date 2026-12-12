// Unit test for the shared tap engine (src/common/interact.h): g++ -std=c++17 -I src tests/interact_test.cpp && ./a.out
#include "common/interact.h"
#include <cstdio>
#include <deque>
#include <string>
#include <vector>
using namespace interact;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
// map: '.' floor, '#' wall, 'P' person, 'I' item ball, 'H' hidden item on floor, 'S' sign (reads from below only),
// 'C' counter, 'T' cut tree, '~' water, 'D' stairs, '@' player
struct World {
    std::vector<std::string> g; int px = 0, py = 0; std::vector<int> d;
    World(std::vector<std::string> rows) : g(rows) {
        for (int y = 0; y < (int)g.size(); y++) for (int x = 0; x < (int)g[0].size(); x++) if (g[y][x] == '@') { px = x; py = y; g[y][x] = '.'; }
        int w = g[0].size(), h = g.size(); d.assign(w * h, -1); std::deque<int> q; d[py * w + px] = 0; q.push_back(py * w + px);
        while (!q.empty()) { int u = q.front(); q.pop_front(); for (int k = 0; k < 4; k++) { int x = u % w + kDX[k], y = u / w + kDY[k];
            if (x < 0 || y < 0 || x >= w || y >= h || d[y * w + x] >= 0 || solid(x, y)) continue;
            d[y * w + x] = d[u] + 1; q.push_back(y * w + x); } }
    }
    bool solid(int x, int y) const { char c = g[y][x]; return !(c == '.' || c == 'H' || c == 'D'); }
    Map map() const {
        Map m; m.w = g[0].size(); m.h = g.size();
        m.dist = [this](int x, int y) { return d[y * g[0].size() + x]; };
        m.solid = [this](int x, int y) { return solid(x, y); };
        m.counter = [this](int x, int y) { return g[y][x] == 'C'; };
        m.what = [this](int x, int y) { switch (g[y][x]) { case 'P': return Kind::Person; case 'I': return Kind::Item; case 'H': return Kind::Hidden;
            case 'S': return Kind::Sign; case 'T': return Kind::Cut; case '~': return Kind::Surf; case 'D': return Kind::Warp; default: return Kind::None; } };
        m.face_ok = [this](int x, int y, int dx, int dy) { (void)dx; return g[y][x] != 'S' || dy < 0; };
        return m;
    }
};
int main() {
    World w({"#########",
             "#..P....#",
             "#.......#",
             "#..H..S.#",
             "#.......#",
             "#@...I..#",
             "#CCC.##.#",
             "#.P..##T#",
             "#~~~...D#",
             "#########"});
    Map m = w.map();
    Plan p = resolve(m, 3, 1);                     // person: stand next to it, face it, press A
    CHECK(p.ok && p.use == Use::PressA && p.kind == Kind::Person && std::abs(p.sx - 3) + std::abs(p.sy - 1) == 1 && p.sx + p.dx == 3 && p.sy + p.dy == 1);
    p = resolve(m, 3, 3);                          // hidden item on the floor: stand next to it, don't step on it
    CHECK(p.ok && p.kind == Kind::Hidden && !(p.sx == 3 && p.sy == 3) && p.sx + p.dx == 3 && p.sy + p.dy == 3);
    p = resolve(m, 6, 3);                          // sign that reads from below only
    CHECK(p.ok && p.kind == Kind::Sign && p.sx == 6 && p.sy == 4 && p.dy == -1);
    p = resolve(m, 5, 5);                          // item ball
    CHECK(p.ok && p.kind == Kind::Item && p.use == Use::PressA);
    p = resolve(m, 2, 7);                          // person behind the counter: talk across it
    CHECK(p.ok && p.kind == Kind::Person && p.sx == 2 && p.sy == 5 && p.dy == 1);
    p = resolve(m, 7, 8);                          // stairs: walk onto them
    CHECK(p.ok && p.use == Use::Walk && p.sx == 7 && p.sy == 8);
    p = resolve(m, 7, 7);                          // cut tree: next to it, then tap again
    CHECK(p.ok && p.kind == Kind::Cut && p.use == Use::Offer);
    p = resolve(m, 2, 8);                          // water: walk to the shore next to it, then tap again to Surf
    CHECK(p.ok && p.kind == Kind::Surf && p.use == Use::Offer);
    {   World w2({"#####", "##.##", "##.##", "#.@.#", "#####"});   // shelf two tiles tall at (2,1)-(2,0)... tapped top half
        World w3({"#####", "#####", "#####", "#.@.#", "#####"});
        Map m3 = w3.map();
        p = resolve(m3, 2, 1);                     // the far half of a 2-tall machine: the near half
        CHECK(p.ok && p.kind == Kind::Object && p.tx == 2 && p.ty == 2 && p.sx == 2 && p.sy == 3 && p.dy == -1);
        (void)w2; }
    p = resolve(m, 4, 4);                          // plain floor
    CHECK(p.ok && p.use == Use::Walk && p.sx == 4 && p.sy == 4);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
