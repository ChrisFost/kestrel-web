// Nintendo DS system. Clean-room implementation written from GBATEK
// (https://problemkaputt.de/gbatek.htm) descriptions. No BIOS or firmware dumps are needed: the core
// boots games directly (like the real firmware would after its menu) and replaces the BIOS calls in C++.
#pragma once
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdint>
#include <string>
#include <vector>
#include "wifi.h"

namespace nds {

constexpr int kWidth = 256, kHeight = 192;

// buttons (bit order of KEYINPUT, then EXTKEYIN X/Y at bits 10/11)
enum Key : uint16_t { KeyA = 1, KeyB = 2, KeySelect = 4, KeyStart = 8, KeyRight = 16, KeyLeft = 32,
                      KeyUp = 64, KeyDown = 128, KeyR = 256, KeyL = 512, KeyX = 1024, KeyY = 2048 };

class NDS;
struct NDS_Page { uint8_t* p[4]; int n; };

// ---------------------------------------------------------------- CPU
// One interpreter for both cores: ARM946E-S (ARMv5TE, `v5` = true) and ARM7TDMI (ARMv4T).
struct Cpu {
    NDS* sys = nullptr;
    bool v5 = false;                     // true = ARM9
    uint32_t r[16] = {};
    uint32_t cpsr = 0x1F;
    uint32_t spsr_[6] = {};
    uint32_t bank13[6] = {}, bank14[6] = {};
    uint32_t fiq8[5] = {}, usr8[5] = {};
    bool flushed = false;
    bool halted = false;
    bool idle = false;                   // last instruction branched to itself (busy loop)
    bool intrwait = false;               // HLE IntrWait in progress (re-runs the SWI after each interrupt)
    int cycles = 0;                      // cost of the current instruction, in this CPU's clocks
    int64_t time = 0;                    // this CPU's clock, in system (33.5 MHz) units * 2 for ARM9 / * 1 for ARM7
    uint32_t exc_base = 0;               // 0xFFFF0000 for ARM9 high vectors

    void reset();
    int step();                          // run one instruction; returns clocks used
    void branch_to(uint32_t addr);
    void exception(uint32_t vector, uint32_t mode, uint32_t ret);
    void switch_mode(uint32_t m);
    int mode_slot(uint32_t m) const;
    uint32_t& spsr();
    bool thumb() const { return cpsr & 0x20; }
    uint32_t cur_pc() const { return r[15] - (thumb() ? 4 : 8); }
    void irq();

    // state
    void save(std::vector<uint8_t>& o) const;
    bool load(const uint8_t*& p, const uint8_t* end);

  private:
    bool cond(uint32_t c) const;
    void set_nz(uint32_t v) { cpsr = (cpsr & 0x3FFFFFFF) | (v & 0x80000000) | (v == 0 ? 0x40000000 : 0); }
    void set_c(bool c) { cpsr = c ? (cpsr | 0x20000000) : (cpsr & ~0x20000000u); }
    void set_v(bool v) { cpsr = v ? (cpsr | 0x10000000) : (cpsr & ~0x10000000u); }
    bool flag_c() const { return cpsr & 0x20000000; }
    uint32_t shift(uint32_t v, int type, int amount, bool& carry, bool imm);
    uint32_t add(uint32_t a, uint32_t b, uint32_t c, bool s);
    uint32_t sub(uint32_t a, uint32_t b, uint32_t c, bool s);
    void load_pc(uint32_t v);            // LDR/LDM/POP to PC: interworking on ARMv5
    void arm_exec(uint32_t op);
    void arm_data_proc(uint32_t op);
    void arm_block(uint32_t op);
    void arm_v5_misc(uint32_t op);
    void thumb_exec(uint16_t op);
    uint32_t rd32(uint32_t a);
    uint16_t rd16(uint32_t a);
    uint8_t rd8(uint32_t a);
    void wr32(uint32_t a, uint32_t v);
    void wr16(uint32_t a, uint16_t v);
    void wr8(uint32_t a, uint8_t v);
    uint32_t ldr_rot(uint32_t a) { uint32_t v = rd32(a & ~3u); int s = (a & 3) * 8; return s ? (v >> s) | (v << (32 - s)) : v; }
    uint32_t fetch32(uint32_t a);
    uint16_t fetch16(uint32_t a);
};

// ---------------------------------------------------------------- 3D engine (geometry + rasterizer)
struct Gpu3D {
    NDS* sys = nullptr;
    void reset();
    void write_fifo(uint32_t v);                    // GXFIFO (packed commands)
    void write_cmd_port(uint32_t addr, uint32_t v); // 0x04000440..0x040005FF direct ports
    uint32_t read_reg(uint32_t addr);
    void write_reg8(uint32_t addr, uint8_t v);
    void vblank();                                  // swap buffers if requested
    void render();                                  // rasterize the current list (start of frame)
    void check_irq();

    // output for BG0 / capture: bits 0-14 BGR555, bits 24-28 alpha (0 = nothing drawn)
    std::vector<uint32_t> out_color;
    // registers
    uint16_t disp3dcnt = 0;
    uint32_t clear_color = 0; uint16_t clear_depth = 0x7FFF; uint16_t clear_ofs = 0;
    uint16_t edge_color[8] = {}; uint8_t alpha_ref = 0;
    uint32_t fog_color = 0; uint16_t fog_offset = 0; uint8_t fog_table[32] = {};
    uint16_t toon_table[32] = {};
    uint32_t gxstat_ctl = 0;

    void save(std::vector<uint8_t>& o) const;
    bool load(const uint8_t*& p, const uint8_t* end);

    struct Vertex { int32_t x, y, z, w; int32_t s, t; int r, g, b; };            // clip space; color 0..63 (6 bit)
    struct SVertex { float x, y, z, w; float s, t, r, g, b; };                     // screen space
    struct Poly { int nv; SVertex v[10]; uint32_t attr, tex, pal; bool trans; float ymin, ymax; bool wbuf; };
    // geometry state
    int32_t proj[16], pos[16], vec[16], tex[16], clip[16];
    int32_t proj_stack[16], pos_stack[32][16], vec_stack[32][16], tex_stack[16];
    int proj_sp = 0, pos_sp = 0, tex_sp = 0;
    int mtx_mode = 0;
    bool stack_err = false, clip_dirty = true;
    uint32_t poly_attr = 0, poly_attr_next = 0, texparam = 0, texpal = 0;
    int vcol[3] = {63, 63, 63};
    int16_t vlast[3] = {};
    int32_t ts = 0, tt = 0, ts0 = 0, tt0 = 0;
    int prim = 0; bool in_list = false;
    Vertex strip[4]; int strip_n = 0, strip_total = 0;
    int32_t light_vec[4][3] = {}; int light_col[4][3] = {};
    int dif[3] = {}, amb[3] = {}, spe[3] = {}, emi[3] = {}; bool shin_on = false; uint8_t shin[128] = {};
    int viewport[4] = {0, 0, 255, 191};
    bool box_result = false; int32_t pos_result[4] = {}; int16_t vec_result[3] = {};
    uint16_t dot_depth = 0;
    // command decoding
    uint32_t packed_cmds = 0; int packed_n = 0; int cur_cmd = -1; int cur_need = 0; uint32_t params[32]; int nparams = 0;
    // polygon lists: [build] receives new polygons, [1-build] is drawn
    std::vector<Poly> lists[2]; int build = 0; bool swap_pending = false; uint32_t swap_flags = 0, draw_flags = 0;
    int vert_count = 0;
    void command(int cmd, const uint32_t* p);
    void begin_cmd(int cmd);
    void mult(int32_t* m, const int32_t* by);
    void apply(const int32_t* by, bool to_vec, bool to_pos = true);
    void update_clip();
    void vertex(int32_t x, int32_t y, int32_t z);
    void emit_polygon(const Vertex* v, int n);
    void do_lighting(int32_t nx, int32_t ny, int32_t nz);
    uint32_t texel(uint32_t tp, uint32_t pal, int s, int t, int& alpha);
    // drawing: render() at line 0 snapshots state and draws lines in order (on a worker thread unless
    // threaded is false); the 2D engine calls wait_line(y) before reading out_color line y
    struct RenderRegs { uint16_t disp3dcnt = 0; uint32_t clear_color = 0; uint16_t clear_depth = 0x7FFF; uint32_t draw_flags = 0; uint8_t alpha_ref = 0;
        uint16_t edge_color[8] = {}; uint32_t fog_color = 0; uint16_t fog_offset = 0; uint8_t fog_table[32] = {}; uint16_t toon_table[32] = {}; } rregs;
    std::vector<Poly> rlist;
    NDS_Page tex_pages[32] = {}, texpal_pages[8] = {};
    bool threaded = true;
    std::atomic<int> rows_done{192};
    std::thread worker; std::mutex wm; std::condition_variable wcv; bool job = false, quit = false;
    void render_frame();
    void wait_line(int y);
    void finish() { wait_line(191); }
    ~Gpu3D() { if (worker.joinable()) { { std::lock_guard<std::mutex> lk(wm); quit = true; } wcv.notify_one(); worker.join(); } }
    // debugging (env KESTREL_GX_DEBUG=<every N frames>, KESTREL_GX_HACK=<bits>)
    int dbg_every = 0, hack = 0; uint64_t dbg_frame = 0;
    uint64_t c_sub = 0, c_far = 0, c_cull = 0, c_clip = 0, c_full = 0, c_deg = 0;
    uint64_t c_px = 0, c_zfail = 0, c_a0 = 0, c_atest = 0, c_polys = 0, c_trans = 0, c_fmt[8] = {}, c_mode[4] = {}, c_wire = 0;
    std::string far_log;
};

// ---------------------------------------------------------------- 2D engine
struct Gpu2D {
    NDS* sys = nullptr;
    bool is_a = true;
    uint8_t io[0x70] = {};                       // DISPCNT .. MASTER_BRIGHT (engine-relative)
    int32_t bgx[2] = {}, bgy[2] = {};            // affine internal reference points (BG2, BG3)
    uint32_t dispcnt() const { return io[0] | io[1] << 8 | io[2] << 16 | (uint32_t)io[3] << 24; }
    uint16_t r16(int o) const { return (uint16_t)(io[o] | io[o + 1] << 8); }
    void write8(uint32_t off, uint8_t v);
    void latch_affine();
    void render_line(int y, uint32_t* out);      // out: 256 RGB888 pixels
    uint16_t line15[256] = {};                   // last line before master brightness (for display capture)
  private:
    void render_text(int bg, int y, uint16_t* col, uint8_t* ok, uint8_t* alpha);
    void render_affine(int bg, int y, uint16_t* col, uint8_t* ok, bool ext);
    void render_large(int bg, int y, uint16_t* col, uint8_t* ok);
    void render_sprites(int y, uint16_t* col, uint8_t* prio, uint8_t* semi, uint8_t* winmask, uint8_t* ok, uint8_t* oalpha);
    uint8_t bg_byte(uint32_t a);
    uint16_t bg_half(uint32_t a);
    uint8_t obj_byte(uint32_t a);
    uint16_t obj_half(uint32_t a);
    uint16_t pal(int i) const;
    uint16_t obj_pal(int i) const;
    uint16_t ext_bg_pal(int slot, int i) const;
    uint16_t ext_obj_pal(int i) const;
};

// ---------------------------------------------------------------- sound
struct Spu {
    NDS* sys = nullptr;
    struct Ch { uint32_t cnt = 0, src = 0, len = 0; uint16_t tmr = 0, pnt = 0;
                bool on = false; uint32_t pos = 0; int32_t timer = 0; int16_t sample = 0;
                int adpcm_val = 0, adpcm_idx = 0, adpcm_val_l = 0, adpcm_idx_l = 0; int adpcm_hi = 0; uint16_t lfsr = 0x7FFF; int psg_pos = 0; } ch[16];
    uint16_t soundcnt = 0, bias = 0x200;
    uint8_t capcnt[2] = {}; uint32_t capdad[2] = {}; uint16_t caplen[2] = {};
    int64_t phase = 0; int sample_rate = 48000; int acc_n = 0; int64_t acc_l = 0, acc_r = 0; int sub = 0;
    std::vector<int16_t> out;
    void reset();
    void write8(uint32_t a, uint8_t v);
    uint8_t read8(uint32_t a);
    void run(int cycles);                        // system clocks
    void start(int i);
    int16_t next_sample(int i);
};

// ---------------------------------------------------------------- whole system
class NDS {
public:
    using Page = NDS_Page;
    NDS();
    bool load(std::vector<uint8_t> rom, std::string* err);
    // ROM read on demand (web: a 512 MB game stays outside wasm memory). rd copies len bytes at off into dst.
    using RomReader = void (*)(void* ctx, uint32_t off, uint32_t len, uint8_t* dst);
    bool load_streamed(uint32_t size, RomReader rd, void* ctx, std::string* err);
    void reset();
    void run_frame();
    // run until system clock t or the end of the current frame (true = a frame finished); lets linked
    // consoles interleave in small slices
    bool step_to(int64_t t);
    void write_vcount(uint16_t v);
    int64_t clock() const { return now_; }
    Wifi& wifi() { return wifi_; }
    void set_keys(uint16_t pressed);              // Key bits
    void set_touch(bool down, int x, int y);      // lower screen coordinates 0..255, 0..191
    void set_lid(bool closed) { lid_closed_ = closed; }
    const uint32_t* top() const { return fb_[0].data(); }
    const uint32_t* bottom() const { return fb_[1].data(); }
    std::vector<int16_t>& samples() { return spu_.out; }
    void set_sample_rate(int hz) { spu_.sample_rate = hz; }
    std::string title() const;
    std::string game_code() const { return std::string((const char*)rom_.data() + 12, 4); }

    bool has_save() const { return save_size_ > 0; }
    std::vector<uint8_t> save_data() const { return std::vector<uint8_t>(save_.begin(), save_.begin() + save_size_); }
    void load_save_data(const std::vector<uint8_t>& d);
    bool save_dirty = false;

    std::vector<uint8_t> save_state() const;
    bool load_state(const std::vector<uint8_t>& s);
    uint32_t sync_hash() const;

    // cheats: Action Replay DS codes (one cheat per call, all its lines) or raw "AAAAAAAA:VVVVVVVV"
    bool add_cheat_code(const std::string& code, std::string* err = nullptr);
    void clear_cheats() { cheats_.clear(); }

    // firmware user settings used when booting (no firmware dump needed)
    uint8_t mac[6] = {0x00, 0x09, 0xBF, 0x12, 0x34, 0x56};  // wireless MAC address (firmware)
    std::string user_name = "Kestrel"; int user_birth_month = 1, user_birth_day = 1, user_language = 1, user_color = 0;

    // debug
    uint64_t frames = 0;
    uint32_t peek9(uint32_t a) { return a9_read32(a); }
    uint32_t peek7(uint32_t a) { return a7_read32(a); }
    uint8_t* main_ram() { return main_.data(); }   // 4 MB at 0x02000000 (tools read the game's RAM)
    Cpu& arm9() { return c9_; }
    Cpu& arm7() { return c7_; }
    bool trace = false;
    double prof_3d = 0, prof_2d = 0;              // seconds spent drawing (headless timing)
    uint32_t rtc_fixed = 0;                       // 0 = host clock
    bool skip_draw = false; bool draw_now_ = true;
    bool fast_halt = true;                        // skip ahead while both CPUs sleep (exact)                       // frame skip: don't draw this frame (game logic runs as normal)

    // ---------------- used by Cpu / engines ----------------
    uint32_t a9_read32(uint32_t a); uint16_t a9_read16(uint32_t a); uint8_t a9_read8(uint32_t a);
    void a9_write32(uint32_t a, uint32_t v); void a9_write16(uint32_t a, uint16_t v); void a9_write8(uint32_t a, uint8_t v);
    uint32_t a7_read32(uint32_t a); uint16_t a7_read16(uint32_t a); uint8_t a7_read8(uint32_t a);
    void a7_write32(uint32_t a, uint32_t v); void a7_write16(uint32_t a, uint16_t v); void a7_write8(uint32_t a, uint8_t v);
    uint32_t a9_fetch32(uint32_t a);
    uint16_t a9_fetch16(uint32_t a);
    void swi(Cpu& c, uint32_t n);
    bool cp15_mcr(int crn, int crm, int op2, uint32_t v);
    uint32_t cp15_mrc(int crn, int crm, int op2);
    bool irq_pending(bool a9) const { const Irq& q = a9 ? irq9_ : irq7_; return (q.ime & 1) && (q.ie & q.if_); }
    bool irq_wake(bool a9) const { const Irq& q = a9 ? irq9_ : irq7_; return (q.ie & q.if_) != 0; }
    void raise_irq(bool a9, int bit) { (a9 ? irq9_ : irq7_).if_ |= 1u << bit; }

    // VRAM access for the engines
    inline const Page* region_pages(int region, int& n, int& shift) const {
        switch (region) {
        case 0: n = 32; shift = 14; return bga_;
        case 1: n = 8; shift = 14; return bgb_;
        case 2: n = 16; shift = 14; return obja_;
        case 3: n = 8; shift = 14; return objb_;
        case 4: n = 32; shift = 14; return tex_;
        case 5: n = 8; shift = 14; return texpal_;
        case 6: n = 4; shift = 13; return bgaext_;
        case 7: n = 4; shift = 13; return bgbext_;
        case 8: n = 1; shift = 13; return objaext_;
        case 9: n = 1; shift = 13; return objbext_;
        default: n = 64; shift = 14; return lcdc_;
        }
    }
    inline uint8_t vram_read8(int region, uint32_t off) const { int n, s; const Page* p = region_pages(region, n, s); return page_read(p, n, s, off); }     // region: 0 BG-A, 1 BG-B, 2 OBJ-A, 3 OBJ-B, 4 tex, 5 texpal, 6 BGA extpal, 7 BGB extpal, 8 OBJA extpal, 9 OBJB extpal, 10 LCDC
    inline uint16_t vram_read16(int region, uint32_t off) const { int n, s; const Page* p = region_pages(region, n, s); return page_read16(p, n, s, off); }
    std::vector<uint8_t> pal_, oam_;
    Gpu3D gpu3d_;
    Wifi wifi_;
    int vcount() const { return line_; }

private:
    friend struct Cpu; friend struct Gpu2D; friend struct Gpu3D; friend struct Spu; friend struct Wifi;
    Cpu c9_, c7_;
    Gpu2D eng_[2];
    Spu spu_;
    std::vector<uint8_t> rom_;            // whole ROM, or (streamed) its first 32 KB
    uint32_t rom_mask_ = 0, rom_size_ = 0;
    RomReader rom_rd_ = nullptr; void* rom_ctx_ = nullptr;
    static constexpr int kRomPageBits = 15, kRomPages = 1024;   // 32 KB pages, 32 MB cache
    std::vector<uint8_t> rom_cache_; std::vector<uint32_t> rom_tag_;
    const uint8_t* rom_page(uint32_t a);
    uint32_t rom_read32(uint32_t a) { if (!rom_rd_) return rd32le_(&rom_[a]); const uint8_t* p = rom_page(a); return rd32le_(p + (a & ((1u << kRomPageBits) - 1))); }
    void rom_copy(uint32_t a, uint32_t n, uint8_t* dst);
    bool load_common(std::string* err);
    static uint32_t rd32le_(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
    std::vector<uint8_t> main_, wram_, wram7_, itcm_, dtcm_, bios9_, bios7_;
    std::vector<uint8_t> vram_[9];
    static constexpr uint32_t kVramSize[9] = {128 << 10, 128 << 10, 128 << 10, 128 << 10, 64 << 10, 16 << 10, 16 << 10, 32 << 10, 16 << 10};
    uint8_t vramcnt_[9] = {};
    uint8_t wramcnt_ = 3;
    // VRAM page maps (16 KB pages; ext palettes 8 KB)
    Page bga_[32], bgb_[8], obja_[16], objb_[8], arm7v_[16], tex_[32], texpal_[8], bgaext_[4], bgbext_[4], objaext_[1], objbext_[1], lcdc_[64];
    void vram_remap();
    inline uint8_t page_read(const Page* pages, int npages, int shift, uint32_t off) const {
        const Page& p = pages[(off >> shift) & (npages - 1)];
        uint32_t o = off & ((1u << shift) - 1);
        if (__builtin_expect(p.n == 1, 1)) return p.p[0][o];
        uint8_t v = 0;
        for (int i = 0; i < p.n; i++) v |= p.p[i][o];
        return v;
    }
    inline uint16_t page_read16(const Page* pages, int npages, int shift, uint32_t off) const {
        const Page& p = pages[(off >> shift) & (npages - 1)];
        uint32_t o = off & ((1u << shift) - 1);
        if (__builtin_expect(p.n == 1, 1) && !(o & 1)) { const uint8_t* q = p.p[0] + o; return (uint16_t)(q[0] | q[1] << 8); }
        return (uint16_t)(page_read(pages, npages, shift, off) | page_read(pages, npages, shift, off + 1) << 8);
    }
    void page_write8(Page* pages, int npages, int shift, uint32_t off, uint8_t v);
    void page_write16(Page* pages, int npages, int shift, uint32_t off, uint16_t v);
    uint8_t vram9_read8(uint32_t a);
    void vram9_write16(uint32_t a, uint16_t v);
    void vram9_write8(uint32_t a, uint8_t v) { (void)a; (void)v; } // 8-bit VRAM writes are ignored by the hardware
    uint8_t vram7_read8(uint32_t a);
    void vram7_write8(uint32_t a, uint8_t v);

    // CP15
    uint32_t cp15_ctrl_ = 0x00012078, dtcm_reg_ = 0, itcm_reg_ = 0;
    uint32_t dtcm_base_ = 0x0B000000, dtcm_size_ = 0, itcm_size_ = 0;
    bool itcm_on_ = false, dtcm_on_ = false, itcm_rd_ = false, dtcm_rd_ = false;
    uint32_t cp15_misc_[16] = {};
    void cp15_update();

    // IO
    struct Irq { uint32_t ime = 0, ie = 0, if_ = 0; } irq9_, irq7_;
    uint8_t io9_read8(uint32_t a); void io9_write8(uint32_t a, uint8_t v);
    uint8_t io7_read8(uint32_t a); void io7_write8(uint32_t a, uint8_t v);
    uint32_t io9_read32(uint32_t a); void io9_write32(uint32_t a, uint32_t v);
    uint32_t io7_read32(uint32_t a); void io7_write32(uint32_t a, uint32_t v);
    uint16_t io9_read16(uint32_t a); void io9_write16(uint32_t a, uint16_t v);
    uint16_t io7_read16(uint32_t a); void io7_write16(uint32_t a, uint16_t v);
    uint16_t keys_ = 0;                          // pressed mask (Key bits)
    bool touch_down_ = false; int touch_x_ = 0, touch_y_ = 0; bool lid_closed_ = false;
    uint16_t dispstat_[2] = {}; // per CPU
    uint16_t powcnt1_ = 0x020F, powcnt2_ = 1, exmemcnt_ = 0x6000, exmem7_ = 0, keycnt_[2] = {};
    uint8_t postflg9_ = 1, postflg7_ = 1, haltcnt_ = 0;
    uint16_t rcnt_ = 0;
    // math
    uint16_t divcnt_ = 0; int64_t div_num_ = 0, div_den_ = 0, div_res_ = 0, div_rem_ = 0;
    uint16_t sqrtcnt_ = 0; uint64_t sqrt_param_ = 0; uint32_t sqrt_res_ = 0;
    void do_div(); void do_sqrt();
    // IPC
    uint16_t ipcsync9_ = 0, ipcsync7_ = 0;       // each side's own register (out bits 8-11, irq enable 14)
    uint16_t fifocnt9_ = 0x0101, fifocnt7_ = 0x0101;
    std::vector<uint32_t> fifo9to7_, fifo7to9_;
    uint32_t fifo_last9_ = 0, fifo_last7_ = 0;   // last value read (when empty)
    void ipc_sync_write(bool a9, uint16_t v);
    uint16_t ipc_sync_read(bool a9) const;
    void fifocnt_write(bool a9, uint16_t v);
    uint16_t fifocnt_read(bool a9) const;
    void fifo_send(bool a9, uint32_t v);
    uint32_t fifo_recv(bool a9);
    void fifo_irqs();
    // timers
    struct Timer { uint16_t reload = 0, ctrl = 0; uint32_t counter = 0; int64_t sub = 0; };
    Timer tm_[2][4];
    void timers_run(int cpu, int cycles);
    int64_t timers_next_irq() const;   // system clocks until the next timer interrupt could fire
    uint16_t timer_read(int cpu, int i);
    void timer_ctrl_write(int cpu, int i, uint16_t v);
    // DMA
    struct Dma { uint32_t src = 0, dst = 0, isrc = 0, idst = 0, count = 0, icount = 0, ctrl = 0; bool active = false; uint32_t fill = 0; };
    Dma dma_[2][4];
    uint32_t dmafill_[4] = {};
    void dma_write_ctrl(int cpu, int ch, uint32_t v);
    void dma_trigger(int cpu, int timing);
    void dma_run(int cpu, int ch);
    // cartridge
    uint32_t romctrl_[2] = {}; uint16_t auxspicnt_ = 0; uint8_t cart_cmd_[8] = {};
    uint32_t cart_addr_ = 0; int cart_left_ = 0; int cart_cmd_type_ = 0; uint32_t cart_data_ = 0; bool cart_ready_ = false;
    bool exmem_cart_arm7() const { return exmemcnt_ & 0x0800; }
    void cart_start(int cpu);
    uint32_t cart_read_data(int cpu);
    uint32_t chip_id_ = 0x00001FC2;
    // save memory (AUXSPI)
    std::vector<uint8_t> save_; uint32_t save_size_ = 0; int save_kind_ = 0; // 1 eeprom512, 2 eeprom, 3 flash, 4 fram
    int save_addr_bytes_ = 0;
    uint8_t aux_data_ = 0; int aux_state_ = 0; uint8_t aux_cmd_ = 0; uint32_t aux_addr_ = 0; int aux_count_ = 0; bool aux_wel_ = false; bool aux_hold_ = false;
    void aux_write(uint8_t v);
    void detect_save();
    // SPI (ARM7): power, firmware, touchscreen
    uint16_t spicnt_ = 0; uint8_t spi_data_ = 0; int spi_dev_ = -1;
    std::vector<uint8_t> firmware_;
    int fw_state_ = 0; uint8_t fw_cmd_ = 0; uint32_t fw_addr_ = 0; bool fw_wel_ = false;
    uint8_t tsc_ctrl_ = 0; uint16_t tsc_val_ = 0; int tsc_byte_ = 0;
    int pm_state_ = 0; uint8_t pm_reg_ = 0; uint8_t pm_regs_[8] = {};
    void spi_write(uint8_t v);
    void build_firmware();
    // RTC (ARM7 0x04000138)
    uint8_t rtc_reg_ = 0; int rtc_bit_ = 0; uint8_t rtc_byte_ = 0; int rtc_state_ = 0; uint8_t rtc_cmd_ = 0; int rtc_idx_ = 0;
    uint8_t rtc_buf_[8] = {}; uint8_t rtc_wbuf_[8] = {}; bool rtc_log_ = false; uint8_t rtc_stat1_ = 0, rtc_stat2_ = 0; int64_t rtc_offset_ = 0; bool rtc_out_ = false;
    void rtc_write(uint8_t v);
    void rtc_latch();
    void rtc_set_time(bool time_only);
    // video timing
    int line_ = 0;
    std::array<std::vector<uint32_t>, 2> fb_;
    void hblank(); void line_start(); void vblank();
    void capture_line(int y, const uint32_t* engA_line);
    std::vector<uint16_t> cap_line3d_;
    uint32_t dispcapcnt_ = 0; bool capturing_ = false;
    // scheduling
    int64_t now_ = 0;                            // system clock (33.51 MHz)
    int ev_ = 0; int64_t ev_time_ = 0, frame_start_ = 0;  // step_to: next line event and its time
    void run_until(int64_t t);
    void direct_boot();
    // cheats
    struct Cheat { std::vector<uint32_t> words; };
    std::vector<Cheat> cheats_;
    void run_cheats();
};

} // namespace nds
