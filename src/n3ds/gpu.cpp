#include <cstdlib>
// PICA200 command processing, vertex fetch, primitive assembly, and the GX transfer engines.
#include "gpu.h"
#include <algorithm>
#include <cstring>

namespace n3ds {

float f24_to_f32(uint32_t v) {
    v &= 0xFFFFFF;
    uint32_t sign = v >> 23, exp = (v >> 16) & 0x7F, mant = v & 0xFFFF;
    uint32_t bits;
    if (exp == 0 && mant == 0) bits = sign << 31;
    else if (exp == 0x7F) bits = (sign << 31) | (0xFFu << 23) | (mant << 7);
    else if (exp == 0) bits = sign << 31; // denormals flush to zero
    else bits = (sign << 31) | ((exp - 63 + 127) << 23) | (mant << 7);
    float f; std::memcpy(&f, &bits, 4); return f;
}

float f16_to_f32(uint32_t v) {
    v &= 0xFFFF;
    uint32_t sign = v >> 15, exp = (v >> 10) & 0x1F, mant = v & 0x3FF, bits;
    if (exp == 0 && mant == 0) bits = sign << 31;
    else if (exp == 0x1F) bits = (sign << 31) | (0xFFu << 23) | (mant << 13);
    else if (exp == 0) bits = sign << 31;
    else bits = (sign << 31) | ((exp - 15 + 127) << 23) | (mant << 13);
    float f; std::memcpy(&f, &bits, 4); return f;
}

float f31_to_f32(uint32_t v) {
    v &= 0x7FFFFFFF;
    uint32_t sign = v >> 30, exp = (v >> 23) & 0x7F, mant = v & 0x7FFFFF, bits;
    if (exp == 0) bits = sign << 31;
    else bits = (sign << 31) | ((exp - 63 + 127) << 23) | mant;
    float f; std::memcpy(&f, &bits, 4); return f;
}

Gpu::Gpu(System& s) : sys(s) {
    for (auto& v : fixed_attr) v = {0, 0, 0, 1};
}

// ---------------------------------------------------------------- tiling helpers

static inline uint32_t morton8(uint32_t x, uint32_t y) {
    // interleave: x0 y0 x1 y1 x2 y2
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}
static const struct Morton { uint8_t t[64]; Morton() { for (uint32_t y = 0; y < 8; y++) for (uint32_t x = 0; x < 8; x++) t[y * 8 + x] = (uint8_t)morton8(x, y); } } kMorton;
uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width) { // in pixels
    return ((y & ~7u) * width) + ((x & ~7u) << 3) + kMorton.t[(y & 7) * 8 + (x & 7)];
}

static int fb_bpp(uint32_t fmt) { switch (fmt) { case 0: return 4; case 1: return 3; default: return 2; } }

static void decode_fb_pixel(const uint8_t* p, uint32_t fmt, uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) {
    switch (fmt) {
    case 0: a = p[0]; b = p[1]; g = p[2]; r = p[3]; break;
    case 1: b = p[0]; g = p[1]; r = p[2]; a = 255; break;
    case 2: { uint16_t v = p[0] | (p[1] << 8); r = (uint8_t)(((v >> 11) & 31) * 255 / 31); g = (uint8_t)(((v >> 5) & 63) * 255 / 63); b = (uint8_t)((v & 31) * 255 / 31); a = 255; break; }
    case 3: { uint16_t v = p[0] | (p[1] << 8); r = (uint8_t)(((v >> 11) & 31) * 255 / 31); g = (uint8_t)(((v >> 6) & 31) * 255 / 31); b = (uint8_t)(((v >> 1) & 31) * 255 / 31); a = (v & 1) ? 255 : 0; break; }
    default: { uint16_t v = p[0] | (p[1] << 8); r = (uint8_t)((v >> 12) * 17); g = (uint8_t)(((v >> 8) & 15) * 17); b = (uint8_t)(((v >> 4) & 15) * 17); a = (uint8_t)((v & 15) * 17); break; }
    }
}

static void encode_fb_pixel(uint8_t* p, uint32_t fmt, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    switch (fmt) {
    case 0: p[0] = a; p[1] = b; p[2] = g; p[3] = r; break;
    case 1: p[0] = b; p[1] = g; p[2] = r; break;
    case 2: { uint16_t v = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
    case 3: { uint16_t v = (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a >= 128 ? 1 : 0)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
    default: { uint16_t v = (uint16_t)(((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (a >> 4)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
    }
}

// ---------------------------------------------------------------- GX engines

void Gpu::memory_fill(uint32_t start, uint32_t end, uint32_t value, uint32_t control) {
    cap_op({2, start, end, value, control});
    flush_tris();
    uint8_t* p = sys.phys_ptr(start); uint8_t* e = sys.phys_ptr(end - 1);
    if (!p || !e || end <= start) return;
    uint32_t n = end - start;
    int width = (control >> 8) & 3;
    gpu_mem_written(start, end);
    if (width == 0) { uint16_t v = (uint16_t)value; for (uint32_t i = 0; i + 1 < n; i += 2) std::memcpy(p + i, &v, 2); }
    else if (width == 1) { for (uint32_t i = 0; i + 2 < n; i += 3) { p[i] = value & 0xFF; p[i + 1] = (value >> 8) & 0xFF; p[i + 2] = (value >> 16) & 0xFF; } }
    else { for (uint32_t i = 0; i + 3 < n; i += 4) std::memcpy(p + i, &value, 4); }
}

void Gpu::display_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim, uint32_t flags) {
    cap_op({3, in, out, in_dim, out_dim, flags});
    flush_tris();
    if (fs_on) sys.log("display transfer %08X -> %08X in %ux%u out %ux%u flags %08X", in, out, in_dim & 0xFFFF, in_dim >> 16, out_dim & 0xFFFF, out_dim >> 16, flags);
    if (flags & 8) { bool c = capturing; capturing = false; texture_copy(in, out, in_dim, 0, 0, flags); capturing = c; return; }
    uint8_t* src = sys.phys_ptr(in); uint8_t* dst = sys.phys_ptr(out);
    if (!src || !dst) { sys.log("display transfer: bad address %08X -> %08X", in, out); return; }
    uint32_t in_w = in_dim & 0xFFFF, in_h = in_dim >> 16, out_w = out_dim & 0xFFFF, out_h = out_dim >> 16;
    uint32_t in_fmt = (flags >> 8) & 7, out_fmt = (flags >> 12) & 7;
    int scale = (flags >> 24) & 3;
    bool flip = flags & 1, to_tiled = flags & 2, tiled_both = flags & 0x20;
    int sx = scale ? 2 : 1, sy = scale == 2 ? 2 : 1;
    int ib = fb_bpp(in_fmt), ob = fb_bpp(out_fmt);
    // the output dimension registers hold the size BEFORE downscaling (as Citra does): the real output is out/scale
    out_w /= sx; out_h /= sy;
    uint32_t w = std::min(out_w, in_w / sx), h = std::min(out_h, in_h / sy);
    if (!w || !h) { w = in_w / sx; h = in_h / sy; }
    gpu_mem_written(out, out + std::max(w, out_w) * std::max(h, out_h) * ob);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t r = 0, g = 0, b = 0, a = 0;
            for (int dy = 0; dy < sy; dy++) for (int dx = 0; dx < sx; dx++) {
                uint32_t ix = x * sx + dx, iy = y * sy + dy;
                uint32_t off = (to_tiled && !tiled_both) ? (iy * in_w + ix) : tiled_offset(ix, iy, in_w);
                uint8_t pr, pg, pb, pa; decode_fb_pixel(src + off * ib, in_fmt, pr, pg, pb, pa);
                r += pr; g += pg; b += pb; a += pa;
            }
            int n = sx * sy;
            uint32_t oy = flip ? h - 1 - y : y;
            uint32_t ooff = (to_tiled || tiled_both) ? tiled_offset(x, oy, out_w) : (oy * out_w + x);
            encode_fb_pixel(dst + ooff * ob, out_fmt, (uint8_t)(r / n), (uint8_t)(g / n), (uint8_t)(b / n), (uint8_t)(a / n));
        }
    }
}

void Gpu::texture_copy(uint32_t in, uint32_t out, uint32_t size, uint32_t in_dim, uint32_t out_dim, uint32_t tflags) {
    cap_op({4, in, out, size, in_dim, out_dim, tflags});
    flush_tris();
    uint8_t* src = sys.phys_ptr(in); uint8_t* dst = sys.phys_ptr(out);
    if (!src || !dst) { sys.log("texture copy: bad address %08X -> %08X", in, out); return; }
    uint32_t in_w = (in_dim & 0xFFFF) * 16, in_gap = (in_dim >> 16) * 16;
    uint32_t out_w = (out_dim & 0xFFFF) * 16, out_gap = (out_dim >> 16) * 16;
    if (!in_w) in_w = size;
    if (!out_w) out_w = size;
    gpu_mem_written(out, out + (size / out_w + 1) * (out_w + out_gap));
    uint32_t si = 0, di = 0, done = 0, sline = 0, dline = 0;
    size &= ~15u;
    while (done < size) {
        uint32_t chunk = std::min({in_w - sline, out_w - dline, size - done});
        std::memmove(dst + di, src + si, chunk);
        si += chunk; di += chunk; done += chunk; sline += chunk; dline += chunk;
        if (sline == in_w) { si += in_gap; sline = 0; }
        if (dline == out_w) { di += out_gap; dline = 0; }
    }
}

// ---------------------------------------------------------------- hardware register window for GSP WriteHWRegs

void Gpu::write_hw(uint32_t off, uint32_t v) {
    cap_op({5, off, v});
    // off is relative to 0x1EB00000: LCD framebuffer setup at 0x400400 (top) / 0x400500 (bottom), PICA at 0x401000
    if (off >= 0x400400 && off < 0x400600) {
        int scr = off >= 0x400500 ? 1 : 0;
        uint32_t r = (off & 0xFF) / 4;
        lcd_regs[scr][r] = v;
        Fb& f = screen_fb[scr];
        switch (off & 0xFF) {
        case 0x68: if (!(lcd_regs[scr][0x78 / 4] & 1)) { f.addr_left = v; f.valid = true; } break;
        case 0x6C: if (lcd_regs[scr][0x78 / 4] & 1) { f.addr_left = v; f.valid = true; } break;
        case 0x70: f.format = v & 7; break;
        case 0x78: f.select = v & 1; f.addr_left = lcd_regs[scr][(v & 1) ? 0x6C / 4 : 0x68 / 4]; break;
        case 0x90: f.stride = v; break;
        default: break;
        }
        return;
    }
    if (off >= 0x401000 && off < 0x401000 + 0x300 * 4) { write_reg((off - 0x401000) / 4, v, 0xF); return; }
}

uint32_t Gpu::read_hw(uint32_t off) {
    if (off >= 0x400400 && off < 0x400600) return lcd_regs[off >= 0x400500 ? 1 : 0][(off & 0xFF) / 4];
    if (off >= 0x401000 && off < 0x401000 + 0x300 * 4) return regs[(off - 0x401000) / 4];
    return 0;
}

// ---------------------------------------------------------------- display

void gsp_apply_fb(System& sys);
template <class T> static void put(std::vector<uint8_t>& o, const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof v); }
template <class T> static void get(const uint8_t*& p, T& v) { std::memcpy(&v, p, sizeof v); p += sizeof v; }
void Gpu::save_state(std::vector<uint8_t>& o) {
    put(o, regs); put(o, lcd_regs); put(o, vs); put(o, gs); put(o, fixed_attr); put(o, fixed_buf); put(o, fixed_count); put(o, fixed_index);
    put(o, light_lut); put(o, fog_lut); put(o, proctex_lut); put(o, gas_lut); put(o, lut_index); put(o, fog_index); put(o, proctex_index); put(o, gas_index);
    put(o, screen_fb);
}
void Gpu::load_state(const uint8_t*& p) {
    get(p, regs); get(p, lcd_regs); get(p, vs); get(p, gs); get(p, fixed_attr); get(p, fixed_buf); get(p, fixed_count); get(p, fixed_index);
    get(p, light_lut); get(p, fog_lut); get(p, proctex_lut); get(p, gas_lut); get(p, lut_index); get(p, fog_index); get(p, proctex_index); get(p, gas_index);
    get(p, screen_fb);
    static uint64_t epoch = 0; epoch++;   // invalidate decoded shader programs: the restored counters may repeat
    vs.code_hash_dirty += epoch << 40; gs.code_hash_dirty += epoch << 40;
}

void Gpu::vblank() {
    flush_tris();
    frame_no++;
    static std::vector<long> cap_frames; static bool cap_init = false; static long cap_frame = -1;
    if (!cap_init) { cap_init = true; if (const char* e = getenv("KESTREL_3DS_GPUCAP")) while (*e) { cap_frames.push_back(strtol(e, (char**)&e, 10)); if (*e) e++; } }
    if (capturing) {
        capturing = false;
        char fn[64]; snprintf(fn, sizeof fn, "gpucap-f%ld.bin", cap_frame);
        if (FILE* f = fopen(fn, "wb")) {
            uint32_t hdr[4] = {0x50414347, (uint32_t)cap_state.size(), (uint32_t)cap_ops.size(), 0x08000000};
            fwrite(hdr, 4, 4, f); fwrite(cap_state.data(), 1, cap_state.size(), f); fwrite(cap_ops.data(), 4, cap_ops.size(), f);
            fwrite(sys.fcram, 1, 0x08000000, f); fwrite(sys.vram, 1, kVramSize, f); fclose(f);
            sys.log("GPU capture written: %s (%zu ops)", fn, cap_ops.size());
        }
        cap_ops.clear(); cap_state.clear();
    }
    if (!capturing && std::find(cap_frames.begin(), cap_frames.end(), (long)frame_no) != cap_frames.end()) {
        cap_frame = (long)frame_no; capturing = true; cap_state.clear(); save_state(cap_state);
    }
    gsp_apply_fb(sys);
    for (int scr = 0; scr < 2 && !front_skipped; scr++) {   // a skipped frame's picture is not shown
        Fb& f = screen_fb[scr];
        if (!f.valid || !f.addr_left) continue;
        uint8_t* p = sys.phys_ptr(f.addr_left);
        if (!p) continue;
        int w = scr == 0 ? kTopW : kBotW;
        int bpp = fb_bpp(f.format);
        uint32_t stride = f.stride ? f.stride : 240 * bpp;
        uint32_t* out = scr == 0 ? sys.fb.top.data() : sys.fb.bottom.data();
        for (int x = 0; x < w; x++) {
            const uint8_t* line = p + x * stride;
            if (!sys.phys_ptr(f.addr_left + x * stride + 239 * bpp)) break;
            for (int y = 0; y < kScreenH; y++) {
                uint8_t r, g, b, a;
                decode_fb_pixel(line + (239 - y) * bpp, f.format, r, g, b, a);
                out[y * w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
    gsp_interrupt(sys, 2); // VBlank0 (top)
    gsp_interrupt(sys, 3); // VBlank1 (bottom)
}

// ---------------------------------------------------------------- command lists

void Gpu::run_command_list(uint32_t pa, uint32_t size) {
    cap_op({1, pa, size});
    cmdlists++;
    // games chain many small buffers with CMDBUF_JUMP (Pokemon's engine jumps once or more per mesh), so
    // bound the total work instead of the number of jumps
    int depth = 0; uint64_t budget = 64u << 20;  // words
    while (size && budget) {
        uint8_t* p = sys.phys_ptr(pa);
        if (!p || !sys.phys_ptr(pa + size - 1)) { sys.log("PICA command list at bad address %08X", pa); return; }
        const uint32_t* w = (const uint32_t*)p;
        uint32_t n = size / 4, i = 0;
        budget = budget > n ? budget - n : 0;
        jump_pending = false;
        while (i + 1 < n) {
            uint32_t param = w[i], hdr = w[i + 1];
            uint32_t id = hdr & 0xFFFF, mask = (hdr >> 16) & 0xF, extra = (hdr >> 20) & 0xFF;
            bool group = hdr >> 31;
            write_reg(id, param, mask);
            for (uint32_t k = 0; k < extra && i + 2 + k < n; k++) {
                if (group) id++;
                write_reg(id, w[i + 2 + k], mask);
            }
            i += 2 + extra;
            if (i & 1) i++; // 8-byte alignment
            if (jump_pending) break;
        }
        if (!jump_pending) break;
        pa = jump_addr; size = jump_size; depth++;
    }
    flush_tris();
    if (!budget) sys.log("PICA command list: jump chain too long (%d jumps)", depth);
    static int max_depth = 64;
    if (depth > max_depth) { max_depth = depth; sys.log("PICA command list with %d jumps (old limit was 64)", depth); }
}

void Gpu::write_reg(uint32_t id, uint32_t value, uint32_t mask) {
    if (id >= 0x300) return;
    if (!tri_queue.empty()) flush_tris();
    uint32_t m = (mask & 1 ? 0xFF : 0) | (mask & 2 ? 0xFF00 : 0) | (mask & 4 ? 0xFF0000 : 0) | (mask & 8 ? 0xFF000000u : 0);
    uint32_t v = (regs[id] & ~m) | (value & m);
    regs[id] = v;
    switch (id) {
    case 0x010: break; // FINALIZE: the GSP raises P3D when the list ends
    case 0x0AF: proctex_index = v; break;
    case 0x0B0: case 0x0B1: case 0x0B2: case 0x0B3: case 0x0B4: case 0x0B5: case 0x0B6: case 0x0B7: {
        uint32_t table = (proctex_index >> 8) & 7, idx = proctex_index & 0xFF;
        if (table < 6) proctex_lut[table][idx] = v;
        proctex_index = (proctex_index & ~0xFFu) | ((idx + 1) & 0xFF);
        break;
    }
    case 0x0E6: fog_index = v & 0x7F; break;
    case 0x0E8: case 0x0E9: case 0x0EA: case 0x0EB: case 0x0EC: case 0x0ED: case 0x0EE: case 0x0EF:
        fog_lut[fog_index & 0x7F] = v; fog_index++; break;
    case 0x123: gas_index = v & 0xF; break;
    case 0x124: gas_lut[gas_index & 15] = v; gas_index++; break;
    case 0x1C5: lut_index = v; break;
    case 0x1C8: case 0x1C9: case 0x1CA: case 0x1CB: case 0x1CC: case 0x1CD: case 0x1CE: case 0x1CF: {
        uint32_t table = (lut_index >> 8) & 0x1F, idx = lut_index & 0xFF;
        if (table < 24) light_lut[table][idx] = v;
        lut_index = (lut_index & ~0xFFu) | ((idx + 1) & 0xFF);
        break;
    }
    case 0x22E: if (skip_draws) { skipped_draws++; break; } draw(false); break;
    case 0x22F: if (skip_draws) { skipped_draws++; break; } draw(true); break;
    case 0x232: fixed_index = v & 0xF; fixed_count = 0; if (fixed_index == 0xF) { immediate_attrs.clear(); strip_n = 0; strip_odd = false; } break;
    case 0x233: case 0x234: case 0x235: {
        fixed_buf[fixed_count++] = v;
        if (fixed_count == 3) {
            fixed_count = 0;
            Vec4 a;
            a.x = f24_to_f32(fixed_buf[2] & 0xFFFFFF);
            a.y = f24_to_f32(((fixed_buf[1] & 0xFFFF) << 8) | (fixed_buf[2] >> 24));
            a.z = f24_to_f32(((fixed_buf[0] & 0xFF) << 16) | (fixed_buf[1] >> 16));
            a.w = f24_to_f32(fixed_buf[0] >> 8);
            if (fixed_index == 0xF) {
                immediate_attrs.push_back(a);
                uint32_t total = ((regs[0x202] >> 28) & 0xF) + 1;
                if (immediate_attrs.size() == total) {
                    Vec4 attrs[16];
                    for (uint32_t k = 0; k < 16; k++) attrs[k] = k < total ? immediate_attrs[k] : fixed_attr[k];
                    topology = (regs[0x25E] >> 8) & 3;
                    if (!skip_draws) { OutVertex ov; shade_vertex(attrs, ov); submit_vertex(ov); }
                    immediate_attrs.clear();
                }
            } else if (fixed_index < 16) { fixed_attr[fixed_index] = a; fixed_index++; }
        }
        break;
    }
    case 0x23C: case 0x23D: { // CMDBUF_JUMP
        int k = id - 0x23C;
        jump_addr = regs[0x23A + k] << 3; jump_size = regs[0x238 + k] << 3; jump_pending = true;
        break;
    }
    case 0x25F: strip_n = 0; strip_odd = false; break; // RESTART_PRIMITIVE
    default:
        if (id >= 0x280 && id < 0x2B0) shader_reg_write(gs, id - 0x280, v);
        else if (id >= 0x2B0 && id < 0x2E0) {
            shader_reg_write(vs, id - 0x2B0, v);
            // when the geometry shader is not in use, writes to the VS are mirrored to it (shared units)
            if (((regs[0x244] & 1) == 0) && id - 0x2B0 >= 0x0B) shader_reg_write(gs, id - 0x2B0, v);
        }
        break;
    }
}

void Gpu::shader_reg_write(ShaderSetup& s, uint32_t r, uint32_t v) {
    switch (r) {
    case 0x00: s.b = (uint16_t)v; break;
    case 0x01: case 0x02: case 0x03: case 0x04: { int k = r - 1; s.i[k][0] = v & 0xFF; s.i[k][1] = (v >> 8) & 0xFF; s.i[k][2] = (v >> 16) & 0xFF; s.i[k][3] = v >> 24; break; }
    case 0x0A: s.entry = v & 0xFFFF; break;
    case 0x10: s.f_index = v & 0xFF; s.f_f32 = v >> 31; s.f_count = 0; break;
    case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: {
        s.f_buf[s.f_count++] = v;
        int need = s.f_f32 ? 4 : 3;
        if (s.f_count == need) {
            s.f_count = 0;
            Vec4 u;
            if (s.f_f32) {
                std::memcpy(&u.w, &s.f_buf[0], 4); std::memcpy(&u.z, &s.f_buf[1], 4); std::memcpy(&u.y, &s.f_buf[2], 4); std::memcpy(&u.x, &s.f_buf[3], 4);
            } else {
                u.x = f24_to_f32(s.f_buf[2] & 0xFFFFFF);
                u.y = f24_to_f32(((s.f_buf[1] & 0xFFFF) << 8) | (s.f_buf[2] >> 24));
                u.z = f24_to_f32(((s.f_buf[0] & 0xFF) << 16) | (s.f_buf[1] >> 16));
                u.w = f24_to_f32(s.f_buf[0] >> 8);
            }
            if (s.f_index < 96) s.f[s.f_index] = u;
            s.f_index++;
        }
        break;
    }
    case 0x1B: s.code_index = v & 0xFFF; break;
    case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x20: case 0x21: case 0x22: case 0x23:
        if (s.code_index < 4096) s.code[s.code_index] = v;
        s.code_index++; s.code_hash_dirty++;
        break;
    case 0x25: s.opdesc_index = v & 0x7F; break;
    case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D:
        if (s.opdesc_index < 128) s.opdesc[s.opdesc_index] = v;
        s.opdesc_index++; s.code_hash_dirty++;
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- vertex fetch

void Gpu::load_vertex(uint32_t index, Vec4* attrs) {
    uint32_t base = regs[0x200] << 3;
    uint64_t fmt = regs[0x201] | ((uint64_t)regs[0x202] << 32);
    uint32_t fixed_mask = (regs[0x202] >> 16) & 0xFFF;
    for (int i = 0; i < 16; i++) attrs[i] = fixed_attr[i];
    for (int b = 0; b < 12; b++) {
        uint32_t off = regs[0x203 + b * 3], c1 = regs[0x204 + b * 3], c2 = regs[0x205 + b * 3];
        uint32_t ncomp = c2 >> 28, stride = (c2 >> 16) & 0xFF;
        if (!ncomp) continue;
        uint32_t addr = base + off + index * stride, pos = 0;
        for (uint32_t k = 0; k < ncomp; k++) {
            uint32_t comp = k < 8 ? (c1 >> (k * 4)) & 0xF : (c2 >> ((k - 8) * 4)) & 0xF;
            if (comp >= 12) { pos += (comp - 11) * 4; continue; }
            uint32_t type = (fmt >> (comp * 4)) & 3, cnt = ((fmt >> (comp * 4 + 2)) & 3) + 1;
            uint32_t es = type == 3 ? 4 : type == 2 ? 2 : 1;
            pos = (pos + es - 1) & ~(es - 1);
            if (fixed_mask & (1u << comp)) { pos += cnt * es; continue; }
            uint8_t* p = sys.phys_ptr(addr + pos);
            Vec4 a = {0, 0, 0, 1};
            if (p) {
                for (uint32_t c = 0; c < cnt; c++) {
                    float f;
                    switch (type) {
                    case 0: f = (float)(int8_t)p[c]; break;
                    case 1: f = (float)p[c]; break;
                    case 2: { int16_t s; std::memcpy(&s, p + c * 2, 2); f = (float)s; break; }
                    default: std::memcpy(&f, p + c * 4, 4); break;
                    }
                    a[c] = f;
                }
            }
            attrs[comp] = a;
            pos += cnt * es;
        }
    }
}

void Gpu::shade_vertex(const Vec4* attrs, OutVertex& out) {
    ShaderState st;
    uint32_t nin = (regs[0x2B9] & 0xF) + 1;
    uint64_t perm = regs[0x2BB] | ((uint64_t)regs[0x2BC] << 32);
    for (uint32_t i = 0; i < nin && i < 16; i++) st.in[(perm >> (i * 4)) & 0xF] = attrs[i];
    run_shader(vs, st, false);
    if ((regs[0x229] & 3) == 2) { // geometry shader stage
        uint32_t mask = regs[0x2BD];
        for (int i = 0; i < 16; i++) if (mask & (1 << i)) gs_input.push_back(st.out[i]);
        gs_pending = true;
        return;
    }
    output_to_vertex(st, out);
}

void Gpu::output_to_vertex(const ShaderState& st, OutVertex& out) {
    uint32_t mask = (regs[0x229] & 3) == 2 ? regs[0x28D] : regs[0x2BD];
    int k = 0;
    float sem[0x20];
    for (int i = 0; i < 0x20; i++) sem[i] = 0;
    sem[3] = 1; // w
    for (int i = 0; i < 16 && k < 7; i++) {
        if (!(mask & (1 << i))) continue;
        uint32_t map = regs[0x50 + k];
        for (int c = 0; c < 4; c++) {
            uint32_t s = (map >> (c * 8)) & 0x1F;
            if (s < 0x1F) sem[s] = st.out[i][c];
        }
        k++;
    }
    out.pos = {sem[0], sem[1], sem[2], sem[3]};
    out.quat = {sem[4], sem[5], sem[6], sem[7]};
    auto clamp01 = [](float v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : (std::isnan(v) ? 0.0f : v); };
    out.color = {clamp01(sem[8]), clamp01(sem[9]), clamp01(sem[10]), clamp01(sem[11])};
    out.tc0[0] = sem[0xC]; out.tc0[1] = sem[0xD]; out.tc1[0] = sem[0xE]; out.tc1[1] = sem[0xF];
    out.tc0w = sem[0x10];
    out.view[0] = sem[0x12]; out.view[1] = sem[0x13]; out.view[2] = sem[0x14];
    out.tc2[0] = sem[0x16]; out.tc2[1] = sem[0x17];
}

// ---------------------------------------------------------------- draw calls

static bool env_on(const char* n) { const char* v = getenv(n); return v && *v && *v != '0'; }

void Gpu::fs_capture(uint32_t vi, const Vec4* attrs, const OutVertex& ov) {
    if (!fs_on) return;
    if (env_on("KESTREL_3DS_VTXDUMP")) {
        char fn[64]; snprintf(fn, sizeof fn, "vtx-d%llu.txt", (unsigned long long)draws);
        if (FILE* f = fopen(fn, "a")) {
            fprintf(f, "%u", vi);
            for (int k = 0; k < 6; k++) fprintf(f, " %g %g %g %g", attrs[k].x, attrs[k].y, attrs[k].z, attrs[k].w);
            fprintf(f, " | %g %g %g %g\n", ov.pos.x, ov.pos.y, ov.pos.z, ov.pos.w);
            fclose(f);
        }
    }
    if (fs_vtx.size() >= 1500) return;
                char b[600]; int n = snprintf(b, sizeof b, " [v%u in", vi);
                uint32_t na = ((regs[0x242] & 0xF) + 1);
                for (uint32_t k = 0; k < na && k < 8; k++) n += snprintf(b + n, sizeof b - n, " (%g %g %g %g)", attrs[k].x, attrs[k].y, attrs[k].z, attrs[k].w);
                snprintf(b + n, sizeof b - n, " -> pos %g %g %g %g]", ov.pos.x, ov.pos.y, ov.pos.z, ov.pos.w);
                fs_vtx += b;
            
}

void Gpu::draw(bool indexed) {
    draws++;
    static long fs_a = -1, fs_b = -1;
    static bool fs_init = false;
    if (!fs_init) { fs_init = true; if (const char* e = getenv("KESTREL_3DS_FRAGSTATS")) { fs_a = atol(e); const char* d = strchr(e, '-'); fs_b = d ? atol(d + 1) : fs_a; } }
    fs_on = fs_a >= 0 && (long)frame_no >= fs_a && (long)frame_no <= fs_b;
    fs = {}; fs_vtx.clear();
    if (fs_on) {   // dump the vertex shader setup of this draw: vsh-d<draw>.bin = code[4096], opdesc[128], f[96] (x,y,z,w floats), b (u32), i[16]
        char fn[64]; snprintf(fn, sizeof fn, "vsh-d%llu.bin", (unsigned long long)draws);
        if (FILE* f = fopen(fn, "wb")) {
            fwrite(vs.code, 4, 4096, f); fwrite(vs.opdesc, 4, 128, f);
            for (int k = 0; k < 96; k++) { float q[4] = {vs.f[k].x, vs.f[k].y, vs.f[k].z, vs.f[k].w}; fwrite(q, 4, 4, f); }
            uint32_t bb = vs.b; fwrite(&bb, 4, 1, f); fwrite(vs.i, 1, 16, f);
            uint32_t r[0x300]; for (int k = 0; k < 0x300; k++) r[k] = regs[k]; fwrite(r, 4, 0x300, f);
            fclose(f);
        }
        if (env_on("KESTREL_3DS_TEXDUMP")) {   // raw texture data per enabled unit: tex-d<draw>-u<i>-<addr>-<w>x<h>-f<fmt>.raw
            static const int bpp[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
            static const uint32_t ub[3] = {0x81, 0x91, 0x99};
            for (int u = 0; u < 3; u++) {
                if (!((regs[0x80] >> u) & 1)) continue;
                uint32_t b = ub[u], h = regs[b + 1] & 0x7FF, w = (regs[b + 1] >> 16) & 0x7FF, addr = regs[b + 4] << 3, fmt = regs[u == 0 ? 0x8E : b + 5] & 0xF;
                if (u == 0 && ((regs[0x83] >> 28) & 7)) addr = regs[0x85] << 3;
                uint8_t* p = sys.phys_ptr(addr);
                size_t n = (size_t)w * h * bpp[fmt] / 8;
                char fn[96]; snprintf(fn, sizeof fn, "tex-d%llu-u%d-%08X-%ux%u-f%u.raw", (unsigned long long)draws, u, addr, w, h, fmt);
                if (p && n) if (FILE* f = fopen(fn, "wb")) { fwrite(p, 1, n, f); fclose(f); }
            }
        }
    }
    struct FsPrint { Gpu& g; bool indexed; ~FsPrint() {
        g.flush_tris();
        if (!g.fs_on) return;
        auto& R = g.regs;
        if (env_on("KESTREL_3DS_FBDUMP")) {   // raw colour buffer after this draw: fb-d<draw>-<addr>-<w>x<h>-f<fmt>.raw (PICA tiled)
            uint32_t w = R[0x11E] & 0x7FF, h = ((R[0x11E] >> 12) & 0x3FF) + 1, fmt = (R[0x117] >> 16) & 7, bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : 2;
            uint8_t* p = g.sys.phys_ptr(R[0x11D] << 3);
            char fn[96]; snprintf(fn, sizeof fn, "fb-d%llu-%08X-%ux%u-f%u.raw", (unsigned long long)g.draws, R[0x11D] << 3, w, h, fmt);
            if (p && w && h) if (FILE* f = fopen(fn, "wb")) { fwrite(p, 1, (size_t)w * h * bpp, f); fclose(f); }
        } uint32_t th = 0; for (int i = 0xC0; i < 0x100; i++) th = th * 31 + R[i];
        g.sys.log("draw f%llu #%llu n %u fb %08X %ux%u cfmt %u dfmt %u | cull %u at %08X st %08X sop %08X dcm %08X colop %08X blend %08X rw %X%X%X%X | light %u tex %X fmt %X/%X/%X tev %08X lut | px %llu alpha %llu sten %llu depth %llu wr %llu nocol %llu | tri %llu cull %llu degen %llu off %llu | vsh %08X gsh %u | tin %llu clip %llu nan %llu planes %llu/%llu/%llu/%llu/%llu/%llu/%llu | topo %u idx %08X%s",
            (unsigned long long)g.frame_no, (unsigned long long)g.draws, R[0x228], R[0x11D] << 3, R[0x11E] & 0x7FF, ((R[0x11E] >> 12) & 0x3FF) + 1, (R[0x117] >> 16) & 7, R[0x116] & 3,
            R[0x40] & 3, R[0x104], R[0x105], R[0x106], R[0x107], R[0x100], R[0x101], R[0x112] & 0xF, R[0x113] & 0xF, R[0x114] & 3, R[0x115] & 3,
            R[0x8F] & 1, R[0x80] & 7, R[0x8E] & 0xF, R[0x96] & 0xF, R[0x9E] & 0xF, th,
            (unsigned long long)g.fs.px, (unsigned long long)g.fs.alpha, (unsigned long long)g.fs.stencil, (unsigned long long)g.fs.depth, (unsigned long long)g.fs.written, (unsigned long long)g.fs.nocolor, (unsigned long long)g.fs.tri, (unsigned long long)g.fs.culled, (unsigned long long)g.fs.degen, (unsigned long long)g.fs.offscr, R[0x2BA], (R[0x244] & 1),
            (unsigned long long)g.fs.tri_in, (unsigned long long)g.fs.clipped, (unsigned long long)g.fs.nan,
            (unsigned long long)g.fs.plane[0], (unsigned long long)g.fs.plane[1], (unsigned long long)g.fs.plane[2], (unsigned long long)g.fs.plane[3],
            (unsigned long long)g.fs.plane[4], (unsigned long long)g.fs.plane[5], (unsigned long long)g.fs.plane[6], (R[0x25E] >> 8) & 3, R[0x227], g.fs_vtx.c_str()); } } fsp{*this, indexed};
    if ((regs[0x229] & 3) != 2) prepare_shader_jit(vs);   // before any (parallel) vertex shading
    uint32_t count = regs[0x228];
    uint32_t base = regs[0x200] << 3;
    uint32_t idx_cfg = regs[0x227];
    uint32_t idx_addr = base + (idx_cfg & 0x0FFFFFFF);
    bool idx16 = idx_cfg >> 31;
    uint32_t first = regs[0x22A];
    topology = (regs[0x25E] >> 8) & 3;
    strip_n = 0; strip_odd = false;
    gs_input.clear();
    // small post-transform cache for indexed draws
    struct CacheEnt { uint32_t idx; OutVertex v; bool valid; };
    static thread_local CacheEnt cache[64];
    for (auto& c : cache) c.valid = false;
    bool use_cache = indexed && (regs[0x229] & 3) != 2;
    // big draws without a geometry shader: shade every distinct vertex once, spread over the worker threads,
    // then assemble primitives in order
    if ((regs[0x229] & 3) != 2 && !fs_on && count >= 192 && gpu_threads() > 1) {
        static std::vector<int32_t> slot(65536, -1);
        std::vector<uint32_t> seq(count), uniq;
        bool ok = true;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t vi;
            if (indexed) {
                uint8_t* p = sys.phys_ptr(idx_addr + i * (idx16 ? 2 : 1));
                if (!p) { count = i; break; }
                vi = idx16 ? (uint32_t)(p[0] | (p[1] << 8)) : p[0];
            } else vi = first + i;
            if (vi >= 65536) { ok = false; break; }
            if (slot[vi] < 0) { slot[vi] = (int32_t)uniq.size(); uniq.push_back(vi); }
            seq[i] = (uint32_t)slot[vi];
        }
        if (ok) {
            prepare_shader(vs);   // decode once here: the workers only read the decoded program
            std::vector<OutVertex> outv(uniq.size());
            gpu_parallel([&](int id, int n) {
                size_t per = (uniq.size() + n - 1) / n, b = per * id, e = std::min(uniq.size(), b + per);
                for (size_t k = b; k < e; k++) { Vec4 attrs[16]; load_vertex(uniq[k], attrs); shade_vertex(attrs, outv[k]); }
            });
            for (uint32_t vi : uniq) slot[vi] = -1;
            for (uint32_t i = 0; i < count; i++) submit_vertex(outv[seq[i]]);
            return;
        }
        for (uint32_t vi : uniq) slot[vi] = -1;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t vi;
        if (indexed) {
            uint8_t* p = sys.phys_ptr(idx_addr + i * (idx16 ? 2 : 1));
            if (!p) break;
            vi = idx16 ? (uint32_t)(p[0] | (p[1] << 8)) : p[0];
        } else vi = first + i;
        OutVertex ov;
        if (use_cache) {
            CacheEnt& c = cache[vi & 63];
            if (c.valid && c.idx == vi) { submit_vertex(c.v); continue; }
            Vec4 attrs[16]; load_vertex(vi, attrs); shade_vertex(attrs, ov); fs_capture(vi, attrs, ov);
            c.idx = vi; c.v = ov; c.valid = true;
        } else {
            Vec4 attrs[16]; load_vertex(vi, attrs); shade_vertex(attrs, ov); fs_capture(vi, attrs, ov);
            if (gs_pending) { gs_pending = false; run_geometry(); continue; }
        }
        submit_vertex(ov);
    }
}

void Gpu::submit_vertex(const OutVertex& v) {
    switch (topology) {
    case 0: case 3: // triangle list (and GS output)
        strip[strip_n++] = v;
        if (strip_n == 3) { triangle(strip[0], strip[1], strip[2]); strip_n = 0; }
        break;
    case 1: // strip
        if (strip_n < 2) { strip[strip_n++] = v; break; }
        if (!strip_odd) triangle(strip[0], strip[1], v); else triangle(strip[1], strip[0], v);
        strip_odd = !strip_odd;
        strip[0] = strip[1]; strip[1] = v;
        break;
    case 2: // fan
        if (strip_n == 0) { fan0 = v; strip_n = 1; break; }
        if (strip_n == 1) { strip[1] = v; strip_n = 2; break; }
        triangle(fan0, strip[1], v);
        strip[1] = v;
        break;
    }
}

// Geometry shader: called once enough vertices for one GS invocation have been collected.
void Gpu::run_geometry() {
    uint32_t cfg = regs[0x289];
    uint32_t nin = (cfg & 0xF) + 1;          // input attributes per vertex as the GS sees them
    uint32_t mode = (cfg >> 8) & 3;           // 0 = point / fixed, 1 = variable, 2 = fixed with stride
    uint32_t stride = ((regs[0x252] >> 0) & 0xFF) + 1; // vertices per primitive for fixed mode (GSH_MISC0)
    (void)mode;
    uint32_t need = std::max<uint32_t>(stride, 1) * std::max<uint32_t>(nin, 1);
    if (gs_input.size() < need) return;
    ShaderState st;
    uint64_t perm = regs[0x28B] | ((uint64_t)regs[0x28C] << 32);
    // inputs fill v0.. in order, then the remaining go to the float uniform area (c0..) like hardware
    std::vector<Vec4> in(gs_input.begin(), gs_input.begin() + need);
    gs_input.erase(gs_input.begin(), gs_input.begin() + need);
    ShaderSetup& g = gs;
    for (uint32_t k = 0; k < need; k++) {
        if (k < 16) st.in[(perm >> ((k % 16) * 4)) & 0xF] = in[k];
        else if (k - 16 < 96) g.f[k - 16] = in[k];
    }
    gs_emit_n = 0;
    run_shader(gs, st, true);
}

void Gpu::gs_emit(const ShaderState& st) {
    OutVertex v; output_to_vertex(st, v);
    gs_buf[st.emit_vtx & 3] = v;
    if (st.emit_prim) {
        if (st.winding) triangle(gs_buf[0], gs_buf[2], gs_buf[1]);
        else triangle(gs_buf[0], gs_buf[1], gs_buf[2]);
    }
}

} // namespace n3ds
