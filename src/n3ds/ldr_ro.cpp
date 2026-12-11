// ldr:ro, the CRO (dynamic module) loader and linker.
// Written from the 3dbrew.org "CRO0" and "RO Services" pages and wwylele's CRO notes (format only).
//
// The game reads a .cro file into a buffer and asks RO to map it at a fixed address, place its .data/.bss in
// buffers it supplies, apply internal relocations, and patch imports against the other loaded modules (and
// the static module, described by the .crs file). We keep our own copy of each module's tables so linking
// can simply be recomputed for every module whenever the set of loaded modules changes: every patch is
// computed from (symbol, addend, target), so applying it again gives the same result.
#include "services.h"
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace n3ds {

namespace {

constexpr uint32_t kHdr = 0x138;

struct Seg { uint32_t addr, size, type; };

struct Module {
    bool crs = false;
    uint32_t base = 0, size = 0;   // mapped address of the header
    uint32_t buffer = 0;           // the game's buffer (aliased at base)
    uint8_t hdr[kHdr];             // header as loaded (file offsets)
    std::string name;
    std::vector<Seg> segs;
    std::unordered_map<std::string, uint32_t> named_exports;  // name -> segment tag
    bool auto_link = false, linked = false;
    uint32_t on_unresolved = 0;    // address or 0
    int data_seg = -1;             // while LoadCRO runs: import patches aimed at .data go to the CRO buffer's
    uint32_t old_data = 0;         // old copy of .data (the game copies it to the data buffer afterwards)
    uint32_t h(uint32_t off) const { uint32_t v; std::memcpy(&v, hdr + off, 4); return v; }
};

} // namespace

class LdrRo : public Service {
  public:
    using Service::Service;
    std::vector<std::unique_ptr<Module>> mods;  // [0] is the CRS once initialised
    uint32_t unresolved_total = 0, resolved_total = 0;

    uint32_t tag_addr(const Module& m, uint32_t tag) const {
        if (tag == 0xFFFFFFFF) return 0;
        uint32_t idx = tag & 0xF;
        if (idx >= m.segs.size()) return 0;
        return m.segs[idx].addr + (tag >> 4);
    }

    // write one relocation; returns false for an unknown type or an out-of-range branch
    // `target` is where the patch is written; `place` (default: target) is the address the patched word will
    // live at, used for PC-relative types (internal .data patches are written into the CRO buffer's old copy
    // of .data, which the game's ro library copies to the data buffer afterwards)
    bool relocate(uint32_t target, uint8_t type, uint32_t sym, uint32_t addend, uint32_t place = 0) {
        if (!sys.guest(target)) return false;
        if (!place) place = target;
        uint32_t off = sym + addend - place;
        switch (type) {
        case 0: return true;
        case 2: case 38: sys.wr32(target, sym + addend); return true;
        case 3: sys.wr32(target, off); return true;
        case 42: sys.wr32(target, addend + (sym & 0x7FFFFFFF) - place); return true;
        case 28: { // R_ARM_CALL: BL, or BLX for a Thumb target
            int32_t so = (int32_t)off;
            if (so < -0x2000000 || so >= 0x2000000) return false;
            if (sym & 1) { uint32_t o = (sym & ~1u) + addend - target; sys.wr32(target, 0xFA000000 | ((o >> 2) & 0xFFFFFF) | (((o >> 1) & 1) << 24)); }
            else sys.wr32(target, 0xEB000000 | ((off >> 2) & 0xFFFFFF));
            return true;
        }
        case 29: { // R_ARM_JUMP24: keep the condition/opcode byte
            if (sym & 1) return false;
            int32_t so = (int32_t)off;
            if (so < -0x2000000 || so >= 0x2000000) return false;
            sys.wr32(target, (sys.rd32(target) & 0xFF000000) | ((off >> 2) & 0xFFFFFF));
            return true;
        }
        case 10: { // R_ARM_THM_CALL: BL (Thumb target) or BLX (ARM target)
            int32_t so = (int32_t)off;
            if (so < -0x400000 || so >= 0x400000) return false;
            uint16_t hi, lo;
            if (sym & 1) { uint32_t o = (sym & ~1u) + addend - target; hi = 0xF000 | ((o >> 12) & 0x7FF); lo = 0xF800 | ((o >> 1) & 0x7FF); }
            else { uint32_t o = sym + addend - (target & ~3u); hi = 0xF000 | ((o >> 12) & 0x7FF); lo = 0xE800 | ((o >> 1) & 0x7FE); }
            uint8_t* p = sys.guest(target); uint8_t* q = sys.guest(target + 2);
            if (!p || !q) return false;
            p[0] = hi & 0xFF; p[1] = hi >> 8; q[0] = lo & 0xFF; q[1] = lo >> 8;
            return true;
        }
        default:
            sys.log("ldr:ro: unknown relocation type %d at %08X", type, target);
            return false;
        }
    }

    // apply a batch of 12-byte import patches (at file offset `batch` inside module m) with symbol address sym
    void apply_batch(Module& m, uint32_t batch, uint32_t sym, bool resolved) {
        if (!batch || !sym) return;
        for (int guard = 0; guard < 0x10000; guard++) {
            uint32_t e = m.base + batch + guard * 12;
            if (!sys.guest(e)) return;
            uint32_t tag = sys.rd32(e), addend = sys.rd32(e + 8);
            uint8_t type = *sys.guest(e + 4), last = *sys.guest(e + 5);
            uint32_t place = tag_addr(m, tag), target = place;
            if (m.old_data && (int)(tag & 0xF) == m.data_seg) target = m.old_data + (tag >> 4);
            relocate(target, type, sym, addend, place);
            if (guard == 0) *sys.guest(e + 6) = resolved ? 1 : 0;
            if (last) break;
        }
    }

    Module* find_linked(const std::string& name, const Module* not_this) {
        for (auto& p : mods) if (p.get() != not_this && p->linked && p->name == name) return p.get();
        return nullptr;
    }

    uint32_t lookup_named(const std::string& name, const Module* importer) {
        for (auto& p : mods) {
            if (p.get() == importer || !p->linked) continue;
            auto it = p->named_exports.find(name);
            if (it != p->named_exports.end()) return tag_addr(*p, it->second);
        }
        return 0;
    }

    void link_imports(Module& m) {
        uint32_t unres = m.on_unresolved;
        // named imports
        uint32_t nt = m.h(0x100), nn = m.h(0x104);
        for (uint32_t i = 0; i < nn; i++) {
            uint32_t e = m.base + nt + i * 8;
            std::string name = sys.read_cstr(m.base + sys.rd32(e), 256);
            uint32_t batch = sys.rd32(e + 4);
            uint32_t sym = lookup_named(name, &m);
            if (!sym && name == "nnroAeabiAtexit_") sym = lookup_named("__aeabi_atexit", &m);
            if (sym) { resolved_total++; apply_batch(m, batch, sym, true); }
            else { unresolved_total++; if (sys.verbose) sys.log("ldr:ro: %s: unresolved '%s'", m.name.c_str(), name.c_str()); apply_batch(m, batch, unres, false); }
        }
        // per-module imports (indexed and anonymous)
        uint32_t mt = m.h(0xF0), mn = m.h(0xF4);
        for (uint32_t i = 0; i < mn; i++) {
            uint32_t e = m.base + mt + i * 20;
            std::string mod = sys.read_cstr(m.base + sys.rd32(e));
            Module* ex = find_linked(mod, &m);
            uint32_t it = sys.rd32(e + 4), ic = sys.rd32(e + 8), at = sys.rd32(e + 12), ac = sys.rd32(e + 16);
            for (uint32_t k = 0; k < ic; k++) {
                uint32_t ie = m.base + it + k * 8;
                uint32_t index = sys.rd32(ie), batch = sys.rd32(ie + 4), sym = 0;
                if (ex && index < ex->h(0xDC)) sym = tag_addr(*ex, sys.rd32(ex->base + ex->h(0xD8) + index * 4));
                if (sym) { resolved_total++; apply_batch(m, batch, sym, true); } else { unresolved_total++; if (sys.verbose && !m.crs && ex) sys.log("ldr:ro: %s: unresolved index %u of '%s'", m.name.c_str(), index, mod.c_str()); apply_batch(m, batch, unres, false); }
            }
            for (uint32_t k = 0; k < ac; k++) {
                uint32_t ae = m.base + at + k * 8;
                uint32_t tag = sys.rd32(ae), batch = sys.rd32(ae + 4), sym = ex ? tag_addr(*ex, tag) : 0;
                if (sym) { resolved_total++; apply_batch(m, batch, sym, true); } else { unresolved_total++; apply_batch(m, batch, unres, false); }
            }
            if (!ex && sys.verbose) sys.log("ldr:ro: %s: module '%s' not loaded (%u+%u imports)", m.name.c_str(), mod.c_str(), ic, ac);
        }
    }

    void relink_all() {
        resolved_total = unresolved_total = 0;
        for (auto& p : mods) if (p->linked) link_imports(*p);
        if (const char* dd = getenv("KESTREL_3DS_CRODUMP")) {
            for (auto& p : mods) {
                if (p->crs) continue;
                for (size_t i = 0; i < p->segs.size(); i++) {
                    const Seg& sg = p->segs[i];
                    if (!sg.size) continue;
                    char fn[512]; snprintf(fn, sizeof fn, "%s/%s.seg%zu.%08X.bin", dd, p->name.c_str(), i, sg.addr);
                    if (FILE* f = fopen(fn, "wb")) {
                        for (uint32_t o = 0; o < sg.size; o++) { uint8_t* g = sys.guest(sg.addr + o); fputc(g ? *g : 0, f); }
                        fclose(f);
                    }
                }
                char fn[512]; snprintf(fn, sizeof fn, "%s/%s.hdr.%08X.bin", dd, p->name.c_str(), p->base);
                if (FILE* f = fopen(fn, "wb")) { for (uint32_t o = 0; o < p->size; o++) { uint8_t* g = sys.guest(p->base + o); fputc(g ? *g : 0, f); } fclose(f); }
            }
        }
        if (sys.verbose) sys.log("ldr:ro: relinked %zu modules: %u imports resolved, %u unresolved", mods.size(), resolved_total, unresolved_total);
    }

    void update_chain() {
        // header next/prev pointers: CRS -> CRO1 -> CRO2 ...; the first module's prev points at the last one
        if (mods.empty()) return;
        for (size_t i = 0; i < mods.size(); i++) {
            uint32_t next = i + 1 < mods.size() ? mods[i + 1]->base : 0;
            uint32_t prev = i > 1 ? mods[i - 1]->base : (i == 1 ? mods.back()->base : 0);
            sys.wr32(mods[i]->base + 0x88, next);
            sys.wr32(mods[i]->base + 0x8C, i == 0 ? (mods.size() > 1 ? mods.back()->base : 0) : prev);
        }
    }

    bool map_alias(uint32_t dst, uint32_t src, uint32_t size) {
        if (dst == src) return true;
        for (uint32_t off = 0; off < size; off += 0x1000) {
            uint32_t pa = sys.virt_to_phys(src + off);
            if (!pa) { sys.log("ldr:ro: buffer %08X not mapped", src + off); return false; }
        }
        for (uint32_t off = 0; off < size; off += 0x1000) sys.map(dst + off, sys.virt_to_phys(src + off), 0x1000, 7, 0x0B);
        return true;
    }

    std::unique_ptr<Module> parse(uint32_t buffer, uint32_t base, uint32_t size, bool crs) {
        auto m = std::make_unique<Module>();
        m->crs = crs; m->base = base; m->size = size; m->buffer = buffer;
        sys.read_block(base, m->hdr, kHdr);
        if (std::memcmp(m->hdr + 0x80, "CRO0", 4) && std::memcmp(m->hdr + 0x80, "FIXD", 4)) { sys.log("ldr:ro: bad magic at %08X", base); return nullptr; }
        m->name = sys.read_cstr(base + m->h(0xC0), 256);
        uint32_t st = m->h(0xC8), sn = m->h(0xCC);
        for (uint32_t i = 0; i < sn; i++) {
            uint32_t e = base + st + i * 12;
            m->segs.push_back({sys.rd32(e), sys.rd32(e + 4), sys.rd32(e + 8)});
        }
        uint32_t et = m->h(0xD0), en = m->h(0xD4);
        for (uint32_t i = 0; i < en; i++) {
            uint32_t e = base + et + i * 8;
            m->named_exports[sys.read_cstr(base + sys.rd32(e), 256)] = sys.rd32(e + 4);
        }
        return m;
    }

    uint32_t initialize(uint32_t buffer, uint32_t size, uint32_t addr) {
        if (!map_alias(addr, buffer, size)) return 0xD9012FF1;
        auto m = parse(buffer, addr, size, true);
        if (!m) return 0xD9012C22;
        // the static module's segments already hold absolute addresses (.text at 0x00100000)
        m->linked = true; m->auto_link = true;
        m->on_unresolved = 0;
        mods.clear();
        sys.log("ldr:ro: CRS '%s' at %08X: %zu segments, %zu named exports", m->name.c_str(), addr, m->segs.size(), m->named_exports.size());
        mods.push_back(std::move(m));
        return RES_OK;
    }

    uint32_t load_cro(const uint32_t* c, uint32_t& fixed) {
        uint32_t buffer = c[1], addr = c[2], size = c[3], data = c[4], data_size = c[6], bss = c[7], bss_size = c[8];
        bool auto_link = c[9] != 0; uint32_t fix = c[10];
        if (mods.empty()) return 0xD9012FF8;
        if (!map_alias(addr, buffer, size)) return 0xD9012FF1;
        auto m = parse(buffer, addr, size, false);
        if (!m) return 0xD9012C22;
        uint32_t old_data = 0; int data_seg = -1;
        // place the segments
        for (size_t i = 0; i < m->segs.size(); i++) {
            Seg& s = m->segs[i];
            if (s.type == 2) {
                // like RO: no copy here; the game copies .data from the CRO buffer to its data buffer after
                // LoadCRO, so internal patches aimed at .data are written into the old copy (old_data)
                if (s.size && s.size > data_size) return 0xE0E12C1F;
                old_data = addr + s.addr; data_seg = (int)i;
                s.addr = data;
            } else if (s.type == 3) {
                if (s.size) {
                    if (s.size > bss_size) return 0xE0E12C1F;
                    std::vector<uint8_t> z(s.size, 0); sys.write_block(bss, z.data(), s.size);
                }
                s.addr = bss;
            } else {
                s.addr += addr;
            }
        }
        // rewrite the segment table in memory with addresses, as RO does
        for (size_t i = 0; i < m->segs.size(); i++) sys.wr32(addr + m->h(0xC8) + i * 12, m->segs[i].addr);
        // internal relocations
        uint32_t rt = m->h(0x128), rn = m->h(0x12C), bad = 0;
        for (uint32_t i = 0; i < rn; i++) {
            uint32_t e = addr + rt + i * 12;
            uint32_t tag = sys.rd32(e), addend = sys.rd32(e + 8);
            uint8_t type = *sys.guest(e + 4), segi = *sys.guest(e + 5);
            uint32_t sym = segi < m->segs.size() ? m->segs[segi].addr : 0;
            uint32_t place = tag_addr(*m, tag), target = place;
            if ((int)(tag & 0xF) == data_seg && old_data) target = old_data + (tag >> 4);
            if (!relocate(target, type, sym, addend, place)) bad++;
        }
        // static anonymous symbols: this module's symbols patched into the static module
        uint32_t at = m->h(0x120), an = m->h(0x124);
        Module& crs = *mods[0];
        for (uint32_t i = 0; i < an; i++) {
            uint32_t e = addr + at + i * 8;
            uint32_t reloc = sys.rd32(e), sym = tag_addr(*m, sys.rd32(e + 4));
            for (int k = 0; k < 0x10000; k++) {
                uint32_t r = addr + reloc + k * 12;
                if (!sys.guest(r)) break;
                uint32_t tag = sys.rd32(r), addend = sys.rd32(r + 8);
                uint8_t type = *sys.guest(r + 4), last = *sys.guest(r + 5);
                relocate(tag_addr(crs, tag), type, sym, addend);
                if (last) break;
            }
        }
        // header: table offsets become addresses
        uint32_t ou = m->h(0xAC);
        m->on_unresolved = ou == 0xFFFFFFFF ? 0 : tag_addr(*m, ou);
        // 0xA0..0xAC (control object, OnLoad, OnExit, OnUnresolved) stay segment tags: the game's ro library
        // resolves them itself through the (rebased) segment table
        for (uint32_t off = 0xB0; off < kHdr; off += 8) { uint32_t v = m->h(off); if (v) sys.wr32(addr + off, v + addr); }
        sys.wr32(addr + 0x84, m->h(0x84) + addr);
        if (fix) std::memcpy(sys.guest(addr + 0x80), "FIXD", 4);
        m->auto_link = auto_link; m->linked = auto_link;
        sys.log("ldr:ro: loaded CRO '%s' at %08X size %X (data %08X+%X, bss %08X+%X), %zu segments, %zu exports, %u internal relocs (%u failed), %u static anon, auto-link %d",
                m->name.c_str(), addr, size, data, data_size, bss, bss_size, m->segs.size(), m->named_exports.size(), rn, bad, an, auto_link);
        m->old_data = old_data; m->data_seg = data_seg;
        Module* mp = m.get();
        mods.push_back(std::move(m));
        update_chain();
        relink_all();
        mp->old_data = 0;
        fixed = size;
        return RES_OK;
    }

    Module* by_addr(uint32_t addr) { for (auto& p : mods) if (!p->crs && p->base == addr) return p.get(); return nullptr; }

    uint32_t unload_cro(uint32_t addr) {
        for (size_t i = 1; i < mods.size(); i++) {
            if (mods[i]->base != addr) continue;
            Module& m = *mods[i];
            m.linked = false;
            relink_all();  // the others' imports from it go back to their OnUnresolved stubs
            sys.write_block(m.base, m.hdr, kHdr);  // restore the original header and segment offsets
            if (m.base != m.buffer) sys.unmap(m.base, (m.size + 0xFFF) & ~0xFFFu);
            sys.log("ldr:ro: unloaded CRO '%s'", m.name.c_str());
            mods.erase(mods.begin() + i);
            update_chain();
            return RES_OK;
        }
        return 0xD9012C1E;
    }

    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        uint32_t r = RES_OK;
        sys.cpu.invalidate_code();  // modules change code memory
        switch (id) {
        case 0x1: r = initialize(cmd[1], cmd[2], cmd[3]); break;
        case 0x2: case 0x3: break;  // CRR: the module hash list; we don't verify
        case 0x4: case 0x9: {
            uint32_t fixed = 0;
            r = load_cro(cmd, fixed);
            cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = r; cmd[2] = fixed;
            return true;
        }
        case 0x5: r = unload_cro(cmd[1]); break;
        case 0x6: case 0x7: {
            Module* m = by_addr(cmd[1]);
            if (!m) { r = 0xD9012C1E; break; }
            m->linked = id == 6;
            relink_all();
            break;
        }
        case 0x8:
            while (mods.size() > 1) unload_cro(mods.back()->base);
            if (!mods.empty() && mods[0]->base != mods[0]->buffer) sys.unmap(mods[0]->base, (mods[0]->size + 0xFFF) & ~0xFFFu);
            mods.clear();
            break;
        default:
            sys.log("ldr:ro: unknown command %08X", cmd[0]);
            r = RES_NOT_IMPLEMENTED;
        }
        cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = r;
        return true;
    }
};

std::shared_ptr<Service> make_ldr_ro_service(System& s) { return std::make_shared<LdrRo>(s, "ldr:ro"); }

} // namespace n3ds
