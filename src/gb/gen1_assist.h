// Kestrel Gen 1 assist: live info panels (battle, party, route, cheats) and the where-to-go guide
// (mini-map, path that follows the player, multi-floor routing, HM/key-item needs) for
// Pokemon Red/Blue based games. Map, tileset, stat and move data are read from the loaded ROM.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gb { class GameBoy; }

namespace gen1 {

struct Seg { std::string t; uint32_t c; };
struct Line {
    std::vector<Seg> segs;
    int action = -1;        // >= 0: clicking toggles quick cheat #action
    float bar = -1.f;       // >= 0: draw an HP-style bar (0..1) under the text
    uint32_t barc = 0;
    bool on = false;        // for cheat toggles
};
struct Panel { std::string title; uint32_t accent = 0x6aa0ff; std::vector<Line> lines; };
struct Mark { int x, y; std::string label; uint32_t c; };

class Assist {
public:
    Assist();
    ~Assist();
    // Call after a ROM is loaded. Returns true when the ROM is a supported Gen 1 game.
    bool attach(gb::GameBoy& g);
    bool supported() const { return ok_; }
    int variant() const { return variant_; } // 0 = classic special-by-type, 1 = per-move split
    // Call once per shown frame; cheap, heavy work is throttled.
    void update(gb::GameBoy& g);

    bool in_battle() const { return battle_; }
    void battle_panel(Panel& p) const;
    void party_panel(Panel& p) const;
    void route_panel(Panel& p) const;
    void dex_panel(Panel& p) const;   // living-dex tracker
    // PKHeX-style editor bridge: a 32 KB save image of the live game, and writing an edited one back.
    std::vector<uint8_t> live_image(gb::GameBoy& g) const;
    std::string live_apply(gb::GameBoy& g, const std::vector<uint8_t>& img); // "" = ok, else a message
    std::string editor_data_json() const;     // species / moves / items read from the ROM
    void guide_panel(Panel& p) const;

    // ---------------- guide
    bool guide_on = true;          // path overlay + guide panel
    void cycle_target(int dir);    // 0 = back to the suggested target
    std::string target_label() const { return target_label_; }

    // Mini-map of the current map, in tile pixels (map_w*32 x map_h*32), ARGB.
    const std::vector<uint32_t>& map_pixels() const { return map_px_; }
    int map_px_w() const { return map_w_ * 32; }
    int map_px_h() const { return map_h_ * 32; }
    int map_serial() const { return map_serial_; } // changes whenever map_pixels changes
    int player_x() const { return px_; }
    int player_y() const { return py_; }
    const std::vector<std::pair<int, int>>& path() const { return path_; } // step cells
    const std::vector<Mark>& marks() const { return marks_; }

    // Path overlay for the 160x144 game screen: centres of path steps in screen pixels.
    bool overlay_ok() const { return overlay_ok_; }
    const std::vector<std::pair<int, int>>& overlay() const { return overlay_; }
    int overlay_target_x = -1, overlay_target_y = -1;    // step cell of the target
    int overlay_target_px = -999, overlay_target_py = -999; // target on screen (pixels)

    // Quick cheats (names + on flags) shown in the panel, set by the front end.
    std::vector<std::string> quick_names;
    std::vector<bool> quick_on;
    void cheats_panel(Panel& p) const;

    // ---------------- tap / click to walk
    // (sx, sy) = pixel on the 160x144 screen. Returns "" when a walk started, else why not.
    std::string walk_to(gb::GameBoy& g, int sx, int sy);
    // One tap anywhere: walks, does the "tap again" action offered (leave, Cut, Surf, Strength, talk),
    // or in menus/battles moves the ▶ to the option tapped and presses A (plain text: A).
    std::string tap(gb::GameBoy& g, int sx, int sy);
    std::string toss_name(gb::GameBoy& g, int sx, int sy);   // bag item under a long press, "" if none
    std::string toss(gb::GameBoy& g, int sx, int sy);        // toss all of it (after the player confirms)
    // Call every frame before running it: returns the buttons to send (user's buttons cancel the walk).
    uint8_t walk_buttons(gb::GameBoy& g, uint8_t user);
    bool walking() const { return walk_on_; }
    void walk_cancel(const char* why = "") { if (walk_on_) walk_status = why; walk_on_ = false; }
    std::string walk_status;                 // why the last walk ended ("" = arrived)
    int walk_marker_x = -999, walk_marker_y = -999; // target cell's top-left on screen while walking

    // Everything above as JSON (for the web front end).
    std::string json() const;
    std::string debug(int map) const;

    struct Impl;
private:
    Impl* d_;
    bool ok_ = false, battle_ = false, overlay_ok_ = false;
    int variant_ = 0;
    int map_w_ = 0, map_h_ = 0, map_serial_ = 0, px_ = 0, py_ = 0;
    std::vector<uint32_t> map_px_;
    std::vector<std::pair<int, int>> path_, overlay_;
    std::vector<Mark> marks_;
    std::string target_label_;
    bool walk_on_ = false;
    bool walk_plan(gb::GameBoy& g);
    bool offer(gb::GameBoy& g);
    void arrived(gb::GameBoy& g);
    std::string run_pending(gb::GameBoy& g);
    uint8_t mac_buttons(gb::GameBoy& g);
    bool walk_cam(gb::GameBoy& g, int& camx, int& camy);
};

std::string panel_json(const Panel& p);

} // namespace gen1
