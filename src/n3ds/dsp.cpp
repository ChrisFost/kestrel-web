#include "dsp.h"
#include "services.h"
#include <cstring>
#include <algorithm>

namespace n3ds {

constexpr uint64_t kAudioFrameTicks = (uint64_t)(kTickHz * 160 / 32728.498);
constexpr uint32_t kRegion0 = 0x50000, kRegion1 = 0x70000; // byte offsets in DSP RAM

// Layout of the shared audio structures in each region (byte offsets, laid out back to back by size).
// The game uses whatever addresses the pipe reports, so only sizes and non-overlap matter here.
// Structure sizes from 3dbrew.org "DSP Memory Region".
enum : uint32_t {
    kFrameCounter = 0x0000,                       // u16
    kSourceConfig = 0x0002,                       // 24 x 192
    kSourceStatus = kSourceConfig + 24 * 192,     // 24 x 12
    kAdpcmCoefs = kSourceStatus + 24 * 12,        // 24 x 32
    kDspConfig = kAdpcmCoefs + 24 * 32,           // 0xC4
    kDspStatus = kDspConfig + 0xC4,               // 0x20
    kFinalSamples = kDspStatus + 0x20,            // 640 (L[160], R[160])
    kInterSamples = kFinalSamples + 640,          // 160 x 16
    kCompressor = kInterSamples + 160 * 16,       // 0x34
    kDebug = kCompressor + 0x34,                  // 0x260
    kUnknown = kDebug + 0x260,                    // 5 x 0x38
};
static const uint32_t kStructOffsets[15] = {
    kFrameCounter, kSourceConfig, kSourceStatus, kAdpcmCoefs, kDspConfig, kDspStatus, kFinalSamples, kInterSamples,
    kCompressor, kDebug, kUnknown, kUnknown + 0x38, kUnknown + 0x70, kUnknown + 0xA8, kUnknown + 0xE0,
};

void Dsp::write_pipe(int ch, const uint8_t* data, size_t n) {
    if (ch != 2 || n < 2) return;
    uint16_t state = data[0] | (data[1] << 8);
    if (state == 0 || state == 2) { // Initialize / Wakeup
        running = true;
        std::vector<uint8_t>& o = pipe_out[2];
        o.clear();
        auto put16 = [&](uint16_t v) { o.push_back(v & 0xFF); o.push_back(v >> 8); };
        put16(15);
        for (uint32_t off : kStructOffsets) put16((uint16_t)(0x8000 + off / 2));
        next_frame = sys.ticks + kAudioFrameTicks;
        if (pipe_event[2]) { pipe_event[2]->signaled = true; sys.signal(pipe_event[2].get()); }
    } else if (state == 1 || state == 3) {
        running = false;
        if (pipe_event[2]) { pipe_event[2]->signaled = true; sys.signal(pipe_event[2].get()); }
    }
}

// The DSP is a 16-bit machine: 32-bit values in the shared structures are stored high half first.
static uint32_t rd32d(const uint8_t* p) { uint16_t hi, lo; std::memcpy(&hi, p, 2); std::memcpy(&lo, p + 2, 2); return (uint32_t)hi << 16 | lo; }
static void wr32d(uint8_t* p, uint32_t v) { uint16_t hi = v >> 16, lo = (uint16_t)v; std::memcpy(p, &hi, 2); std::memcpy(p + 2, &lo, 2); }
static uint16_t rd16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
static float rdf(const uint8_t* p) { float f; std::memcpy(&f, p, 4); return f; }

namespace {
enum : uint32_t {
    D_FORMAT = 1u << 0, D_MONO_STEREO = 1u << 1, D_ADPCM_COEF = 1u << 2, D_PARTIAL_EMBEDDED = 1u << 3, D_PARTIAL_RESET = 1u << 4,
    D_ENABLE = 1u << 16, D_INTERP = 1u << 17, D_RATE = 1u << 18, D_QUEUE = 1u << 19, D_LOOP = 1u << 20, D_PLAYPOS = 1u << 21,
    D_FILTERS = 1u << 22, D_SIMPLE = 1u << 23, D_BIQUAD = 1u << 24, D_GAIN0 = 1u << 25, D_GAIN1 = 1u << 26, D_GAIN2 = 1u << 27,
    D_SYNC = 1u << 28, D_RESET = 1u << 29, D_EMBEDDED = 1u << 30,
};
}

void Dsp::Voice::reset() {
    queue.clear(); has_cur = false; pos = 0; frac = 0; cur_id = 0; id_dirty = false; prev[0] = prev[1] = 0; last[0] = last[1] = 0;
}

void Dsp::voice_config(int i, uint8_t* cfg, uint8_t* coefs) {
    Voice& v = voices[i];
    uint32_t dirty = rd32d(cfg);
    if (!dirty) return;
    if (dirty & (D_RESET | D_PARTIAL_RESET)) v.reset();
    if (dirty & D_ENABLE) v.enabled = rd16(cfg + 160) != 0;
    if (dirty & D_SYNC) v.sync = rd16(cfg + 162);
    if (dirty & D_RATE) { v.rate = rdf(cfg + 52); if (!(v.rate > 0 && v.rate < 64)) v.rate = 1; }
    if (dirty & (D_FORMAT | D_MONO_STEREO)) {
        uint16_t f = rd16(cfg + 180);
        v.stereo = (f & 3) == 2;
        v.codec = (f >> 2) & 3;
    }
    if (dirty & (D_GAIN0 | D_GAIN1 | D_GAIN2)) for (int m = 0; m < 3; m++) for (int c = 0; c < 4; c++) v.gain[m][c] = rdf(cfg + 4 + (m * 4 + c) * 4);
    if (dirty & D_ADPCM_COEF) for (int k = 0; k < 16; k++) v.coef[k] = (int16_t)rd16(coefs + k * 2);
    if (dirty & (D_EMBEDDED | D_PARTIAL_EMBEDDED)) {
        Buf b;
        b.pa = rd32d(cfg + 172); b.len = rd32d(cfg + 176);
        b.adpcm_ps = cfg[182]; b.yn1 = (int16_t)rd16(cfg + 184); b.yn2 = (int16_t)rd16(cfg + 186);
        b.adpcm_dirty = cfg[188] & 1; b.loop = (cfg[188] >> 1) & 1; b.id = rd16(cfg + 190);
        b.start = (dirty & D_PLAYPOS) ? rd32d(cfg + 164) : 0;
        if (b.len) v.queue.push_back(b);
    }
    if (dirty & D_QUEUE) {
        uint16_t mask = rd16(cfg + 74);
        for (int k = 0; k < 4; k++) {
            if (!(mask & (1 << k))) continue;
            const uint8_t* q = cfg + 76 + k * 20;
            Buf b;
            b.pa = rd32d(q); b.len = rd32d(q + 4);
            b.adpcm_ps = q[8]; b.yn1 = (int16_t)rd16(q + 10); b.yn2 = (int16_t)rd16(q + 12);
            b.adpcm_dirty = q[14]; b.loop = q[15]; b.id = rd16(q + 16);
            if (b.len) v.queue.push_back(b);
        }
        uint16_t z = 0; std::memcpy(cfg + 74, &z, 2);
    }
    // keep the queue in buffer-id order (ids may arrive out of order across the two regions)
    std::stable_sort(v.queue.begin(), v.queue.end(), [](const Buf& a, const Buf& b) { return (int16_t)(a.id - b.id) < 0; });
    wr32d(cfg, 0);
}

bool Dsp::next_buffer(Voice& v) {
    if (v.queue.empty()) { v.has_cur = false; return false; }
    v.cur = v.queue.front(); v.queue.pop_front();
    v.has_cur = true; v.pos = v.cur.start; v.frac = 0;
    if (v.cur.adpcm_dirty) { v.ps = v.cur.adpcm_ps; v.yn1 = v.cur.yn1; v.yn2 = v.cur.yn2; }
    if (v.cur_id != v.cur.id) v.id_dirty = true;
    v.cur_id = v.cur.id;
    return true;
}

// decode one sample frame (L, R) at position v.pos of the current buffer
bool Dsp::fetch(Voice& v, int16_t out[2]) {
    while (!v.has_cur || v.pos >= v.cur.len) {
        if (v.has_cur && v.cur.loop) { v.pos = 0; if (v.cur.adpcm_dirty) { v.ps = v.cur.adpcm_ps; v.yn1 = v.cur.yn1; v.yn2 = v.cur.yn2; } continue; }
        if (!next_buffer(v)) return false;
    }
    uint32_t p = v.pos++;
    int ch = v.stereo ? 2 : 1;
    switch (v.codec) {
    case 0: { // PCM8
        uint8_t* d = sys.phys_ptr(v.cur.pa + p * ch);
        if (!d) return false;
        out[0] = (int16_t)((int8_t)d[0] << 8); out[1] = ch == 2 ? (int16_t)((int8_t)d[1] << 8) : out[0];
        break;
    }
    case 1: { // PCM16
        uint8_t* d = sys.phys_ptr(v.cur.pa + p * 2 * ch);
        if (!d) return false;
        std::memcpy(&out[0], d, 2);
        if (ch == 2) std::memcpy(&out[1], d + 2, 2); else out[1] = out[0];
        break;
    }
    default: { // DSP-ADPCM (mono): frames of 8 bytes = header + 14 samples
        uint32_t frame = p / 14, k = p % 14;
        uint8_t* d = sys.phys_ptr(v.cur.pa + frame * 8);
        if (!d) return false;
        if (k == 0) v.ps = d[0];
        uint8_t byte = d[1 + k / 2];
        int nib = (k & 1) ? (byte & 0xF) : (byte >> 4);
        if (nib >= 8) nib -= 16;
        int scale = 1 << (v.ps & 0xF), pred = (v.ps >> 4) & 7;
        int32_t c1 = v.coef[pred * 2], c2 = v.coef[pred * 2 + 1];
        int32_t s = ((nib * scale) << 11) + 1024 + c1 * v.yn1 + c2 * v.yn2;
        s >>= 11;
        if (s > 32767) s = 32767; if (s < -32768) s = -32768;
        v.yn2 = v.yn1; v.yn1 = (int16_t)s;
        out[0] = out[1] = (int16_t)s;
        break;
    }
    }
    return true;
}

void Dsp::audio_frame() {
    // the region the game wrote last carries the higher frame counter (with wrap-around)
    uint16_t c0, c1;
    std::memcpy(&c0, sys.dspram + kRegion0, 2); std::memcpy(&c1, sys.dspram + kRegion1, 2);
    uint8_t* reg = (uint16_t)(c1 - c0) < 0x8000 && c1 != c0 ? sys.dspram + kRegion1 : sys.dspram + kRegion0;
    float mix[160][2] = {};
    for (int i = 0; i < 24; i++) {
        uint8_t* cfg = reg + kSourceConfig + i * 192;
        voice_config(i, cfg, reg + kAdpcmCoefs + i * 32);
        Voice& v = voices[i];
        if (v.enabled) {
            float gl = v.gain[0][0] + v.gain[0][2] * 0.7f, gr = v.gain[0][1] + v.gain[0][3] * 0.7f;
            for (int s = 0; s < 160; s++) {
                // linear interpolation between the last two decoded sample frames
                v.frac += v.rate;
                while (v.frac >= 1.0) {
                    v.frac -= 1.0;
                    v.prev[0] = v.last[0]; v.prev[1] = v.last[1];
                    int16_t o[2];
                    if (fetch(v, o)) { v.last[0] = o[0]; v.last[1] = o[1]; }
                    else { v.last[0] = v.last[1] = 0; }
                }
                float t = (float)v.frac;
                float l = v.prev[0] + (v.last[0] - v.prev[0]) * t, r = v.prev[1] + (v.last[1] - v.prev[1]) * t;
                mix[s][0] += l * gl; mix[s][1] += r * gr;
            }
        }
        uint8_t* st = reg + kSourceStatus + i * 12;
        st[0] = v.enabled && (v.has_cur || !v.queue.empty()) ? 1 : 0;
        st[1] = v.id_dirty ? 1 : 0; v.id_dirty = false;
        std::memcpy(st + 2, &v.sync, 2);
        wr32d(st + 4, v.has_cur ? v.pos : 0);
        std::memcpy(st + 8, &v.cur_id, 2);
    }
    int16_t* fl = (int16_t*)(reg + kFinalSamples);
    for (int s = 0; s < 160; s++) {
        int32_t l = (int32_t)mix[s][0], r = (int32_t)mix[s][1];
        l = l > 32767 ? 32767 : l < -32768 ? -32768 : l; r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
        fl[s] = (int16_t)l; fl[160 + s] = (int16_t)r;
        samples.push_back((int16_t)l); samples.push_back((int16_t)r);
    }
    if (samples.size() > 32768 * 2) samples.erase(samples.begin(), samples.begin() + (samples.size() - 32768 * 2));
    if (pipe_event[2]) { pipe_event[2]->signaled = true; sys.signal(pipe_event[2].get()); }
}

void Dsp::frame() {
    if (!running) return;
    while (next_frame <= sys.ticks) { audio_frame(); next_frame += kAudioFrameTicks; }
}

// ---------------------------------------------------------------- dsp::DSP service

class DspService : public Service {
  public:
    using Service::Service;
    bool handle(Thread& t, uint32_t* cmd, uint32_t) override {
        Dsp& d = *sys.dsp;
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x0001: cmd[0] = ipc_hdr(1, 2, 0); cmd[1] = RES_OK; cmd[2] = d.loaded ? 1 : 0; return true; // RecvData
        case 0x0002: cmd[0] = ipc_hdr(2, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true;                // RecvDataIsReady
        case 0x0007: d.semaphore = (uint16_t)cmd[1]; if (d.sem_event) { d.sem_event->signaled = true; sys.signal(d.sem_event.get()); } cmd[0] = ipc_hdr(7, 1, 0); cmd[1] = RES_OK; return true;
        case 0x000C: { uint32_t a = cmd[1]; cmd[0] = ipc_hdr(0xC, 2, 0); cmd[1] = RES_OK; cmd[2] = 0x1FF40000 + (a << 1); return true; } // ConvertProcessAddressFromDspDram
        case 0x000D: { // WriteProcessPipe(channel, size, static desc, ptr)
            uint32_t ch = cmd[1], n = cmd[2];
            std::vector<uint8_t> data(n); sys.read_block(cmd[4], data.data(), n);
            d.write_pipe((int)ch, data.data(), n);
            cmd[0] = ipc_hdr(0xD, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x000E: case 0x0010: { // ReadPipe / ReadPipeIfPossible(channel, peer, size)
            uint32_t ch = cmd[1] & 3, n = cmd[3] & 0xFFFF;
            auto& q = d.pipe_out[ch];
            uint32_t got = std::min<uint32_t>(n, (uint32_t)q.size());
            uint32_t a = ipc_write_static(sys, t, 0, q.data(), got);
            q.erase(q.begin(), q.begin() + got);
            if (id == 0x0010) { cmd[0] = ipc_hdr(0x10, 2, 2); cmd[1] = RES_OK; cmd[2] = got; cmd[3] = ipc_static_desc(got, 0); cmd[4] = a; }
            else { cmd[0] = ipc_hdr(0xE, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_static_desc(got, 0); cmd[3] = a; }
            return true;
        }
        case 0x0011: { uint32_t size = cmd[1], ptr = cmd[5]; d.loaded = true; cmd[0] = ipc_hdr(0x11, 2, 2); cmd[1] = RES_OK; cmd[2] = 1; cmd[3] = (size << 4) | 0xA; cmd[4] = ptr; return true; } // LoadComponent
        case 0x0012: d.loaded = false; d.running = false; cmd[0] = ipc_hdr(0x12, 1, 0); cmd[1] = RES_OK; return true;
        case 0x0013: case 0x0014: case 0x0017: case 0x0021: case 0x0018: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        case 0x0015: { // RegisterInterruptEvents(interrupt, channel, event)
            uint32_t type = cmd[1], ch = cmd[2];
            auto ev = std::static_pointer_cast<KEvent>(sys.get_handle(cmd[4]));
            if (type == 2 && ch < 4) d.pipe_event[ch] = ev;
            cmd[0] = ipc_hdr(0x15, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0016: { // GetSemaphoreEventHandle
            if (!d.sem_event) d.sem_event = sys.make_event(ResetType::OneShot, "DSP sem");
            cmd[0] = ipc_hdr(0x16, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_copy_handles(1); cmd[3] = sys.add_handle(d.sem_event); return true;
        }
        case 0x001F: cmd[0] = ipc_hdr(0x1F, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true; // GetHeadphoneStatus
        case 0x0020: cmd[0] = ipc_hdr(0x20, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true;
        default:
            sys.log("dsp: unhandled %08X", cmd[0]);
            cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        }
    }
};

std::shared_ptr<Service> make_dsp_service(System& s) { return std::make_shared<DspService>(s, "dsp::DSP"); }

} // namespace n3ds
