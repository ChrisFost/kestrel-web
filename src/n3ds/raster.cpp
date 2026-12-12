#if defined(__AVX2__)
#include <immintrin.h>
#define K3_AVX2 1
#endif
#include <cstdio>
#include <cstdlib>
// PICA200 rasterizer and fragment pipeline: clipping, triangle setup, texturing (all 14 formats),
// texture combiners (TEV), fragment lighting, fog, alpha/stencil/depth tests and blending.
// Behaviour from 3dbrew.org "GPU/Internal Registers" and "GPU/Fragment Lighting".
#include "gpu.h"
#include <algorithm>
#include <thread>
#include <unordered_map>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <cstring>

namespace n3ds {

uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width);

struct RGBA { int r, g, b, a; };

static inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------------------------------------------------------------- textures

static const int kTexBpp[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};

static RGBA etc1_texel(const uint8_t* blk, int x, int y) {
    uint64_t v; std::memcpy(&v, blk, 8);
    bool flip = (v >> 32) & 1, diff = (v >> 33) & 1;
    int table1 = (v >> 37) & 7, table2 = (v >> 34) & 7;
    int r1, g1, b1, r2, g2, b2;
    if (diff) {
        int r = (v >> 59) & 31, g = (v >> 51) & 31, b = (v >> 43) & 31;
        int dr = ((int)((v >> 56) & 7) << 29) >> 29, dg = ((int)((v >> 48) & 7) << 29) >> 29, db = ((int)((v >> 40) & 7) << 29) >> 29;
        r1 = (r << 3) | (r >> 2); g1 = (g << 3) | (g >> 2); b1 = (b << 3) | (b >> 2);
        int rr = (r + dr) & 31, gg = (g + dg) & 31, bb = (b + db) & 31;
        r2 = (rr << 3) | (rr >> 2); g2 = (gg << 3) | (gg >> 2); b2 = (bb << 3) | (bb >> 2);
    } else {
        r1 = ((v >> 60) & 15) * 17; g1 = ((v >> 52) & 15) * 17; b1 = ((v >> 44) & 15) * 17;
        r2 = ((v >> 56) & 15) * 17; g2 = ((v >> 48) & 15) * 17; b2 = ((v >> 40) & 15) * 17;
    }
    static const int mods[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    int texel = x * 4 + y;
    bool second = flip ? y >= 2 : x >= 2;
    int msb = (v >> (16 + texel)) & 1, lsb = (v >> texel) & 1;
    int m = mods[second ? table2 : table1][lsb];
    if (msb) m = -m;
    int r = second ? r2 : r1, g = second ? g2 : g1, b = second ? b2 : b1;
    return {clamp255(r + m), clamp255(g + m), clamp255(b + m), 255};
}

// fetch one texel (x right, y up from the texture's bottom edge)
static RGBA fetch_texel(const uint8_t* base, uint32_t fmt, int w, int h, int x, int y) {
    int my = h - 1 - y; // memory rows run from the top of the image
    if (fmt == 12 || fmt == 13) {
        int bs = fmt == 13 ? 16 : 8;
        int tile = (my / 8) * (w / 8) + x / 8;
        int tx = x & 7, ty = my & 7;
        int sub = (tx / 4) + 2 * (ty / 4);
        const uint8_t* blk = base + (tile * 4 + sub) * bs;
        RGBA c;
        if (fmt == 13) {
            c = etc1_texel(blk + 8, tx & 3, ty & 3);
            uint64_t a; std::memcpy(&a, blk, 8);
            int ai = (tx & 3) * 4 + (ty & 3);
            c.a = (int)((a >> (ai * 4)) & 15) * 17;
        } else c = etc1_texel(blk, tx & 3, ty & 3);
        return c;
    }
    uint32_t off = tiled_offset((uint32_t)x, (uint32_t)my, (uint32_t)w);
    int bpp = kTexBpp[fmt];
    const uint8_t* p = base + (off * bpp) / 8;
    switch (fmt) {
    case 0: return {p[3], p[2], p[1], p[0]};
    case 1: return {p[2], p[1], p[0], 255};
    case 2: { uint16_t v = p[0] | (p[1] << 8); return {((v >> 11) & 31) * 255 / 31, ((v >> 6) & 31) * 255 / 31, ((v >> 1) & 31) * 255 / 31, (v & 1) ? 255 : 0}; }
    case 3: { uint16_t v = p[0] | (p[1] << 8); return {((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31, 255}; }
    case 4: { uint16_t v = p[0] | (p[1] << 8); return {(v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17}; }
    case 5: return {p[1], p[1], p[1], p[0]};
    case 6: return {p[1], p[0], 0, 255};
    case 7: return {p[0], p[0], p[0], 255};
    case 8: return {0, 0, 0, p[0]};
    case 9: { int i = (p[0] >> 4) * 17, a = (p[0] & 15) * 17; return {i, i, i, a}; }
    case 10: { int v = ((off & 1) ? (p[0] >> 4) : (p[0] & 15)) * 17; return {v, v, v, 255}; }
    case 11: { int v = ((off & 1) ? (p[0] >> 4) : (p[0] & 15)) * 17; return {0, 0, 0, v}; }
    default: return {255, 0, 255, 255};
    }
}

struct TexUnit {
    bool enabled = false;
    const uint8_t* data = nullptr;
    const uint32_t* dec = nullptr;   // decoded RGBA (r | g<<8 | b<<16 | a<<24), row y = logical texel row
    int w = 0, h = 0; uint32_t fmt = 0; uint32_t param = 0; RGBA border{};
    int type = 0;
    int ws = 0, wt = 0; bool linear = false;   // decoded from param in setup
    const uint8_t* faces[6] = {};
};

// decoded copies of textures (all formats): decoding per texel per pixel was a large share of frame time. Checked
// against a hash of the data once per frame, and dropped whenever the GPU itself writes over them (rendering, fills,
// transfers: gpu_mem_written), so render-to-texture results are picked up within the frame.
struct DecTex { std::vector<uint32_t> px; uint64_t hash = 0, frame = ~0ull; };
static std::unordered_map<uint64_t, DecTex> g_dec_cache;
static uint64_t hash_bytes(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t v; std::memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; }
    for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
static inline RGBA unpack(uint32_t v) { return {(int)(v & 0xFF), (int)((v >> 8) & 0xFF), (int)((v >> 16) & 0xFF), (int)(v >> 24)}; }
// mutate = false in worker threads: they only look up entries the pre-pass already validated this frame
static const uint32_t* decoded_texture(const uint8_t* data, uint32_t addr, uint32_t fmt, int w, int h, uint64_t frame, bool mutate) {
    if (fmt > 13 || w <= 0 || h <= 0 || w > 1024 || h > 1024) return nullptr;
    uint64_t key = (uint64_t)addr | ((uint64_t)fmt << 32) | ((uint64_t)w << 36) | ((uint64_t)h << 48);
    auto it = g_dec_cache.find(key);
    if (it != g_dec_cache.end() && it->second.frame == frame) return it->second.px.data();
    if (!mutate) return nullptr;
    size_t bytes = (size_t)w * h * kTexBpp[fmt] / 8;
    uint64_t hs = hash_bytes(data, bytes);
    DecTex& d = g_dec_cache[key];
    if (d.px.size() != (size_t)w * h || d.hash != hs) {
        d.px.resize((size_t)w * h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            RGBA c = fetch_texel(data, fmt, w, h, x, y);
            d.px[(size_t)y * w + x] = (uint32_t)c.r | ((uint32_t)c.g << 8) | ((uint32_t)c.b << 16) | ((uint32_t)c.a << 24);
        }
        d.hash = hs;
    }
    d.frame = frame;
    if (g_dec_cache.size() > 4096) { /* keep memory bounded: drop stale entries */
        for (auto i = g_dec_cache.begin(); i != g_dec_cache.end();) { if (i->second.frame + 120 < frame) i = g_dec_cache.erase(i); else ++i; }
        return g_dec_cache[key].px.data();
    }
    return d.px.data();
}

void gpu_mem_written(uint32_t start, uint32_t end) {
    if (end <= start) return;
    for (auto& kv : g_dec_cache) {
        uint64_t k = kv.first;
        uint32_t addr = (uint32_t)k, fmt = (k >> 32) & 0xF, w = (k >> 36) & 0xFFF, h = (k >> 48) & 0xFFFF;
        uint32_t sz = w * h * kTexBpp[fmt] / 8;
        if (addr < end && start < addr + sz) kv.second.frame = ~0ull;
    }
}

static int wrap_coord(int v, int size, int mode, bool& border) {
    switch (mode) {
    case 0: return v < 0 ? 0 : v >= size ? size - 1 : v;              // clamp to edge
    case 1: if (v < 0 || v >= size) border = true; return v < 0 ? 0 : v >= size ? size - 1 : v;
    case 3: { int p = ((v % (2 * size)) + 2 * size) % (2 * size); return p < size ? p : 2 * size - 1 - p; } // mirrored repeat
    default: return ((v % size) + size) % size;                          // repeat
    }
}

static inline int ffloor(float f) { int i = (int)f; return (float)i > f ? i - 1 : i; }
static RGBA sample(const TexUnit& t, float s, float tt) {
    if (!t.data || t.w <= 0 || t.h <= 0) return {0, 0, 0, 255};
    const int ws = t.ws, wt = t.wt;
    const bool linear = t.linear;
    float fs = s * t.w, ft = tt * t.h;
    if (!linear) {
        bool border = false;
        int x = wrap_coord(ffloor(fs), t.w, ws, border), y = wrap_coord(ffloor(ft), t.h, wt, border);
        if (border) return t.border;
        if (t.dec) return unpack(t.dec[(size_t)y * t.w + x]);
        return fetch_texel(t.data, t.fmt, t.w, t.h, x, y);
    }
    fs -= 0.5f; ft -= 0.5f;
    int x0 = ffloor(fs), y0 = ffloor(ft);
    int fx = (int)((fs - x0) * 256), fy = (int)((ft - y0) * 256);
    RGBA c[4];
    for (int k = 0; k < 4; k++) {
        bool border = false;
        int x = wrap_coord(x0 + (k & 1), t.w, ws, border), y = wrap_coord(y0 + (k >> 1), t.h, wt, border);
        c[k] = border ? t.border : t.dec ? unpack(t.dec[(size_t)y * t.w + x]) : fetch_texel(t.data, t.fmt, t.w, t.h, x, y);
    }
    auto lerp2 = [&](int a, int b, int cc, int d) {
        int top = a * (256 - fx) + b * fx, bot = cc * (256 - fx) + d * fx;
        return (top * (256 - fy) + bot * fy) >> 16;
    };
    return {lerp2(c[0].r, c[1].r, c[2].r, c[3].r), lerp2(c[0].g, c[1].g, c[2].g, c[3].g), lerp2(c[0].b, c[1].b, c[2].b, c[3].b), lerp2(c[0].a, c[1].a, c[2].a, c[3].a)};
}

// ---------------------------------------------------------------- fragment lighting helpers

static float f20_to_f32(uint32_t v) {
    v &= 0xFFFFF;
    uint32_t sign = v >> 19, exp = (v >> 12) & 0x7F, mant = v & 0xFFF, bits;
    if (exp == 0) bits = sign << 31;
    else bits = (sign << 31) | ((exp - 63 + 127) << 23) | (mant << 11);
    float f; std::memcpy(&f, &bits, 4); return f;
}
static float fix13(uint32_t v) { int32_t s = (int32_t)(v << 19) >> 19; return s / 2048.0f; }

constexpr int kSpan = 256;            // pixels per span batch
constexpr int kSpanL = kSpan;
struct V3 { float x, y, z; };
static inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 norm(V3 a) { float l = std::sqrt(dot(a, a)); return l > 0 ? a * (1.0f / l) : a; }
static inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static V3 quat_rotate(const Vec4& q, V3 v) {
    V3 u = {q.x, q.y, q.z};
    return v + cross(u, cross(u, v) + v * q.w) * 2.0f;
}

struct LightColor { float r, g, b; };
static LightColor light_color(uint32_t v) { return {((v >> 20) & 0x3FF) / 255.0f, ((v >> 10) & 0x3FF) / 255.0f, (v & 0x3FF) / 255.0f}; }

// ---------------------------------------------------------------- the fragment pipeline state for one triangle

struct Gpu::Raster {
    Gpu& g;
    uint32_t* R;
    explicit Raster(Gpu& gg) : g(gg), R(gg.regs) {}
    TexUnit tex[3];
    uint32_t fb_w = 0, fb_h = 0;
    uint8_t* color = nullptr; uint8_t* depth = nullptr;
    uint32_t color_fmt = 0, depth_fmt = 0;
    bool color_write = false, color_read = false, depth_write_en = false, depth_read = false;
    bool lighting = false;

    void setup(bool mutate = false) {
        uint32_t dim = R[0x11E];
        fb_w = dim & 0x7FF; fb_h = ((dim >> 12) & 0x3FF) + 1;
        color = g.sys.phys_ptr(R[0x11D] << 3);
        depth = g.sys.phys_ptr(R[0x11C] << 3);
        color_fmt = (R[0x117] >> 16) & 7;
        depth_fmt = R[0x116] & 3;
        color_read = R[0x112] & 0xF; color_write = R[0x113] & 0xF;
        depth_read = R[0x114] & 3; depth_write_en = R[0x115] & 3;
        uint32_t tcfg = R[0x80];
        static const uint32_t base[3] = {0x81, 0x91, 0x99};
        for (int i = 0; i < 3; i++) {
            TexUnit& t = tex[i];
            t.enabled = (tcfg >> i) & 1;
            if (!t.enabled) continue;
            uint32_t b = base[i];
            uint32_t bc = R[b];
            t.border = {(int)(bc & 0xFF), (int)((bc >> 8) & 0xFF), (int)((bc >> 16) & 0xFF), (int)(bc >> 24)};
            t.h = R[b + 1] & 0x7FF; t.w = (R[b + 1] >> 16) & 0x7FF;
            t.param = R[b + 2];
            t.data = g.sys.phys_ptr(R[b + 4] << 3);
            t.fmt = R[i == 0 ? 0x8E : b + 5] & 0xF;
            t.type = (t.param >> 28) & 7;
            t.ws = (t.param >> 12) & 7; t.wt = (t.param >> 8) & 7; t.linear = (t.param >> 1) & 1;
            t.dec = nullptr;
            if (t.data && !(i == 0 && t.type != 0)) t.dec = decoded_texture(t.data, R[b + 4] << 3, t.fmt, t.w, t.h, g.frame_no, mutate);
            if (i == 0 && (t.type == 1 || t.type == 4)) for (int f = 0; f < 6; f++) t.faces[f] = g.sys.phys_ptr((f == 0 ? R[0x85] : ((R[0x85] & 0xFFC00000) | (R[0x86 + f - 1] & 0x3FFFFF))) << 3);
        }
        static const bool nolight = getenv("KESTREL_3DS_GX_HACK") && (strtoul(getenv("KESTREL_3DS_GX_HACK"), nullptr, 0) & 16);
        lighting = (R[0x8F] & 1) && !nolight;
        setup_tev();
    }

    // ---- TEV (stage registers decoded once per batch in setup_tev)
    bool tev_dbg = false;
    struct TevStage { uint8_t src[3], opc[3], srca[3], opa[3]; uint32_t op_rgb, op_a; int sr, sa; RGBA konst; bool passthru; uint8_t nrgb, na; uint8_t cch[3][3], ach[3]; int cinv[3], ainv[3]; };
    TevStage st[6]; RGBA buf0; uint32_t upd = 0;
    RGBA tev_in[16] = {};   // sources 7-C are unused (read as zero); kept across pixels to avoid re-zeroing
    void setup_tev() {
        static const uint32_t stage_base[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
        buf0 = {(int)(R[0xFD] & 0xFF), (int)((R[0xFD] >> 8) & 0xFF), (int)((R[0xFD] >> 16) & 0xFF), (int)(R[0xFD] >> 24)};
        upd = R[0xE0];
        for (int s = 0; s < 6; s++) {
            uint32_t b = stage_base[s];
            uint32_t src = R[b], opnd = R[b + 1], comb = R[b + 2], cst = R[b + 3], scale = R[b + 4];
            TevStage& t = st[s];
            for (int k = 0; k < 3; k++) {
                t.src[k] = (src >> (k * 4)) & 0xF; t.opc[k] = (opnd >> (k * 4)) & 0xF;
                t.srca[k] = (src >> (16 + k * 4)) & 0xF; t.opa[k] = (opnd >> (12 + k * 4)) & 7;
                // colour operand: 0/1 rgb, 2/3 a, 4/5 r, 8/9 g, C/D b (odd = inverted); others read as rgb
                int o = t.opc[k], pick;
                switch (o) { case 2: case 3: pick = 3; break; case 4: case 5: pick = 0; break; case 8: case 9: pick = 1; break; case 0xC: case 0xD: pick = 2; break; default: pick = -1; }
                for (int ch = 0; ch < 3; ch++) t.cch[k][ch] = (uint8_t)(pick < 0 ? ch : pick);
                t.cinv[k] = (o == 1 || (pick >= 0 && (o & 1))) ? 255 : 0;
                static const uint8_t apick[8] = {3, 3, 0, 0, 1, 1, 2, 2};
                t.ach[k] = apick[t.opa[k]]; t.ainv[k] = (t.opa[k] & 1) ? 255 : 0;
            }
            t.op_rgb = comb & 0xF; t.op_a = (comb >> 16) & 0xF;
            t.sr = 1 << (scale & 3); t.sa = 1 << ((scale >> 16) & 3);
            t.konst = {(int)(cst & 0xFF), (int)((cst >> 8) & 0xFF), (int)((cst >> 16) & 0xFF), (int)(cst >> 24)};
            // out = prev exactly: replace of the previous stage's colour and alpha, no scaling
            auto nops = [](uint32_t op) -> uint8_t { return op == 0 ? 1 : (op == 4 || op == 8 || op == 9) ? 3 : (op <= 7) ? 2 : 1; };
            t.nrgb = nops(t.op_rgb); t.na = t.op_rgb == 7 ? 0 : nops(t.op_a);
            t.passthru = t.op_rgb == 0 && t.op_a == 0 && t.src[0] == 0xF && t.srca[0] == 0xF && t.opc[0] == 0 && t.opa[0] == 0 && t.sr == 1 && t.sa == 1;
        }
    }
    static inline int apply_op(uint32_t op, int a, int b, int c) {
        switch (op) {
        case 0: return a;
        case 1: return a * b / 255;
        case 2: return std::min(a + b, 255);
        case 3: return clamp255(a + b - 128);
        case 4: return (a * c + b * (255 - c)) / 255;
        case 5: return std::max(a - b, 0);
        case 8: return std::min(a * b / 255 + c, 255);
        case 9: return std::min(a + b, 255) * c / 255;
        default: return a;
        }
    }
    RGBA tev(const RGBA& prim, const RGBA& fprim, const RGBA& fsec, const RGBA* texc, float depthv) {
        RGBA buffer = buf0, next_buffer = buf0;
        RGBA prev = {0, 0, 0, 0};
        RGBA* in = tev_in;
        in[0] = prim; in[1] = fprim; in[2] = fsec; in[3] = texc[0]; in[4] = texc[1]; in[5] = texc[2]; in[6] = texc[3];
        for (int s = 0; s < 6; s++) {
            const TevStage& t = st[s];
            RGBA out;
            if (t.passthru && !tev_dbg) out = prev;
            else {
            in[0xD] = buffer; in[0xE] = t.konst; in[0xF] = prev;
            int rgb[3][3] = {}, al[3] = {};
            const int nr = tev_dbg ? 3 : t.nrgb, na = tev_dbg ? 3 : t.na;
            // operand modifiers as channel picks + xor 255 (255 - v == v ^ 255 for 0..255), decoded in setup_tev
            for (int k = 0; k < nr; k++) {
                const int* c = &in[t.src[k]].r; const int x = t.cinv[k];
                rgb[k][0] = c[t.cch[k][0]] ^ x; rgb[k][1] = c[t.cch[k][1]] ^ x; rgb[k][2] = c[t.cch[k][2]] ^ x;
            }
            for (int k = 0; k < na; k++) al[k] = (&in[t.srca[k]].r)[t.ach[k]] ^ t.ainv[k];
            uint32_t op_rgb = t.op_rgb, op_a = t.op_a;
            if (op_rgb == 6 || op_rgb == 7) {
                int d = 4 * ((rgb[0][0] - 128) * (rgb[1][0] - 128) + (rgb[0][1] - 128) * (rgb[1][1] - 128) + (rgb[0][2] - 128) * (rgb[1][2] - 128)) / 255;
                d = clamp255(d);
                out.r = out.g = out.b = d;
                if (op_rgb == 7) out.a = d;
            } else {
                switch (op_rgb) {   // one dispatch per stage for all three channels
#define TEV3(OP) for (int ch = 0; ch < 3; ch++) (&out.r)[ch] = apply_op(OP, rgb[0][ch], rgb[1][ch], rgb[2][ch]); break;
                case 0: out.r = rgb[0][0]; out.g = rgb[0][1]; out.b = rgb[0][2]; break;
                case 1: TEV3(1) case 2: TEV3(2) case 3: TEV3(3) case 4: TEV3(4) case 5: TEV3(5) case 8: TEV3(8) case 9: TEV3(9)
                default: out.r = rgb[0][0]; out.g = rgb[0][1]; out.b = rgb[0][2]; break;
#undef TEV3
                }
            }
            if (op_rgb != 7) {
                if (op_a == 6 || op_a == 7) {
                    int d = 4 * ((al[0] - 128) * (al[1] - 128) * 3) / 255; out.a = clamp255(d);
                } else out.a = apply_op(op_a, al[0], al[1], al[2]);
            }
            int sr = t.sr, sa = t.sa;
            out.r = std::min(out.r * sr, 255); out.g = std::min(out.g * sr, 255); out.b = std::min(out.b * sr, 255); out.a = std::min(out.a * sa, 255);
            if (tev_dbg) fprintf(stderr, "  tev%d in (%d %d %d|%d) (%d %d %d|%d) (%d %d %d|%d) op %u/%u -> %d %d %d %d\n", s,
                rgb[0][0], rgb[0][1], rgb[0][2], al[0], rgb[1][0], rgb[1][1], rgb[1][2], al[1], rgb[2][0], rgb[2][1], rgb[2][2], al[2], op_rgb, op_a, out.r, out.g, out.b, out.a);
            }
            prev = out;
            buffer = next_buffer;
            if (s < 4) {
                if ((upd >> (8 + s)) & 1) { next_buffer.r = out.r; next_buffer.g = out.g; next_buffer.b = out.b; }
                if ((upd >> (12 + s)) & 1) next_buffer.a = out.a;
            }
        }
        // fog
        if ((upd & 7) == 5) {
            float z = depthv;
            if ((upd >> 16) & 1) z = 1.0f - z;
            float idx = clampf(z * 128.0f, 0.0f, 127.0f);
            int i = (int)idx; float frac = idx - i;
            uint32_t e = g.fog_lut[i];
            float val = ((e >> 13) & 0x7FF) / 2048.0f;
            float diff = (float)((int32_t)(e << 19) >> 19) / 2048.0f;
            float f = clampf(val + diff * frac, 0.0f, 1.0f);
            uint32_t fc = R[0xE1];
            int fr = fc & 0xFF, fg = (fc >> 8) & 0xFF, fb = (fc >> 16) & 0xFF;
            prev.r = (int)(prev.r * f + fr * (1 - f)); prev.g = (int)(prev.g * f + fg * (1 - f)); prev.b = (int)(prev.b * f + fb * (1 - f));
        }
        return prev;
    }

    // ---- fragment lighting
    float lut(int table, float input, bool abs_in) {
        uint32_t idx; float frac;
        if (abs_in) {
            float v = clampf(input, 0.0f, 1.0f) * 256.0f;
            idx = std::min((uint32_t)v, 255u); frac = v - idx;
        } else {
            float v = clampf(input, -1.0f, 1.0f) * 128.0f;
            int iv = (int)std::floor(v); frac = v - iv;
            idx = (uint32_t)(iv & 0xFF);
        }
        uint32_t e = g.light_lut[table][idx];
        float val = (e & 0xFFF) / 4096.0f;
        float diff = (float)((int32_t)(e << 8) >> 20) / 4096.0f;
        return val + diff * frac;
    }

    // per-light register values decoded once per batch (same arithmetic as decoding them per pixel)
    struct LightK { V3 lpos, sd; uint32_t lcfg; float bias, sc; LightColor s0, s1, dc, am; int id; };
    LightK lk[8]; int nlk = 0; bool lk_ready = false;
    void setup_lights() {
        nlk = (R[0x1C2] & 7) + 1;
        uint32_t perm = R[0x1D9];
        for (int i = 0; i < nlk; i++) {
            int id = (perm >> (i * 4)) & 7;
            uint32_t lb = 0x140 + id * 0x10;
            LightK& k = lk[i];
            k.id = id; k.lcfg = R[lb + 9];
            k.lpos = {f16_to_f32(R[lb + 4] & 0xFFFF), f16_to_f32(R[lb + 4] >> 16), f16_to_f32(R[lb + 5] & 0xFFFF)};
            k.sd = {fix13(R[lb + 6] & 0x1FFF), fix13(R[lb + 6] >> 16), fix13(R[lb + 7] & 0x1FFF)};
            k.bias = f20_to_f32(R[lb + 0xA]); k.sc = f20_to_f32(R[lb + 0xB]);
            k.s0 = light_color(R[lb + 0]); k.s1 = light_color(R[lb + 1]); k.dc = light_color(R[lb + 2]); k.am = light_color(R[lb + 3]);
        }
        uint32_t cfg0 = R[0x1C3], cfg1 = R[0x1C4];
        uint32_t layer = (cfg0 >> 4) & 0xF;
        static const uint8_t avail[9][8] = { // D0 D1 FR RR RG RB SP DA
            {1, 0, 0, 1, 0, 0, 1, 1}, {0, 0, 1, 1, 0, 0, 1, 1}, {1, 1, 0, 1, 0, 0, 0, 1}, {1, 1, 1, 0, 0, 0, 0, 1},
            {1, 1, 0, 1, 1, 1, 1, 1}, {1, 0, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 0, 0, 1, 1}, {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 1, 1, 1, 1}};
        const uint8_t* av = avail[std::min<uint32_t>(layer, 8)];
        lc.d0_on = av[0] && !((cfg1 >> 16) & 1); lc.d1_on = av[1] && !((cfg1 >> 17) & 1); lc.fr_on = av[2] && !((cfg1 >> 19) & 1);
        lc.rr_on = av[3] && !((cfg1 >> 22) & 1); lc.rg_on = av[4] && !((cfg1 >> 21) & 1); lc.rb_on = av[5] && !((cfg1 >> 20) & 1);
        lc.sp_av = av[6];
        uint32_t absr = R[0x1D0], sel = R[0x1D1], scl = R[0x1D2];
        static const float st[8] = {1, 2, 4, 8, 1, 1, 0.25f, 0.5f};
        for (int k = 0; k < 8; k++) {
            lc.scale[k] = st[(scl >> (k * 4)) & 7]; lc.absf[k] = !((absr >> (k * 4 + 1)) & 1);
            lc.sel[k] = (uint8_t)((sel >> (k * 4)) & 7);
        }
        lc.cfg0 = cfg0; lc.cfg1 = cfg1; lc.ga = light_color(R[0x1C0]);
        lc.bump_mode = (cfg0 >> 28) & 3; lc.bump_sel = std::min<int>((cfg0 >> 22) & 3, 2); lc.bump_noz = (cfg0 >> 30) & 1;
        lc.clamp_hl = (cfg0 >> 27) & 1;
        lk_ready = true;
    }
    struct LightCfg { bool d0_on, d1_on, fr_on, rr_on, rg_on, rb_on, sp_av, absf[8], bump_noz, clamp_hl; float scale[8]; uint8_t sel[8];
        uint32_t cfg0, cfg1, bump_mode; int bump_sel; LightColor ga; } lc;
    void light(const Vec4& quat_in, const float* viewv, const RGBA* texc, RGBA& prim, RGBA& sec) {
        if (!lk_ready) setup_lights();
        const uint32_t cfg0 = lc.cfg0, cfg1 = lc.cfg1;
        Vec4 q = quat_in;
        float ql = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        if (ql > 0) { q.x /= ql; q.y /= ql; q.z /= ql; q.w /= ql; }
        V3 n = {0, 0, 1};
        if (lc.bump_mode) {
            const RGBA& b = texc[lc.bump_sel];
            V3 p = {b.r / 127.5f - 1.0f, b.g / 127.5f - 1.0f, b.b / 127.5f - 1.0f};
            if (!lc.bump_noz) p.z = std::sqrt(std::max(0.0f, 1.0f - p.x * p.x - p.y * p.y));
            if (lc.bump_mode == 1) n = p;
        }
        n = norm(quat_rotate(q, n));
        V3 v = {viewv[0], viewv[1], viewv[2]};
        V3 vn = norm(v);
        const bool d0_on = lc.d0_on, d1_on = lc.d1_on, fr_on = lc.fr_on, rr_on = lc.rr_on, rg_on = lc.rg_on, rb_on = lc.rb_on;
        auto scale_of = [&](int k) { return lc.scale[k]; };
        auto abs_of = [&](int k) { return lc.absf[k]; };
        float dr = 0, dg = 0, db = 0, sr = 0, sg = 0, sb = 0;
        float fresnel = 1.0f; bool have_fresnel = false;
        for (int i = 0; i < nlk; i++) {
            const LightK& K = lk[i];
            int id = K.id;
            uint32_t lcfg = K.lcfg;
            V3 lpos = K.lpos;
            bool directional = lcfg & 1;
            V3 lvec = directional ? lpos : lpos + v;
            float dist = std::sqrt(dot(lvec, lvec));
            V3 l = norm(lvec);
            V3 hraw = l + vn;
            V3 h = norm(hraw);
            float nl = dot(n, l);
            auto input = [&](int k) -> float {
                switch (lc.sel[k]) {
                case 0: return dot(n, h);
                case 1: return dot(vn, h);
                case 2: return dot(n, vn);
                case 3: return dot(l, n);
                case 4: return -dot(l, K.sd);
                default: return dot(n, h);
                }
            };
            float atten = 1.0f;
            if (!((cfg1 >> (24 + id)) & 1)) { // distance attenuation
                float bias = K.bias, sc = K.sc;
                atten *= lut(16 + id, clampf(dist * sc + bias, 0, 1), true);
            }
            if (!((cfg1 >> (8 + id)) & 1) && lc.sp_av) atten *= lut(8 + id, input(2), abs_of(2)) * scale_of(2);
            float d0 = d0_on ? lut(0, input(0), abs_of(0)) * scale_of(0) : 1.0f;
            float d1 = d1_on ? lut(1, input(1), abs_of(1)) * scale_of(1) : 1.0f;
            float rr = rr_on ? lut(6, input(6), abs_of(6)) * scale_of(6) : 1.0f;
            float rg = rg_on ? lut(5, input(5), abs_of(5)) * scale_of(5) : rr;
            float rb = rb_on ? lut(4, input(4), abs_of(4)) * scale_of(4) : rr;
            if (fr_on) { fresnel = lut(3, input(3), abs_of(3)) * scale_of(3); have_fresnel = true; }
            float geo0 = 1, geo1 = 1;
            if ((lcfg >> 2) & 3) {
                float hh = dot(hraw, hraw);
                float gf = hh == 0 ? 0 : clampf(nl / hh, 0, 1);
                if ((lcfg >> 2) & 1) geo0 = gf;
                if ((lcfg >> 3) & 1) geo1 = gf;
            }
            float clampf_ = lc.clamp_hl && nl <= 0 ? 0.0f : 1.0f;
            float diff = (lcfg & 2) ? std::fabs(nl) : std::max(nl, 0.0f);
            const LightColor &s0 = K.s0, &s1 = K.s1, &dc = K.dc, &am = K.am;
            dr += (dc.r * diff + am.r) * atten; dg += (dc.g * diff + am.g) * atten; db += (dc.b * diff + am.b) * atten;
            float k0 = d0 * geo0, k1 = d1 * geo1;
            sr += (s0.r * k0 + s1.r * k1 * rr) * atten * clampf_;
            sg += (s0.g * k0 + s1.g * k1 * rg) * atten * clampf_;
            sb += (s0.b * k0 + s1.b * k1 * rb) * atten * clampf_;
        }
        const LightColor& ga = lc.ga;
        prim = {clamp255((int)((dr + ga.r) * 255)), clamp255((int)((dg + ga.g) * 255)), clamp255((int)((db + ga.b) * 255)), 255};
        sec = {clamp255((int)(sr * 255)), clamp255((int)(sg * 255)), clamp255((int)(sb * 255)), 255};
        if (have_fresnel) {
            int fa = clamp255((int)(fresnel * 255));
            if ((cfg0 >> 2) & 1) prim.a = fa;
            if ((cfg0 >> 3) & 1) sec.a = fa;
        }
    }

    // Fragment lighting for a span of pixels: the same float operations in the same order as light(), written as
    // loops over pixels so the compiler can vectorise them (results are identical). Not used with bump mapping.
    // 8 pixels at a time with GCC vector types: every lane does exactly the scalar operation sequence of light().
    typedef float f8 __attribute__((vector_size(32)));
    typedef int32_t i8 __attribute__((vector_size(32)));
    typedef uint32_t u8v __attribute__((vector_size(32)));
    static inline f8 ld(const float* p) { f8 v; std::memcpy(&v, p, 32); return v; }
    static inline f8 bc(float x) { return (f8){x, x, x, x, x, x, x, x}; }
#ifdef K3_AVX2
    static inline f8 sel(i8 m, f8 a, f8 b) { return (f8)_mm256_blendv_ps((__m256)b, (__m256)a, (__m256)m); }   // m ? a : b
    static inline f8 vsqrt(f8 a) { return (f8)_mm256_sqrt_ps((__m256)a); }
#else   // portable lane-by-lane versions (wasm): masks from comparisons are all-ones, so a bit select is a blend
    static inline f8 sel(i8 m, f8 a, f8 b) { return (f8)(((i8)a & m) | ((i8)b & ~m)); }
    static inline f8 vsqrt(f8 a) { for (int i = 0; i < 8; i++) a[i] = std::sqrt(a[i]); return a; }
#endif
    static inline f8 vclamp(f8 v, float lo, float hi) { return sel(v < bc(lo), bc(lo), sel(v > bc(hi), bc(hi), v)); }
#ifdef K3_AVX2
    static inline i8 vtrunc(f8 v) { return (i8)_mm256_cvttps_epi32((__m256)v); }
    static inline f8 vfloat(i8 v) { return (f8)_mm256_cvtepi32_ps((__m256i)v); }
#else
    static inline i8 vtrunc(f8 v) { i8 r; for (int i = 0; i < 8; i++) r[i] = (v[i] != v[i] || v[i] >= 2147483648.0f || v[i] < -2147483648.0f) ? INT32_MIN : (int32_t)v[i]; return r; }
    static inline f8 vfloat(i8 v) { return __builtin_convertvector(v, f8); }
#endif
    f8 lut8(int table, f8 input, bool abs_in) {
        const int* L = (const int*)g.light_lut[table];
        i8 idx; f8 frac;
        if (abs_in) {
            f8 v = vclamp(input, 0.0f, 1.0f) * bc(256.0f);
            i8 iv = vtrunc(v);
#ifdef K3_AVX2
            i8 mn = (i8)_mm256_min_epu32((__m256i)iv, _mm256_set1_epi32(255));
            idx = (i8)_mm256_andnot_si256((__m256i)(v != v), (__m256i)mn);
#else
            i8 mn; for (int i = 0; i < 8; i++) mn[i] = (uint32_t)iv[i] > 255u ? 255 : iv[i];
            idx = mn & ~(i8)(v != v);
#endif   // (uint32_t)NaN is 0 on x86-64
            frac = v - vfloat(idx);
        } else {
            f8 v = vclamp(input, -1.0f, 1.0f) * bc(128.0f);
#ifdef K3_AVX2
            i8 iv = vtrunc((f8)_mm256_floor_ps((__m256)v));
#else
            f8 fl = v; for (int i = 0; i < 8; i++) fl[i] = std::floor(fl[i]);
            i8 iv = vtrunc(fl);
#endif
            frac = v - vfloat(iv);
            idx = iv & 0xFF;
        }
#ifdef K3_AVX2
        i8 e = (i8)_mm256_i32gather_epi32(L, (__m256i)idx, 4);
#else
        i8 e; for (int i = 0; i < 8; i++) e[i] = L[idx[i]];
#endif
        f8 val = vfloat(e & 0xFFF) / bc(4096.0f);
        f8 diff = vfloat((e << 8) >> 20) / bc(4096.0f);
        return val + diff * frac;
    }
    static inline void norm8(f8& x, f8& y, f8& z) {
        f8 l = vsqrt(x * x + y * y + z * z);
        f8 r = bc(1.0f) / l;
        i8 pos = l > bc(0.0f);
        x = sel(pos, x * r, x); y = sel(pos, y * r, y); z = sel(pos, z * r, z);
    }
    // q0..q2: perspective-correct barycentrics; out: prim/sec colour channels (P[1], P[2]). Not used with bump mapping.
    void light_span(const OutVertex& v0, const OutVertex& v1, const OutVertex& v2, const float* q0, const float* q1, const float* q2,
                    int m, int (*prim)[kSpan], int (*sec)[kSpan]) {
        if (!lk_ready) setup_lights();
        const uint32_t cfg0 = lc.cfg0, cfg1 = lc.cfg1;
        const LightColor ga = lc.ga;
        const bool fa_p = lc.fr_on && ((cfg0 >> 2) & 1), fa_s = lc.fr_on && ((cfg0 >> 3) & 1);
        for (int j = 0; j < m; j += 8) {   // span arrays hold kSpan (a multiple of 8) entries: the tail lanes are ignored
            f8 a0 = ld(q0 + j), a1 = ld(q1 + j), a2 = ld(q2 + j);
            auto I = [&](float a, float b, float c) { return bc(a) * a0 + bc(b) * a1 + bc(c) * a2; };
            f8 x = I(v0.quat.x, v1.quat.x, v2.quat.x), y = I(v0.quat.y, v1.quat.y, v2.quat.y);
            f8 z = I(v0.quat.z, v1.quat.z, v2.quat.z), w = I(v0.quat.w, v1.quat.w, v2.quat.w);
            f8 ql = vsqrt(x * x + y * y + z * z + w * w);
            i8 pos = ql > bc(0.0f);
            x = sel(pos, x / ql, x); y = sel(pos, y / ql, y); z = sel(pos, z / ql, z); w = sel(pos, w / ql, w);
            // quat_rotate(q, (0,0,1)) exactly as written there
            const f8 px = bc(0.0f), py = bc(0.0f), pz = bc(1.0f);
            f8 c1x = y * pz - z * py, c1y = z * px - x * pz, c1z = x * py - y * px;
            f8 tx = c1x + px * w, ty = c1y + py * w, tz = c1z + pz * w;
            f8 c2x = y * tz - z * ty, c2y = z * tx - x * tz, c2z = x * ty - y * tx;
            f8 nx = px + c2x * bc(2.0f), ny = py + c2y * bc(2.0f), nz = pz + c2z * bc(2.0f);
            norm8(nx, ny, nz);
            f8 vx = I(v0.view[0], v1.view[0], v2.view[0]), vy = I(v0.view[1], v1.view[1], v2.view[1]), vz = I(v0.view[2], v1.view[2], v2.view[2]);
            f8 wx = vx, wy = vy, wz = vz;
            norm8(wx, wy, wz);
            f8 dr = bc(0), dg = bc(0), db = bc(0), sr = bc(0), sg = bc(0), sb = bc(0), fresnel = bc(1.0f);
            for (int i = 0; i < nlk; i++) {
                const LightK& K = lk[i];
                const int id = K.id; const uint32_t lcfg = K.lcfg;
                f8 lx, ly, lz;
                if (lcfg & 1) { lx = bc(K.lpos.x); ly = bc(K.lpos.y); lz = bc(K.lpos.z); }
                else { lx = bc(K.lpos.x) + vx; ly = bc(K.lpos.y) + vy; lz = bc(K.lpos.z) + vz; }
                f8 dist = vsqrt(lx * lx + ly * ly + lz * lz);
                norm8(lx, ly, lz);
                f8 hx = lx + wx, hy = ly + wy, hz = lz + wz;
                f8 hh = hx * hx + hy * hy + hz * hz;
                norm8(hx, hy, hz);
                f8 nl = nx * lx + ny * ly + nz * lz;
                auto input = [&](int k) -> f8 {
                    switch (lc.sel[k]) {
                    case 1: return wx * hx + wy * hy + wz * hz;
                    case 2: return nx * wx + ny * wy + nz * wz;
                    case 3: return lx * nx + ly * ny + lz * nz;
                    case 4: return -(lx * bc(K.sd.x) + ly * bc(K.sd.y) + lz * bc(K.sd.z));
                    default: return nx * hx + ny * hy + nz * hz;
                    }
                };
                auto scaled = [&](int k, int table) { return lut8(table, input(k), lc.absf[k]) * bc(lc.scale[k]); };
                f8 atten = bc(1.0f);
                if (!((cfg1 >> (24 + id)) & 1)) atten *= lut8(16 + id, vclamp(dist * bc(K.sc) + bc(K.bias), 0, 1), true);
                if (!((cfg1 >> (8 + id)) & 1) && lc.sp_av) atten *= scaled(2, 8 + id);
                f8 d0 = lc.d0_on ? scaled(0, 0) : bc(1.0f);
                f8 d1 = lc.d1_on ? scaled(1, 1) : bc(1.0f);
                f8 rr = lc.rr_on ? scaled(6, 6) : bc(1.0f);
                f8 rg = lc.rg_on ? scaled(5, 5) : rr;
                f8 rb = lc.rb_on ? scaled(4, 4) : rr;
                if (lc.fr_on) fresnel = scaled(3, 3);
                f8 geo0 = bc(1), geo1 = bc(1);
                if ((lcfg >> 2) & 3) {
                    f8 gf = sel(hh == bc(0.0f), bc(0.0f), vclamp(nl / hh, 0, 1));
                    if ((lcfg >> 2) & 1) geo0 = gf;
                    if ((lcfg >> 3) & 1) geo1 = gf;
                }
                f8 clampf_ = lc.clamp_hl ? sel(nl <= bc(0.0f), bc(0.0f), bc(1.0f)) : bc(1.0f);
#ifdef K3_AVX2
                f8 diff = (lcfg & 2) ? (f8)_mm256_andnot_ps(_mm256_set1_ps(-0.0f), (__m256)nl) : sel(nl < bc(0.0f), bc(0.0f), nl);
#else
                f8 diff = (lcfg & 2) ? (f8)((i8)nl & 0x7FFFFFFF) : sel(nl < bc(0.0f), bc(0.0f), nl);
#endif
                const LightColor s0 = K.s0, s1 = K.s1, dc = K.dc, am = K.am;
                dr += (bc(dc.r) * diff + bc(am.r)) * atten; dg += (bc(dc.g) * diff + bc(am.g)) * atten; db += (bc(dc.b) * diff + bc(am.b)) * atten;
                f8 k0 = d0 * geo0, k1 = d1 * geo1;
                sr += (bc(s0.r) * k0 + bc(s1.r) * k1 * rr) * atten * clampf_;
                sg += (bc(s0.g) * k0 + bc(s1.g) * k1 * rg) * atten * clampf_;
                sb += (bc(s0.b) * k0 + bc(s1.b) * k1 * rb) * atten * clampf_;
            }
            auto out = [&](f8 v, int* dst) {
                i8 iv = vtrunc(v * bc(255));
#ifdef K3_AVX2
                iv = (i8)_mm256_min_epi32(_mm256_max_epi32((__m256i)iv, _mm256_setzero_si256()), _mm256_set1_epi32(255));
#else
                for (int i = 0; i < 8; i++) iv[i] = iv[i] < 0 ? 0 : iv[i] > 255 ? 255 : iv[i];
#endif
                std::memcpy(dst, &iv, 32);
            };
            out(dr + bc(ga.r), prim[0] + j); out(dg + bc(ga.g), prim[1] + j); out(db + bc(ga.b), prim[2] + j);
            out(sr, sec[0] + j); out(sg, sec[1] + j); out(sb, sec[2] + j);
            if (fa_p) out(fresnel, prim[3] + j); else std::fill(prim[3] + j, prim[3] + j + 8, 255);
            if (fa_s) out(fresnel, sec[3] + j); else std::fill(sec[3] + j, sec[3] + j + 8, 255);
        }
    }

    // ---- framebuffer access
    RGBA read_color(uint32_t off) {
        uint8_t* p = color + off * (color_fmt == 0 ? 4 : color_fmt == 1 ? 3 : 2);
        switch (color_fmt) {
        case 0: return {p[3], p[2], p[1], p[0]};
        case 1: return {p[2], p[1], p[0], 255};
        case 2: { uint16_t v = p[0] | (p[1] << 8); return {((v >> 11) & 31) * 255 / 31, ((v >> 6) & 31) * 255 / 31, ((v >> 1) & 31) * 255 / 31, (v & 1) ? 255 : 0}; }
        case 3: { uint16_t v = p[0] | (p[1] << 8); return {((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31, 255}; }
        default: { uint16_t v = p[0] | (p[1] << 8); return {(v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17}; }
        }
    }
    void write_color(uint32_t off, RGBA c) {
        uint8_t* p = color + off * (color_fmt == 0 ? 4 : color_fmt == 1 ? 3 : 2);
        switch (color_fmt) {
        case 0: p[0] = (uint8_t)c.a; p[1] = (uint8_t)c.b; p[2] = (uint8_t)c.g; p[3] = (uint8_t)c.r; break;
        case 1: p[0] = (uint8_t)c.b; p[1] = (uint8_t)c.g; p[2] = (uint8_t)c.r; break;
        case 2: { uint16_t v = (uint16_t)(((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | (c.a >= 128)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
        case 3: { uint16_t v = (uint16_t)(((c.r >> 3) << 11) | ((c.g >> 2) << 5) | (c.b >> 3)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
        default: { uint16_t v = (uint16_t)(((c.r >> 4) << 12) | ((c.g >> 4) << 8) | ((c.b >> 4) << 4) | (c.a >> 4)); p[0] = v & 0xFF; p[1] = v >> 8; break; }
        }
    }
};

// ---------------------------------------------------------------- clipping + setup

static OutVertex lerp_vertex(const OutVertex& a, const OutVertex& b, float t) {
    OutVertex r;
    auto L = [t](float x, float y) { return x + (y - x) * t; };
    for (int i = 0; i < 4; i++) { r.pos[i] = L(a.pos[i], b.pos[i]); r.quat[i] = L(a.quat[i], b.quat[i]); r.color[i] = L(a.color[i], b.color[i]); }
    for (int i = 0; i < 2; i++) { r.tc0[i] = L(a.tc0[i], b.tc0[i]); r.tc1[i] = L(a.tc1[i], b.tc1[i]); r.tc2[i] = L(a.tc2[i], b.tc2[i]); }
    r.tc0w = L(a.tc0w, b.tc0w);
    for (int i = 0; i < 3; i++) r.view[i] = L(a.view[i], b.view[i]);
    return r;
}

void Gpu::triangle(const OutVertex& a, const OutVertex& b, const OutVertex& c) {
    tris++;
    if (fs_on) {
        fs.tri_in++;
        for (const OutVertex* v : {&a, &b, &c}) if (std::isnan(v->pos.x) || std::isnan(v->pos.y) || std::isnan(v->pos.z) || std::isnan(v->pos.w)) { fs.nan++; break; }
    }
    // clip against w > 0, -w <= z <= 0 and the x/y guard planes
    std::vector<OutVertex> poly = {a, b, c}, next;
    const float EPS = 1e-5f;
    auto plane = [](int k, const Vec4& p) -> float {
        switch (k) {
        case 0: return p.w - 1e-5f;     // w > 0
        case 1: return -p.z;             // z <= 0
        case 2: return p.z + p.w;        // z >= -w
        case 3: return p.w - p.x;        // guard band: |x| <= w (wide enough for viewport)
        case 4: return p.w + p.x;
        case 5: return p.w - p.y;
        default: return p.w + p.y;
        }
    };
    (void)EPS;
    for (int k = 0; k < 7 && poly.size() >= 3; k++) {
        bool all_in = true;
        for (auto& v : poly) if (plane(k, v.pos) < 0) { all_in = false; break; }
        if (all_in) continue;
        if (fs_on) { bool all_out = true; for (auto& v : poly) if (!(plane(k, v.pos) < 0)) { all_out = false; break; } if (all_out) fs.plane[k]++; }
        next.clear();
        for (size_t i = 0; i < poly.size(); i++) {
            const OutVertex& p = poly[i]; const OutVertex& q = poly[(i + 1) % poly.size()];
            float dp = plane(k, p.pos), dq = plane(k, q.pos);
            if (dp >= 0) next.push_back(p);
            if ((dp >= 0) != (dq >= 0)) next.push_back(lerp_vertex(p, q, dp / (dp - dq)));
        }
        poly.swap(next);
    }
    if (poly.size() < 3) { if (fs_on) fs.clipped++; return; }
    float hw = f24_to_f32(regs[0x41]), hh = f24_to_f32(regs[0x43]);
    int ox = (int)((int32_t)(regs[0x68] << 22) >> 22), oy = (int)((int32_t)((regs[0x68] >> 16) << 22) >> 22);
    for (auto& v : poly) {
        float iw = 1.0f / v.pos.w;
        v.inv_w = iw;
        v.sx = (v.pos.x * iw + 1.0f) * hw + ox;
        v.sy = (v.pos.y * iw + 1.0f) * hh + oy;
        v.sz = v.pos.z * iw;
    }
    for (size_t i = 1; i + 1 < poly.size(); i++) raster_triangle(poly[0], poly[i], poly[i + 1]);
}

void Gpu::raster_triangle(OutVertex v0, OutVertex v1, OutVertex v2) {
    float area = (v1.sx - v0.sx) * (v2.sy - v0.sy) - (v2.sx - v0.sx) * (v1.sy - v0.sy);
    static const bool tri_dbg = getenv("KESTREL_3DS_TRI") != nullptr;
    if (tri_dbg) fprintf(stderr, "tri (%.1f,%.1f) (%.1f,%.1f) (%.1f,%.1f) area %.1f col %.2f %.2f %.2f\n", v0.sx, v0.sy, v1.sx, v1.sy, v2.sx, v2.sy, area, v0.color.x, v0.color.y, v0.color.z);
    if (fs_on) fs.tri++;
    if (area == 0 || std::isnan(area)) { if (fs_on) fs.degen++; return; }
    static const uint32_t hack = getenv("KESTREL_3DS_GX_HACK") ? (uint32_t)strtoul(getenv("KESTREL_3DS_GX_HACK"), nullptr, 0) : 0;
    uint32_t cull = (hack & 8) ? 0 : regs[0x40] & 3;
    if ((cull == 1 && area > 0) || (cull == 2 && area < 0)) { if (fs_on) fs.culled++; return; }
    if (area < 0) { std::swap(v1, v2); area = -area; }

    uint32_t dim = regs[0x11E], fbw = dim & 0x7FF, fbh = ((dim >> 12) & 0x3FF) + 1;
    if (!fbw || !fbh) return;
    int minx = (int)std::floor(std::min({v0.sx, v1.sx, v2.sx})), maxx = (int)std::ceil(std::max({v0.sx, v1.sx, v2.sx}));
    int miny = (int)std::floor(std::min({v0.sy, v1.sy, v2.sy})), maxy = (int)std::ceil(std::max({v0.sy, v1.sy, v2.sy}));
    minx = std::max(minx, 0); miny = std::max(miny, 0);
    maxx = std::min(maxx, (int)fbw - 1); maxy = std::min(maxy, (int)fbh - 1);
    uint32_t sc_mode = regs[0x65] & 3;
    int sx1 = regs[0x66] & 0x3FF, sy1 = (regs[0x66] >> 16) & 0x3FF, sx2 = regs[0x67] & 0x3FF, sy2 = (regs[0x67] >> 16) & 0x3FF;
    if (sc_mode == 3) { minx = std::max(minx, sx1); miny = std::max(miny, sy1); maxx = std::min(maxx, sx2); maxy = std::min(maxy, sy2); }
    if (minx > maxx || miny > maxy) { if (fs_on) fs.offscr++; return; }
    tri_queue.push_back({v0, v1, v2, area, minx, maxx, miny, maxy});
    if (tri_queue.size() >= 8192) flush_tris();
}

namespace {
struct RasterPool {
    std::vector<std::thread> th; std::mutex m; std::condition_variable cv, done_cv;
    uint64_t gen = 0; int pending = 0, n = 1; std::function<void(int, int)> job;
    RasterPool() {
        int hw = (int)std::thread::hardware_concurrency();
        n = std::max(1, std::min(hw > 2 ? hw - 1 : hw, 8));
        if (const char* e = getenv("KESTREL_3DS_THREADS")) n = std::max(1, std::min(atoi(e), 32));
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
        n = 1;   // no threads in the plain web build
#elif defined(__EMSCRIPTEN_PTHREADS__)
        n = std::min(n, 7);   // the page's pthread pool holds at most 6 helpers (it must exist before the first draw)
#endif
        for (int i = 1; i < n; i++) std::thread([this, i] { loop(i); }).detach();
    }
    void loop(int id) {
        uint64_t seen = 0;
        for (;;) {
            std::unique_lock<std::mutex> l(m);
            cv.wait(l, [&] { return gen != seen; });
            seen = gen; auto j = job; l.unlock();
            j(id, n);
            l.lock(); if (--pending == 0) done_cv.notify_one();
        }
    }
    void run(const std::function<void(int, int)>& fn) {
        { std::lock_guard<std::mutex> l(m); job = fn; pending = n - 1; gen++; }
        cv.notify_all();
        fn(0, n);
        std::unique_lock<std::mutex> l(m);
        done_cv.wait(l, [&] { return pending == 0; });
    }
};
RasterPool& pool() { static RasterPool* p = new RasterPool(); return *p; }   // never destroyed: workers are detached
}

int gpu_threads() { return pool().n; }
void gpu_parallel(const std::function<void(int, int)>& fn) { if (pool().n == 1) fn(0, 1); else pool().run(fn); }

void Gpu::flush_tris() {
    if (tri_queue.empty()) return;
    { Raster pre(*this); pre.setup(true); }   // decode/validate cached textures before the workers start
    uint64_t work = 0;
    for (auto& t : tri_queue) work += (uint64_t)(t.maxx - t.minx + 1) * (t.maxy - t.miny + 1);
    static const bool old_path = getenv("KESTREL_3DS_OLDRASTER") || getenv("KESTREL_3DS_TEVPIX") || getenv("KESTREL_3DS_NO_EARLYZ");
    const bool spans = !old_path && !fs_on;
    if (fs_on || work < 4096 || pool().n == 1) { if (spans) raster_batch_spans(0, 1); else raster_batch(0, 1); }
    else if (spans) pool().run([this](int id, int n) { raster_batch_spans(id, n); });
    else pool().run([this](int id, int n) { raster_batch(id, n); });
    tri_queue.clear();
    {   // the colour/depth buffers just written may be sampled as textures later in the frame
        uint32_t dim = regs[0x11E], w = dim & 0x7FF, h = ((dim >> 12) & 0x3FF) + 1;
        uint32_t cf = (regs[0x117] >> 16) & 7, cb = cf == 0 ? 4 : cf == 1 ? 3 : 2, df = regs[0x116] & 3, db = df == 0 ? 2 : df == 2 ? 3 : 4;
        if (regs[0x113] & 0xF) gpu_mem_written(regs[0x11D] << 3, (regs[0x11D] << 3) + w * h * cb);
        if (regs[0x115] & 3) gpu_mem_written(regs[0x11C] << 3, (regs[0x11C] << 3) + w * h * db);
    }
}

// rasterizes the queued triangles' rows y with (y / 4) % n == id
void Gpu::raster_batch(int id, int nb) {
    static const uint32_t hack = getenv("KESTREL_3DS_GX_HACK") ? (uint32_t)strtoul(getenv("KESTREL_3DS_GX_HACK"), nullptr, 0) : 0;
    static const std::vector<std::pair<int,int>> dbg_px = [] {
        std::vector<std::pair<int,int>> v;
        if (const char* e = getenv("KESTREL_3DS_TEVPIX")) { int a, b, n; while (sscanf(e, "%d,%d%n", &a, &b, &n) == 2) { v.push_back({a, b}); e += n; if (*e) e++; else break; } }
        return v; }();
    Raster rs(*this);
    rs.setup();
    if (!rs.color && !rs.depth) return;
    uint32_t sc_mode = regs[0x65] & 3;
    int sx1 = regs[0x66] & 0x3FF, sy1 = (regs[0x66] >> 16) & 0x3FF, sx2 = regs[0x67] & 0x3FF, sy2 = (regs[0x67] >> 16) & 0x3FF;
    float dscale = f24_to_f32(regs[0x4D]), doff = f24_to_f32(regs[0x4E]);
    bool wbuf = !(regs[0x6D] & 1);   // GPUREG_DEPTHMAP_ENABLE: 1 = z/w depth, 0 = w-buffer
    uint32_t alpha_test = regs[0x104], stencil = regs[0x105], stencil_op = regs[0x106], dcm = regs[0x107];
    uint32_t colop = regs[0x100], blend = regs[0x101], logic = regs[0x102] & 0xF, bconst = regs[0x103];
    bool depth_test = (dcm & 1) && !(hack & 4); uint32_t dfunc = (dcm >> 4) & 7;
    bool depth_write = ((dcm >> 12) & 1) && rs.depth_write_en;
    uint32_t cmask = (dcm >> 8) & 0xF;
    auto cmp = [](uint32_t f, uint32_t a, uint32_t b) {
        switch (f) { case 0: return false; case 1: return true; case 2: return a == b; case 3: return a != b; case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b; }
    };
    RGBA texc[4];
    texc[3] = {0, 0, 0, 0};
    uint32_t tcfg = regs[0x80];
    bool tex2_uses_tc1 = (tcfg >> 13) & 1;
    int dbpp = rs.depth_fmt == 0 ? 2 : rs.depth_fmt == 2 ? 3 : 4;
    uint32_t dmax = rs.depth_fmt == 0 ? 0xFFFF : 0xFFFFFF;
    static const bool no_early = getenv("KESTREL_3DS_NO_EARLYZ") != nullptr;
    const bool early_ok = !no_early && !fs_on && dbg_px.empty();
  for (const TriJob& tj : tri_queue) {
    const OutVertex &v0 = tj.v0, &v1 = tj.v1, &v2 = tj.v2;
    float area = tj.area;
    int minx = tj.minx, maxx = tj.maxx, miny = tj.miny, maxy = tj.maxy;
    // fixed point edges (4 sub-pixel bits) with a top-left fill rule
    auto fx = [](float v) { return (int64_t)std::lround(v * 16.0f); };
    int64_t X0 = fx(v0.sx), Y0 = fx(v0.sy), X1 = fx(v1.sx), Y1 = fx(v1.sy), X2 = fx(v2.sx), Y2 = fx(v2.sy);
    auto edge_bias = [](int64_t ax, int64_t ay, int64_t bx, int64_t by) -> int64_t {
        // top-left rule (y up): left edges and top edges are inclusive
        bool top = ay == by && bx < ax, left = by > ay;
        (void)top; return (left || (ay == by && bx > ax)) ? 0 : -1;
    };
    int64_t b0 = edge_bias(X1, Y1, X2, Y2), b1 = edge_bias(X2, Y2, X0, Y0), b2 = edge_bias(X0, Y0, X1, Y1);
    float inv_area = 1.0f / area;

    for (int y = miny; y <= maxy; y++) {
        if (nb > 1 && ((y >> 2) % nb) != id) continue;
        int64_t py = y * 16 + 8;
        // edge functions stepped incrementally along the row (exact integer arithmetic, same values as direct
        // evaluation); the covered span of a triangle row is contiguous, so stop once we leave it
        int64_t px0 = (int64_t)minx * 16 + 8;
        int64_t w0r = (X2 - X1) * (py - Y1) - (Y2 - Y1) * (px0 - X1) + b0;
        int64_t w1r = (X0 - X2) * (py - Y2) - (Y0 - Y2) * (px0 - X2) + b1;
        int64_t w2r = (X1 - X0) * (py - Y0) - (Y1 - Y0) * (px0 - X0) + b2;
        const int64_t d0 = -(Y2 - Y1) * 16, d1 = -(Y0 - Y2) * 16, d2 = -(Y1 - Y0) * 16;
        bool entered = false;
        for (int x = minx; x <= maxx; x++, w0r += d0, w1r += d1, w2r += d2) {
            const int64_t w0 = w0r, w1 = w1r, w2 = w2r;
            if (w0 < 0 || w1 < 0 || w2 < 0) { if (entered) break; continue; }
            entered = true;
            if (sc_mode == 1 && x >= sx1 && x <= sx2 && y >= sy1 && y <= sy2) continue; // exclude inside
            float l0 = (float)w0 / 256.0f * inv_area, l1 = (float)w1 / 256.0f * inv_area, l2 = (float)w2 / 256.0f * inv_area;
            float s = l0 + l1 + l2; if (s <= 0) continue; l0 /= s; l1 /= s; l2 /= s;
            float iw = l0 * v0.inv_w + l1 * v1.inv_w + l2 * v2.inv_w;
            float p0 = l0 * v0.inv_w / iw, p1 = l1 * v1.inv_w / iw, p2 = l2 * v2.inv_w / iw;
            auto I = [&](float a, float b, float c) { return a * p0 + b * p1 + c * p2; };
            float zw = l0 * v0.sz + l1 * v1.sz + l2 * v2.sz;
            float depth = zw * dscale + doff;
            if (wbuf) depth = (I(v0.pos.z, v1.pos.z, v2.pos.z) * dscale + I(v0.pos.w, v1.pos.w, v2.pos.w) * doff);
            depth = clampf(depth, 0.0f, 1.0f);
            uint32_t zval = (uint32_t)(depth * dmax);
            uint32_t row = rs.fb_h - 1 - (uint32_t)y;
            uint32_t off = tiled_offset((uint32_t)x, row, rs.fb_w);

            // stencil + depth. Without an alpha test nothing after this depends on the fragment colour, so the
            // tests run first and rejected fragments skip texturing/lighting/TEV (same result, less work). With an
            // alpha test only a plain depth failure (no stencil) is rejected early.
            uint8_t* dp = rs.depth ? rs.depth + off * dbpp : nullptr;
            uint32_t stored_z = 0; uint8_t sval = 0;
            if (dp) {
                if (dbpp == 2) stored_z = dp[0] | (dp[1] << 8);
                else { stored_z = dp[0] | (dp[1] << 8) | (dp[2] << 16); if (dbpp == 4) sval = dp[3]; }
            }
            bool stencil_on = (stencil & 1) && dp && rs.depth_fmt == 3 && !(hack & 2);
            uint8_t sref = (stencil >> 16) & 0xFF, smask_in = (stencil >> 24) & 0xFF, smask_w = (stencil >> 8) & 0xFF;
            auto stencil_apply = [&](uint32_t op) {
                uint8_t nv = sval;
                switch (op) { case 0: break; case 1: nv = 0; break; case 2: nv = sref; break; case 3: nv = sval == 255 ? 255 : sval + 1; break;
                              case 4: nv = sval == 0 ? 0 : sval - 1; break; case 5: nv = ~sval; break; case 6: nv = sval + 1; break; default: nv = sval - 1; break; }
                sval = (uint8_t)((sval & ~smask_w) | (nv & smask_w));
                dp[3] = sval;
            };
            auto depth_stencil = [&]() -> bool {
                if (stencil_on && !cmp((stencil >> 4) & 7, sref & smask_in, sval & smask_in)) { stencil_apply(stencil_op & 7); if (fs_on) fs.stencil++; return false; }
                if (depth_test && dp && rs.depth_read) {
                    if (!cmp(dfunc, zval, stored_z)) { if (stencil_on) stencil_apply((stencil_op >> 4) & 7); if (fs_on) fs.depth++; return false; }
                } else if (depth_test && dfunc == 0) { if (fs_on) fs.depth++; return false; }
                if (stencil_on) stencil_apply((stencil_op >> 8) & 7);
                if (depth_write && dp) { dp[0] = zval & 0xFF; dp[1] = (zval >> 8) & 0xFF; if (dbpp >= 3) dp[2] = (zval >> 16) & 0xFF; }
                return true;
            };
            bool atest = (alpha_test & 1) && !(hack & 1);
            if (!early_ok) {}
            else if (!atest) { if (!depth_stencil()) continue; }
            else if (!stencil_on && depth_test && dp && rs.depth_read && !cmp(dfunc, zval, stored_z)) { if (fs_on) fs.depth++; continue; }
            // textures
            float u0 = I(v0.tc0[0], v1.tc0[0], v2.tc0[0]), t0 = I(v0.tc0[1], v1.tc0[1], v2.tc0[1]);
            for (int k = 0; k < 3; k++) {
                if (!rs.tex[k].enabled) { texc[k] = {0, 0, 0, 255}; continue; }
                float u, v;
                if (k == 0) {
                    u = u0; v = t0;
                    int type = rs.tex[0].type;
                    if (type == 3) { float w = I(v0.tc0w, v1.tc0w, v2.tc0w); if (w != 0) { u /= w; v /= w; } }
                    if (type == 1 || type == 4) { // cube map: direction (u, v, w)
                        float dx = u, dy = v, dz = I(v0.tc0w, v1.tc0w, v2.tc0w);
                        float ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
                        int face; float sc, tc, ma;
                        if (ax >= ay && ax >= az) { ma = ax; face = dx > 0 ? 0 : 1; sc = dx > 0 ? -dz : dz; tc = dy; }
                        else if (ay >= az) { ma = ay; face = dy > 0 ? 2 : 3; sc = dx; tc = dy > 0 ? -dz : dz; }
                        else { ma = az; face = dz > 0 ? 4 : 5; sc = dz > 0 ? dx : -dx; tc = dy; }
                        TexUnit t = rs.tex[0]; t.data = t.faces[face];
                        texc[0] = sample(t, (sc / ma + 1) * 0.5f, (tc / ma + 1) * 0.5f);
                        continue;
                    }
                } else if (k == 1 || tex2_uses_tc1) { u = I(v0.tc1[0], v1.tc1[0], v2.tc1[0]); v = I(v0.tc1[1], v1.tc1[1], v2.tc1[1]); }
                else { u = I(v0.tc2[0], v1.tc2[0], v2.tc2[0]); v = I(v0.tc2[1], v1.tc2[1], v2.tc2[1]); }
                texc[k] = sample(rs.tex[k], u, v);
            }
            RGBA prim = {(int)(I(v0.color.x, v1.color.x, v2.color.x) * 255 + 0.5f), (int)(I(v0.color.y, v1.color.y, v2.color.y) * 255 + 0.5f),
                         (int)(I(v0.color.z, v1.color.z, v2.color.z) * 255 + 0.5f), (int)(I(v0.color.w, v1.color.w, v2.color.w) * 255 + 0.5f)};
            prim = {clamp255(prim.r), clamp255(prim.g), clamp255(prim.b), clamp255(prim.a)};
            RGBA fprim = {0, 0, 0, 0}, fsec = {0, 0, 0, 0};
            if (rs.lighting) {
                Vec4 q = {I(v0.quat.x, v1.quat.x, v2.quat.x), I(v0.quat.y, v1.quat.y, v2.quat.y), I(v0.quat.z, v1.quat.z, v2.quat.z), I(v0.quat.w, v1.quat.w, v2.quat.w)};
                float vv[3] = {I(v0.view[0], v1.view[0], v2.view[0]), I(v0.view[1], v1.view[1], v2.view[1]), I(v0.view[2], v1.view[2], v2.view[2])};
                rs.light(q, vv, texc, fprim, fsec);
            }
            rs.tev_dbg = false;
            if (!dbg_px.empty() && (fs_on || getenv("KESTREL_3DS_TEVPIX_ALL"))) for (auto& d : dbg_px) if (d.first == x && d.second == y) rs.tev_dbg = true;
            if (rs.tev_dbg) fprintf(stderr, "pixel %d,%d draw %llu tex0 %d %d %d %d tex1 %d %d %d %d tex2 %d %d %d %d prim %d %d %d %d fprim %d %d %d %d fsec %d %d %d %d uv0 %g %g\n", x, y, (unsigned long long)draws, texc[0].r, texc[0].g, texc[0].b, texc[0].a,
                texc[1].r, texc[1].g, texc[1].b, texc[1].a, texc[2].r, texc[2].g, texc[2].b, texc[2].a, prim.r, prim.g, prim.b, prim.a, fprim.r, fprim.g, fprim.b, fprim.a, fsec.r, fsec.g, fsec.b, fsec.a, u0, t0);
            RGBA c = rs.tev(prim, fprim, fsec, texc, depth);
            if (rs.tev_dbg) fprintf(stderr, "  -> %d %d %d %d\n", c.r, c.g, c.b, c.a);
            if (fs_on) fs.px++;
            // alpha test
            if (atest) { if (!cmp((alpha_test >> 4) & 7, (uint32_t)c.a, (alpha_test >> 8) & 0xFF)) { if (fs_on) fs.alpha++; continue; } }
            if (!early_ok || atest) { if (!depth_stencil()) continue; }
            // blend / logic op
            if (!rs.color || !rs.color_write || !cmask) { if (fs_on) fs.nocolor++; continue; }
            if (fs_on) fs.written++;
            RGBA d = rs.read_color(off);
            RGBA out = c;
            if ((colop >> 8) & 1) {
                RGBA k = {(int)(bconst & 0xFF), (int)((bconst >> 8) & 0xFF), (int)((bconst >> 16) & 0xFF), (int)(bconst >> 24)};
                auto factor = [&](uint32_t f, int ch, bool alpha) -> int {
                    auto pick = [&](const RGBA& x) { return alpha ? x.a : (ch == 0 ? x.r : ch == 1 ? x.g : x.b); };
                    switch (f) {
                    case 0: return 0; case 1: return 255;
                    case 2: return pick(c); case 3: return 255 - pick(c);
                    case 4: return pick(d); case 5: return 255 - pick(d);
                    case 6: return c.a; case 7: return 255 - c.a;
                    case 8: return d.a; case 9: return 255 - d.a;
                    case 10: return pick(k); case 11: return 255 - pick(k);
                    case 12: return k.a; case 13: return 255 - k.a;
                    case 14: return alpha ? 255 : std::min(c.a, 255 - d.a);
                    default: return 255;
                    }
                };
                auto eq = [&](uint32_t e, int s, int dd, int sf, int df) -> int {
                    int a = s * sf, b = dd * df;
                    switch (e) {
                    case 0: return clamp255((a + b) / 255);
                    case 1: return clamp255((a - b) / 255);
                    case 2: return clamp255((b - a) / 255);
                    case 3: return std::min(s, dd);
                    default: return std::max(s, dd);
                    }
                };
                uint32_t erg = blend & 7, ea = (blend >> 8) & 7;
                uint32_t srgb = (blend >> 16) & 0xF, drgb = (blend >> 20) & 0xF, sa = (blend >> 24) & 0xF, da = (blend >> 28) & 0xF;
                out.r = eq(erg, c.r, d.r, factor(srgb, 0, false), factor(drgb, 0, false));
                out.g = eq(erg, c.g, d.g, factor(srgb, 1, false), factor(drgb, 1, false));
                out.b = eq(erg, c.b, d.b, factor(srgb, 2, false), factor(drgb, 2, false));
                out.a = eq(ea, c.a, d.a, factor(sa, 3, true), factor(da, 3, true));
            } else {
                auto lop = [&](int s, int dd) -> int {
                    switch (logic) {
                    case 0: return 0; case 1: return s & dd; case 2: return s & ~dd; case 3: return s; case 4: return ~s & dd; case 5: return dd;
                    case 6: return s ^ dd; case 7: return s | dd; case 8: return ~(s | dd); case 9: return ~(s ^ dd); case 10: return ~dd;
                    case 11: return s | ~dd; case 12: return ~s; case 13: return ~s | dd; case 14: return ~(s & dd); default: return 255;
                    }
                };
                out = {lop(c.r, d.r) & 255, lop(c.g, d.g) & 255, lop(c.b, d.b) & 255, lop(c.a, d.a) & 255};
            }
            if (!(cmask & 1)) out.r = d.r;
            if (!(cmask & 2)) out.g = d.g;
            if (!(cmask & 4)) out.b = d.b;
            if (!(cmask & 8)) out.a = d.a;
            rs.write_color(off, out);
        }
    }
  }
}


// ---------------------------------------------------------------- span pipeline
// Same per-pixel arithmetic as raster_batch, organised stage by stage over up to kSpan pixels of one triangle
// (structure of arrays): the register/config decoding happens once per stage per chunk instead of once per pixel,
// and the inner loops are simple enough for the compiler to vectorise. Outputs are byte-identical.
namespace {

struct SpanBuf {
    int n = 0;
    int x[kSpan], y[kSpan];
    int64_t w0[kSpan], w1[kSpan], w2[kSpan];
    float p0[kSpan], p1[kSpan], p2[kSpan], depth[kSpan];
    uint32_t zval[kSpan], off[kSpan];
    uint8_t ok[kSpan];
    int m = 0;                       // survivors after early tests (compacted)
    float q0[kSpan], q1[kSpan], q2[kSpan], qd[kSpan];
    uint32_t qz[kSpan], qoff[kSpan];
    int P[7][4][kSpan];              // TEV sources 0..6: prim, frag prim, frag sec, tex0..2, tex3 (zero)
    int buf[4][kSpan], nbuf[4][kSpan], prev[4][kSpan], out[4][kSpan], konst[4][kSpan], zero[kSpan];
    int op[3][3][kSpan], al[3][kSpan];
    int bidx[kSpan], bs[4][kSpan], bd[4][kSpan], bo[4][kSpan], bsf[kSpan], bdf[kSpan];   // span blend
};
}


// texture lookups for a span of pixels: decoded texture, clamp-to-edge or power-of-two repeat in both directions
// (the common cases) as straight-line loops; anything else goes through sample() per pixel. Same arithmetic.
static const bool g_light_scalar = getenv("KESTREL_3DS_LIGHTSCALAR") != nullptr;
static const bool g_tex_scalar = getenv("KESTREL_3DS_TEXSCALAR") != nullptr;
// per-axis wrap, as wrap_coord: 0 clamp, 1 border (clamped index + border flag), 2 repeat, 3 mirrored repeat,
// 4 repeat on a power-of-two size
template <int M> static inline int wrap_ax(int v, int size, bool& border) {
    if (M == 0) return v < 0 ? 0 : v >= size ? size - 1 : v;
    if (M == 1) { border |= (v < 0) | (v >= size); return v < 0 ? 0 : v >= size ? size - 1 : v; }
    if (M == 3) { int p = ((v % (2 * size)) + 2 * size) % (2 * size); return p < size ? p : 2 * size - 1 - p; }
    if (M == 4) return v & (size - 1);
    return ((v % size) + size) % size;
}
#ifdef K3_AVX2
// AVX2 version of the wrap for modes 0 (clamp), 1 (border) and 4 (power-of-two repeat); same integer results
template <int M> static inline __m256i wrap_ax8(__m256i v, int size, __m256i& border) {
    const __m256i zero = _mm256_setzero_si256(), last = _mm256_set1_epi32(size - 1);
    if (M == 4) return _mm256_and_si256(v, last);
    if (M == 1) border = _mm256_or_si256(border, _mm256_or_si256(_mm256_cmpgt_epi32(zero, v), _mm256_cmpgt_epi32(v, last)));
    return _mm256_min_epi32(_mm256_max_epi32(v, zero), last);
}
static inline __m256i ffloor8(__m256 f) {
    __m256i i = _mm256_cvttps_epi32(f);
    __m256 fi = _mm256_cvtepi32_ps(i);
    return _mm256_add_epi32(i, _mm256_castps_si256(_mm256_cmp_ps(fi, f, _CMP_GT_OQ)));   // -1 where (float)i > f
}
template <int MS, int MT, bool LIN>
static int sample_span_k8(const uint32_t* tex, int w, int h, uint32_t bc, const float* U, const float* V, int m, int (*T)[kSpan]) {
    const __m256 wf = _mm256_set1_ps((float)w), hf = _mm256_set1_ps((float)h), half = _mm256_set1_ps(0.5f), k256 = _mm256_set1_ps(256.0f);
    const __m256i wi = _mm256_set1_epi32(w), bcv = _mm256_set1_epi32((int)bc), ff = _mm256_set1_epi32(0xFF), i256 = _mm256_set1_epi32(256);
    const __m256i one = _mm256_set1_epi32(1);
    const int* t32 = (const int*)tex;
    int j = 0;
    for (; j + 8 <= m; j += 8) {
        __m256 u = _mm256_mul_ps(_mm256_loadu_ps(U + j), wf), v = _mm256_mul_ps(_mm256_loadu_ps(V + j), hf);
        if (!LIN) {
            __m256i bd = _mm256_setzero_si256();
            __m256i x = wrap_ax8<MS>(ffloor8(u), w, bd), y = wrap_ax8<MT>(ffloor8(v), h, bd);
            __m256i c = _mm256_i32gather_epi32(t32, _mm256_add_epi32(_mm256_mullo_epi32(y, wi), x), 4);
            if (MS == 1 || MT == 1) c = _mm256_blendv_epi8(c, bcv, bd);
            for (int ch = 0; ch < 4; ch++) _mm256_storeu_si256((__m256i*)(T[ch] + j), _mm256_and_si256(_mm256_srli_epi32(c, ch * 8), ff));
            continue;
        }
        __m256 fs = _mm256_sub_ps(u, half), ft = _mm256_sub_ps(v, half);
        __m256i x0 = ffloor8(fs), y0 = ffloor8(ft);
        __m256i fx = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_sub_ps(fs, _mm256_cvtepi32_ps(x0)), k256));
        __m256i fy = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_sub_ps(ft, _mm256_cvtepi32_ps(y0)), k256));
        __m256i bxa = _mm256_setzero_si256(), bxb = bxa, bya = bxa, byb = bxa;
        __m256i xa = wrap_ax8<MS>(x0, w, bxa), xb = wrap_ax8<MS>(_mm256_add_epi32(x0, one), w, bxb);
        __m256i ya = wrap_ax8<MT>(y0, h, bya), yb = wrap_ax8<MT>(_mm256_add_epi32(y0, one), h, byb);
        ya = _mm256_mullo_epi32(ya, wi); yb = _mm256_mullo_epi32(yb, wi);
        __m256i c0 = _mm256_i32gather_epi32(t32, _mm256_add_epi32(ya, xa), 4), c1 = _mm256_i32gather_epi32(t32, _mm256_add_epi32(ya, xb), 4);
        __m256i c2 = _mm256_i32gather_epi32(t32, _mm256_add_epi32(yb, xa), 4), c3 = _mm256_i32gather_epi32(t32, _mm256_add_epi32(yb, xb), 4);
        if (MS == 1 || MT == 1) {
            c0 = _mm256_blendv_epi8(c0, bcv, _mm256_or_si256(bxa, bya)); c1 = _mm256_blendv_epi8(c1, bcv, _mm256_or_si256(bxb, bya));
            c2 = _mm256_blendv_epi8(c2, bcv, _mm256_or_si256(bxa, byb)); c3 = _mm256_blendv_epi8(c3, bcv, _mm256_or_si256(bxb, byb));
        }
        __m256i ifx = _mm256_sub_epi32(i256, fx), ify = _mm256_sub_epi32(i256, fy);
        for (int ch = 0; ch < 4; ch++) {
            const int sh = ch * 8;
            __m256i a = _mm256_and_si256(_mm256_srli_epi32(c0, sh), ff), b = _mm256_and_si256(_mm256_srli_epi32(c1, sh), ff);
            __m256i c = _mm256_and_si256(_mm256_srli_epi32(c2, sh), ff), d = _mm256_and_si256(_mm256_srli_epi32(c3, sh), ff);
            __m256i top = _mm256_add_epi32(_mm256_mullo_epi32(a, ifx), _mm256_mullo_epi32(b, fx));
            __m256i bot = _mm256_add_epi32(_mm256_mullo_epi32(c, ifx), _mm256_mullo_epi32(d, fx));
            __m256i r = _mm256_srai_epi32(_mm256_add_epi32(_mm256_mullo_epi32(top, ify), _mm256_mullo_epi32(bot, fy)), 16);
            _mm256_storeu_si256((__m256i*)(T[ch] + j), r);
        }
    }
    return j;
}
#else
template <int MS, int MT, bool LIN>
static int sample_span_k8(const uint32_t*, int, int, uint32_t, const float*, const float*, int, int (*)[kSpan]) { return 0; }
#endif
template <int MS, int MT, bool LIN>
static void sample_span_k(const uint32_t* tex, int w, int h, uint32_t bc, const float* U, const float* V, int m, int (*T)[kSpan]) {
    int j0 = 0;
    if ((MS == 0 || MS == 1 || MS == 4) && (MT == 0 || MT == 1 || MT == 4) && !g_tex_scalar)
        j0 = sample_span_k8<(MS == 0 || MS == 1 || MS == 4) ? MS : 0, (MT == 0 || MT == 1 || MT == 4) ? MT : 0, LIN>(tex, w, h, bc, U, V, m, T);
    for (int j = j0; j < m; j++) {
        if (!LIN) {
            bool border = false;
            int x = wrap_ax<MS>(ffloor(U[j] * w), w, border), y = wrap_ax<MT>(ffloor(V[j] * h), h, border);
            uint32_t c = tex[(size_t)y * w + x];
            if (MS == 1 || MT == 1) c = border ? bc : c;
            T[0][j] = c & 0xFF; T[1][j] = (c >> 8) & 0xFF; T[2][j] = (c >> 16) & 0xFF; T[3][j] = c >> 24;
            continue;
        }
        float fs = U[j] * w - 0.5f, ft = V[j] * h - 0.5f;
        int x0 = ffloor(fs), y0 = ffloor(ft);
        int fx = (int)((fs - x0) * 256), fy = (int)((ft - y0) * 256);
        bool bxa = false, bxb = false, bya = false, byb = false;
        int xa = wrap_ax<MS>(x0, w, bxa), xb = wrap_ax<MS>(x0 + 1, w, bxb), ya = wrap_ax<MT>(y0, h, bya), yb = wrap_ax<MT>(y0 + 1, h, byb);
        uint32_t c0 = tex[(size_t)ya * w + xa], c1 = tex[(size_t)ya * w + xb], c2 = tex[(size_t)yb * w + xa], c3 = tex[(size_t)yb * w + xb];
        if (MS == 1 || MT == 1) {
            c0 = (bxa | bya) ? bc : c0; c1 = (bxb | bya) ? bc : c1; c2 = (bxa | byb) ? bc : c2; c3 = (bxb | byb) ? bc : c3;
        }
        for (int ch = 0; ch < 4; ch++) {
            int sh = ch * 8;
            int a = (c0 >> sh) & 0xFF, b = (c1 >> sh) & 0xFF, c = (c2 >> sh) & 0xFF, d = (c3 >> sh) & 0xFF;
            int top = a * (256 - fx) + b * fx, bot = c * (256 - fx) + d * fx;
            T[ch][j] = (top * (256 - fy) + bot * fy) >> 16;
        }
    }
}
typedef void (*SampleK)(const uint32_t*, int, int, uint32_t, const float*, const float*, int, int (*)[kSpan]);
template <int MS, int MT> static SampleK pick_lin(bool lin) { return lin ? sample_span_k<MS, MT, true> : sample_span_k<MS, MT, false>; }
template <int MS> static SampleK pick_t(int mt, bool lin) {
    switch (mt) { case 0: return pick_lin<MS, 0>(lin); case 1: return pick_lin<MS, 1>(lin); case 3: return pick_lin<MS, 3>(lin);
    case 4: return pick_lin<MS, 4>(lin); default: return pick_lin<MS, 2>(lin); }
}
static void sample_span(const TexUnit& t, const float* U, const float* V, int m, int (*T)[kSpan]) {
    if (!t.dec || !t.data || t.w <= 0 || t.h <= 0) {
        for (int j = 0; j < m; j++) { RGBA c = sample(t, U[j], V[j]); T[0][j] = c.r; T[1][j] = c.g; T[2][j] = c.b; T[3][j] = c.a; }
        return;
    }
    const int w = t.w, h = t.h;
    const bool pw = !(w & (w - 1)), ph = !(h & (h - 1));
    auto mk = [](int mode, bool pow2) { return mode == 0 ? 0 : mode == 1 ? 1 : mode == 3 ? 3 : pow2 ? 4 : 2; };
    const int ms = mk(t.ws, pw), mt = mk(t.wt, ph);
    const uint32_t bc = (uint32_t)t.border.r | ((uint32_t)t.border.g << 8) | ((uint32_t)t.border.b << 16) | ((uint32_t)t.border.a << 24);
    SampleK k;
    switch (ms) { case 0: k = pick_t<0>(mt, t.linear); break; case 1: k = pick_t<1>(mt, t.linear); break;
    case 3: k = pick_t<3>(mt, t.linear); break; case 4: k = pick_t<4>(mt, t.linear); break; default: k = pick_t<2>(mt, t.linear); break; }
    k(t.dec, w, h, bc, U, V, m, T);
}

void Gpu::raster_batch_spans(int id, int nb) {
    static const uint32_t hack = getenv("KESTREL_3DS_GX_HACK") ? (uint32_t)strtoul(getenv("KESTREL_3DS_GX_HACK"), nullptr, 0) : 0;
    static thread_local SpanBuf* bufp = nullptr;
    if (!bufp) bufp = new SpanBuf();   // per worker thread, never freed (threads are detached and live forever)
    SpanBuf& B = *bufp;
    Raster rs(*this);
    rs.setup();
    if (!rs.color && !rs.depth) return;
    uint32_t sc_mode = regs[0x65] & 3;
    int sx1 = regs[0x66] & 0x3FF, sy1 = (regs[0x66] >> 16) & 0x3FF, sx2 = regs[0x67] & 0x3FF, sy2 = (regs[0x67] >> 16) & 0x3FF;
    float dscale = f24_to_f32(regs[0x4D]), doff = f24_to_f32(regs[0x4E]);
    bool wbuf = !(regs[0x6D] & 1);
    uint32_t alpha_test = regs[0x104], stencil = regs[0x105], stencil_op = regs[0x106], dcm = regs[0x107];
    uint32_t colop = regs[0x100], blend = regs[0x101], logic = regs[0x102] & 0xF, bconst = regs[0x103];
    bool depth_test = (dcm & 1) && !(hack & 4); uint32_t dfunc = (dcm >> 4) & 7;
    bool depth_write = ((dcm >> 12) & 1) && rs.depth_write_en;
    uint32_t cmask = (dcm >> 8) & 0xF;
    auto cmp = [](uint32_t f, uint32_t a, uint32_t b) {
        switch (f) { case 0: return false; case 1: return true; case 2: return a == b; case 3: return a != b; case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b; }
    };
    uint32_t tcfg = regs[0x80];
    bool tex2_uses_tc1 = (tcfg >> 13) & 1;
    int dbpp = rs.depth_fmt == 0 ? 2 : rs.depth_fmt == 2 ? 3 : 4;
    uint32_t dmax = rs.depth_fmt == 0 ? 0xFFFF : 0xFFFFFF;
    const bool atest = (alpha_test & 1) && !(hack & 1);
    const bool stencil_cfg = (stencil & 1) && rs.depth_fmt == 3 && !(hack & 2);
    const uint8_t sref = (stencil >> 16) & 0xFF, smask_in = (stencil >> 24) & 0xFF, smask_w = (stencil >> 8) & 0xFF;
    const bool write_colour = rs.color && rs.color_write && cmask;
    std::fill(B.zero, B.zero + kSpan, 0);

    // depth/stencil for one pixel (same as raster_batch's depth_stencil)
    auto depth_stencil = [&](uint32_t off, uint32_t zval) -> bool {
        uint8_t* dp = rs.depth ? rs.depth + off * dbpp : nullptr;
        uint32_t stored_z = 0; uint8_t sval = 0;
        if (dp) {
            if (dbpp == 2) stored_z = dp[0] | (dp[1] << 8);
            else { stored_z = dp[0] | (dp[1] << 8) | (dp[2] << 16); if (dbpp == 4) sval = dp[3]; }
        }
        bool stencil_on = stencil_cfg && dp;
        auto stencil_apply = [&](uint32_t op) {
            uint8_t nv = sval;
            switch (op) { case 0: break; case 1: nv = 0; break; case 2: nv = sref; break; case 3: nv = sval == 255 ? 255 : sval + 1; break;
                          case 4: nv = sval == 0 ? 0 : sval - 1; break; case 5: nv = ~sval; break; case 6: nv = sval + 1; break; default: nv = sval - 1; break; }
            sval = (uint8_t)((sval & ~smask_w) | (nv & smask_w));
            dp[3] = sval;
        };
        if (stencil_on && !cmp((stencil >> 4) & 7, sref & smask_in, sval & smask_in)) { stencil_apply(stencil_op & 7); return false; }
        if (depth_test && dp && rs.depth_read) {
            if (!cmp(dfunc, zval, stored_z)) { if (stencil_on) stencil_apply((stencil_op >> 4) & 7); return false; }
        } else if (depth_test && dfunc == 0) return false;
        if (stencil_on) stencil_apply((stencil_op >> 8) & 7);
        if (depth_write && dp) { dp[0] = zval & 0xFF; dp[1] = (zval >> 8) & 0xFF; if (dbpp >= 3) dp[2] = (zval >> 16) & 0xFF; }
        return true;
    };
    // plain depth failure check (no side effects) for the alpha-tested early reject
    auto depth_fails = [&](uint32_t off, uint32_t zval) -> bool {
        if (stencil_cfg && rs.depth) return false;
        if (!(depth_test && rs.depth && rs.depth_read)) return false;
        const uint8_t* dp = rs.depth + off * dbpp;
        uint32_t stored_z = dbpp == 2 ? (uint32_t)(dp[0] | (dp[1] << 8)) : (uint32_t)(dp[0] | (dp[1] << 8) | (dp[2] << 16));
        return !cmp(dfunc, zval, stored_z);
    };
    // the two blend setups nearly every draw uses, done directly (same arithmetic as the general path below)
    const int bl_fast = ((colop >> 8) & 1) && cmask == 0xF && rs.color_fmt == 0 ? (blend == 0x01010000 ? 1 : blend == 0x76760000 ? 2 : 0) : 0;
    const bool bl_span = ((colop >> 8) & 1) && rs.color_fmt == 0 && rs.color && bl_fast != 1;
    auto blend_write = [&](uint32_t off, RGBA c) {
        if (bl_fast == 1) { rs.write_color(off, c); return; }
        if (bl_fast == 2) {
            uint8_t* p = rs.color + off * 4;
            int sa = c.a, ia = 255 - c.a;
            int r = clamp255((c.r * sa + p[3] * ia) / 255), g = clamp255((c.g * sa + p[2] * ia) / 255);
            int b = clamp255((c.b * sa + p[1] * ia) / 255), al = clamp255((c.a * sa + p[0] * ia) / 255);
            p[0] = (uint8_t)al; p[1] = (uint8_t)b; p[2] = (uint8_t)g; p[3] = (uint8_t)r;
            return;
        }
        RGBA d = rs.read_color(off);
        RGBA out = c;
        if ((colop >> 8) & 1) {
            RGBA k = {(int)(bconst & 0xFF), (int)((bconst >> 8) & 0xFF), (int)((bconst >> 16) & 0xFF), (int)(bconst >> 24)};
            auto factor = [&](uint32_t f, int ch, bool alpha) -> int {
                auto pick = [&](const RGBA& x) { return alpha ? x.a : (ch == 0 ? x.r : ch == 1 ? x.g : x.b); };
                switch (f) {
                case 0: return 0; case 1: return 255;
                case 2: return pick(c); case 3: return 255 - pick(c);
                case 4: return pick(d); case 5: return 255 - pick(d);
                case 6: return c.a; case 7: return 255 - c.a;
                case 8: return d.a; case 9: return 255 - d.a;
                case 10: return pick(k); case 11: return 255 - pick(k);
                case 12: return k.a; case 13: return 255 - k.a;
                case 14: return alpha ? 255 : std::min(c.a, 255 - d.a);
                default: return 255;
                }
            };
            auto eq = [&](uint32_t e, int s, int dd, int sf, int df) -> int {
                int a = s * sf, b = dd * df;
                switch (e) {
                case 0: return clamp255((a + b) / 255);
                case 1: return clamp255((a - b) / 255);
                case 2: return clamp255((b - a) / 255);
                case 3: return std::min(s, dd);
                default: return std::max(s, dd);
                }
            };
            uint32_t erg = blend & 7, ea = (blend >> 8) & 7;
            uint32_t srgb = (blend >> 16) & 0xF, drgb = (blend >> 20) & 0xF, sa = (blend >> 24) & 0xF, da = (blend >> 28) & 0xF;
            out.r = eq(erg, c.r, d.r, factor(srgb, 0, false), factor(drgb, 0, false));
            out.g = eq(erg, c.g, d.g, factor(srgb, 1, false), factor(drgb, 1, false));
            out.b = eq(erg, c.b, d.b, factor(srgb, 2, false), factor(drgb, 2, false));
            out.a = eq(ea, c.a, d.a, factor(sa, 3, true), factor(da, 3, true));
        } else {
            auto lop = [&](int s, int dd) -> int {
                switch (logic) {
                case 0: return 0; case 1: return s & dd; case 2: return s & ~dd; case 3: return s; case 4: return ~s & dd; case 5: return dd;
                case 6: return s ^ dd; case 7: return s | dd; case 8: return ~(s | dd); case 9: return ~(s ^ dd); case 10: return ~dd;
                case 11: return s | ~dd; case 12: return ~s; case 13: return ~s | dd; case 14: return ~(s & dd); default: return 255;
                }
            };
            out = {lop(c.r, d.r) & 255, lop(c.g, d.g) & 255, lop(c.b, d.b) & 255, lop(c.a, d.a) & 255};
        }
        if (!(cmask & 1)) out.r = d.r;
        if (!(cmask & 2)) out.g = d.g;
        if (!(cmask & 4)) out.b = d.b;
        if (!(cmask & 8)) out.a = d.a;
        rs.write_color(off, out);
    };

    const TriJob* tjp = nullptr; float inv_area = 0;
    auto process = [&]() {
        const TriJob& tj = *tjp;
        const OutVertex &v0 = tj.v0, &v1 = tj.v1, &v2 = tj.v2;
        const int n = B.n;
        // barycentrics, perspective weights, depth (vectorisable; invalid pixels are filtered below)
        for (int i = 0; i < n; i++) {
            float l0 = (float)B.w0[i] / 256.0f * inv_area, l1 = (float)B.w1[i] / 256.0f * inv_area, l2 = (float)B.w2[i] / 256.0f * inv_area;
            float s = l0 + l1 + l2;
            B.ok[i] = s > 0;
            l0 /= s; l1 /= s; l2 /= s;
            float iw = l0 * v0.inv_w + l1 * v1.inv_w + l2 * v2.inv_w;
            float p0 = l0 * v0.inv_w / iw, p1 = l1 * v1.inv_w / iw, p2 = l2 * v2.inv_w / iw;
            B.p0[i] = p0; B.p1[i] = p1; B.p2[i] = p2;
            float zw = l0 * v0.sz + l1 * v1.sz + l2 * v2.sz;
            float depth = zw * dscale + doff;
            if (wbuf) depth = ((v0.pos.z * p0 + v1.pos.z * p1 + v2.pos.z * p2) * dscale + (v0.pos.w * p0 + v1.pos.w * p1 + v2.pos.w * p2) * doff);
            B.depth[i] = clampf(depth, 0.0f, 1.0f);
        }
        // early tests + compaction
        int m = 0;
        for (int i = 0; i < n; i++) {
            if (!B.ok[i]) continue;
            uint32_t zval = (uint32_t)(B.depth[i] * dmax);
            uint32_t off = tiled_offset((uint32_t)B.x[i], rs.fb_h - 1 - (uint32_t)B.y[i], rs.fb_w);
            if (!atest) { if (!depth_stencil(off, zval)) continue; }
            else if (depth_fails(off, zval)) continue;
            B.q0[m] = B.p0[i]; B.q1[m] = B.p1[i]; B.q2[m] = B.p2[i]; B.qd[m] = B.depth[i]; B.qz[m] = zval; B.qoff[m] = off; m++;
        }
        if (!m) return;
        const float *q0 = B.q0, *q1 = B.q1, *q2 = B.q2;
        auto interp = [&](float a, float b, float c, float* dst) { for (int j = 0; j < m; j++) dst[j] = a * q0[j] + b * q1[j] + c * q2[j]; };
        // textures
        static thread_local float U[kSpan], V[kSpan], W[kSpan];
        for (int k = 0; k < 3; k++) {
            int (*T)[kSpan] = B.P[3 + k];
            if (!rs.tex[k].enabled) { for (int j = 0; j < m; j++) { T[0][j] = 0; T[1][j] = 0; T[2][j] = 0; T[3][j] = 255; } continue; }
            const TexUnit& tu = rs.tex[k];
            if (k == 0) {
                interp(v0.tc0[0], v1.tc0[0], v2.tc0[0], U); interp(v0.tc0[1], v1.tc0[1], v2.tc0[1], V);
                int type = tu.type;
                if (type == 3 || type == 1 || type == 4) interp(v0.tc0w, v1.tc0w, v2.tc0w, W);
                if (type == 1 || type == 4) {
                    for (int j = 0; j < m; j++) {
                        float dx = U[j], dy = V[j], dz = W[j];
                        float ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
                        int face; float sc, tc, ma;
                        if (ax >= ay && ax >= az) { ma = ax; face = dx > 0 ? 0 : 1; sc = dx > 0 ? -dz : dz; tc = dy; }
                        else if (ay >= az) { ma = ay; face = dy > 0 ? 2 : 3; sc = dx; tc = dy > 0 ? -dz : dz; }
                        else { ma = az; face = dz > 0 ? 4 : 5; sc = dz > 0 ? dx : -dx; tc = dy; }
                        TexUnit t = tu; t.data = t.faces[face];
                        RGBA c = sample(t, (sc / ma + 1) * 0.5f, (tc / ma + 1) * 0.5f);
                        T[0][j] = c.r; T[1][j] = c.g; T[2][j] = c.b; T[3][j] = c.a;
                    }
                    continue;
                }
                if (type == 3) for (int j = 0; j < m; j++) { float w = W[j]; if (w != 0) { U[j] /= w; V[j] /= w; } }
            } else if (k == 1 || tex2_uses_tc1) { interp(v0.tc1[0], v1.tc1[0], v2.tc1[0], U); interp(v0.tc1[1], v1.tc1[1], v2.tc1[1], V); }
            else { interp(v0.tc2[0], v1.tc2[0], v2.tc2[0], U); interp(v0.tc2[1], v1.tc2[1], v2.tc2[1], V); }
            sample_span(tu, U, V, m, T);
        }
        // primary colour
        {
            const float* cv0 = &v0.color.x; const float* cv1 = &v1.color.x; const float* cv2 = &v2.color.x;
            for (int ch = 0; ch < 4; ch++) {
                int* d = B.P[0][ch]; float a = cv0[ch], b = cv1[ch], c = cv2[ch];
                for (int j = 0; j < m; j++) d[j] = clamp255((int)((a * q0[j] + b * q1[j] + c * q2[j]) * 255 + 0.5f));
            }
        }
        // fragment lighting
        if (rs.lighting && !g_light_scalar && !(regs[0x1C3] >> 28 & 3)) {
            rs.light_span(v0, v1, v2, q0, q1, q2, m, B.P[1], B.P[2]);
        } else if (rs.lighting) {
            for (int j = 0; j < m; j++) {
                float a0 = q0[j], a1 = q1[j], a2 = q2[j];
                auto I = [&](float a, float b, float c) { return a * a0 + b * a1 + c * a2; };
                Vec4 q = {I(v0.quat.x, v1.quat.x, v2.quat.x), I(v0.quat.y, v1.quat.y, v2.quat.y), I(v0.quat.z, v1.quat.z, v2.quat.z), I(v0.quat.w, v1.quat.w, v2.quat.w)};
                float vv[3] = {I(v0.view[0], v1.view[0], v2.view[0]), I(v0.view[1], v1.view[1], v2.view[1]), I(v0.view[2], v1.view[2], v2.view[2])};
                RGBA texc[4];
                for (int k = 0; k < 3; k++) texc[k] = {B.P[3 + k][0][j], B.P[3 + k][1][j], B.P[3 + k][2][j], B.P[3 + k][3][j]};
                texc[3] = {0, 0, 0, 0};
                RGBA fp, fsx; rs.light(q, vv, texc, fp, fsx);
                B.P[1][0][j] = fp.r; B.P[1][1][j] = fp.g; B.P[1][2][j] = fp.b; B.P[1][3][j] = fp.a;
                B.P[2][0][j] = fsx.r; B.P[2][1][j] = fsx.g; B.P[2][2][j] = fsx.b; B.P[2][3][j] = fsx.a;
            }
        } else for (int ch = 0; ch < 4; ch++) { std::fill(B.P[1][ch], B.P[1][ch] + m, 0); std::fill(B.P[2][ch], B.P[2][ch] + m, 0); }
        for (int ch = 0; ch < 4; ch++) std::fill(B.P[6][ch], B.P[6][ch] + m, 0);
        // texture combiners, stage by stage
        const int b0v[4] = {rs.buf0.r, rs.buf0.g, rs.buf0.b, rs.buf0.a};
        for (int ch = 0; ch < 4; ch++) { std::fill(B.buf[ch], B.buf[ch] + m, b0v[ch]); std::fill(B.nbuf[ch], B.nbuf[ch] + m, b0v[ch]); std::fill(B.prev[ch], B.prev[ch] + m, 0); }
        for (int s = 0; s < 6; s++) {
            const auto& t = rs.st[s];
            if (!t.passthru) {
                const int kv[4] = {t.konst.r, t.konst.g, t.konst.b, t.konst.a};
                auto plane = [&](int src, int ch) -> const int* {
                    if (src <= 6) return B.P[src][ch];
                    if (src == 0xD) return B.buf[ch];
                    if (src == 0xE) { std::fill(B.konst[ch], B.konst[ch] + m, kv[ch]); return B.konst[ch]; }
                    if (src == 0xF) return B.prev[ch];
                    return B.zero;
                };
                for (int k = 0; k < t.nrgb; k++) for (int ch = 0; ch < 3; ch++) {
                    const int* sp = plane(t.src[k], t.cch[k][ch]); const int x = t.cinv[k]; int* d = B.op[k][ch];
                    for (int j = 0; j < m; j++) d[j] = sp[j] ^ x;
                }
                for (int k = 0; k < t.na; k++) {
                    const int* sp = plane(t.srca[k], t.ach[k]); const int x = t.ainv[k]; int* d = B.al[k];
                    for (int j = 0; j < m; j++) d[j] = sp[j] ^ x;
                }
                auto run_op = [&](uint32_t op, const int* a, const int* b, const int* c, int* d) {
                    switch (op) {
                    case 0: for (int j = 0; j < m; j++) d[j] = a[j]; break;
                    case 1: for (int j = 0; j < m; j++) d[j] = a[j] * b[j] / 255; break;
                    case 2: for (int j = 0; j < m; j++) d[j] = std::min(a[j] + b[j], 255); break;
                    case 3: for (int j = 0; j < m; j++) d[j] = clamp255(a[j] + b[j] - 128); break;
                    case 4: for (int j = 0; j < m; j++) d[j] = (a[j] * c[j] + b[j] * (255 - c[j])) / 255; break;
                    case 5: for (int j = 0; j < m; j++) d[j] = std::max(a[j] - b[j], 0); break;
                    case 8: for (int j = 0; j < m; j++) d[j] = std::min(a[j] * b[j] / 255 + c[j], 255); break;
                    case 9: for (int j = 0; j < m; j++) d[j] = std::min(a[j] + b[j], 255) * c[j] / 255; break;
                    default: for (int j = 0; j < m; j++) d[j] = a[j]; break;
                    }
                };
                uint32_t op_rgb = t.op_rgb, op_a = t.op_a;
                if (op_rgb == 6 || op_rgb == 7) {
                    for (int j = 0; j < m; j++) {
                        int d = 4 * ((B.op[0][0][j] - 128) * (B.op[1][0][j] - 128) + (B.op[0][1][j] - 128) * (B.op[1][1][j] - 128) + (B.op[0][2][j] - 128) * (B.op[1][2][j] - 128)) / 255;
                        d = clamp255(d);
                        B.out[0][j] = B.out[1][j] = B.out[2][j] = d;
                        if (op_rgb == 7) B.out[3][j] = d;
                    }
                } else for (int ch = 0; ch < 3; ch++) run_op(op_rgb, B.op[0][ch], B.op[1][ch], B.op[2][ch], B.out[ch]);
                if (op_rgb != 7) {
                    if (op_a == 6 || op_a == 7) { for (int j = 0; j < m; j++) { int d = 4 * ((B.al[0][j] - 128) * (B.al[1][j] - 128) * 3) / 255; B.out[3][j] = clamp255(d); } }
                    else run_op(op_a, B.al[0], B.al[1], B.al[2], B.out[3]);
                }
                if (t.sr != 1) for (int ch = 0; ch < 3; ch++) { int* d = B.out[ch]; const int sr = t.sr; for (int j = 0; j < m; j++) d[j] = std::min(d[j] * sr, 255); }
                else for (int ch = 0; ch < 3; ch++) { int* d = B.out[ch]; for (int j = 0; j < m; j++) d[j] = std::min(d[j], 255); }
                { int* d = B.out[3]; const int sa = t.sa; for (int j = 0; j < m; j++) d[j] = std::min(d[j] * sa, 255); }
                for (int ch = 0; ch < 4; ch++) std::copy(B.out[ch], B.out[ch] + m, B.prev[ch]);
            }
            // buffer = next_buffer; next_buffer updated from this stage's output (prev)
            for (int ch = 0; ch < 4; ch++) std::copy(B.nbuf[ch], B.nbuf[ch] + m, B.buf[ch]);
            if (s < 4) {
                if ((rs.upd >> (8 + s)) & 1) for (int ch = 0; ch < 3; ch++) std::copy(B.prev[ch], B.prev[ch] + m, B.nbuf[ch]);
                if ((rs.upd >> (12 + s)) & 1) std::copy(B.prev[3], B.prev[3] + m, B.nbuf[3]);
            }
        }
        // fog
        if ((rs.upd & 7) == 5) {
            uint32_t fc = regs[0xE1];
            int fr = fc & 0xFF, fg = (fc >> 8) & 0xFF, fb = (fc >> 16) & 0xFF;
            bool inv = (rs.upd >> 16) & 1;
            for (int j = 0; j < m; j++) {
                float z = B.qd[j];
                if (inv) z = 1.0f - z;
                float idx = clampf(z * 128.0f, 0.0f, 127.0f);
                int i = (int)idx; float frac = idx - i;
                uint32_t e = fog_lut[i];
                float val = ((e >> 13) & 0x7FF) / 2048.0f;
                float diff = (float)((int32_t)(e << 19) >> 19) / 2048.0f;
                float f = clampf(val + diff * frac, 0.0f, 1.0f);
                B.prev[0][j] = (int)(B.prev[0][j] * f + fr * (1 - f)); B.prev[1][j] = (int)(B.prev[1][j] * f + fg * (1 - f)); B.prev[2][j] = (int)(B.prev[2][j] * f + fb * (1 - f));
            }
        }
        // alpha test, late depth/stencil, blend + write
        if (bl_span && write_colour) {
            // general blend on RGBA8: same arithmetic as blend_write, with the factor/equation choice made once per span
            int k = 0;
            for (int j = 0; j < m; j++) {
                if (atest) {
                    if (!cmp((alpha_test >> 4) & 7, (uint32_t)B.prev[3][j], (alpha_test >> 8) & 0xFF)) continue;
                    if (!depth_stencil(B.qoff[j], B.qz[j])) continue;
                }
                B.bidx[k++] = j;
            }
            if (!k) return;
            for (int i = 0; i < k; i++) {
                const int j = B.bidx[i];
                const uint8_t* p = rs.color + B.qoff[j] * 4;
                B.bd[0][i] = p[3]; B.bd[1][i] = p[2]; B.bd[2][i] = p[1]; B.bd[3][i] = p[0];
                for (int ch = 0; ch < 4; ch++) B.bs[ch][i] = B.prev[ch][j];
            }
            const int kc[4] = {(int)(bconst & 0xFF), (int)((bconst >> 8) & 0xFF), (int)((bconst >> 16) & 0xFF), (int)(bconst >> 24)};
            auto factor = [&](uint32_t f, int ch, bool alpha, int* o) {
                const int pc = alpha ? 3 : ch;
                const int* S = B.bs[pc]; const int* D = B.bd[pc]; const int* SA = B.bs[3]; const int* DA = B.bd[3];
                switch (f) {
                case 0: for (int i = 0; i < k; i++) o[i] = 0; break;
                case 1: for (int i = 0; i < k; i++) o[i] = 255; break;
                case 2: for (int i = 0; i < k; i++) o[i] = S[i]; break;
                case 3: for (int i = 0; i < k; i++) o[i] = 255 - S[i]; break;
                case 4: for (int i = 0; i < k; i++) o[i] = D[i]; break;
                case 5: for (int i = 0; i < k; i++) o[i] = 255 - D[i]; break;
                case 6: for (int i = 0; i < k; i++) o[i] = SA[i]; break;
                case 7: for (int i = 0; i < k; i++) o[i] = 255 - SA[i]; break;
                case 8: for (int i = 0; i < k; i++) o[i] = DA[i]; break;
                case 9: for (int i = 0; i < k; i++) o[i] = 255 - DA[i]; break;
                case 10: for (int i = 0; i < k; i++) o[i] = kc[pc]; break;
                case 11: for (int i = 0; i < k; i++) o[i] = 255 - kc[pc]; break;
                case 12: for (int i = 0; i < k; i++) o[i] = kc[3]; break;
                case 13: for (int i = 0; i < k; i++) o[i] = 255 - kc[3]; break;
                case 14: if (alpha) { for (int i = 0; i < k; i++) o[i] = 255; } else for (int i = 0; i < k; i++) o[i] = std::min(SA[i], 255 - DA[i]); break;
                default: for (int i = 0; i < k; i++) o[i] = 255; break;
                }
            };
            const uint32_t erg = blend & 7, ea = (blend >> 8) & 7;
            const uint32_t srgb = (blend >> 16) & 0xF, drgb = (blend >> 20) & 0xF, sa = (blend >> 24) & 0xF, da = (blend >> 28) & 0xF;
            for (int ch = 0; ch < 4; ch++) {
                const bool al = ch == 3;
                int* SF = B.bsf; int* DF = B.bdf; int* O = B.bo[ch];
                factor(al ? sa : srgb, ch, al, SF); factor(al ? da : drgb, ch, al, DF);
                const int* S = B.bs[ch]; const int* D = B.bd[ch];
                switch (al ? ea : erg) {
                case 0: for (int i = 0; i < k; i++) O[i] = clamp255((S[i] * SF[i] + D[i] * DF[i]) / 255); break;
                case 1: for (int i = 0; i < k; i++) O[i] = clamp255((S[i] * SF[i] - D[i] * DF[i]) / 255); break;
                case 2: for (int i = 0; i < k; i++) O[i] = clamp255((D[i] * DF[i] - S[i] * SF[i]) / 255); break;
                case 3: for (int i = 0; i < k; i++) O[i] = std::min(S[i], D[i]); break;
                default: for (int i = 0; i < k; i++) O[i] = std::max(S[i], D[i]); break;
                }
                if (!((cmask >> ch) & 1)) std::copy(D, D + k, O);
            }
            for (int i = 0; i < k; i++) {
                uint8_t* p = rs.color + B.qoff[B.bidx[i]] * 4;
                p[0] = (uint8_t)B.bo[3][i]; p[1] = (uint8_t)B.bo[2][i]; p[2] = (uint8_t)B.bo[1][i]; p[3] = (uint8_t)B.bo[0][i];
            }
            return;
        }
        for (int j = 0; j < m; j++) {
            RGBA c = {B.prev[0][j], B.prev[1][j], B.prev[2][j], B.prev[3][j]};
            if (atest) {
                if (!cmp((alpha_test >> 4) & 7, (uint32_t)c.a, (alpha_test >> 8) & 0xFF)) continue;
                if (!depth_stencil(B.qoff[j], B.qz[j])) continue;
            }
            if (!write_colour) continue;
            blend_write(B.qoff[j], c);
        }
    };

  for (const TriJob& tj : tri_queue) {
    const OutVertex &v0 = tj.v0, &v1 = tj.v1, &v2 = tj.v2;
    int minx = tj.minx, maxx = tj.maxx, miny = tj.miny, maxy = tj.maxy;
    auto fx = [](float v) { return (int64_t)std::lround(v * 16.0f); };
    int64_t X0 = fx(v0.sx), Y0 = fx(v0.sy), X1 = fx(v1.sx), Y1 = fx(v1.sy), X2 = fx(v2.sx), Y2 = fx(v2.sy);
    auto edge_bias = [](int64_t ax, int64_t ay, int64_t bx, int64_t by) -> int64_t {
        bool left = by > ay;
        return (left || (ay == by && bx > ax)) ? 0 : -1;
    };
    int64_t b0 = edge_bias(X1, Y1, X2, Y2), b1 = edge_bias(X2, Y2, X0, Y0), b2 = edge_bias(X0, Y0, X1, Y1);
    tjp = &tj; inv_area = 1.0f / tj.area;
    B.n = 0;
    for (int y = miny; y <= maxy; y++) {
        if (nb > 1 && ((y >> 2) % nb) != id) continue;
        int64_t py = y * 16 + 8;
        int64_t px0 = (int64_t)minx * 16 + 8;
        int64_t w0r = (X2 - X1) * (py - Y1) - (Y2 - Y1) * (px0 - X1) + b0;
        int64_t w1r = (X0 - X2) * (py - Y2) - (Y0 - Y2) * (px0 - X2) + b1;
        int64_t w2r = (X1 - X0) * (py - Y0) - (Y1 - Y0) * (px0 - X0) + b2;
        const int64_t d0 = -(Y2 - Y1) * 16, d1 = -(Y0 - Y2) * 16, d2 = -(Y1 - Y0) * 16;
        bool entered = false;
        for (int x = minx; x <= maxx; x++, w0r += d0, w1r += d1, w2r += d2) {
            if (w0r < 0 || w1r < 0 || w2r < 0) { if (entered) break; continue; }
            entered = true;
            if (sc_mode == 1 && x >= sx1 && x <= sx2 && y >= sy1 && y <= sy2) continue;
            B.x[B.n] = x; B.y[B.n] = y; B.w0[B.n] = w0r; B.w1[B.n] = w1r; B.w2[B.n] = w2r;
            if (++B.n == kSpan) { process(); B.n = 0; }
        }
    }
    if (B.n) { process(); B.n = 0; }
  }
}

} // namespace n3ds
