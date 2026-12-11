// DS 3D engine: geometry commands (matrices, lighting, texture coordinates, primitives, clipping) and a
// software rasterizer (perspective-correct texturing, Z/W buffer, translucency, alpha test, toon/highlight,
// fog, edge marking). Written from GBATEK's "DS 3D" chapters.
#include <cstdlib>
#include "nds.h"
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace nds {

static const int8_t kParams[256] = {
    // 0x00-0x0F
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x10-0x1F
    1, 0, 1, 1, 1, 0, 16, 12, 16, 12, 9, 3, 3, 0, 0, 0,
    // 0x20-0x2F
    1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
    // 0x30-0x3F
    1, 1, 1, 1, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x40-0x4F
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x50-0x5F
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x60-0x6F
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x70-0x7F
    3, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static void identity(int32_t* m) { std::memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 0x1000; }

void Gpu3D::reset() {
    out_color.assign(256 * 192, 0);
    if (const char* e = getenv("KESTREL_GX_DEBUG")) dbg_every = atoi(e);
    if (const char* e = getenv("KESTREL_GX_HACK")) hack = atoi(e);
    if (const char* e = getenv("KESTREL_GX_THREADS")) threaded = atoi(e) != 0;
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    threaded = false;   // web build without threads: draw on the emulation thread
#endif
    finish();
    identity(proj); identity(pos); identity(vec); identity(tex); identity(clip);
    proj_sp = pos_sp = tex_sp = 0; mtx_mode = 0; stack_err = false; clip_dirty = true;
    poly_attr = poly_attr_next = texparam = texpal = 0;
    vcol[0] = vcol[1] = vcol[2] = 63; ts = tt = ts0 = tt0 = 0; prim = 0; in_list = false; strip_n = strip_total = 0;
    packed_n = 0; cur_cmd = -1; cur_need = 0; nparams = 0;
    lists[0].clear(); lists[1].clear(); build = 0; swap_pending = false; swap_flags = draw_flags = 0; vert_count = 0;
    disp3dcnt = 0; clear_color = 0; clear_depth = 0x7FFF; clear_ofs = 0; gxstat_ctl = 0;
    viewport[0] = 0; viewport[1] = 0; viewport[2] = 255; viewport[3] = 191;
    std::memset(light_vec, 0, sizeof light_vec); std::memset(light_col, 0, sizeof light_col);
    std::memset(dif, 0, sizeof dif); std::memset(amb, 0, sizeof amb); std::memset(spe, 0, sizeof spe); std::memset(emi, 0, sizeof emi);
}

// ---------------------------------------------------------------- matrices

void Gpu3D::mult(int32_t* m, const int32_t* by) { // m = by * m
    int32_t r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            int64_t s = 0;
            for (int k = 0; k < 4; k++) s += (int64_t)by[i * 4 + k] * m[k * 4 + j];
            r[i * 4 + j] = (int32_t)(s >> 12);
        }
    std::memcpy(m, r, sizeof r);
}

void Gpu3D::apply(const int32_t* by, bool to_vec, bool to_pos) {
    switch (mtx_mode) {
    case 0: mult(proj, by); break;
    case 1: mult(pos, by); break;
    case 2: if (to_pos) mult(pos, by); if (to_vec) mult(vec, by); break;
    default: mult(tex, by); break;
    }
    clip_dirty = true;
}

void Gpu3D::update_clip() {
    if (!clip_dirty) return;
    std::memcpy(clip, proj, 64);
    mult(clip, pos);
    clip_dirty = false;
}

// ---------------------------------------------------------------- command input

void Gpu3D::write_fifo(uint32_t v) {
    if (cur_cmd >= 0) { // collecting parameters
        params[nparams++] = v;
        if (nparams >= cur_need) { int c = cur_cmd; cur_cmd = -1; command(c, params); }
        else return;
    } else {
        packed_cmds = v; packed_n = 4;
    }
    // continue with the remaining commands of the packed word
    while (packed_n > 0 && cur_cmd < 0) {
        int c = packed_cmds & 0xFF; packed_cmds >>= 8; packed_n--;
        if (c == 0 && packed_cmds == 0) { packed_n = 0; break; }
        int need = kParams[c & 0x7F];
        if (c > 0x72) need = 0;
        if (need == 0) { command(c, nullptr); continue; }
        cur_cmd = c; cur_need = need; nparams = 0;
    }
}

void Gpu3D::write_cmd_port(uint32_t addr, uint32_t v) {
    int c = (int)((addr & 0x1FF) >> 2);
    int need = kParams[c & 0x7F];
    if (need == 0) { command(c, nullptr); return; }
    if (cur_cmd != c) { cur_cmd = c; cur_need = need; nparams = 0; packed_n = 0; }
    params[nparams++] = v;
    if (nparams >= cur_need) { cur_cmd = -1; command(c, params); }
}

static inline int32_t s16(uint32_t v) { return (int16_t)(v & 0xFFFF); }
static inline int32_t s10(uint32_t v) { return (int32_t)((v & 0x3FF) << 22) >> 22; }

void Gpu3D::command(int cmd, const uint32_t* p) {
    switch (cmd) {
    case 0x10: mtx_mode = p[0] & 3; break;
    case 0x11: // push
        if (mtx_mode == 0) { if (proj_sp >= 1) stack_err = true; std::memcpy(proj_stack, proj, 64); proj_sp = 1; }
        else if (mtx_mode == 3) { std::memcpy(tex_stack, tex, 64); tex_sp = 1; }
        else { int i = pos_sp & 31; if (pos_sp >= 31) stack_err = true; std::memcpy(pos_stack[i], pos, 64); std::memcpy(vec_stack[i], vec, 64); pos_sp = (pos_sp + 1) & 63; }
        break;
    case 0x12: { // pop
        if (mtx_mode == 0) { proj_sp = 0; std::memcpy(proj, proj_stack, 64); clip_dirty = true; }
        else if (mtx_mode == 3) { tex_sp = 0; std::memcpy(tex, tex_stack, 64); }
        else {
            int n = (int)((p[0] & 0x3F) << 26) >> 26;
            pos_sp = (pos_sp - n) & 63;
            if (pos_sp >= 31) stack_err = true;
            std::memcpy(pos, pos_stack[pos_sp & 31], 64); std::memcpy(vec, vec_stack[pos_sp & 31], 64); clip_dirty = true;
        }
        break;
    }
    case 0x13: { // store
        if (mtx_mode == 0) std::memcpy(proj_stack, proj, 64);
        else if (mtx_mode == 3) std::memcpy(tex_stack, tex, 64);
        else { int i = p[0] & 31; if (i == 31) stack_err = true; std::memcpy(pos_stack[i], pos, 64); std::memcpy(vec_stack[i], vec, 64); }
        break;
    }
    case 0x14: { // restore
        if (mtx_mode == 0) std::memcpy(proj, proj_stack, 64);
        else if (mtx_mode == 3) std::memcpy(tex, tex_stack, 64);
        else { int i = p[0] & 31; if (i == 31) stack_err = true; std::memcpy(pos, pos_stack[i], 64); std::memcpy(vec, vec_stack[i], 64); }
        clip_dirty = true;
        break;
    }
    case 0x15: // identity
        if (mtx_mode == 0) identity(proj); else if (mtx_mode == 3) identity(tex);
        else { identity(pos); if (mtx_mode == 2) identity(vec); }
        clip_dirty = true;
        break;
    case 0x16: case 0x17: { // load 4x4 / 4x3
        int32_t m[16];
        if (cmd == 0x16) for (int i = 0; i < 16; i++) m[i] = (int32_t)p[i];
        else { for (int r = 0; r < 4; r++) { for (int c = 0; c < 3; c++) m[r * 4 + c] = (int32_t)p[r * 3 + c]; m[r * 4 + 3] = r == 3 ? 0x1000 : 0; } }
        if (mtx_mode == 0) std::memcpy(proj, m, 64); else if (mtx_mode == 3) std::memcpy(tex, m, 64);
        else { std::memcpy(pos, m, 64); if (mtx_mode == 2) std::memcpy(vec, m, 64); }
        clip_dirty = true;
        break;
    }
    case 0x18: case 0x19: case 0x1A: { // multiply 4x4 / 4x3 / 3x3
        int32_t m[16]; identity(m);
        if (cmd == 0x18) for (int i = 0; i < 16; i++) m[i] = (int32_t)p[i];
        else if (cmd == 0x19) { for (int r = 0; r < 4; r++) for (int c = 0; c < 3; c++) m[r * 4 + c] = (int32_t)p[r * 3 + c]; }
        else { for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) m[r * 4 + c] = (int32_t)p[r * 3 + c]; }
        apply(m, true);
        break;
    }
    case 0x1B: { int32_t m[16]; identity(m); m[0] = (int32_t)p[0]; m[5] = (int32_t)p[1]; m[10] = (int32_t)p[2]; apply(m, false); break; } // scale (not vector matrix)
    case 0x1C: { int32_t m[16]; identity(m); m[12] = (int32_t)p[0]; m[13] = (int32_t)p[1]; m[14] = (int32_t)p[2]; apply(m, true); break; }
    case 0x20: { // color
        uint32_t c = p[0];
        for (int i = 0; i < 3; i++) { int v = (c >> (i * 5)) & 31; vcol[i] = v ? v * 2 + 1 : 0; }
        break;
    }
    case 0x21: { // normal
        int32_t nx = s10(p[0]) << 3, ny = s10(p[0] >> 10) << 3, nz = s10(p[0] >> 20) << 3; // 1.0 = 0x1000 (from 1.0.9)
        if ((texparam >> 30) == 2) {
            ts = (int32_t)(((int64_t)nx * tex[0] + (int64_t)ny * tex[4] + (int64_t)nz * tex[8]) >> 24) + ts0;
            tt = (int32_t)(((int64_t)nx * tex[1] + (int64_t)ny * tex[5] + (int64_t)nz * tex[9]) >> 24) + tt0;
        }
        do_lighting(nx, ny, nz);
        break;
    }
    case 0x22: { // texcoord
        ts0 = s16(p[0]); tt0 = s16(p[0] >> 16);
        if ((texparam >> 30) == 1) {
            // (s, t, 1/16, 1/16) * texture matrix
            ts = (int32_t)(((int64_t)ts0 * tex[0] + (int64_t)tt0 * tex[4] + tex[8] + tex[12]) >> 12);
            tt = (int32_t)(((int64_t)ts0 * tex[1] + (int64_t)tt0 * tex[5] + tex[9] + tex[13]) >> 12);
        } else { ts = ts0; tt = tt0; }
        break;
    }
    case 0x23: vertex(s16(p[0]), s16(p[0] >> 16), s16(p[1])); break;
    case 0x24: vertex(s10(p[0]) << 6, s10(p[0] >> 10) << 6, s10(p[0] >> 20) << 6); break;
    case 0x25: vertex(s16(p[0]), s16(p[0] >> 16), vlast[2]); break;
    case 0x26: vertex(s16(p[0]), vlast[1], s16(p[0] >> 16)); break;
    case 0x27: vertex(vlast[0], s16(p[0]), s16(p[0] >> 16)); break;
    case 0x28: vertex((int16_t)(vlast[0] + (s10(p[0]))), (int16_t)(vlast[1] + s10(p[0] >> 10)), (int16_t)(vlast[2] + s10(p[0] >> 20))); break;
    case 0x29: poly_attr_next = p[0]; break;
    case 0x2A: texparam = p[0]; break;
    case 0x2B: texpal = p[0] & 0x1FFF; break;
    case 0x30: {
        uint32_t v = p[0];
        for (int i = 0; i < 3; i++) { dif[i] = (v >> (i * 5)) & 31; amb[i] = (v >> (16 + i * 5)) & 31; }
        if (v & 0x8000) for (int i = 0; i < 3; i++) { int c = dif[i]; vcol[i] = c ? c * 2 + 1 : 0; }
        break;
    }
    case 0x31: { uint32_t v = p[0]; for (int i = 0; i < 3; i++) { spe[i] = (v >> (i * 5)) & 31; emi[i] = (v >> (16 + i * 5)) & 31; } shin_on = v & 0x8000; break; }
    case 0x32: { // light vector (transformed by the vector matrix)
        int l = p[0] >> 30;
        int32_t x = s10(p[0]) << 3, y = s10(p[0] >> 10) << 3, z = s10(p[0] >> 20) << 3;
        light_vec[l][0] = (int32_t)(((int64_t)x * vec[0] + (int64_t)y * vec[4] + (int64_t)z * vec[8]) >> 12);
        light_vec[l][1] = (int32_t)(((int64_t)x * vec[1] + (int64_t)y * vec[5] + (int64_t)z * vec[9]) >> 12);
        light_vec[l][2] = (int32_t)(((int64_t)x * vec[2] + (int64_t)y * vec[6] + (int64_t)z * vec[10]) >> 12);
        break;
    }
    case 0x33: { int l = p[0] >> 30; for (int i = 0; i < 3; i++) light_col[l][i] = (p[0] >> (i * 5)) & 31; break; }
    case 0x34: for (int i = 0; i < 32; i++) for (int b = 0; b < 4; b++) shin[i * 4 + b] = (p[i] >> (b * 8)) & 0xFF; break;
    case 0x40: prim = p[0] & 3; in_list = true; strip_n = 0; strip_total = 0; poly_attr = poly_attr_next; break;
    case 0x41: in_list = false; break;
    case 0x50: swap_pending = true; swap_flags = p[0] & 3; break;
    case 0x60: viewport[0] = p[0] & 0xFF; viewport[1] = (p[0] >> 8) & 0xFF; viewport[2] = (p[0] >> 16) & 0xFF; viewport[3] = (p[0] >> 24) & 0xFF; break;
    case 0x70: { // box test
        update_clip();
        int32_t x = s16(p[0]), y = s16(p[0] >> 16), z = s16(p[1]), w = s16(p[1] >> 16), h = s16(p[2]), d = s16(p[2] >> 16);
        int out_all[6] = {}; bool any_in = false; int n = 0;
        double cx[8], cy[8], cz[8], cw[8];
        for (int i = 0; i < 8; i++) {
            int64_t vx = x + ((i & 1) ? w : 0), vy = y + ((i & 2) ? h : 0), vz = z + ((i & 4) ? d : 0);
            cx[i] = (double)((vx * clip[0] + vy * clip[4] + vz * clip[8] + ((int64_t)clip[12] << 12)) >> 12);
            cy[i] = (double)((vx * clip[1] + vy * clip[5] + vz * clip[9] + ((int64_t)clip[13] << 12)) >> 12);
            cz[i] = (double)((vx * clip[2] + vy * clip[6] + vz * clip[10] + ((int64_t)clip[14] << 12)) >> 12);
            cw[i] = (double)((vx * clip[3] + vy * clip[7] + vz * clip[11] + ((int64_t)clip[15] << 12)) >> 12);
            bool in = true;
            if (cx[i] < -cw[i]) { out_all[0]++; in = false; } if (cx[i] > cw[i]) { out_all[1]++; in = false; }
            if (cy[i] < -cw[i]) { out_all[2]++; in = false; } if (cy[i] > cw[i]) { out_all[3]++; in = false; }
            if (cz[i] < -cw[i]) { out_all[4]++; in = false; } if (cz[i] > cw[i]) { out_all[5]++; in = false; }
            if (in) any_in = true;
            n++;
        }
        bool culled = false; for (int k = 0; k < 6; k++) if (out_all[k] == 8) culled = true;
        box_result = any_in || !culled;
        break;
    }
    case 0x71: { // position test
        update_clip();
        int64_t x = s16(p[0]), y = s16(p[0] >> 16), z = s16(p[1]);
        for (int i = 0; i < 4; i++) pos_result[i] = (int32_t)((x * clip[i] + y * clip[4 + i] + z * clip[8 + i] + ((int64_t)clip[12 + i] << 12)) >> 12);
        vlast[0] = (int16_t)x; vlast[1] = (int16_t)y; vlast[2] = (int16_t)z;
        break;
    }
    case 0x72: { // vector test
        int64_t x = s10(p[0]) << 3, y = s10(p[0] >> 10) << 3, z = s10(p[0] >> 20) << 3;
        for (int i = 0; i < 3; i++) { int32_t r = (int32_t)((x * vec[i] + y * vec[4 + i] + z * vec[8 + i]) >> 12); vec_result[i] = (int16_t)((r << 4) >> 4); }
        break;
    }
    default: break;
    }
}

void Gpu3D::do_lighting(int32_t nx, int32_t ny, int32_t nz) {
    // normal through the vector matrix
    int64_t n[3];
    for (int i = 0; i < 3; i++) n[i] = ((int64_t)nx * vec[i] + (int64_t)ny * vec[4 + i] + (int64_t)nz * vec[8 + i]) >> 12;
    int c[3] = {emi[0] << 14, emi[1] << 14, emi[2] << 14}; // 5.14
    for (int l = 0; l < 4; l++) {
        if (!(poly_attr & (1 << l))) continue;
        int64_t ld = -((light_vec[l][0] * n[0] + light_vec[l][1] * n[1] + light_vec[l][2] * n[2]) >> 12);
        if (ld < 0) ld = 0; if (ld > 0x1000) ld = 0x1000;
        // half vector between light and the line of sight (0,0,-1); hardware squares it as 2*x*x - 1
        int64_t hx = light_vec[l][0], hy = light_vec[l][1], hz = light_vec[l][2] - 0x1000;
        int64_t lvl = -((hx * n[0] + hy * n[1] + hz * n[2]) >> 12) / 2; // 1.12
        lvl >>= 4; // 0..256
        if (lvl < 0) lvl = 0; else if (lvl > 255) lvl = (0x100 - lvl) & 0xFF;
        lvl = ((lvl * lvl) >> 7) - 0x100;
        if (lvl < 0) lvl = 0;
        if (shin_on) lvl = shin[lvl >> 1];
        int64_t sh = lvl << 4; // 1.12
        for (int i = 0; i < 3; i++) {
            int64_t v = (int64_t)spe[i] * light_col[l][i] * sh + (int64_t)dif[i] * light_col[l][i] * ld + ((int64_t)amb[i] * light_col[l][i] << 12);
            c[i] += (int)(v >> 3); // /32 * 4 -> 5.14 scale: (5bit*5bit*12bit) >> 3 ~= <<14/32
        }
    }
    for (int i = 0; i < 3; i++) { int v = c[i] >> 14; if (v > 31) v = 31; if (v < 0) v = 0; vcol[i] = v ? v * 2 + 1 : 0; }
}

// ---------------------------------------------------------------- vertices and polygons

void Gpu3D::vertex(int32_t x, int32_t y, int32_t z) {
    vlast[0] = (int16_t)x; vlast[1] = (int16_t)y; vlast[2] = (int16_t)z;
    if (!in_list) return;
    update_clip();
    Vertex v;
    int64_t X = x, Y = y, Z = z;
    v.x = (int32_t)((X * clip[0] + Y * clip[4] + Z * clip[8] + ((int64_t)clip[12] << 12)) >> 12);
    v.y = (int32_t)((X * clip[1] + Y * clip[5] + Z * clip[9] + ((int64_t)clip[13] << 12)) >> 12);
    v.z = (int32_t)((X * clip[2] + Y * clip[6] + Z * clip[10] + ((int64_t)clip[14] << 12)) >> 12);
    v.w = (int32_t)((X * clip[3] + Y * clip[7] + Z * clip[11] + ((int64_t)clip[15] << 12)) >> 12);
    if ((texparam >> 30) == 3) {
        v.s = (int32_t)((X * tex[0] + Y * tex[4] + Z * tex[8]) >> 24) + ts0;
        v.t = (int32_t)((X * tex[1] + Y * tex[5] + Z * tex[9]) >> 24) + tt0;
    } else { v.s = ts; v.t = tt; }
    v.r = vcol[0]; v.g = vcol[1]; v.b = vcol[2];
    strip[strip_n++] = v;
    strip_total++;
    switch (prim) {
    case 0: if (strip_n == 3) { emit_polygon(strip, 3); strip_n = 0; } break;
    case 1: if (strip_n == 4) { emit_polygon(strip, 4); strip_n = 0; } break;
    case 2: // triangle strip: alternate winding
        if (strip_n == 3) {
            if (strip_total & 1) emit_polygon(strip, 3);
            else { Vertex t[3] = {strip[1], strip[0], strip[2]}; emit_polygon(t, 3); }
            strip[0] = strip[1]; strip[1] = strip[2]; strip_n = 2;
        }
        break;
    default: // quad strip: v0 v1 v3 v2
        if (strip_n == 4) {
            Vertex t[4] = {strip[0], strip[1], strip[3], strip[2]};
            emit_polygon(t, 4);
            strip[0] = strip[2]; strip[1] = strip[3]; strip_n = 2;
        }
        break;
    }
}

// clip a polygon against one homogeneous plane: comp (0 x, 1 y, 2 z), sign (+1: v <= w, -1: v >= -w)
static int clip_plane(const Gpu3D::Vertex* in, int n, Gpu3D::Vertex* out, int comp, int sign) {
    auto val = [&](const Gpu3D::Vertex& v) -> int64_t { int32_t c = comp == 0 ? v.x : comp == 1 ? v.y : v.z; return (int64_t)v.w - sign * (int64_t)c; };
    int m = 0;
    for (int i = 0; i < n; i++) {
        const Gpu3D::Vertex& a = in[i]; const Gpu3D::Vertex& b = in[(i + 1) % n];
        int64_t da = val(a), db = val(b);
        if (da >= 0) out[m++] = a;
        if ((da >= 0) != (db >= 0)) {
            double t = (double)da / (double)(da - db);
            Gpu3D::Vertex v;
            v.x = (int32_t)(a.x + (b.x - a.x) * t); v.y = (int32_t)(a.y + (b.y - a.y) * t);
            v.z = (int32_t)(a.z + (b.z - a.z) * t); v.w = (int32_t)(a.w + (b.w - a.w) * t);
            v.s = (int32_t)(a.s + (b.s - a.s) * t); v.t = (int32_t)(a.t + (b.t - a.t) * t);
            v.r = (int)(a.r + (b.r - a.r) * t); v.g = (int)(a.g + (b.g - a.g) * t); v.b = (int)(a.b + (b.b - a.b) * t);
            out[m++] = v;
        }
        if (m >= 10) break;
    }
    return m;
}

void Gpu3D::emit_polygon(const Vertex* vin, int n) {
    std::vector<Poly>& L = lists[build];
    c_sub++;
    if (L.size() >= 2048 || vert_count >= 6144) { c_full++; return; }
    uint32_t attr = poly_attr;
    // far plane: reject polygons crossing it unless bit 12 is set
    bool far_cross = false;
    for (int i = 0; i < n; i++) if (vin[i].z > vin[i].w) far_cross = true;
    if (far_cross && !(attr & (1 << 12)) && !(hack & 1)) {
        c_far++;
        if (dbg_every && far_log.size() < 600) {
            char b[200]; snprintf(b, sizeof b, " [a%08X t%08X z/w %d/%d %d/%d %d/%d]", attr, texparam, vin[0].z, vin[0].w, vin[1].z, vin[1].w, vin[2].z, vin[2].w);
            far_log += b;
        }
        return;
    }
    // facing (in clip space using screen-projected winding)
    {
        double area = 0;
        for (int i = 0; i < n; i++) {
            const Vertex& a = vin[i]; const Vertex& b = vin[(i + 1) % n];
            if (a.w == 0 || b.w == 0) continue;
            double ax = (double)a.x / a.w, ay = (double)a.y / a.w, bx = (double)b.x / b.w, by = (double)b.y / b.w;
            area += ax * by - bx * ay;
        }
        // use the sign from the first three vertices with w (handles behind-camera better)
        int64_t x0 = vin[0].x, y0 = vin[0].y, w0 = vin[0].w, x1 = vin[1].x, y1 = vin[1].y, w1 = vin[1].w, x2 = vin[2].x, y2 = vin[2].y, w2 = vin[2].w;
        double d = (double)x0 * ((double)y1 * w2 - (double)w1 * y2) - (double)y0 * ((double)x1 * w2 - (double)w1 * x2) + (double)w0 * ((double)x1 * y2 - (double)y1 * x2);
        bool front = d > 0; // clockwise on screen (y down) = counter-clockwise in clip space; confirmed on White 2
        if (d == 0) front = area > 0;
        if (!(hack & 4)) {
            if (front && !(attr & 0x80)) { c_cull++; return; }
            if (!front && !(attr & 0x40)) { c_cull++; return; }
        }
    }
    Vertex a[10], b[10];
    int m = n; for (int i = 0; i < n; i++) a[i] = vin[i];
    m = clip_plane(a, m, b, 2, -1); if (m < 3) { c_clip++; return; }
    m = clip_plane(b, m, a, 2, +1); if (m < 3) { c_clip++; return; }
    m = clip_plane(a, m, b, 0, -1); if (m < 3) { c_clip++; return; }
    m = clip_plane(b, m, a, 0, +1); if (m < 3) { c_clip++; return; }
    m = clip_plane(a, m, b, 1, -1); if (m < 3) { c_clip++; return; }
    m = clip_plane(b, m, a, 1, +1); if (m < 3) { c_clip++; return; }
    Poly p; p.nv = m; p.attr = attr; p.tex = texparam; p.pal = texpal; p.wbuf = false;
    int vx = viewport[0], vy = viewport[1];
    int vw = viewport[2] - viewport[0] + 1, vh = viewport[3] - viewport[1] + 1;
    p.ymin = 1e9f; p.ymax = -1e9f;
    for (int i = 0; i < m; i++) {
        const Vertex& v = a[i];
        SVertex& s = p.v[i];
        float w = v.w ? (float)v.w : 1.0f;
        s.x = ((float)v.x + w) * vw / (2 * w) + vx;
        s.y = 192.0f - (((float)v.y + w) * vh / (2 * w) + vy);
        s.z = (float)v.z / w; // -1..1
        s.w = w;
        s.s = (float)v.s; s.t = (float)v.t; s.r = (float)v.r; s.g = (float)v.g; s.b = (float)v.b;
        p.ymin = std::min(p.ymin, s.y); p.ymax = std::max(p.ymax, s.y);
    }
    int alpha = (attr >> 16) & 31;
    int fmt = (texparam >> 26) & 7;
    p.trans = (alpha != 0 && alpha != 31) || fmt == 1 || fmt == 6;
    L.push_back(p);
    vert_count += m;
}

// ---------------------------------------------------------------- registers

uint32_t Gpu3D::read_reg(uint32_t a) {
    uint32_t o = a & 0xFFF;
    if (o >= 0x640 && o < 0x680) { update_clip(); return (uint32_t)clip[(o - 0x640) >> 2]; }
    if (o >= 0x680 && o < 0x6A4) { int i = (o - 0x680) >> 2; return (uint32_t)vec[(i / 3) * 4 + i % 3]; }
    if (o >= 0x620 && o < 0x630) return (uint32_t)pos_result[(o - 0x620) >> 2];
    if (o >= 0x630 && o < 0x638) { int i = (o - 0x630) >> 1; return (uint16_t)vec_result[i] | (i + 1 < 3 ? (uint32_t)(uint16_t)vec_result[i + 1] << 16 : 0); }
    switch (o) {
    case 0x600: {
        uint32_t v = (box_result ? 2 : 0) | ((pos_sp & 31) << 8) | (proj_sp << 13) | (stack_err ? 0x8000 : 0);
        v |= (1u << 25) | (1u << 26); // FIFO less than half full, empty
        v |= gxstat_ctl & 0xC0000000;
        return v;
    }
    case 0x604: return (uint32_t)lists[build].size() | ((uint32_t)vert_count << 16);
    case 0x320: return 46; // RDLINES_COUNT
    default: return 0;
    }
}

void Gpu3D::write_reg8(uint32_t a, uint8_t v) {
    uint32_t o = a & 0xFFF;
    auto set16 = [&](uint16_t& r, int byte) { r = byte ? (uint16_t)((r & 0xFF) | v << 8) : (uint16_t)((r & 0xFF00) | v); };
    if (o >= 0x330 && o < 0x340) { set16(edge_color[(o - 0x330) >> 1], o & 1); return; }
    if (o == 0x340) { alpha_ref = v & 31; return; }
    if (o >= 0x350 && o < 0x354) { int sh = (o - 0x350) * 8; clear_color = (clear_color & ~(0xFFu << sh)) | ((uint32_t)v << sh); return; }
    if (o == 0x354 || o == 0x355) { set16(clear_depth, o & 1); clear_depth &= 0x7FFF; return; }
    if (o == 0x356 || o == 0x357) { set16(clear_ofs, o & 1); return; }
    if (o >= 0x358 && o < 0x35C) { int sh = (o - 0x358) * 8; fog_color = (fog_color & ~(0xFFu << sh)) | ((uint32_t)v << sh); return; }
    if (o == 0x35C || o == 0x35D) { set16(fog_offset, o & 1); return; }
    if (o >= 0x360 && o < 0x380) { fog_table[o - 0x360] = v & 0x7F; return; }
    if (o >= 0x380 && o < 0x3C0) { set16(toon_table[(o - 0x380) >> 1], o & 1); return; }
    if (o >= 0x600 && o < 0x604) {
        if (o == 0x601 && (v & 0x80)) { stack_err = false; }
        if (o == 0x603) { gxstat_ctl = (gxstat_ctl & 0x3FFFFFFF) | ((uint32_t)(v & 0xC0) << 24); check_irq(); }
        return;
    }
    if (o == 0x610 || o == 0x611) { set16(dot_depth, o & 1); return; }
}

void Gpu3D::check_irq() {
    int mode = gxstat_ctl >> 30;
    if (mode == 1 || mode == 2) sys->raise_irq(true, 21); // our FIFO is always empty
}

void Gpu3D::vblank() {
    finish();
    if (swap_pending) {
        build ^= 1;
        lists[build].clear();
        draw_flags = swap_flags;
        swap_pending = false;
        vert_count = 0;
    }
    check_irq();
}

// ---------------------------------------------------------------- textures

uint32_t Gpu3D::texel(uint32_t tp, uint32_t pal, int s, int t, int& alpha) {
    int fmt = (tp >> 26) & 7;
    int sw = 8 << ((tp >> 20) & 7), th = 8 << ((tp >> 23) & 7);
    // wrap / clamp
    auto wrap = [](int c, int size, bool rep, bool flip) {
        if (!rep) return std::clamp(c, 0, size - 1);
        if (flip) { int period = size * 2; c = ((c % period) + period) % period; if (c >= size) c = period - 1 - c; return c; }
        return c & (size - 1);
    };
    s = wrap(s, sw, tp & (1 << 16), tp & (1 << 18));
    t = wrap(t, th, tp & (1 << 17), tp & (1 << 19));
    uint32_t base = (tp & 0xFFFF) << 3;
    uint32_t idx = (uint32_t)(t * sw + s);
    auto pal16 = [&](uint32_t off) { return sys->page_read16(texpal_pages, 8, 14, off & 0x1FFFF); };
    bool c0t = tp & (1 << 29);
    alpha = 31;
    switch (fmt) {
    case 1: { uint8_t b = sys->page_read(tex_pages, 32, 14, base + idx); int a = b >> 5; alpha = a * 4 + a / 2; return pal16(pal * 16 + (b & 31) * 2) & 0x7FFF; }
    case 2: { uint8_t b = sys->page_read(tex_pages, 32, 14, base + idx / 4); int ci = (b >> ((idx & 3) * 2)) & 3; if (c0t && !ci) alpha = 0; return pal16(pal * 8 + ci * 2) & 0x7FFF; }
    case 3: { uint8_t b = sys->page_read(tex_pages, 32, 14, base + idx / 2); int ci = (b >> ((idx & 1) * 4)) & 15; if (c0t && !ci) alpha = 0; return pal16(pal * 16 + ci * 2) & 0x7FFF; }
    case 4: { uint8_t ci = sys->page_read(tex_pages, 32, 14, base + idx); if (c0t && !ci) alpha = 0; return pal16(pal * 16 + ci * 2) & 0x7FFF; }
    case 5: { // 4x4 compressed
        int bx = s >> 2, by = t >> 2;
        uint32_t blk = base + (uint32_t)(by * (sw / 4) + bx) * 4;
        uint8_t row = sys->page_read(tex_pages, 32, 14, blk + (t & 3));
        int ci = (row >> ((s & 3) * 2)) & 3;
        uint32_t slot = blk & 0x3FFFF; // slot 0 or 2
        uint32_t ia = 0x20000 + ((slot & 0x1FFFF) >> 1) + (slot >= 0x40000 ? 0x10000 : 0);
        if ((blk >> 17) == 2) ia = 0x20000 + 0x10000 + ((blk & 0x1FFFF) >> 1);
        else ia = 0x20000 + ((blk & 0x1FFFF) >> 1);
        uint16_t pi = sys->page_read16(tex_pages, 32, 14, ia);
        uint32_t pb = pal * 16 + (pi & 0x3FFF) * 4;
        int mode = pi >> 14;
        auto c = [&](int i) { return pal16(pb + i * 2) & 0x7FFF; };
        auto mix = [](uint16_t a, uint16_t b, int wa, int wb, int d) {
            int r = ((a & 31) * wa + (b & 31) * wb) / d, g = (((a >> 5) & 31) * wa + ((b >> 5) & 31) * wb) / d, bl = (((a >> 10) & 31) * wa + ((b >> 10) & 31) * wb) / d;
            return (uint32_t)(r | g << 5 | bl << 10);
        };
        switch (mode) {
        case 0: if (ci == 3) { alpha = 0; return 0; } return c(ci);
        case 1: if (ci == 3) { alpha = 0; return 0; } if (ci == 2) return mix(c(0), c(1), 1, 1, 2); return c(ci);
        case 2: return c(ci);
        default: if (ci == 2) return mix(c(0), c(1), 5, 3, 8); if (ci == 3) return mix(c(0), c(1), 3, 5, 8); return c(ci);
        }
    }
    case 6: { uint8_t b = sys->page_read(tex_pages, 32, 14, base + idx); alpha = b >> 3; return pal16(pal * 16 + (b & 7) * 2) & 0x7FFF; }
    case 7: { uint16_t v = sys->page_read16(tex_pages, 32, 14, base + idx * 2); alpha = (v & 0x8000) ? 31 : 0; return v & 0x7FFF; }
    default: return 0;
    }
}

// ---------------------------------------------------------------- rasterizer

void Gpu3D::render() {
    // called at line 0: snapshot the drawn list, registers and texture VRAM mapping, then draw (on the worker if enabled)
    finish();
    if (dbg_every && (dbg_frame++ % dbg_every) == 0) {
        fprintf(stderr, "GX f%llu sub %llu far %llu cull %llu clip %llu full %llu | drawn %llu trans %llu wire %llu fmt %llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu mode %llu/%llu/%llu/%llu | px %llu zfail %llu a0 %llu atest %llu | 3dcnt %04X flags %X clear %08X cdepth %04X alpharef %d\n",
            (unsigned long long)dbg_frame - 1, (unsigned long long)c_sub, (unsigned long long)c_far, (unsigned long long)c_cull, (unsigned long long)c_clip, (unsigned long long)c_full,
            (unsigned long long)c_polys, (unsigned long long)c_trans, (unsigned long long)c_wire,
            (unsigned long long)c_fmt[0], (unsigned long long)c_fmt[1], (unsigned long long)c_fmt[2], (unsigned long long)c_fmt[3], (unsigned long long)c_fmt[4], (unsigned long long)c_fmt[5], (unsigned long long)c_fmt[6], (unsigned long long)c_fmt[7],
            (unsigned long long)c_mode[0], (unsigned long long)c_mode[1], (unsigned long long)c_mode[2], (unsigned long long)c_mode[3],
            (unsigned long long)c_px, (unsigned long long)c_zfail, (unsigned long long)c_a0, (unsigned long long)c_atest,
            disp3dcnt, draw_flags, clear_color, clear_depth, alpha_ref);
        fprintf(stderr, "GX light col %d,%d,%d/%d,%d,%d dif %d,%d,%d amb %d,%d,%d emi %d,%d,%d far:%s\n",
            light_col[0][0], light_col[0][1], light_col[0][2], light_col[1][0], light_col[1][1], light_col[1][2],
            dif[0], dif[1], dif[2], amb[0], amb[1], amb[2], emi[0], emi[1], emi[2], far_log.c_str());
        far_log.clear();
    }
    if (dbg_every) { c_sub = c_far = c_cull = c_clip = c_full = c_deg = 0; c_px = c_zfail = c_a0 = c_atest = c_polys = c_trans = c_wire = 0; for (auto& c : c_fmt) c = 0; for (auto& c : c_mode) c = 0; }
    rlist = lists[build ^ 1];
    rregs.disp3dcnt = disp3dcnt; rregs.clear_color = clear_color; rregs.clear_depth = clear_depth; rregs.draw_flags = draw_flags; rregs.alpha_ref = alpha_ref;
    std::memcpy(rregs.edge_color, edge_color, sizeof edge_color); rregs.fog_color = fog_color; rregs.fog_offset = fog_offset;
    std::memcpy(rregs.fog_table, fog_table, sizeof fog_table); std::memcpy(rregs.toon_table, toon_table, sizeof toon_table);
    std::memcpy(tex_pages, sys->tex_, sizeof tex_pages); std::memcpy(texpal_pages, sys->texpal_, sizeof texpal_pages);
    rows_done.store(0, std::memory_order_release);
    if (!threaded) { render_frame(); return; }
    if (!worker.joinable()) worker = std::thread([this] {
        std::unique_lock<std::mutex> lk(wm);
        for (;;) {
            wcv.wait(lk, [this] { return job || quit; });
            if (quit) return;
            job = false;
            lk.unlock(); render_frame(); lk.lock();
        }
    });
    { std::lock_guard<std::mutex> lk(wm); job = true; }
    wcv.notify_one();
}

void Gpu3D::wait_line(int y) {
    if (rows_done.load(std::memory_order_acquire) > y) return;
    while (rows_done.load(std::memory_order_acquire) <= y) std::this_thread::yield();
}

void Gpu3D::render_frame() {
    const RenderRegs& rr = rregs;
    const uint16_t disp3dcnt = rr.disp3dcnt; const uint32_t clear_color = rr.clear_color; const uint16_t clear_depth = rr.clear_depth;
    const uint32_t draw_flags = rr.draw_flags; const uint8_t alpha_ref = rr.alpha_ref; const uint16_t* edge_color = rr.edge_color;
    const uint32_t fog_color = rr.fog_color; const uint16_t fog_offset = rr.fog_offset; const uint8_t* fog_table = rr.fog_table; const uint16_t* toon_table = rr.toon_table;
    std::vector<Poly>& L = rlist;
    // clear
    thread_local std::vector<uint32_t> depth; thread_local std::vector<uint8_t> pid, fogf; thread_local std::vector<uint8_t> opaque_id;  // per render thread (two consoles can render at once)
    depth.resize(256 * 192); pid.resize(256 * 192); fogf.resize(256 * 192); opaque_id.resize(256 * 192);
    uint32_t cc = clear_color;
    int ca = (cc >> 16) & 31;
    uint32_t cval = (cc & 0x7FFF) | ((uint32_t)ca << 24);
    uint32_t cd = ((uint32_t)clear_depth * 0x200) + ((clear_depth + 1) / 0x8000) * 0x1FF;

    bool wbuf = draw_flags & 2;
    bool tex_on = disp3dcnt & 1;
    bool hilite = disp3dcnt & 2;
    bool atest = disp3dcnt & 4;
    bool blend = disp3dcnt & 8;
    // order: opaque first, then translucent (sorted by Y unless manual sort)
    std::vector<int> order; order.reserve(L.size());
    for (int i = 0; i < (int)L.size(); i++) if (!L[i].trans) order.push_back(i);
    std::vector<int> tr;
    for (int i = 0; i < (int)L.size(); i++) if (L[i].trans) tr.push_back(i);
    if (!(draw_flags & 1)) std::stable_sort(tr.begin(), tr.end(), [&](int a, int b) { if (L[a].ymax != L[b].ymax) return L[a].ymax < L[b].ymax; return L[a].ymin < L[b].ymin; });
    order.insert(order.end(), tr.begin(), tr.end());
    thread_local std::vector<uint8_t> stencil; stencil.assign(256 * 192, 0);
    if (getenv("KESTREL_GX_DUMP")) for (int pi : order) { const Poly& P = L[pi]; int ta; uint32_t tc = texel(P.tex, P.pal, (int)P.v[0].s >> 4, (int)P.v[0].t >> 4, ta);
        fprintf(stderr, "poly a%08X t%08X p%04X nv%d y%.0f-%.0f v0 x%.0f st %.0f,%.0f rgb %.0f,%.0f,%.0f texel %04X a%d\n", P.attr, P.tex, P.pal, P.nv, P.ymin, P.ymax, P.v[0].x, P.v[0].s, P.v[0].t, P.v[0].r, P.v[0].g, P.v[0].b, tc, ta);
        if (((P.tex >> 26) & 7) == 4) { uint32_t base = (P.tex & 0xFFFF) << 3; fprintf(stderr, "  idx:"); for (int k = 0; k < 16; k++) fprintf(stderr, " %02X", sys->page_read(tex_pages, 32, 14, base + 128 * 100 + 40 + k)); fprintf(stderr, "\n  pal:"); for (int k = 0; k < 16; k++) fprintf(stderr, " %04X", sys->page_read16(texpal_pages, 8, 14, P.pal * 16 + k * 2)); fprintf(stderr, "\n"); } }
    for (int pi : order) { const Poly& P = L[pi]; uint32_t attr = P.attr; c_polys++; if (P.trans) c_trans++; c_fmt[(P.tex >> 26) & 7]++; c_mode[(attr >> 4) & 3]++; if (!((attr >> 16) & 31)) c_wire++; }
    auto post_line = [&](int y) {
        // edge marking
        if (disp3dcnt & 0x20) {
            for (int x = 0; x < 256; x++) {
                int idx = y * 256 + x;
                if (!(out_color[idx] >> 24) || opaque_id[idx] == 0xFF) continue;
                uint8_t me = opaque_id[idx];
                auto diff = [&](int nx, int ny) { if (nx < 0 || ny < 0 || nx > 255 || ny > 191) return false; int j = ny * 256 + nx; return opaque_id[j] != me && depth[idx] < depth[j]; };
                if (diff(x - 1, y) || diff(x + 1, y) || diff(x, y - 1) || diff(x, y + 1))
                    out_color[idx] = (out_color[idx] & 0xFF000000) | (edge_color[me >> 3] & 0x7FFF);
            }
        }
        // fog
        if (disp3dcnt & 0x80) {
            int shift = (disp3dcnt >> 8) & 15;
            bool alpha_only = disp3dcnt & 0x40;
            for (int i = y * 256; i < y * 256 + 256; i++) {
                if (!fogf[i]) continue;
                int32_t d = (int32_t)(depth[i] >> 9) - fog_offset; // 15-bit depth
                int step = 0x400 >> shift;
                int dens;
                if (d < 0) dens = fog_table[0];
                else {
                    int pos2 = step ? d / step : 31;
                    if (pos2 >= 31) dens = fog_table[31];
                    else { int frac = step ? d % step : 0; dens = (fog_table[pos2] * (step - frac) + fog_table[pos2 + 1] * frac) / std::max(1, step); }
                }
                dens = std::min(dens, 127); if (dens == 127) dens = 128;
                uint32_t c = out_color[i]; int a = (c >> 24) & 31;
                int fa = (fog_color >> 16) & 31;
                int na = (fa * dens + a * (128 - dens)) >> 7;
                uint32_t nc = c & 0x7FFF;
                if (!alpha_only) {
                    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                    int fr = fog_color & 31, fg = (fog_color >> 5) & 31, fb = (fog_color >> 10) & 31;
                    r = (fr * dens + r * (128 - dens)) >> 7; g = (fg * dens + g * (128 - dens)) >> 7; b = (fb * dens + b * (128 - dens)) >> 7;
                    nc = (uint32_t)(r | g << 5 | b << 10);
                }
                out_color[i] = nc | ((uint32_t)na << 24);
            }
        }
    };
    for (int y = 0; y < 192; y++) {
    {
        uint32_t pidc = (cc >> 24) & 0x3F, fgc = (cc >> 15) & 1;
        for (int i = y * 256; i < y * 256 + 256; i++) { out_color[i] = cval; depth[i] = cd; pid[i] = (uint8_t)pidc; fogf[i] = (uint8_t)fgc; opaque_id[i] = 0xFF; }
    }
    for (int pi : order) {
        const Poly& P = L[pi];
        uint32_t attr = P.attr;
        int palpha = (attr >> 16) & 31;
        bool wire = palpha == 0;
        if (wire) palpha = 31;
        int mode = (attr >> 4) & 3;
        int id = (attr >> 24) & 0x3F;
        bool depth_eq = attr & (1 << 14);
        bool upd_depth_trans = attr & (1 << 11);
        bool fog_on = attr & (1 << 15);
        uint32_t tp = P.tex; int fmt = (tp >> 26) & 7;
        bool textured = tex_on && fmt != 0;
        int tsw = 8 << ((tp >> 20) & 7), tth = 8 << ((tp >> 23) & 7); (void)tsw; (void)tth;
        int n = P.nv;
        // y range
        int y0 = std::max(0, (int)std::ceil(P.ymin - 0.5f)), y1 = std::min(191, (int)std::floor(P.ymax - 0.5f));
        if (P.ymax - P.ymin < 1.0f) { y0 = std::max(0, (int)P.ymin); y1 = std::min(191, y0); }
        if (y >= y0 && y <= y1) {
            float fy = y + 0.5f;
            // find the left and right crossings of this scanline
            float xl = 1e9f, xr = -1e9f; float al[9] = {}, ar[9] = {};
            for (int i = 0; i < n; i++) {
                const SVertex& a = P.v[i]; const SVertex& b = P.v[(i + 1) % n];
                float ya = a.y, yb = b.y;
                if (ya == yb) {
                    if (std::fabs(fy - ya) <= 0.5f) {
                        // horizontal edge on this line: use both endpoints
                        const SVertex* e[2] = {&a, &b};
                        for (auto* v : e) {
                            float iw = 1.0f / v->w;
                            float at[9] = {v->z, iw, v->s * iw, v->t * iw, v->r * iw, v->g * iw, v->b * iw, v->w, 0};
                            if (v->x < xl) { xl = v->x; std::memcpy(al, at, sizeof at); }
                            if (v->x > xr) { xr = v->x; std::memcpy(ar, at, sizeof at); }
                        }
                    }
                    continue;
                }
                if ((fy < std::min(ya, yb)) || (fy > std::max(ya, yb))) continue;
                float t = (fy - ya) / (yb - ya);
                float x = a.x + (b.x - a.x) * t;
                float iwa = 1.0f / a.w, iwb = 1.0f / b.w;
                float at[9];
                at[0] = a.z + (b.z - a.z) * t;
                at[1] = iwa + (iwb - iwa) * t;
                at[2] = a.s * iwa + (b.s * iwb - a.s * iwa) * t;
                at[3] = a.t * iwa + (b.t * iwb - a.t * iwa) * t;
                at[4] = a.r * iwa + (b.r * iwb - a.r * iwa) * t;
                at[5] = a.g * iwa + (b.g * iwb - a.g * iwa) * t;
                at[6] = a.b * iwa + (b.b * iwb - a.b * iwa) * t;
                at[7] = 1.0f / at[1]; at[8] = 0;
                if (x < xl) { xl = x; std::memcpy(al, at, sizeof at); }
                if (x > xr) { xr = x; std::memcpy(ar, at, sizeof at); }
            }
            if (xl > xr) continue;
            int x0 = std::max(0, (int)std::ceil(xl - 0.5f)), x1 = std::min(255, (int)std::floor(xr - 0.5f));
            if (x1 < x0 && xr - xl < 1.0f) { x0 = std::max(0, (int)xl); x1 = std::min(255, x0); }
            float span = xr - xl;
            for (int x = x0; x <= x1; x++) {
                if (wire && x != x0 && x != x1 && y != y0 && y != y1) continue;
                float t = span > 0 ? ((x + 0.5f) - xl) / span : 0;
                t = std::clamp(t, 0.0f, 1.0f);
                float z = al[0] + (ar[0] - al[0]) * t;
                float iw = al[1] + (ar[1] - al[1]) * t;
                float w = 1.0f / iw;
                int idx = y * 256 + x;
                uint32_t dz;
                if (wbuf) dz = (uint32_t)std::clamp((hack & 2) ? w * 16.0f : w, 0.0f, 16777215.0f); // W-buffer stores raw W (1.19.12)
                else dz = (uint32_t)std::clamp((z * 0.5f + 0.5f) * 16777215.0f, 0.0f, 16777215.0f);
                // shadow polygons
                if (mode == 3) {
                    if (id == 0) { // mask: mark where the depth test fails
                        if (!(dz < depth[idx])) stencil[idx] = 1;
                        continue;
                    }
                    if (!stencil[idx]) continue;
                    stencil[idx] = 0;
                    if (opaque_id[idx] == id) continue;
                }
                bool pass = depth_eq ? (dz <= depth[idx] + 0x200 && dz + 0x200 >= depth[idx]) : dz < depth[idx];
                if (hack & 8) pass = true;
                if (!pass) { c_zfail++; continue; }
                if (P.trans && pid[idx] == id && (out_color[idx] >> 24) && (out_color[idx] >> 24) < 31) continue;
                int vr = (int)((al[4] + (ar[4] - al[4]) * t) * w), vg = (int)((al[5] + (ar[5] - al[5]) * t) * w), vb = (int)((al[6] + (ar[6] - al[6]) * t) * w);
                vr = std::clamp(vr, 0, 63); vg = std::clamp(vg, 0, 63); vb = std::clamp(vb, 0, 63);
                int r = vr, g = vg, b = vb, a = palpha;
                if (mode == 2) { // toon / highlight: table lookup by red
                    uint16_t tc = toon_table[vr >> 1];
                    int tr2 = (tc & 31) * 2 + ((tc & 31) ? 1 : 0), tg = ((tc >> 5) & 31) * 2 + (((tc >> 5) & 31) ? 1 : 0), tb = ((tc >> 10) & 31) * 2 + (((tc >> 10) & 31) ? 1 : 0);
                    if (!hilite) { r = tr2; g = tg; b = tb; }
                }
                if (textured) {
                    int ss = (int)((al[2] + (ar[2] - al[2]) * t) * w), tt2 = (int)((al[3] + (ar[3] - al[3]) * t) * w);
                    int ta; uint32_t tc = texel(tp, P.pal, ss >> 4, tt2 >> 4, ta);
                    int tr = (tc & 31) * 2 + ((tc & 31) ? 1 : 0), tg = ((tc >> 5) & 31) * 2 + (((tc >> 5) & 31) ? 1 : 0), tb = ((tc >> 10) & 31) * 2 + (((tc >> 10) & 31) ? 1 : 0);
                    if (mode == 1) { // decal
                        if (ta == 31) { r = tr; g = tg; b = tb; }
                        else if (ta > 0) { r = (tr * ta + r * (31 - ta)) / 31; g = (tg * ta + g * (31 - ta)) / 31; b = (tb * ta + b * (31 - ta)) / 31; }
                    } else { // modulate (also toon/highlight)
                        r = ((tr + 1) * (r + 1) - 1) / 64; g = ((tg + 1) * (g + 1) - 1) / 64; b = ((tb + 1) * (b + 1) - 1) / 64;
                        a = ((ta + 1) * (palpha + 1) - 1) / 32;
                    }
                }
                if (mode == 2 && hilite) {
                    uint16_t tc = toon_table[vr >> 1];
                    r = std::min(63, r + (tc & 31) * 2); g = std::min(63, g + ((tc >> 5) & 31) * 2); b = std::min(63, b + ((tc >> 10) & 31) * 2);
                }
                if (a <= 0) { c_a0++; continue; }
                if (atest && a <= alpha_ref) { c_atest++; continue; }
                c_px++;
                uint32_t c15 = (uint32_t)((r >> 1) | (g >> 1) << 5 | (b >> 1) << 10);
                bool trans_px = a < 31;
                if (trans_px) {
                    uint32_t dst = out_color[idx];
                    int da = (dst >> 24) & 31;
                    if (blend && da) {
                        int dr = dst & 31, dg = (dst >> 5) & 31, db = (dst >> 10) & 31;
                        int nr = ((r >> 1) * (a + 1) + dr * (31 - a)) / 32, ng = ((g >> 1) * (a + 1) + dg * (31 - a)) / 32, nb = ((b >> 1) * (a + 1) + db * (31 - a)) / 32;
                        c15 = (uint32_t)(std::min(nr, 31) | std::min(ng, 31) << 5 | std::min(nb, 31) << 10);
                        a = std::max(a, da);
                    }
                    if (upd_depth_trans) depth[idx] = dz;
                    pid[idx] = (uint8_t)id;
                } else {
                    depth[idx] = dz; pid[idx] = (uint8_t)id; opaque_id[idx] = (uint8_t)id;
                }
                fogf[idx] = fog_on ? fogf[idx] & 1 : 0;
                if (fog_on) fogf[idx] = 1;
                out_color[idx] = c15 | ((uint32_t)a << 24);
            }
        }
    }
    // (end of polygons on line y)
    if (y > 0) { post_line(y - 1); rows_done.store(y, std::memory_order_release); }
    } // lines
    post_line(191);
    if (const char* f = getenv("KESTREL_GX_PPM")) { FILE* fp = fopen(f, "wb"); if (fp) { fprintf(fp, "P6 256 192 255\n"); for (int i = 0; i < 256 * 192; i++) { uint32_t c = out_color[i]; bool a = (c >> 24) & 31; uint8_t px[3] = {(uint8_t)(a ? (c & 31) << 3 : 255), (uint8_t)(a ? ((c >> 5) & 31) << 3 : 0), (uint8_t)(a ? ((c >> 10) & 31) << 3 : 255)}; fwrite(px, 1, 3, fp); } fclose(fp); } }
    rows_done.store(192, std::memory_order_release);
}

// ---------------------------------------------------------------- state

template <class T> static void put(std::vector<uint8_t>& o, const T& v) { const uint8_t* p = (const uint8_t*)&v; o.insert(o.end(), p, p + sizeof(T)); }
template <class T> static bool get(const uint8_t*& p, const uint8_t* e, T& v) { if (e - p < (long)sizeof(T)) return false; std::memcpy(&v, p, sizeof(T)); p += sizeof(T); return true; }

void Gpu3D::save(std::vector<uint8_t>& o) const {
    put(o, disp3dcnt); put(o, clear_color); put(o, clear_depth); put(o, clear_ofs); put(o, edge_color); put(o, alpha_ref);
    put(o, fog_color); put(o, fog_offset); put(o, fog_table); put(o, toon_table); put(o, gxstat_ctl);
    put(o, proj); put(o, pos); put(o, vec); put(o, tex); put(o, proj_stack); put(o, pos_stack); put(o, vec_stack); put(o, tex_stack);
    put(o, proj_sp); put(o, pos_sp); put(o, tex_sp); put(o, mtx_mode); put(o, stack_err);
    put(o, poly_attr); put(o, poly_attr_next); put(o, texparam); put(o, texpal); put(o, vcol); put(o, vlast);
    put(o, ts); put(o, tt); put(o, ts0); put(o, tt0); put(o, prim); put(o, in_list); put(o, strip); put(o, strip_n); put(o, strip_total);
    put(o, light_vec); put(o, light_col); put(o, dif); put(o, amb); put(o, spe); put(o, emi); put(o, shin_on); put(o, shin);
    put(o, viewport); put(o, box_result); put(o, pos_result); put(o, vec_result); put(o, dot_depth);
    put(o, packed_cmds); put(o, packed_n); put(o, cur_cmd); put(o, cur_need); put(o, params); put(o, nparams);
    put(o, build); put(o, swap_pending); put(o, swap_flags); put(o, draw_flags); put(o, vert_count);
    for (int l = 0; l < 2; l++) { uint32_t n = (uint32_t)lists[l].size(); put(o, n); const uint8_t* p = (const uint8_t*)lists[l].data(); o.insert(o.end(), p, p + n * sizeof(Poly)); }
}

bool Gpu3D::load(const uint8_t*& p, const uint8_t* e) {
    bool ok = get(p, e, disp3dcnt) && get(p, e, clear_color) && get(p, e, clear_depth) && get(p, e, clear_ofs) && get(p, e, edge_color) && get(p, e, alpha_ref) &&
        get(p, e, fog_color) && get(p, e, fog_offset) && get(p, e, fog_table) && get(p, e, toon_table) && get(p, e, gxstat_ctl) &&
        get(p, e, proj) && get(p, e, pos) && get(p, e, vec) && get(p, e, tex) && get(p, e, proj_stack) && get(p, e, pos_stack) && get(p, e, vec_stack) && get(p, e, tex_stack) &&
        get(p, e, proj_sp) && get(p, e, pos_sp) && get(p, e, tex_sp) && get(p, e, mtx_mode) && get(p, e, stack_err) &&
        get(p, e, poly_attr) && get(p, e, poly_attr_next) && get(p, e, texparam) && get(p, e, texpal) && get(p, e, vcol) && get(p, e, vlast) &&
        get(p, e, ts) && get(p, e, tt) && get(p, e, ts0) && get(p, e, tt0) && get(p, e, prim) && get(p, e, in_list) && get(p, e, strip) && get(p, e, strip_n) && get(p, e, strip_total) &&
        get(p, e, light_vec) && get(p, e, light_col) && get(p, e, dif) && get(p, e, amb) && get(p, e, spe) && get(p, e, emi) && get(p, e, shin_on) && get(p, e, shin) &&
        get(p, e, viewport) && get(p, e, box_result) && get(p, e, pos_result) && get(p, e, vec_result) && get(p, e, dot_depth) &&
        get(p, e, packed_cmds) && get(p, e, packed_n) && get(p, e, cur_cmd) && get(p, e, cur_need) && get(p, e, params) && get(p, e, nparams) &&
        get(p, e, build) && get(p, e, swap_pending) && get(p, e, swap_flags) && get(p, e, draw_flags) && get(p, e, vert_count);
    if (!ok) return false;
    for (int l = 0; l < 2; l++) {
        uint32_t n; if (!get(p, e, n)) return false;
        if ((size_t)(e - p) < n * sizeof(Poly)) return false;
        lists[l].resize(n); std::memcpy(lists[l].data(), p, n * sizeof(Poly)); p += n * sizeof(Poly);
    }
    clip_dirty = true;
    return true;
}

} // namespace nds
