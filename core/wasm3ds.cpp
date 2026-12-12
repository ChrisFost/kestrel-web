// Kestrel 3DS core for the phone app: runs inside a Web Worker (app/k3ds-worker.js). The game file stays in the
// browser and is read on demand (Module.k3Read); keys and the save folder live in the worker's memory file system.
#include <emscripten.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "../src/n3ds/n3ds.h"
#include "../src/n3ds/dsp.h"
#include "../src/n3ds/gpu.h"
#include "../src/n3ds/loader.h"

static std::unique_ptr<n3ds::System> g_s;
static std::string g_err;
static std::vector<uint32_t> g_rgba(400 * 480);   // top 400x240, then bottom 320x240 centred (x 40..359)
static std::vector<int16_t> g_audio;

extern "C" {

EMSCRIPTEN_KEEPALIVE int k3_load(const char* path, const char* keys, const char* user_dir, double rtc) {
    g_s.reset(new n3ds::System());
    g_s->keys_path = keys; g_s->user_dir = user_dir;
    if (rtc > 0) g_s->rtc_epoch_override = (int64_t)rtc;
    g_err.clear();
    if (!g_s->load(path, g_err)) { g_s.reset(); return 0; }
    return 1;
}
EMSCRIPTEN_KEEPALIVE const char* k3_error() { return g_err.c_str(); }
EMSCRIPTEN_KEEPALIVE const char* k3_stop_reason() { static std::string r; r = g_s ? g_s->stop_reason : ""; return r.c_str(); }

// one video frame with these buttons (DS/3DS key bits) and the stylus; returns 0 when the game stopped
EMSCRIPTEN_KEEPALIVE int k3_frame(uint32_t keys, int touch, int x, int y) {
    if (!g_s) return 0;
    g_s->keys = keys; g_s->touch = touch != 0; g_s->touch_x = x; g_s->touch_y = y;
    bool ok = g_s->run_frame();
    auto& smp = g_s->dsp->samples;
    g_audio.insert(g_audio.end(), smp.begin(), smp.end());
    smp.clear();
    if (g_audio.size() > 32728 * 2) g_audio.erase(g_audio.begin(), g_audio.end() - 32728);   // keep at most ~0.5 s
    return ok ? 1 : 0;
}

// RGBA (canvas byte order) of both screens, 400x480
EMSCRIPTEN_KEEPALIVE uint32_t* k3_frame_rgba() {
    if (!g_s) return g_rgba.data();
    auto cv = [](uint32_t c) { return 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); };
    const uint32_t* t = g_s->fb.top.data();
    for (int i = 0; i < 400 * 240; i++) g_rgba[i] = cv(t[i]);
    const uint32_t* b = g_s->fb.bottom.data();
    for (int y = 0; y < 240; y++) {
        uint32_t* row = g_rgba.data() + (240 + y) * 400;
        for (int x = 0; x < 40; x++) { row[x] = 0xFF000000u; row[360 + x] = 0xFF000000u; }
        for (int x = 0; x < 320; x++) row[40 + x] = cv(b[y * 320 + x]);
    }
    return g_rgba.data();
}

EMSCRIPTEN_KEEPALIVE int16_t* k3_audio() { return g_audio.data(); }
EMSCRIPTEN_KEEPALIVE int k3_audio_len() { return (int)g_audio.size(); }
EMSCRIPTEN_KEEPALIVE void k3_audio_clear() { g_audio.clear(); }
EMSCRIPTEN_KEEPALIVE double k3_title_id() { return g_s && g_s->rom ? (double)g_s->rom->program_id : 0; }
EMSCRIPTEN_KEEPALIVE void k3_set_skip(int n) { if (g_s) g_s->gpu->skip_level = n < 0 ? 0 : n > 3 ? 3 : n; }
EMSCRIPTEN_KEEPALIVE int k3_threads() { return n3ds::gpu_threads(); }
EMSCRIPTEN_KEEPALIVE void k3_close() { g_s.reset(); }

}
