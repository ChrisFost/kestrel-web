#include <string>
// PICA200 GPU + the LCD/transfer engines, software rendered. Written from 3dbrew.org "GPU" pages
// (registers, command lists, shader instruction set, texture formats, TEV, fragment lighting).
#pragma once
#include "n3ds.h"
#include <cmath>
#include <functional>
#include <vector>

namespace n3ds {

struct Vec4 {
    float x = 0, y = 0, z = 0, w = 0;
    float& operator[](int i) { return (&x)[i]; }
    float operator[](int i) const { return (&x)[i]; }
};

float f24_to_f32(uint32_t v);
float f16_to_f32(uint32_t v);
float f31_to_f32(uint32_t v);

// one shader unit's program + uniforms (vertex shader or geometry shader)
struct ShaderSetup {
    uint32_t code[4096] = {};
    uint32_t opdesc[128] = {};
    Vec4 f[96];
    uint16_t b = 0;
    uint8_t i[4][4] = {};
    uint32_t code_index = 0, opdesc_index = 0;
    uint32_t f_index = 0; bool f_f32 = false; uint32_t f_buf[4] = {}; int f_count = 0;
    uint32_t entry = 0;
    uint64_t code_hash_dirty = 1;
};
// pre-decoded operands of a shader program (shader.cpp), rebuilt by prepare_shader() when code/opdesc changed
struct DSrc { uint8_t file, idx, sw[4], neg, rel; };
struct DInst { DSrc a, b, c; uint8_t dst_tmp, dst_idx, mask; };
const DInst* prepare_shader(const ShaderSetup& s);
struct ShaderState;
// interpreter call/if/loop frames (also kept by JIT code on its stack)
struct ShaderFrame { uint32_t final_pc, return_pc, loop_pc; int repeat, incr; bool loop; };
struct ShaderCtl { ShaderFrame stack[16]; int sp = 0; int guard = 0; };
// x86-64 JIT for vertex shaders (shader_jit.cpp). prepare_shader_jit compiles (or finds) the current program and
// must run on the GPU thread before any parallel shading; lookup is read-only. Null = use the interpreter.
typedef void (*ShaderJitFn)(ShaderState* st, const ShaderSetup* s);
void prepare_shader_jit(const ShaderSetup& s);
ShaderJitFn shader_jit_lookup(const ShaderSetup& s);

// state of one shader run
struct ShaderState {
    Vec4 in[16], out[16], tmp[16];
    int32_t a0x = 0, a0y = 0, aL = 0;
    bool cmpx = false, cmpy = false;
    // geometry shader emit
    bool emit_prim = false, winding = false; int emit_vtx = 0;
};

// attributes after vertex shading, in the semantic order the rasterizer uses
struct OutVertex {
    Vec4 pos;            // clip space
    Vec4 quat;
    Vec4 color;
    float tc0[2] = {}, tc1[2] = {}, tc2[2] = {}, tc0w = 0;
    float view[3] = {};
    // after projection
    float sx = 0, sy = 0, sz = 0, inv_w = 0;
};

class Gpu {
  public:
    explicit Gpu(System& s);
    System& sys;

    // ---- GSP-visible hardware registers (offset from 0x1EB00000 as GSP sees them, i.e. 0x00400000 = LCD)
    void write_hw(uint32_t off, uint32_t v);
    uint32_t read_hw(uint32_t off);
    uint32_t lcd_regs[2][0x40] = {};   // framebuffer setup for top (0x400) and bottom (0x500)

    // GX operations (addresses are physical)
    void memory_fill(uint32_t start, uint32_t end, uint32_t value, uint32_t control);
    void display_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim, uint32_t flags);
    void texture_copy(uint32_t in, uint32_t out, uint32_t size, uint32_t in_gap, uint32_t out_gap, uint32_t flags);
    void run_command_list(uint32_t pa, uint32_t size);

    // display framebuffers (set by GSP SetBufferSwap / shared memory)
    struct Fb { uint32_t addr_left = 0, addr_right = 0, stride = 0, format = 0, select = 0; bool valid = false; };
    Fb screen_fb[2];
    void vblank();                    // copy framebuffers to sys.fb
    // frame skip (phone): skip_level N = draw 1 game frame of N+1. A game frame ends when the game hands the top
    // screen a new framebuffer; draws of a skipped frame are dropped and its picture is never shown (the last
    // drawn one stays on screen). Copies/fills still run, so the next drawn frame is complete.
    int skip_level = 0; bool skip_draws = false, front_skipped = false; uint64_t game_frames = 0, skipped_draws = 0;
    void game_frame_swap() { front_skipped = skip_draws; game_frames++; skip_draws = skip_level > 0 && (game_frames % (uint64_t)(skip_level + 1)) != 0; }
    uint64_t draws = 0, tris = 0, cmdlists = 0;
    uint64_t frame_no = 0;
    // debug: per-draw fragment statistics for one frame (env KESTREL_3DS_FRAGSTATS=<frame>), GX hacks (KESTREL_3DS_GX_HACK bits)
    struct FragStats { uint64_t px, alpha, stencil, depth, written, nocolor, tri, culled, degen, offscr, tri_in, clipped, nan; uint64_t plane[7]; } fs = {};
    void fs_capture(uint32_t vi, const Vec4* attrs, const OutVertex& ov);
    std::string fs_vtx;  // first vertices of the draw (inputs and output position)
    bool fs_on = false;
    // GPU frame capture (env KESTREL_3DS_GPUCAP=<frame>): GPU state at the frame's start, every GX/register op during
    // it, then FCRAM+VRAM at its end -> gpucap-f<frame>.bin, replayed offline by tools/gpureplay for profiling
    bool capturing = false; std::vector<uint32_t> cap_ops; std::vector<uint8_t> cap_state;
    void cap_op(std::initializer_list<uint32_t> v) { if (capturing) { cap_ops.push_back((uint32_t)v.size()); cap_ops.insert(cap_ops.end(), v); } }
    void save_state(std::vector<uint8_t>& out);
    void load_state(const uint8_t*& p);

    // ---- PICA registers
    uint32_t regs[0x300] = {};
    void write_reg(uint32_t id, uint32_t value, uint32_t mask);

  private:
    // shader units
    ShaderSetup vs, gs;
    void shader_reg_write(ShaderSetup& s, uint32_t r, uint32_t v);
    void run_shader(const ShaderSetup& s, ShaderState& st, bool geometry);
    // vertex processing
    Vec4 fixed_attr[16]; uint32_t fixed_buf[3]; int fixed_count = 0; uint32_t fixed_index = 0;
    std::vector<Vec4> immediate_attrs; // immediate-mode vertex attribute stream
    void draw(bool indexed);
    void load_vertex(uint32_t index, Vec4* attrs);
    void shade_vertex(const Vec4* attrs, OutVertex& out);
    void output_to_vertex(const ShaderState& st, OutVertex& out);
    void submit_vertex(const OutVertex& v);
    void gs_submit(const OutVertex& v);
    // primitive assembly
    OutVertex strip[3]; int strip_n = 0; bool strip_odd = false; OutVertex fan0;
    int topology = 0;
    // geometry shader input buffer
    std::vector<Vec4> gs_input;
    bool gs_pending = false; int gs_emit_n = 0; OutVertex gs_buf[4];
    void run_geometry();
  public:
    void gs_emit(const ShaderState& st);
  private:
    bool jump_pending = false; uint32_t jump_addr = 0, jump_size = 0;
    uint32_t gas_index = 0;
    // rasterization
    void triangle(const OutVertex& a, const OutVertex& b, const OutVertex& c);
    void raster_triangle(OutVertex v0, OutVertex v1, OutVertex v2);
  public:
    // triangles are queued and rasterized in bands of rows on worker threads; any register write or GX op flushes first
    struct TriJob { OutVertex v0, v1, v2; float area; int minx, maxx, miny, maxy; };
    std::vector<TriJob> tri_queue;
    void flush_tris();
    void raster_batch(int id, int n);
    void raster_batch_spans(int id, int n);   // same results, stage-by-stage over pixel spans (raster.cpp)
  private:
    // texture / fragment helpers live in raster.cpp
  public:
    // lookup tables
    uint32_t light_lut[24][256] = {};
    uint32_t fog_lut[128] = {};
    uint32_t proctex_lut[6][256] = {};
    uint32_t gas_lut[16] = {};
    uint32_t lut_index = 0, fog_index = 0, proctex_index = 0;
    struct Raster;  // fragment pipeline state snapshot (raster.cpp)
};

// worker pool shared by rasterization and vertex shading (raster.cpp): fn(id, n) runs on n threads
int gpu_threads();
void gpu_mem_written(uint32_t start, uint32_t end);   // drop decoded textures overlapping a GPU write
void gpu_parallel(const std::function<void(int, int)>& fn);

// GSP side: interrupt delivery to the game's registered relay queue
void gsp_interrupt(System& sys, int id);

} // namespace n3ds
