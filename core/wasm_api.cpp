// Plain C interface between the Kestrel cores and the web app (JavaScript drives
// rendering, audio, input, storage and networking).
#include <emscripten/emscripten.h>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include "../src/gb/gb.h"
#include "../src/gba/gba.h"
#include "../src/common/rewind.h"
#include "../src/gb/name_typer.h"
#include "../src/gb/gen1_assist.h"
#include "../src/gba/gen3_walk.h"
#include "../src/nds/gen5_walk.h"
#include "../src/nds/nds.h"
#include "../src/nds/ndslink.h"

namespace {

// Link cable over the web: JS moves bytes between this queue and a WebSocket relay.
struct WebLink : gb::LinkPort {
    bool up = false, host = false;
    std::deque<std::pair<uint8_t, uint8_t>> in;
    std::vector<uint8_t> out;
    bool connected() const override { return up; }
    bool is_host() const override { return host; }
    void send(uint8_t t, uint8_t b) override { out.push_back(t); out.push_back(b); }
    void poll(gb::GameBoy& g) override {
        while (!in.empty()) { auto m = in.front(); in.pop_front(); g.link_receive(m.first, m.second); }
    }
};

std::unique_ptr<gb::GameBoy> g_gb;
std::unique_ptr<gba::GBA> g_gba;
std::unique_ptr<nds::NDS> g_nds;
// DS ROMs (White 2 is 512 MB) stay in JavaScript memory; the core reads pages on demand.
EM_JS(void, js_rom_read, (int ctx, uint32_t off, uint32_t len, uint8_t* dst), { Module.kRomRead(ctx, off >>> 0, len >>> 0, dst >>> 0); });
void nds_rom_read(void* ctx, uint32_t off, uint32_t len, uint8_t* dst) { js_rom_read((int)(intptr_t)ctx, off, len, dst); }
bool g_touch = false; int g_tx = 0, g_ty = 0;
int g_rewind_every = 8;
WebLink g_link;
std::vector<uint32_t> g_rgba;
std::vector<uint8_t> g_buf, g_out;
int g_system = 0; // 1 = GB/GBC, 2 = GBA, 3 = DS
gb::NameTyper g_typer;
uint8_t g_gb_keys = 0;
uint16_t g_gba_keys = 0;
gen3::Walk g_walk3;   // tap to walk, GBA Pokémon
gen5::Walk g_walk5;   // tap to walk, Black 2 / White 2
bool g5_game() { if (!g_nds) return false; std::string c = g_nds->game_code(); return c.size() >= 3 && c[0] == 'I' && c[1] == 'R' && (c[2] == 'A' || c[2] == 'B' || c[2] == 'D' || c[2] == 'E'); }
std::string g_walk_msg;
bool g_np_active_c();
std::unique_ptr<gen1::Assist> g_assist_p;
#define g_assist (*g_assist_p)
bool g_assist_on = false;
std::string g_json;
std::vector<uint32_t> g_map_rgba;
// rewind: one snapshot every 8 frames, about 40 seconds
RewindBuffer g_rewind(300);
int g_rewind_tick = 0;

}

extern "C" {

EMSCRIPTEN_KEEPALIVE uint8_t* k_alloc(int n) { g_buf.assign(n, 0); return g_buf.data(); }

// system: 1 = GB/GBC, 2 = GBA. Data must be in the k_alloc buffer. bios_len > 0: optional GBA BIOS follows the ROM.
EMSCRIPTEN_KEEPALIVE int k_load(int len, int system, int bios_len) {
    std::string err;
    g_gb.reset(); g_gba.reset(); g_nds.reset(); g_assist_on = false; g_rewind_every = 8;
    std::vector<uint8_t> rom(g_buf.begin(), g_buf.begin() + len);
    if (system == 2) {
        std::vector<uint8_t> bios;
        if (bios_len == 0x4000) bios.assign(g_buf.begin() + len, g_buf.begin() + len + bios_len);
        g_gba.reset(new gba::GBA());
        g_gba->set_sample_rate(48000);
        if (!g_gba->load(std::move(rom), bios.empty() ? nullptr : &bios, &err)) { g_gba.reset(); return 0; }
        g_rgba.assign(gba::kWidth * gba::kHeight, 0);
        g_walk3.attach(*g_gba);
    } else {
        g_gb.reset(new gb::GameBoy());
        if (!g_gb->load(std::move(rom), gb::Model::Auto, &err)) { g_gb.reset(); return 0; }
        g_gb->apu.set_sample_rate(48000);
        g_gb->set_link(&g_link);
        g_typer.configure(g_gb->cart.title());
        g_rgba.assign(gb::kWidth * gb::kHeight, 0);
        g_assist_p.reset(new gen1::Assist());
        g_assist_on = g_assist.attach(*g_gb);
    }
    g_system = system == 2 ? 2 : 1;
    g_rewind.clear();
    return 1;
}

// DS: the ROM is read through Module.kRomRead(ctx, offset, length, pointer). size = ROM bytes.
EMSCRIPTEN_KEEPALIVE int k_load_nds(uint32_t size, int ctx) {
    std::string err;
    g_gb.reset(); g_gba.reset(); g_nds.reset(); g_assist_on = false; g_walk5 = gen5::Walk();
    g_nds.reset(new nds::NDS());
    g_nds->set_sample_rate(48000);
    if (!g_nds->load_streamed(size, nds_rom_read, (void*)(intptr_t)ctx, &err)) { g_nds.reset(); return 0; }
    g_rgba.assign(256 * 384, 0);
    g_system = 3; g_touch = false;
    g_rewind.clear(); g_rewind_every = 15;   // a DS state is ~5 MB: one snapshot every 1/4 s
    return 1;
}
// touch the lower screen: x 0..255, y 0..191
EMSCRIPTEN_KEEPALIVE void k_touch(int down, int x, int y) { g_touch = down != 0; g_tx = x; g_ty = y; }  // applied at the next frame
// the DS main RAM (4 MB at 0x02000000) for the Pokémon tools; re-read HEAPU8 after calls (memory can grow)
EMSCRIPTEN_KEEPALIVE uint8_t* k_nds_ram() { return g_nds ? g_nds->main_ram() : nullptr; }
// frame skip: 1 = run the next frames without drawing them (the game runs as normal)
EMSCRIPTEN_KEEPALIVE void k_skip_draw(int on) { if (g_nds) g_nds->skip_draw = on != 0; }
// speed options for tests (bit 0 = sleep skip-ahead off)
EMSCRIPTEN_KEEPALIVE void k_nds_opt(int bits) { if (g_nds) g_nds->fast_halt = !(bits & 1); }
// fixed clock for tests (Unix seconds, 0 = phone clock)
EMSCRIPTEN_KEEPALIVE void k_nds_rtc(double t) { if (g_nds) g_nds->rtc_fixed = (uint32_t)t; }
EMSCRIPTEN_KEEPALIVE const char* k_game_code() { static std::string c; c = g_nds ? g_nds->game_code() : ""; return c.c_str(); }

// ---------------- GBA link play over the internet ("netplay") ----------------
// Each phone runs BOTH linked GBAs from identical starting states; only button presses travel between phones.
// Player 0 (the room's host) is the link parent. g_gba stays "my" game (screen, sound, battery save).
std::unique_ptr<gba::GBA> g_np_peer;
gba::LinkCable g_np_cable;
int g_np_me = -1;

// g_buf = [my ROM][my state][peer ROM][peer state]; T = host's Unix time (RTC for both games)
EMSCRIPTEN_KEEPALIVE int k_np_begin(int me, int my_rom, int my_state, int peer_rom, int peer_state, double T) {
    if (!g_gba) return 0;
    size_t o = 0; std::string err;
    std::vector<uint8_t> r1(g_buf.begin(), g_buf.begin() + my_rom); o += my_rom;
    std::vector<uint8_t> s1(g_buf.begin() + o, g_buf.begin() + o + my_state); o += my_state;
    std::vector<uint8_t> r2(g_buf.begin() + o, g_buf.begin() + o + peer_rom); o += peer_rom;
    std::vector<uint8_t> s2(g_buf.begin() + o, g_buf.begin() + o + peer_state);
    // both phones build both games the same way: built-in BIOS, no cheats, clock from the host's time
    std::unique_ptr<gba::GBA> mine(new gba::GBA()), peer(new gba::GBA());
    if (!mine->load(std::move(r1), nullptr, &err) || !mine->load_state(s1)) return -1;
    if (!peer->load(std::move(r2), nullptr, &err) || !peer->load_state(s2)) return -2;
    for (auto* g : {mine.get(), peer.get()}) { g->set_sample_rate(48000); g->set_rtc_emulated((int64_t)T - (int64_t)(g->total_cycles >> 24)); }
    mine->save_dirty = false;
    g_gba = std::move(mine); g_np_peer = std::move(peer); g_np_me = me ? 1 : 0;
    g_np_cable = gba::LinkCable();
    g_np_cable.port[g_np_me] = g_gba.get(); g_np_cable.port[1 - g_np_me] = g_np_peer.get();
    g_gba->link_attach(&g_np_cable, g_np_me); g_np_peer->link_attach(&g_np_cable, 1 - g_np_me);
    g_rewind.clear();
    return 1;
}
// one frame of both games; k0/k1 = buttons of player 0 / player 1
EMSCRIPTEN_KEEPALIVE void k_np_frame(int k0, int k1) {
    if (!g_np_peer) return;
    gba::GBA* p0 = g_np_cable.port[0]; gba::GBA* p1 = g_np_cable.port[1];
    p0->set_keys((uint16_t)k0); p1->set_keys((uint16_t)k1);
    bool d0 = false, d1 = false;
    (void)d0; (void)d1; g_np_cable.run_frame();
    g_np_peer->samples().clear();
}
EMSCRIPTEN_KEEPALIVE uint32_t k_np_hash() { return g_np_peer ? (g_np_cable.port[0]->sync_hash() * 31u) ^ g_np_cable.port[1]->sync_hash() : 0; }
// leave link play: my game keeps running from where it is, alone again
EMSCRIPTEN_KEEPALIVE void k_np_end() {
    if (!g_gba) return;
    g_gba->link_attach(nullptr, 0); g_gba->set_rtc_emulated(-1);
    g_np_peer.reset(); g_np_me = -1; g_np_cable = gba::LinkCable(); g_rewind.clear();
}
EMSCRIPTEN_KEEPALIVE int k_np_active() { return g_np_peer ? 1 : 0; }

// ---------------- DS wireless play over the internet: like the GBA, each phone runs BOTH DS consoles in
// lockstep (nds::LinkRunner) from the two players' states; only button presses + touches travel.
// Input word: keys (12 bits) | touch down << 12 | x << 13 | y << 21.
std::unique_ptr<nds::NDS> g_dsnp_peer;
std::unique_ptr<nds::LinkRunner> g_dsnp_run;
int g_dsnp_me = -1;
static void dsnp_input(nds::NDS& n, uint32_t in) { n.set_keys((uint16_t)(in & 0xFFF)); n.set_touch((in >> 12) & 1, (in >> 13) & 0xFF, (in >> 21) & 0xFF); }
// g_buf = [my state][peer state]; ROMs: mine = ctx 0, peer = ctx peer_ctx (0 when it is the same game file)
EMSCRIPTEN_KEEPALIVE int k_dsnp_begin(int me, int my_state, int peer_state, uint32_t peer_rom_size, int peer_ctx, double T) {
    if (!g_nds) return 0;
    std::vector<uint8_t> s1(g_buf.begin(), g_buf.begin() + my_state), s2(g_buf.begin() + my_state, g_buf.begin() + my_state + peer_state);
    std::string err;
    std::unique_ptr<nds::NDS> peer(new nds::NDS());
    if (!peer->load_streamed(peer_rom_size, nds_rom_read, (void*)(intptr_t)peer_ctx, &err)) return -2;
    if (!g_nds->load_state(s1)) return -1;
    if (!peer->load_state(s2)) return -3;
    for (auto* n : {g_nds.get(), peer.get()}) { n->set_sample_rate(48000); n->rtc_fixed = (uint32_t)T; n->gpu3d_.threaded = false; }
    peer->skip_draw = true;   // the partner's screens are never shown: don't draw them
    g_dsnp_me = me ? 1 : 0;
    g_dsnp_peer = std::move(peer);
    nds::NDS& p0 = g_dsnp_me == 0 ? *g_nds : *g_dsnp_peer;
    nds::NDS& p1 = g_dsnp_me == 0 ? *g_dsnp_peer : *g_nds;
    g_dsnp_run.reset(new nds::LinkRunner(p0, p1, false));
    g_rewind.clear();
    return 1;
}
EMSCRIPTEN_KEEPALIVE void k_dsnp_frame(uint32_t in0, uint32_t in1) {
    if (!g_dsnp_run) return;
    dsnp_input(*g_dsnp_run->n[0], in0); dsnp_input(*g_dsnp_run->n[1], in1);
    g_dsnp_run->run_frame();
    g_dsnp_peer->samples().clear();
}
EMSCRIPTEN_KEEPALIVE uint32_t k_dsnp_hash() { return g_dsnp_run ? (g_dsnp_run->n[0]->sync_hash() * 31u) ^ g_dsnp_run->n[1]->sync_hash() : 0; }
EMSCRIPTEN_KEEPALIVE void k_dsnp_end() {
    if (!g_dsnp_run) return;
    g_dsnp_run.reset(); g_dsnp_peer.reset(); g_dsnp_me = -1;
    if (g_nds) { g_nds->wifi().air = nullptr; g_nds->wifi().air_id = -1; g_nds->rtc_fixed = 0; }
    g_rewind.clear();
}
EMSCRIPTEN_KEEPALIVE int k_dsnp_active() { return g_dsnp_run ? 1 : 0; }
// current keys + touch as one input word (for link play)
EMSCRIPTEN_KEEPALIVE uint32_t k_ds_input() { return (g_gba_keys & 0xFFF) | (g_touch ? 1u << 12 : 0) | ((uint32_t)(g_tx & 0xFF) << 13) | ((uint32_t)(g_ty & 0xFF) << 21); }

EMSCRIPTEN_KEEPALIVE void k_set_rate(int hz) {
    if (g_gba) g_gba->set_sample_rate(hz);
    if (g_gb) g_gb->apu.set_sample_rate(hz);
    if (g_nds) g_nds->set_sample_rate(hz);
}

EMSCRIPTEN_KEEPALIVE int k_width() { return g_system == 3 ? 256 : g_system == 2 ? gba::kWidth : gb::kWidth; }
EMSCRIPTEN_KEEPALIVE int k_height() { return g_system == 3 ? 384 : g_system == 2 ? gba::kHeight : gb::kHeight; }
EMSCRIPTEN_KEEPALIVE int k_is_cgb() { return g_gb && g_gb->cgb() ? 1 : 0; }

EMSCRIPTEN_KEEPALIVE const char* k_title() {
    static std::string t;
    t = g_nds ? g_nds->title() : g_gba ? g_gba->title() : (g_gb ? g_gb->cart.title() : "");
    return t.c_str();
}

// keys: GBA KEYINPUT bit order (A B Select Start Right Left Up Down R L)
EMSCRIPTEN_KEEPALIVE void k_set_keys(int k) {
    g_gba_keys = (uint16_t)k;
    if (g_gba) g_gba->set_keys((uint16_t)k);
    // DS: keys (+ X 1024, Y 2048) are applied at the start of the next frame (k_run_frame / link play)
    if (g_gb) {
        uint8_t m = 0;
        if (k & 1) m |= gb::BtnA; if (k & 2) m |= gb::BtnB; if (k & 4) m |= gb::BtnSelect; if (k & 8) m |= gb::BtnStart;
        if (k & 16) m |= gb::BtnRight; if (k & 32) m |= gb::BtnLeft; if (k & 64) m |= gb::BtnUp; if (k & 128) m |= gb::BtnDown;
        g_gb_keys = m;
    }
}

EMSCRIPTEN_KEEPALIVE void k_run_frame() {
    if (g_nds) { uint16_t k = g_gba_keys & 0xFFF; if (g_walk5.active() && !g_dsnp_run) k = g_walk5.keys(g_nds->main_ram(), g_nds->top(), k); g_nds->set_keys(k); g_nds->set_touch(g_touch, g_tx, g_ty); g_nds->run_frame(); }
    else if (g_gba) { if (g_walk3.active()) g_gba->set_keys(g_walk3.keys(*g_gba, g_gba_keys)); g_gba->run_frame(); }
    else if (g_gb) {
        uint8_t b = g_gb_keys;
        if (g_assist_on && g_assist.walking()) b = g_assist.walk_buttons(*g_gb, b);
        g_gb->set_buttons(g_typer.busy() ? g_typer.tick(*g_gb) : b); g_gb->run_frame();
        if (g_assist_on) g_assist.update(*g_gb);
    }
    if (!g_link.up && !g_dsnp_run && ++g_rewind_tick >= g_rewind_every) {
        g_rewind_tick = 0;
        auto st = g_nds ? g_nds->save_state() : g_gba ? g_gba->save_state() : (g_gb ? g_gb->save_state() : std::vector<uint8_t>());
        if (!st.empty()) g_rewind.push(std::move(st));
    }
}

// Rewind one step (about 8 frames). Returns the steps left, or -1 when there is no history.
EMSCRIPTEN_KEEPALIVE int k_rewind_step() {
    if (!g_rewind.size() || g_link.up) return -1;
    g_walk5.cancel("");
    auto st = g_rewind.pop();
    if (g_nds) { g_nds->load_state(st); g_nds->run_frame(); g_nds->samples().clear(); return (int)g_rewind.size(); }
    if (g_gba) g_gba->load_state(st); else if (g_gb) g_gb->load_state(st);
    if (g_gba) { g_gba->run_frame(); g_gba->samples().clear(); }
    else if (g_gb) { g_gb->set_buttons(0); g_gb->run_frame(); g_gb->apu.samples().clear(); if (g_assist_on) g_assist.update(*g_gb); }
    return (int)g_rewind.size();
}

// Gen 1 Pokémon assist: panels, guide path, mini-map (JSON for the UI)
EMSCRIPTEN_KEEPALIVE int k_assist_ok() { return g_assist_on && g_gb ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE const char* k_assist_json() { g_json = g_assist_on ? g_assist.json() : "{\"ok\":false}"; return g_json.c_str(); }
// PKHeX-style editor: 32 KB save image of the live game, and applying an edited one
EMSCRIPTEN_KEEPALIVE const char* k_editor_data() { g_json = g_assist_on ? g_assist.editor_data_json() : "{}"; return g_json.c_str(); }
EMSCRIPTEN_KEEPALIVE uint8_t* k_live_get() { g_out = g_assist_on ? g_assist.live_image(*g_gb) : std::vector<uint8_t>(); return g_out.data(); }
EMSCRIPTEN_KEEPALIVE const char* k_live_put(int len) {
    std::vector<uint8_t> d(g_buf.begin(), g_buf.begin() + len);
    g_json = g_assist_on ? g_assist.live_apply(*g_gb, d) : "Not supported";
    if (g_json.empty()) g_rewind.clear(); // rewinding past an edit would undo it
    return g_json.c_str();
}
EMSCRIPTEN_KEEPALIVE void k_assist_guide(int on) { if (g_assist_p) g_assist.guide_on = on != 0; }
EMSCRIPTEN_KEEPALIVE void k_assist_target(int dir) { if (g_assist_on) g_assist.cycle_target(dir); }
// mini-map pixels as RGBA bytes (size from the JSON map w/h)
EMSCRIPTEN_KEEPALIVE uint32_t* k_assist_map() {
    if (!g_assist_on) return g_map_rgba.data();
    const auto& px = g_assist.map_pixels();
    g_map_rgba.resize(px.size());
    for (size_t i = 0; i < px.size(); i++) { uint32_t c = px[i]; g_map_rgba[i] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
    return g_map_rgba.data();
}

// Pokémon Gen 1 naming screen: type letters with a keyboard
EMSCRIPTEN_KEEPALIVE int k_name_active() { return g_gb && g_typer.active(*g_gb) ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE void k_name_type(int ch) { if (ch > 0 && ch < 128) g_typer.type((char)ch); }
EMSCRIPTEN_KEEPALIVE void k_name_back() { g_typer.backspace(); }
EMSCRIPTEN_KEEPALIVE void k_name_done() { g_typer.finish(); }

// RGBA bytes for canvas ImageData
EMSCRIPTEN_KEEPALIVE uint32_t* k_frame() {
    if (g_nds) {
        for (int s = 0; s < 2; s++) {
            const uint32_t* src = s ? g_nds->bottom() : g_nds->top();
            uint32_t* dst = g_rgba.data() + s * 256 * 192;
            for (int i = 0; i < 256 * 192; i++) { uint32_t c = src[i]; dst[i] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
        }
        return g_rgba.data();
    }
    const uint32_t* src = g_gba ? g_gba->frame() : (g_gb ? g_gb->frame() : nullptr);
    if (!src) return g_rgba.data();
    for (size_t i = 0; i < g_rgba.size(); i++) {
        uint32_t c = src[i];
        g_rgba[i] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
    }
    return g_rgba.data();
}

static std::vector<int16_t>* audio_vec() { return g_nds ? &g_nds->samples() : g_gba ? &g_gba->samples() : (g_gb ? &g_gb->apu.samples() : nullptr); }
EMSCRIPTEN_KEEPALIVE int16_t* k_audio() { auto v = audio_vec(); return v ? v->data() : nullptr; }
EMSCRIPTEN_KEEPALIVE int k_audio_len() { auto v = audio_vec(); return v ? (int)v->size() : 0; }
EMSCRIPTEN_KEEPALIVE void k_audio_clear() { auto v = audio_vec(); if (v) v->clear(); }

// battery saves
EMSCRIPTEN_KEEPALIVE int k_has_save() { return g_nds ? g_nds->has_save() : g_gba ? g_gba->has_save() : (g_gb ? g_gb->cart.has_battery() : 0); }
EMSCRIPTEN_KEEPALIVE int k_save_dirty() { return g_nds ? g_nds->save_dirty : g_gba ? g_gba->save_dirty : (g_gb ? g_gb->cart.ram_dirty : 0); }
EMSCRIPTEN_KEEPALIVE uint8_t* k_save_get() {
    g_out = g_nds ? g_nds->save_data() : g_gba ? g_gba->save_data() : (g_gb ? g_gb->cart.save_data() : std::vector<uint8_t>());
    if (g_nds) g_nds->save_dirty = false;
    else if (g_gba) g_gba->save_dirty = false; else if (g_gb) g_gb->cart.ram_dirty = false;
    return g_out.data();
}
EMSCRIPTEN_KEEPALIVE int k_out_len() { return (int)g_out.size(); }
EMSCRIPTEN_KEEPALIVE void k_save_set(int len) {
    std::vector<uint8_t> d(g_buf.begin(), g_buf.begin() + len);
    if (g_nds) { g_nds->load_save_data(d); g_nds->save_dirty = false; }
    else if (g_gba) { g_gba->load_save_data(d); g_gba->save_dirty = false; }
    else if (g_gb) { g_gb->cart.load_save_data(d); g_gb->cart.ram_dirty = false; }
}

// save states
EMSCRIPTEN_KEEPALIVE uint8_t* k_state_get() {
    g_out = g_nds ? g_nds->save_state() : g_gba ? g_gba->save_state() : (g_gb ? g_gb->save_state() : std::vector<uint8_t>());
    return g_out.data();
}
EMSCRIPTEN_KEEPALIVE int k_state_set(int len) {
    std::vector<uint8_t> d(g_buf.begin(), g_buf.begin() + len);
    if (g_nds) { g_walk5.cancel(""); bool ok = g_nds->load_state(d); g_rewind.clear(); return ok; }
    return g_gba ? g_gba->load_state(d) : (g_gb ? g_gb->load_state(d) : 0);
}

// ---------------- tap to walk (Pokémon Gen 1 + Gen 3). x, y = pixel on the game screen.
// Returns "" when the player starts walking, else a short reason to show.
EMSCRIPTEN_KEEPALIVE const char* k_walk_tap(int x, int y) {
    if (g_nds) g_walk_msg = !g5_game() ? "Tap to walk works in Pokémon Black, White, Black 2 and White 2" : g_dsnp_run ? "Not while linked" : (y >= 192 ? "" : g_walk5.tap(g_nds->main_ram(), g_nds->top(), x, y));
    else if (g_gba) g_walk_msg = g_np_active_c() ? "Not while linked" : g_walk3.tap(*g_gba, x, y);
    else if (g_gb && g_assist_on) g_walk_msg = g_assist.tap(*g_gb, x, y);
    else g_walk_msg = "Tap to walk works in the Pokémon games";
    return g_walk_msg.c_str();
}
// long press / right-click: name of the bag item there that can be tossed ("" = none), and toss it (all)
EMSCRIPTEN_KEEPALIVE const char* k_toss_name(int x, int y) {
    g_walk_msg = g_gb && g_assist_on ? g_assist.toss_name(*g_gb, x, y) : g_gba && !g_np_active_c() ? g_walk3.toss_name(*g_gba, x, y) : "";
    return g_walk_msg.c_str();
}
EMSCRIPTEN_KEEPALIVE const char* k_toss(int x, int y) {
    g_walk_msg = g_gb && g_assist_on ? g_assist.toss(*g_gb, x, y) : g_gba && !g_np_active_c() ? g_walk3.toss(*g_gba, x, y) : "Not in this game";
    return g_walk_msg.c_str();
}
// 0 = no Pokémon game, 1 = supported
EMSCRIPTEN_KEEPALIVE int k_walk_ok() { if (g_nds) return g5_game() ? 1 : 0; return (g_gba && g_walk3.supported()) || (g_gb && g_assist_on) ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE int k_walk_active() { if (g_nds) return g_walk5.active(); return g_gba ? g_walk3.active() : (g_gb && g_assist_on && g_assist.walking()); }
EMSCRIPTEN_KEEPALIVE void k_walk_cancel() { g_walk5.cancel(""); if (g_gba) g_walk3.cancel(""); if (g_gb && g_assist_on) g_assist.walk_cancel(""); }
// why the last walk ended ("" = arrived)
EMSCRIPTEN_KEEPALIVE const char* k_walk_status() { g_walk_msg = g_nds ? g_walk5.status : g_gba ? g_walk3.status : (g_gb && g_assist_on ? g_assist.walk_status : ""); return g_walk_msg.c_str(); }
// target cell's top-left on screen (x | y << 16, both + 1024), 0 when none
EMSCRIPTEN_KEEPALIVE int k_walk_marker() {
    int x, y;
    if (g_nds) { if (!g_walk5.marker(g_nds->main_ram(), x, y)) return 0; x -= 8; y -= 7; }
    else if (g_gba && g_walk3.walking_path()) { x = g_walk3.target_x; y = g_walk3.target_y; }
    else if (g_gb && g_assist_on && g_assist.walking()) { x = g_assist.walk_marker_x; y = g_assist.walk_marker_y; }
    else return 0;
    if (x < -512 || y < -512 || x > 512 || y > 512) return 0;
    return (x + 1024) | (y + 1024) << 16;
}

// bulk read for the Gen 3 panels (EWRAM/IWRAM); result in g_out, length k_out_len()
EMSCRIPTEN_KEEPALIVE uint8_t* k_mem(int a, int n) {
  g_out.resize(n > 0 ? n : 0);
  for (int i = 0; i < n; i++) g_out[i] = g_nds ? g_nds->a9_read8((uint32_t)(a + i)) : g_gba ? g_gba->peek8((uint32_t)(a + i)) : (g_gb ? g_gb->peek((uint16_t)(a + i)) : 0);
  return g_out.data();
}
EMSCRIPTEN_KEEPALIVE int k_peek(int a) { return g_nds ? g_nds->a9_read8((uint32_t)a) : g_gba ? g_gba->peek8((uint32_t)a) : (g_gb ? g_gb->peek((uint16_t)a) : 0); }

EMSCRIPTEN_KEEPALIVE void k_reset() { g_walk5.cancel(""); if (g_nds) g_nds->reset(); if (g_gba) g_gba->reset(); if (g_gb) g_gb->reset(); }

// cheats. GB/GBC: one GameShark / Game Genie code per call. GBA: one whole cheat (all its lines) per call:
// CodeBreaker, GameShark v1/v2, Action Replay v3 / GameShark SP (encrypted or not), or AAAAAAAA:VV.
static std::string g_cheat_err;
EMSCRIPTEN_KEEPALIVE int k_cheat_add(const char* code) { g_cheat_err.clear(); return g_nds ? g_nds->add_cheat_code(code, &g_cheat_err) : g_gba ? g_gba->add_cheat_code(code, &g_cheat_err) : g_gb ? g_gb->add_cheat_code(code) : 0; }
EMSCRIPTEN_KEEPALIVE const char* k_cheat_error() { return g_cheat_err.c_str(); }
// write RAM for the Gen 3 quick cheats (EWRAM/IWRAM only)
EMSCRIPTEN_KEEPALIVE void k_poke(int a, int w, int v) {
    uint32_t ad = (uint32_t)a;
    if (!g_gba || ((ad >> 24) != 2 && (ad >> 24) != 3)) return;
    g_gba->cheat_write(ad, w, (uint32_t)v);
}
EMSCRIPTEN_KEEPALIVE void k_cheat_clear() { if (g_nds) g_nds->clear_cheats(); if (g_gb) g_gb->clear_cheats(); if (g_gba) g_gba->clear_cheats(); }

// link cable (GB/GBC)
EMSCRIPTEN_KEEPALIVE void k_link_state(int up, int host) {
    bool was = g_link.up;
    g_link.up = up; g_link.host = host;
    if (!up) { g_link.in.clear(); g_link.out.clear(); if (was && g_gb) g_gb->link_disconnected(); }
}
EMSCRIPTEN_KEEPALIVE void k_link_in(int type, int b) { g_link.in.push_back({(uint8_t)type, (uint8_t)b}); }
// Hand received bytes to the Game Boy right away (between frames), so a waiting receiver answers without waiting for the next frame.
EMSCRIPTEN_KEEPALIVE void k_link_poll() { if (g_gb && g_link.up) g_link.poll(*g_gb); }
EMSCRIPTEN_KEEPALIVE int k_link_stalled() { return g_gb && g_link.up && g_gb->link_stalled() ? 1 : 0; }
EMSCRIPTEN_KEEPALIVE uint8_t* k_link_out() { g_out = g_link.out; g_link.out.clear(); return g_out.data(); }

}

namespace { bool g_np_active_c() { return k_np_active() != 0; } }
