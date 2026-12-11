// Core HLE services: srv:, APT, HID, CFG, PTM and the many small services games touch at startup.
// Command numbers and layouts from 3dbrew.org service pages.
#include "services.h"
#include "gpu.h"
#include "dsp.h"
#include "loader.h"
#include <cstring>

namespace n3ds {

uint32_t ipc_write_static(System& sys, Thread& t, int idx, const void* data, uint32_t n) {
    uint32_t desc = sys.rd32(t.tls + 0x180 + idx * 8), addr = sys.rd32(t.tls + 0x184 + idx * 8);
    uint32_t cap = desc >> 14;
    if (n > cap) n = cap;
    if (addr && n) sys.write_block(addr, data, n);
    return addr;
}

bool StubService::handle(Thread& t, uint32_t* cmd, uint32_t) {
    uint16_t id = cmd[0] >> 16;
    auto it = cmds.find(id);
    if (it != cmds.end()) { it->second(t, cmd); return true; }
    if (!warned.count(id)) { warned.insert(id); sys.log("%s: unhandled command %04X (%08X), answering success", name.c_str(), id, cmd[0]); }
    // generic success with a few zeroed output words
    cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = RES_OK; cmd[2] = 0;
    return true;
}

// ---------------------------------------------------------------- srv:

class SrvService : public Service {
  public:
    using Service::Service;
    std::shared_ptr<KSemaphore> notif = std::make_shared<KSemaphore>();
    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x0001: cmd[0] = ipc_hdr(1, 1, 0); cmd[1] = RES_OK; return true; // RegisterClient
        case 0x0002: { // EnableNotification
            notif->max = 64;
            cmd[0] = ipc_hdr(2, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_copy_handles(1); cmd[3] = sys.add_handle(notif); return true;
        }
        case 0x0005: { // GetServiceHandle(name[8], len, flags)
            char n[9] = {}; std::memcpy(n, &cmd[1], 8); n[std::min<uint32_t>(cmd[3], 8)] = 0;
            uint32_t h = sys.connect_service(n);
            if (!h) {
                sys.log("srv: service '%s' not available", n);
                cmd[0] = ipc_hdr(5, 1, 0); cmd[1] = 0xD8E06406; return true;
            }
            if (sys.verbose) sys.log("srv: connected to %s", n);
            cmd[0] = ipc_hdr(5, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_move_handles(1); cmd[3] = h; return true;
        }
        case 0x0009: case 0x000A: case 0x000C: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true; // Subscribe/Unsubscribe/Publish
        case 0x000B: cmd[0] = ipc_hdr(0xB, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true;             // ReceiveNotification
        case 0x000E: { // IsServiceRegistered
            char n[9] = {}; std::memcpy(n, &cmd[1], 8); n[std::min<uint32_t>(cmd[3], 8)] = 0;
            cmd[0] = ipc_hdr(0xE, 2, 0); cmd[1] = RES_OK; cmd[2] = sys.services.count(n) ? 1 : 0; return true;
        }
        default:
            sys.log("srv: unhandled %08X", cmd[0]);
            cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        }
    }
};

// ---------------------------------------------------------------- APT (shared state for APT:U / APT:A / APT:S)

struct AptState {
    std::shared_ptr<KMutex> lock = std::make_shared<KMutex>();
    std::shared_ptr<KEvent> notif_event, param_event;
    bool param_ready = false;
    uint32_t param_sender = 0, param_cmd = 0, param_dest = 0;
    std::vector<uint8_t> param_data;
    KRef param_handle;
    std::shared_ptr<KSharedMem> font;
    std::vector<uint32_t> notifications;
    uint32_t cpu_limit = 0;
    uint32_t applet_pending = 0;         // library applet being started (HLE applets.cpp)
};

class AptService : public Service {
  public:
    AptService(System& s, std::string n, std::shared_ptr<AptState> st) : Service(s, std::move(n)), a(std::move(st)) {}
    std::shared_ptr<AptState> a;
    void send_param(uint32_t sender, uint32_t dest, uint32_t command, const std::vector<uint8_t>& data, KRef h) {
        a->param_ready = true; a->param_sender = sender; a->param_dest = dest; a->param_cmd = command; a->param_data = data; a->param_handle = h;
        if (a->param_event) { a->param_event->signaled = true; sys.signal(a->param_event.get()); }
    }
    bool handle(Thread& t, uint32_t* cmd, uint32_t) override;
};

std::shared_ptr<AptState> g_apt_state_dummy;

bool AptService::handle(Thread& t, uint32_t* cmd, uint32_t) {
    uint16_t id = cmd[0] >> 16;
    switch (id) {
    case 0x0001: // GetLockHandle
        cmd[0] = ipc_hdr(1, 3, 2); cmd[1] = RES_OK; cmd[2] = 0; cmd[3] = 0; cmd[4] = ipc_copy_handles(1); cmd[5] = sys.add_handle(a->lock);
        return true;
    case 0x0002: // Initialize(appid, attr)
        if (!a->notif_event) { a->notif_event = sys.make_event(ResetType::OneShot, "APT notif"); a->param_event = sys.make_event(ResetType::OneShot, "APT param"); }
        cmd[0] = ipc_hdr(2, 1, 3); cmd[1] = RES_OK; cmd[2] = ipc_copy_handles(2);
        cmd[3] = sys.add_handle(a->notif_event); cmd[4] = sys.add_handle(a->param_event);
        return true;
    case 0x0003: // Enable: the "home menu" wakes the application up
        cmd[0] = ipc_hdr(3, 1, 0); cmd[1] = RES_OK;
        send_param(0x101, 0x300, 1 /*Wakeup*/, {}, nullptr);
        return true;
    case 0x0004: case 0x0005: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true; // Finalize / GetAppletManInfo
    case 0x0006: { // GetAppletInfo(appid)
        cmd[0] = ipc_hdr(6, 7, 0); cmd[1] = RES_OK; cmd[2] = (uint32_t)sys.title_id; cmd[3] = (uint32_t)(sys.title_id >> 32);
        cmd[4] = 1; cmd[5] = 1; cmd[6] = 1; cmd[7] = 0; return true;
    }
    case 0x0009: cmd[0] = ipc_hdr(9, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true; // IsRegistered
    case 0x000B: { // InquireNotification
        uint32_t n = 0;
        if (!a->notifications.empty()) { n = a->notifications.front(); a->notifications.erase(a->notifications.begin()); }
        cmd[0] = ipc_hdr(0xB, 2, 0); cmd[1] = RES_OK; cmd[2] = n; return true;
    }
    case 0x000C: { // SendParameter(src, dst, cmd, size, handle desc, handle, static desc, addr)
        uint32_t src = cmd[1], dst = cmd[2], command = cmd[3], size = cmd[4];
        KRef h = sys.get_handle(cmd[6]);
        std::vector<uint8_t> data(size); sys.read_block(cmd[8], data.data(), size);
        sys.apt_send_to_applet(src, dst, command, data, h);
        cmd[0] = ipc_hdr(0xC, 1, 0); cmd[1] = RES_OK; return true;
    }
    case 0x000D: case 0x000E: { // ReceiveParameter / GlanceParameter(appid, size)
        uint32_t size = cmd[2];
        if (!a->param_ready) { cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = 0xC8A0CFEF; return true; }
        uint32_t n = std::min<uint32_t>(size, (uint32_t)a->param_data.size());
        uint32_t addr = ipc_write_static(sys, t, 0, a->param_data.data(), n);
        cmd[0] = ipc_hdr(id, 4, 4); cmd[1] = RES_OK; cmd[2] = a->param_sender; cmd[3] = a->param_cmd; cmd[4] = n;
        cmd[5] = ipc_move_handles(1); cmd[6] = a->param_handle ? sys.add_handle(a->param_handle) : 0;
        cmd[7] = ipc_static_desc(n, 0); cmd[8] = addr;
        if (id == 0x000D) { a->param_ready = false; a->param_handle = nullptr; }
        return true;
    }
    case 0x000F: { // CancelParameter
        bool had = a->param_ready; a->param_ready = false;
        cmd[0] = ipc_hdr(0xF, 2, 0); cmd[1] = RES_OK; cmd[2] = had; return true;
    }
    case 0x0016: case 0x0018: case 0x0015: case 0x0017: // PreloadLibraryApplet / PrepareToStartLibraryApplet / ...
        a->applet_pending = cmd[1];
        cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
    case 0x0019: case 0x001A: cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true; // IsReady / PrepareToStart...
    case 0x001E: { // StartLibraryApplet(appid, size, handle, buffer)
        uint32_t appid = cmd[1], size = cmd[2];
        KRef h = sys.get_handle(cmd[4]);
        std::vector<uint8_t> data(size); sys.read_block(cmd[6], data.data(), size);
        sys.apt_start_applet(appid, data, h);
        cmd[0] = ipc_hdr(0x1E, 1, 0); cmd[1] = RES_OK; return true;
    }
    case 0x003B: cmd[0] = ipc_hdr(0x3B, 1, 0); cmd[1] = RES_OK; return true; // CancelLibraryApplet
    case 0x003E: case 0x0040: case 0x0042: case 0x0043: case 0x0055: case 0x0056: case 0x0058: case 0x0054:
        cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
    case 0x0044: { // GetSharedFont
        if (!a->font) {
            a->font = std::make_shared<KSharedMem>(); a->font->size = 0x332000;
            a->font->paddr = sys.alloc_fcram(a->font->size, true);
            a->font->name = "APT font";
            sys.load_shared_font(a->font->paddr);
        }
        cmd[0] = ipc_hdr(0x44, 2, 2); cmd[1] = RES_OK; cmd[2] = 0x18000000 + 0; cmd[3] = ipc_copy_handles(1); cmd[4] = sys.add_handle(a->font);
        return true;
    }
    case 0x0046: cmd[0] = ipc_hdr(0x46, 1, 0); cmd[1] = RES_OK; return true; // GetWirelessRebootInfo
    case 0x004B: { // AppletUtility(utility, input size, output size, ...) -> result in cmd[2]
        cmd[0] = ipc_hdr(0x4B, 2, 2); cmd[1] = RES_OK; cmd[2] = RES_OK; cmd[3] = ipc_static_desc(0, 0); cmd[4] = 0; return true;
    }
    case 0x004F: a->cpu_limit = cmd[2]; cmd[0] = ipc_hdr(0x4F, 1, 0); cmd[1] = RES_OK; return true; // SetApplicationCpuTimeLimit
    case 0x0050: cmd[0] = ipc_hdr(0x50, 2, 0); cmd[1] = RES_OK; cmd[2] = a->cpu_limit; return true;
    case 0x0051: { // GetStartupArgument(size, type) -> exists
        uint32_t size = cmd[1]; std::vector<uint8_t> z(std::min<uint32_t>(size, 0x1000));
        uint32_t addr = ipc_write_static(sys, t, 0, z.data(), (uint32_t)z.size());
        cmd[0] = ipc_hdr(0x51, 2, 2); cmd[1] = RES_OK; cmd[2] = 0; cmd[3] = ipc_static_desc((uint32_t)z.size(), 0); cmd[4] = addr; return true;
    }
    case 0x004D: case 0x004E: { // GetProgramIdOnApplicationJump / ...
        cmd[0] = ipc_hdr(id, 7, 0); cmd[1] = RES_OK; cmd[2] = (uint32_t)sys.title_id; cmd[3] = (uint32_t)(sys.title_id >> 32); cmd[4] = 1;
        cmd[5] = (uint32_t)sys.title_id; cmd[6] = (uint32_t)(sys.title_id >> 32); cmd[7] = 1; return true;
    }
    case 0x0101: cmd[0] = ipc_hdr(0x101, 2, 0); cmd[1] = RES_OK; cmd[2] = sys.new3ds ? 1 : 0; return true; // CheckNew3DSApp
    case 0x0102: cmd[0] = ipc_hdr(0x102, 2, 0); cmd[1] = RES_OK; cmd[2] = sys.new3ds ? 1 : 0; return true; // CheckNew3DS
    case 0x0103: cmd[0] = ipc_hdr(0x103, 1, 0); cmd[1] = RES_OK; return true; // Unknown0x0103
    default:
        sys.log("%s: unhandled command %08X", name.c_str(), cmd[0]);
        cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
    }
}

std::shared_ptr<AptState> apt_state(System& s);

// ---------------------------------------------------------------- HID

class HidService : public Service {
  public:
    HidService(System& s, std::string n, std::shared_ptr<KSharedMem> m, std::vector<std::shared_ptr<KEvent>> ev) : Service(s, std::move(n)), mem(std::move(m)), events(std::move(ev)) {}
    std::shared_ptr<KSharedMem> mem;
    std::vector<std::shared_ptr<KEvent>> events;
    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x000A: // GetIPCHandles
            cmd[0] = ipc_hdr(0xA, 1, 7); cmd[1] = RES_OK; cmd[2] = ipc_copy_handles(6);
            cmd[3] = sys.add_handle(mem);
            for (int i = 0; i < 5; i++) cmd[4 + i] = sys.add_handle(events[i]);
            return true;
        case 0x0015: { float f = 14.375f; cmd[0] = ipc_hdr(0x15, 2, 0); cmd[1] = RES_OK; std::memcpy(&cmd[2], &f, 4); return true; }
        case 0x0016: { cmd[0] = ipc_hdr(0x16, 6, 0); cmd[1] = RES_OK; for (int i = 2; i < 7; i++) cmd[i] = 0; return true; }
        case 0x0017: cmd[0] = ipc_hdr(0x17, 2, 0); cmd[1] = RES_OK; cmd[2] = 0x3F; return true;
        default: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        }
    }
};

// ---------------------------------------------------------------- CFG

static void utf16_put(uint8_t* dst, const char* s, int max_chars) {
    for (int i = 0; i < max_chars; i++) { uint16_t c = (uint8_t)s[i]; dst[i * 2] = c & 0xFF; dst[i * 2 + 1] = c >> 8; if (!s[i]) break; }
}

bool cfg_block(System& sys, uint32_t block, std::vector<uint8_t>& out) {
    out.assign(0x100, 0);
    switch (block) {
    case 0x000A0000: out.assign(0x1C, 0); utf16_put(out.data(), sys.username.c_str(), 10); return true;  // username
    case 0x000A0001: out.assign(2, 0); out[0] = 1; out[1] = 1; return true;                               // birthday (month, day)
    case 0x000A0002: out.assign(1, sys.language); return true;                                           // language
    case 0x000B0000: out.assign(4, 0); out[2] = 2; out[3] = 49; return true;                              // country: USA
    case 0x000B0001: out.assign(0x800, 0); for (int i = 0; i < 16; i++) utf16_put(out.data() + i * 0x80, "United States", 64); return true;
    case 0x000B0002: out.assign(0x800, 0); for (int i = 0; i < 16; i++) utf16_put(out.data() + i * 0x80, "Texas", 64); return true;
    case 0x000B0003: out.assign(4, 0); return true;                                                      // coordinates
    case 0x00070001: out.assign(1, 1); return true;                                                      // sound: stereo
    case 0x00030001: out.assign(8, 0); return true;                                                      // user time offset
    case 0x000C0000: out.assign(0xC0, 0); return true;                                                   // parental controls off
    case 0x000C0001: out.assign(0x14, 0); return true;
    case 0x000C0002: out.assign(0x200, 0); return true;
    case 0x000D0000: out.assign(4, 0); out[0] = 0xFF; out[1] = 0xFF; return true;                         // EULA accepted
    case 0x000F0004: out.assign(4, 0); out[0] = sys.new3ds ? 2 : 0; return true;                           // system model
    case 0x00050005: { out.assign(0x20, 0); float f[8] = {62.0f, 289.0f, 76.80000305f, 46.08000183f, 10.0f, 5.0f, 55.58000183f, 21.56999969f}; std::memcpy(out.data(), f, 32); return true; }
    case 0x00090000: case 0x00090001: out.assign(8, 0x5A); return true;                                  // console unique ids
    case 0x00110000: out.assign(4, 0); return true;
    case 0x00160000: out.assign(4, 0); return true;
    case 0x00170000: out.assign(4, 0); return true;                                                      // miiverse
    case 0x00130000: out.assign(4, 0); return true;
    case 0x00100001: out.assign(0x94, 0); return true;
    case 0x00050001: out.assign(2, 0); return true;
    case 0x00050009: out.assign(8, 0); return true;
    case 0x00020000: out.assign(0x1, 0); return true;
    case 0x00100000: out.assign(0x10, 0); return true;
    case 0x000E0000: out.assign(1, 0); return true;
    default:
        sys.log("cfg: unknown config block %08X (zeros)", block);
        return true;
    }
}

class CfgService : public Service {
  public:
    using Service::Service;
    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x0001: case 0x0401: case 0x0801: { // GetConfigInfoBlk2(size, block, buffer) / Blk8
            uint32_t size = cmd[1], block = cmd[2], addr = cmd[4];
            std::vector<uint8_t> d; cfg_block(sys, block, d); d.resize(std::max<size_t>(d.size(), size));
            sys.write_block(addr, d.data(), size);
            cmd[0] = ipc_hdr(id, 1, 2); cmd[1] = RES_OK; return true;
        }
        case 0x0002: cmd[0] = ipc_hdr(2, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true;               // GetRegion: USA
        case 0x0003: cmd[0] = ipc_hdr(3, 3, 0); cmd[1] = RES_OK; cmd[2] = 0x12345678; cmd[3] = 0x9ABCDEF0; return true; // GenHashConsoleUnique
        case 0x0004: cmd[0] = ipc_hdr(4, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true;               // GetRegionCanadaUSA
        case 0x0005: cmd[0] = ipc_hdr(5, 2, 0); cmd[1] = RES_OK; cmd[2] = sys.new3ds ? 2 : 0; return true; // GetSystemModel
        case 0x0006: cmd[0] = ipc_hdr(6, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true;               // IsNFCSupported? / GetModelNintendo2DS: 1 = not 2DS
        case 0x0009: cmd[0] = ipc_hdr(9, 2, 0); cmd[1] = RES_OK; cmd[2] = 'U' | ('S' << 8); return true; // GetCountryCodeString
        case 0x000A: cmd[0] = ipc_hdr(0xA, 2, 0); cmd[1] = RES_OK; cmd[2] = 49; return true;            // GetCountryCodeID
        case 0x0408: case 0x0808: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;             // UpdateConfigNANDSavegame
        default:
            sys.log("cfg: unhandled %08X", cmd[0]);
            cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true;
        }
    }
};

// ---------------------------------------------------------------- frame-time duties

void System::on_vblank() {
    // HID: write PAD, touch, accelerometer, gyro sections and signal the update events
    if (hid_mem) {
        uint8_t* m = hid_mem.get();
        auto w32 = [&](uint32_t off, uint32_t v) { std::memcpy(m + off, &v, 4); };
        auto w64 = [&](uint32_t off, uint64_t v) { std::memcpy(m + off, &v, 8); };
        uint32_t held = keys;
        // circle pad from the d-pad keys if no analog value
        int cx = circle_x, cy = circle_y;
        if (held & KeyCRight) cx = 155; if (held & KeyCLeft) cx = -155; if (held & KeyCUp) cy = 155; if (held & KeyCDown) cy = -155;
        if (cx > 41) held |= KeyCRight; if (cx < -41) held |= KeyCLeft; if (cy > 41) held |= KeyCUp; if (cy < -41) held |= KeyCDown;
        // the touch bit is not part of the HID PAD state in shared memory: games read the touch ring itself
        // PAD + touch. Real HID samples these at ~234 Hz, so 4 ring entries per frame with ticks a quarter frame apart:
        // nn::hid works out how many entries are new from the tick difference, and one entry per frame made it
        // re-read stale samples (every touch typed 2-3 letters in Ultra Sun's keyboard).
        const uint64_t frame_ticks = 268111856ull / 60, q = frame_ticks / 4;
        for (int k = 0; k < 4; k++) {
            uint64_t t = ticks > 3 * q ? ticks - (uint64_t)(3 - k) * q : ticks + k;
            uint32_t idx = (rd_hid32(0x10) + 1) % 8;
            uint64_t prev = 0; std::memcpy(&prev, m + 0x00, 8);
            w64(0x08, prev); w64(0x00, t); w32(0x10, idx);
            uint32_t pressed = held & ~hid_prev_keys, released = ~held & hid_prev_keys;
            uint32_t e = 0x28 + idx * 0x10;
            w32(e, held); w32(e + 4, pressed); w32(e + 8, released);
            int16_t cxs = (int16_t)cx, cys = (int16_t)cy; std::memcpy(m + e + 12, &cxs, 2); std::memcpy(m + e + 14, &cys, 2);
            hid_prev_keys = held;
            uint32_t tidx = (rd_hid32(0xB8) + 1) % 8;
            std::memcpy(&prev, m + 0xA8, 8); w64(0xB0, prev); w64(0xA8, t); w32(0xB8, tidx);
            uint32_t te = 0xC8 + tidx * 8;
            uint16_t tx = touch ? (uint16_t)touch_x : 0, ty = touch ? (uint16_t)touch_y : 0;
            std::memcpy(m + te, &tx, 2); std::memcpy(m + te + 2, &ty, 2); w32(te + 4, touch ? 1 : 0);
            std::memcpy(m + 0xC0, &tx, 2); std::memcpy(m + 0xC2, &ty, 2); w32(0xC4, touch ? 1 : 0);   // raw latest
        }
        float slider = 0.0f; std::memcpy(m + 0x18, &slider, 4);
        uint64_t prev = 0;
        // accelerometer (device lying flat) and gyro (still)
        uint32_t aidx = (rd_hid32(0x118) + 1) % 8;
        std::memcpy(&prev, m + 0x108, 8); w64(0x110, prev); w64(0x108, ticks); w32(0x118, aidx);
        int16_t acc[3] = {0, -512, 0}; std::memcpy(m + 0x128 + aidx * 8, acc, 6);
        uint32_t gidx = (rd_hid32(0x168) + 1) % 32;
        std::memcpy(&prev, m + 0x158, 8); w64(0x160, prev); w64(0x158, ticks); w32(0x168, gidx);
        int16_t gy[3] = {0, 0, 0}; std::memcpy(m + 0x178 + gidx * 6, gy, 6);
        for (int i = 0; i < 4; i++) if (hid_events[i]) { hid_events[i]->signaled = true; signal(hid_events[i].get()); }
    }
    if (gpu) gpu->vblank();
    if (dsp) dsp->frame();
}

// ---------------------------------------------------------------- registry

void System::register_services() {
    auto add = [&](std::shared_ptr<Service> s) { services[s->name] = s; };
    srv = std::make_shared<SrvService>(*this, "srv:");
    add(srv);
    auto apt = std::make_shared<AptState>();
    apt_state_ = apt;
    for (auto n : {"APT:U", "APT:A", "APT:S"}) add(std::make_shared<AptService>(*this, n, apt));

    // HID shared memory + events
    hid_mem.reset(new uint8_t[0x1000]()); 
    auto hm = std::make_shared<KSharedMem>(); hm->host = hid_mem.get(); hm->size = 0x1000; hm->name = "HID";
    for (int i = 0; i < 5; i++) hid_events.push_back(make_event(ResetType::OneShot, "HID"));
    for (auto n : {"hid:USER", "hid:SPVR"}) add(std::make_shared<HidService>(*this, n, hm, hid_events));
    for (auto n : {"cfg:u", "cfg:s", "cfg:i"}) add(std::make_shared<CfgService>(*this, n));
    add(make_fs_service(*this));
    add(make_gsp_service(*this));
    add(make_dsp_service(*this));
    add(make_ldr_ro_service(*this));

    auto stub = [&](const char* n) { auto s = std::make_shared<StubService>(*this, n); add(s); return s; };
    auto ok = [](uint16_t id, std::vector<uint32_t> outs) {
        return [id, outs](Thread&, uint32_t* c) { c[0] = ipc_hdr(id, 1 + (uint32_t)outs.size(), 0); c[1] = RES_OK; for (size_t i = 0; i < outs.size(); i++) c[2 + i] = outs[i]; };
    };
    { auto s = stub("ptm:u"); s->cmds[0x5] = ok(5, {0}); s->cmds[0x6] = ok(6, {1}); s->cmds[0x7] = ok(7, {5}); s->cmds[0x8] = ok(8, {0});
      s->cmds[0x9] = ok(9, {0}); s->cmds[0xC] = ok(0xC, {0}); s->cmds[0xB] = ok(0xB, {}); s->cmds[0xD] = ok(0xD, {0}); s->cmds[0xE] = ok(0xE, {0}); }
    for (auto n : {"ptm:sysm", "ptm:s", "ptm:gets", "ptm:sets", "ptm:play"}) { auto s = stub(n); s->cmds[0x5] = ok(5, {0}); s->cmds[0x6] = ok(6, {1}); s->cmds[0x7] = ok(7, {5}); }
    stub("ndm:u");
    { auto s = stub("frd:u"); s->cmds[0x1] = ok(1, {0}); s->cmds[0x2] = ok(2, {0}); s->cmds[0x5] = ok(5, {0x1234, 0, 0, 0});
      s->cmds[0x32] = ok(0x32, {}); s->cmds[0x11] = ok(0x11, {0}); s->cmds[0x20] = ok(0x20, {}); }
    for (auto n : {"frd:a", "frd:n"}) stub(n);
    { auto s = stub("ac:u"); s->cmds[0xD] = ok(0xD, {0}); s->cmds[0xC] = ok(0xC, {0}); s->cmds[0x3E] = ok(0x3E, {0});
      s->cmds[0x1] = [this](Thread& t, uint32_t* c) { std::vector<uint8_t> z(0x200); uint32_t a = ipc_write_static(*this, t, 0, z.data(), 0x200); c[0] = ipc_hdr(1, 1, 2); c[1] = RES_OK; c[2] = ipc_static_desc(0x200, 0); c[3] = a; };
      s->cmds[0x4] = [](Thread&, uint32_t* c) { c[0] = ipc_hdr(4, 1, 0); c[1] = 0xE0A09D2E; }; // ConnectAsync: fail (offline)
      s->cmds[0x5] = [](Thread&, uint32_t* c) { c[0] = ipc_hdr(5, 1, 0); c[1] = 0xE0A09D2E; };
    }
    stub("ac:i");
    for (auto n : {"boss:U", "boss:P"}) { auto s = stub(n); s->cmds[0x1] = ok(1, {}); s->cmds[0x2] = ok(2, {}); s->cmds[0x7] = ok(7, {0}); s->cmds[0xB] = ok(0xB, {0}); }
    for (auto n : {"cecd:u", "cecd:s"}) {
        auto s = stub(n);
        s->cmds[0xF] = [this](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "cecd"); c[0] = ipc_hdr(0xF, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
        s->cmds[0x10] = [this](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "cecd"); c[0] = ipc_hdr(0x10, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
        s->cmds[0xE] = ok(0xE, {0});
    }
    for (auto n : {"am:app", "am:net", "am:u", "nim:aoc", "nim:u", "news:u", "act:u", "act:a", "pm:app", "ns:s", "nfc:u", "nfc:m",
                   "http:C", "soc:U", "ssl:C", "ps:ps", "pxi:dev", "dlp:SRVR", "dlp:FKCL", "nwm::UDS", "nwm::EXT", "csnd:SND", "mvd:STD",
                   "qtm:u", "qtm:s", "qtm:sp", "y2r:u", "cam:u", "mic:u", "ir:rst", "ir:USER", "ir:u", "gsp::Lcd", "mcu::HWC", "pm:dbg",
                   "err:f", "fs:LDR", "ldr:ro2", "cdc:CHK", "i2c::MCU", "mcu::RTC", "ptm:play", "hio:SIO", "nwm::INF", "dlp:CLNT",
                   "ndm:s", "news:s", "cfg:nor", "y2r2:u", "irrst:u", "plgldr"}) {
        if (!services.count(n)) stub(n);
    }
    // services that must hand out an event / shared memory to keep games happy
    {
        auto s = std::static_pointer_cast<StubService>(services["ir:rst"]);
        s->cmds[0x1] = [this](Thread&, uint32_t* c) { // GetHandles: shared memory + event
            if (!irrst_mem) { irrst_mem = std::make_shared<KSharedMem>(); irrst_mem->size = 0x1000; irrst_host.reset(new uint8_t[0x1000]()); irrst_mem->host = irrst_host.get(); }
            auto e = make_event(ResetType::OneShot, "irrst");
            c[0] = ipc_hdr(1, 1, 3); c[1] = RES_OK; c[2] = ipc_move_handles(2); c[3] = add_handle(irrst_mem); c[4] = add_handle(e);
        };
    }
    {
        auto s = std::static_pointer_cast<StubService>(services["gsp::Lcd"]);
        (void)s;
    }
    for (auto n : {"y2r:u", "cam:u", "mic:u", "nwm::UDS", "csnd:SND", "nfc:u", "news:u", "boss:U", "act:u"}) {
        auto s = std::static_pointer_cast<StubService>(services[n]);
        (void)s;
    }
    {   // err:f ThrowFatalError: the game gave up; show what it reported
        auto s = std::static_pointer_cast<StubService>(services["err:f"]);
        s->cmds[0x1] = [this](Thread&, uint32_t* c) {
            uint8_t type = c[1] & 0xFF;
            log("err:f: FATAL ERROR from game: type %u, result %08X, pc %08X, words %08X %08X %08X %08X %08X %08X", type, c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9]);
            if (type == 4 || type == 5) { // exception info or a message
                std::string msg; for (int i = 0; i < 0x60 && c[10 + i / 4]; i++) { char ch = (char)(c[10 + i / 4] >> (8 * (i & 3))); if (!ch) break; msg += ch; }
                if (!msg.empty()) log("err:f: message: %s", msg.c_str());
            }
            halt("game reported a fatal error (err:f)");
            c[0] = ipc_hdr(1, 1, 0); c[1] = RES_OK;
        };
    }
    {   // y2r: completion events
        auto s = std::static_pointer_cast<StubService>(services["y2r:u"]);
        s->cmds[0xD] = [this](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "y2r"); e->signaled = true; c[0] = ipc_hdr(0xD, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
        s->cmds[0x27] = ok(0x27, {1});
    }
    {   // csnd: Initialize returns shared memory mutex + shared memory
        auto s = std::static_pointer_cast<StubService>(services["csnd:SND"]);
        s->cmds[0x1] = [this](Thread&, uint32_t* c) {
            auto m = std::make_shared<KMutex>(); auto sm = std::make_shared<KSharedMem>(); sm->size = (c[1] + 0xFFF) & ~0xFFF; sm->paddr = alloc_fcram(sm->size, true);
            c[0] = ipc_hdr(1, 1, 3); c[1] = RES_OK; c[2] = ipc_copy_handles(2); c[3] = add_handle(m); c[4] = add_handle(sm);
        };
    }
    {   // mic: shared memory
        auto s = std::static_pointer_cast<StubService>(services["mic:u"]);
        s->cmds[0x6] = [this](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "mic"); c[0] = ipc_hdr(6, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
    }
    {   // nfc: tag events
        auto s = std::static_pointer_cast<StubService>(services["nfc:u"]);
        for (uint16_t id : {0xB, 0xC}) s->cmds[id] = [this, id](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "nfc"); c[0] = ipc_hdr(id, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
        s->cmds[0xD] = ok(0xD, {0}); // GetTagState: not initialized/no tag
    }
    {   // cam: events for buffer errors / vsync / receive
        auto s = std::static_pointer_cast<StubService>(services["cam:u"]);
        for (uint16_t id : {0x5, 0x6, 0x7}) s->cmds[id] = [this, id](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "cam"); c[0] = ipc_hdr(id, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
    }
    {   // nwm::UDS: Initialize returns a status event
        auto s = std::static_pointer_cast<StubService>(services["nwm::UDS"]);
        s->cmds[0x1B] = [this](Thread&, uint32_t* c) { auto e = make_event(ResetType::OneShot, "uds"); c[0] = ipc_hdr(0x1B, 1, 2); c[1] = RES_OK; c[2] = ipc_copy_handles(1); c[3] = add_handle(e); };
    }
}

} // namespace n3ds

namespace n3ds {
void apt_deliver_param(System& sys, uint32_t sender, uint32_t command, const std::vector<uint8_t>& data, KRef h) {
    auto a = sys.apt_state_;
    if (!a) return;
    a->param_ready = true; a->param_sender = sender; a->param_dest = 0x300; a->param_cmd = command; a->param_data = data; a->param_handle = h;
    if (a->param_event) { a->param_event->signaled = true; sys.signal(a->param_event.get()); }
}
} // namespace n3ds
