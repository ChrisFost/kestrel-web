// PICA200 shader unit interpreter (vertex and geometry shaders). Instruction set from 3dbrew.org
// "Shader Instruction Set".
#include "gpu.h"
#include <cmath>
#include <cstdio>

namespace n3ds {

static inline float pmul(float a, float b) {
    float r = a * b;
    if (std::isnan(r) && !std::isnan(a) && !std::isnan(b)) return 0.0f; // PICA: 0 * inf = 0
    return r;
}

bool g_shader_trace = false;

// Decode every instruction's operands once per program upload: register file, index, swizzle, negate and which
// address register offsets it. Not thread-safe: called on the GPU thread before any (parallel) shading.
struct DecCache { const ShaderSetup* owner = nullptr; uint64_t version = 0; std::vector<DInst> d; };
static DecCache g_dec[2];   // the GPU has two shader units (vertex, geometry)
static DecCache& dec_slot(const ShaderSetup& s) {
    for (auto& c : g_dec) if (c.owner == &s) return c;
    for (auto& c : g_dec) if (!c.owner) { c.owner = &s; return c; }
    g_dec[1] = DecCache{}; g_dec[1].owner = &s; return g_dec[1];
}
const DInst* prepare_shader(const ShaderSetup& s) {
    DecCache& cache = dec_slot(s);
    if (cache.version == s.code_hash_dirty && !cache.d.empty()) return cache.d.data();
    cache.d.resize(4096);
    auto src = [&](uint32_t idx, uint32_t d, int negbit, int swzbit, uint8_t rel) {
        DSrc r{};
        if (idx < 0x10) { r.file = 0; r.idx = (uint8_t)idx; }
        else if (idx < 0x20) { r.file = 1; r.idx = (uint8_t)(idx - 0x10); }
        else { r.file = 2; r.idx = (uint8_t)(idx - 0x20); }
        uint32_t swz = (d >> swzbit) & 0xFF;
        r.sw[0] = (swz >> 6) & 3; r.sw[1] = (swz >> 4) & 3; r.sw[2] = (swz >> 2) & 3; r.sw[3] = swz & 3;
        r.neg = (d >> negbit) & 1; r.rel = r.file == 2 ? rel : 0;
        return r;
    };
    for (uint32_t pc = 0; pc < 4096; pc++) {
        uint32_t code = s.code[pc], op = code >> 26;
        DInst& di = cache.d[pc]; di = {};
        uint32_t dst;
        if (op <= 0x13 || (op >= 0x18 && op <= 0x1B)) {
            bool inv = op >= 0x18;
            uint32_t d = s.opdesc[code & 0x7F];
            uint8_t rel = (code >> 19) & 3;
            uint32_t s1 = inv ? (code >> 14) & 0x1F : (code >> 12) & 0x7F, s2 = inv ? (code >> 7) & 0x7F : (code >> 7) & 0x1F;
            di.a = src(s1, d, 4, 5, inv ? 0 : rel); di.b = src(s2, d, 13, 14, inv ? rel : 0);
            dst = (code >> 21) & 0x1F; di.mask = d & 0xF;
        } else if (op == 0x2E || op == 0x2F) {
            uint32_t d = s.opdesc[code & 0x7F];
            di.a = src((code >> 12) & 0x7F, d, 4, 5, (code >> 19) & 3); di.b = src((code >> 7) & 0x1F, d, 13, 14, 0);
            continue;
        } else if (op >= 0x30) {
            bool madi = op < 0x38;
            uint32_t d = s.opdesc[code & 0x1F];
            uint8_t rel = (code >> 22) & 3;
            di.a = src((code >> 17) & 0x1F, d, 4, 5, 0);
            di.b = src(madi ? (code >> 12) & 0x1F : (code >> 10) & 0x7F, d, 13, 14, madi ? 0 : rel);
            di.c = src(madi ? (code >> 5) & 0x7F : (code >> 5) & 0x1F, d, 22, 23, madi ? rel : 0);
            dst = (code >> 24) & 0x1F; di.mask = d & 0xF;
        } else continue;
        di.dst_tmp = dst >= 0x10; di.dst_idx = dst & 0xF;
    }
    cache.version = s.code_hash_dirty;
    return cache.d.data();
}

// one data instruction (arithmetic, CMP, MAD): shared by the interpreter and the JIT (which calls it for the ops it
// does not emit inline), so both give identical results
void shader_exec_data(const ShaderSetup& s, ShaderState& st, const DInst& di, uint32_t code) {
    const uint32_t op = code >> 26;
    auto addr_off = [&](uint32_t idx) -> int { return idx == 1 ? st.a0x : idx == 2 ? st.a0y : idx == 3 ? st.aL : 0; };
    static const Vec4 kOnes = {1, 1, 1, 1};
    auto rd = [&](const DSrc& o) -> Vec4 {
        const Vec4* v;
        if (o.file == 0) v = &st.in[o.idx];
        else if (o.file == 1) v = &st.tmp[o.idx];
        else { int u = (int)o.idx + (o.rel ? addr_off(o.rel) : 0); v = (u >= 0 && u < 96) ? &s.f[u] : &kOnes; }
        const float* f = &v->x;
        Vec4 r{f[o.sw[0]], f[o.sw[1]], f[o.sw[2]], f[o.sw[3]]};
        if (o.neg) { r.x = -r.x; r.y = -r.y; r.z = -r.z; r.w = -r.w; }
        return r;
    };
    auto write_dst = [&](uint32_t mask, const Vec4& v) {
        Vec4* d = di.dst_tmp ? &st.tmp[di.dst_idx] : &st.out[di.dst_idx];
        if (mask & 8) d->x = v.x;
        if (mask & 4) d->y = v.y;
        if (mask & 2) d->z = v.z;
        if (mask & 1) d->w = v.w;
        if (g_shader_trace) fprintf(stderr, "       %s%u.%s%s%s%s = %g %g %g %g\n", di.dst_tmp ? "r" : "o", di.dst_idx, mask & 8 ? "x" : "", mask & 4 ? "y" : "", mask & 2 ? "z" : "", mask & 1 ? "w" : "", d->x, d->y, d->z, d->w);
    };
    if (op == 0x2E || op == 0x2F) {   // CMP
        Vec4 a = rd(di.a), b = rd(di.b);
        auto cmp = [](uint32_t o, float x, float y) {
            switch (o) { case 0: return x == y; case 1: return x != y; case 2: return x < y; case 3: return x <= y; case 4: return x > y; case 5: return x >= y; default: return true; }
        };
        st.cmpx = cmp((code >> 24) & 7, a.x, b.x);
        st.cmpy = cmp((code >> 21) & 7, a.y, b.y);
        return;
    }
    if (op >= 0x30) {   // MAD / MADI
        Vec4 a = rd(di.a), b = rd(di.b), c = rd(di.c);
        Vec4 r = {pmul(a.x, b.x) + c.x, pmul(a.y, b.y) + c.y, pmul(a.z, b.z) + c.z, pmul(a.w, b.w) + c.w};
        write_dst(di.mask, r);
        return;
    }
    uint32_t mask = di.mask;
    Vec4 a = rd(di.a), b = rd(di.b);
    Vec4 r;
    switch (op) {
    case 0x00: r = {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; break;
    case 0x01: { float t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z); r = {t, t, t, t}; break; }
    case 0x02: { float t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z) + pmul(a.w, b.w); r = {t, t, t, t}; break; }
    case 0x03: case 0x18: { float t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z) + b.w; r = {t, t, t, t}; break; }
    case 0x04: case 0x19: r = {1.0f, pmul(a.y, b.y), a.z, b.w}; break;
    case 0x05: { float t = std::exp2(a.x); r = {t, t, t, t}; break; }
    case 0x06: { float t = std::log2(a.x); r = {t, t, t, t}; break; }
    case 0x07: {
        r.x = std::max(a.x, 0.0f); r.y = std::min(std::max(a.y, -127.9961f), 127.9961f); r.z = 0; r.w = std::max(a.w, 0.0f);
        st.cmpx = a.x >= 0; st.cmpy = a.w >= 0; break;
    }
    case 0x08: r = {pmul(a.x, b.x), pmul(a.y, b.y), pmul(a.z, b.z), pmul(a.w, b.w)}; break;
    case 0x09: case 0x1A: r = {a.x >= b.x ? 1.f : 0.f, a.y >= b.y ? 1.f : 0.f, a.z >= b.z ? 1.f : 0.f, a.w >= b.w ? 1.f : 0.f}; break;
    case 0x0A: case 0x1B: r = {a.x < b.x ? 1.f : 0.f, a.y < b.y ? 1.f : 0.f, a.z < b.z ? 1.f : 0.f, a.w < b.w ? 1.f : 0.f}; break;
    case 0x0B: r = {std::floor(a.x), std::floor(a.y), std::floor(a.z), std::floor(a.w)}; break;
    case 0x0C: r = {a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z, a.w > b.w ? a.w : b.w}; break;
    case 0x0D: r = {a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z, a.w < b.w ? a.w : b.w}; break;
    case 0x0E: { float t = 1.0f / a.x; r = {t, t, t, t}; break; }
    case 0x0F: { float t = 1.0f / std::sqrt(a.x); r = {t, t, t, t}; break; }
    case 0x12: // MOVA
        if (mask & 8) st.a0x = (int)a.x;
        if (mask & 4) st.a0y = (int)a.y;
        return;
    case 0x13: r = a; break;
    default: return;
    }
    write_dst(mask, r);
}


// the interpreter proper; g is only used for geometry-shader EMIT
// runs from start_pc with the given CALL/IF/LOOP frames until END (returns ~0u), or for one instruction plus the
// frame check when one_step (returns the next pc; the JIT uses this for control instructions)
static uint32_t interpret(Gpu* g, const ShaderSetup& s, ShaderState& st, bool geometry, uint32_t start_pc, ShaderCtl& ctl, bool one_step) {
    ShaderFrame* stack = ctl.stack; int& sp = ctl.sp; int& guard = ctl.guard;
    uint32_t pc = start_pc;
    const DInst* dec = prepare_shader(s);
    auto cond = [&](uint32_t code) -> bool {
        bool refx = (code >> 25) & 1, refy = (code >> 24) & 1;
        bool rx = st.cmpx == refx, ry = st.cmpy == refy;
        switch ((code >> 22) & 3) {
        case 0: return rx || ry;
        case 1: return rx && ry;
        case 2: return rx;
        default: return ry;
        }
    };
    while (guard++ < 200000) {
        if (pc >= 4096) break;
        uint32_t code = s.code[pc];
        uint32_t op = code >> 26;
        if (g_shader_trace) fprintf(stderr, "  %03X: %08X op %02X  a0 %d,%d aL %d cmp %d%d sp %d\n", pc, code, op, st.a0x, st.a0y, st.aL, st.cmpx, st.cmpy, sp);
        uint32_t next = pc + 1;
        bool done = false;
        const DInst& di = dec[pc];
        switch (op) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
        case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x12: case 0x13:
        case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x2E: case 0x2F:
            shader_exec_data(s, st, di, code);
            break;
        case 0x20: // BREAK
            while (sp > 0 && !stack[sp - 1].loop) sp--;
            if (sp > 0) { next = stack[sp - 1].return_pc; sp--; }
            break;
        case 0x21: break; // NOP
        case 0x22: done = true; break; // END
        case 0x23: // BREAKC
            if (cond(code)) { while (sp > 0 && !stack[sp - 1].loop) sp--; if (sp > 0) { next = stack[sp - 1].return_pc; sp--; } }
            break;
        case 0x24: case 0x25: case 0x26: { // CALL / CALLC / CALLU
            bool take = op == 0x24 || (op == 0x25 && cond(code)) || (op == 0x26 && ((s.b >> ((code >> 22) & 0xF)) & 1));
            uint32_t dst = (code >> 10) & 0xFFF, num = code & 0xFF;
            if (take && sp < 16) { stack[sp++] = {dst + num, pc + 1, 0, 0, 0, false}; next = dst; }
            break;
        }
        case 0x27: case 0x28: { // IFU / IFC
            bool take = op == 0x28 ? cond(code) : ((s.b >> ((code >> 22) & 0xF)) & 1);
            uint32_t dst = (code >> 10) & 0xFFF, num = code & 0xFF;
            if (take) { if (sp < 16) stack[sp++] = {dst, dst + num, 0, 0, 0, false}; }
            else next = dst;
            break;
        }
        case 0x29: { // LOOP
            uint32_t dst = (code >> 10) & 0xFFF;
            const uint8_t* iu = s.i[(code >> 22) & 3];
            st.aL = iu[1];
            if (sp < 16) stack[sp++] = {dst + 1, dst + 1, pc + 1, iu[0], (int)(int8_t)iu[2], true};
            break;
        }
        case 0x2A: // EMIT
            if (geometry && g) g->gs_emit(st);
            break;
        case 0x2B: // SETEMIT
            st.emit_vtx = (code >> 24) & 3; st.emit_prim = (code >> 23) & 1; st.winding = (code >> 22) & 1;
            break;
        case 0x2C: if (cond(code)) next = (code >> 10) & 0xFFF; break; // JMPC
        case 0x2D: { // JMPU (num bit 0 inverts)
            bool b = (s.b >> ((code >> 22) & 0xF)) & 1;
            if (b != (bool)(code & 1)) next = (code >> 10) & 0xFFF;
            break;
        }
        default:
            if (op >= 0x30) shader_exec_data(s, st, di, code);   // MAD / MADI
            break;
        }
        if (done) return ~0u;
        pc = next;
        while (sp > 0 && pc == stack[sp - 1].final_pc) {
            ShaderFrame& f = stack[sp - 1];
            if (f.loop && f.repeat > 0) { f.repeat--; st.aL += f.incr; pc = f.loop_pc; break; }
            pc = f.return_pc; sp--;
        }
        if (one_step) return pc;
    }
    return ~0u;
}

// JIT helpers (vertex shaders only): a control instruction, the frame check after a data instruction, the tail
uint32_t shader_jit_ctl(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc) {
    if (pc >= 4096) return ~0u;
    return interpret(nullptr, *s, *st, false, pc, *c, true);
}
// Branch instructions with compile-time targets (CALL/CALLC/CALLU, IFU/IFC, JMPC/JMPU): same effect as one
// interpreter step, but only says which way it went. 2 = step budget exhausted (the interpreter stops: END).
// CALL*: 1 = frame pushed (next = dst), 0 = not (next = pc + 1). IF*: 1 = condition true (next = pc + 1, frame
// pushed if room), 0 = false (next = dst). JMP*: 1 = jump (next = dst), 0 = next = pc + 1.
int shader_jit_branch(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc) {
    if (c->guard++ >= 200000) return 2;
    const uint32_t code = s->code[pc], op = code >> 26;
    auto cond = [&]() -> bool {
        bool refx = (code >> 25) & 1, refy = (code >> 24) & 1;
        bool rx = st->cmpx == refx, ry = st->cmpy == refy;
        switch ((code >> 22) & 3) { case 0: return rx || ry; case 1: return rx && ry; case 2: return rx; default: return ry; }
    };
    const uint32_t dst = (code >> 10) & 0xFFF, num = code & 0xFF;
    switch (op) {
    case 0x24: case 0x25: case 0x26: {
        bool take = op == 0x24 || (op == 0x25 && cond()) || (op == 0x26 && ((s->b >> ((code >> 22) & 0xF)) & 1));
        if (take && c->sp < 16) { c->stack[c->sp++] = {dst + num, pc + 1, 0, 0, 0, false}; return 1; }
        return 0;
    }
    case 0x27: case 0x28: {
        bool take = op == 0x28 ? cond() : ((s->b >> ((code >> 22) & 0xF)) & 1);
        if (take) { if (c->sp < 16) c->stack[c->sp++] = {dst, dst + num, 0, 0, 0, false}; return 1; }
        return 0;
    }
    case 0x2C: return cond() ? 1 : 0;
    default: { bool bb = (s->b >> ((code >> 22) & 0xF)) & 1; return bb != (bool)(code & 1) ? 1 : 0; }   // JMPU
    }
}
uint32_t shader_jit_check(ShaderCtl* c, ShaderState* st, uint32_t pc) {
    if (++c->guard >= 200000) return ~0u;
    while (c->sp > 0 && pc == c->stack[c->sp - 1].final_pc) {
        ShaderFrame& f = c->stack[c->sp - 1];
        if (f.loop && f.repeat > 0) { f.repeat--; st->aL += f.incr; pc = f.loop_pc; break; }
        pc = f.return_pc; c->sp--;
    }
    return pc;
}
void shader_jit_tail(ShaderCtl* c, ShaderState* st, const ShaderSetup* s, uint32_t pc) { interpret(nullptr, *s, *st, false, pc, *c, false); }

void Gpu::run_shader(const ShaderSetup& s, ShaderState& st, bool geometry) {
    if (!geometry && !g_shader_trace) {
        if (ShaderJitFn f = shader_jit_lookup(s)) { f(&st, &s); return; }
    }
    ShaderCtl ctl;
    interpret(this, s, st, geometry, s.entry, ctl, false);
}

} // namespace n3ds
