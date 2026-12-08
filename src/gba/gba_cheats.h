// GBA cheat devices: CodeBreaker (plain and encrypted), GameShark v1/v2 (GSA), Action Replay v3 /
// GameShark SP (PAR v3), both encrypted and already-decrypted, plus Kestrel's own "AAAAAAAA:VV" raw writes.
// One cheat = all of its lines; the device is picked from a prefix ("GS:", "GSRAW:", "AR:", "ARRAW:", "CB:")
// or guessed from how plausible the decrypted lines look. Codes run once per frame (no hook is needed).
// Code formats follow the publicly documented device formats (as also implemented by mGBA and VBA-M).
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace gba {

struct CheatOp {
    enum Kind : uint8_t { ASSIGN, INDIRECT, AND_, OR_, ADD_, IF_EQ, IF_NE, IF_LT, IF_GT, IF_LE, IF_GE, IF_ULT, IF_UGT, IF_AND, IF_NAND, NEVER, NOP };
    Kind kind = ASSIGN;
    uint8_t width = 1;             // bytes
    uint32_t addr = 0, operand = 0;
    uint32_t count = 1;            // writes: how many times (address/operand step each time)
    uint32_t addr_step = 0, op_step = 0;
    int skip = 0, else_skip = 0;   // conditions: ops skipped when false / else-block length
    bool cond() const { return kind >= IF_EQ && kind <= NEVER; }
};

struct CheatRomPatch { uint32_t addr; uint16_t value; };

class CheatCompiler {
public:
    enum Device { AUTO, CB, GS, GS_RAW, AR, AR_RAW };
    std::vector<CheatOp> ops;
    std::vector<CheatRomPatch> patches;
    std::string error;

    // `rom_size` is used to judge plausible addresses while guessing the device
    bool compile(const std::string& text, uint32_t rom_size) {
        rom_size_ = rom_size ? rom_size : 0x2000000;
        Device dev = AUTO;
        std::vector<std::pair<std::string, std::string>> lines; // hex groups per line
        std::vector<std::string> raw;
        std::string t;
        for (char c : text) t += (c == ',' || c == ';' || c == '\r') ? '\n' : c;
        // tokens
        std::vector<std::string> toks; std::string cur;
        auto flush = [&]() { if (!cur.empty()) toks.push_back(cur); cur.clear(); };
        for (char c : t) { if (c == ' ' || c == '\t' || c == '\n' || c == '-') flush(); else cur += c; }
        flush();
        // "AR:0123ABCD ..." -> "AR:" + "0123ABCD"
        for (size_t i = 0; i < toks.size(); i++) {
            size_t c = toks[i].find(':');
            if (c != std::string::npos && c > 0 && c != 8 && c + 1 < toks[i].size()) { // (8 digits before ':' = a raw address)
                std::string rest = toks[i].substr(c + 1); toks[i] = toks[i].substr(0, c + 1); toks.insert(toks.begin() + i + 1, rest);
            }
        }
        auto ishex = [](const std::string& s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }); };
        for (size_t i = 0; i < toks.size(); i++) {
            std::string k = toks[i]; std::string up; for (char c : k) up += (char)toupper((unsigned char)c);
            if (up.back() == ':' || !ishex(up)) {
                std::string p = up; if (!p.empty() && p.back() == ':') p.pop_back();
                if (p == "CB" || p == "CODEBREAKER") { dev = CB; continue; }
                if (p == "GS" || p == "GS1" || p == "GSV1" || p == "GS2" || p == "GSA") { dev = GS; continue; }
                if (p == "GSRAW") { dev = GS_RAW; continue; }
                if (p == "AR" || p == "AR3" || p == "PAR" || p == "PAR3" || p == "ARV3" || p == "GSSP" || p == "GS3") { dev = AR; continue; }
                if (p == "ARRAW" || p == "PARRAW") { dev = AR_RAW; continue; }
                if (up.find(':') != std::string::npos) { raw.push_back(up); continue; }
                error = "not a code: " + k; return false;
            }
            if (up.size() == 16) { lines.push_back({up.substr(0, 8), up.substr(8)}); continue; }
            if (up.size() == 12) { lines.push_back({up.substr(0, 8), up.substr(8)}); continue; }
            if (up.size() == 8 && i + 1 < toks.size() && ishex(toks[i + 1]) && (toks[i + 1].size() == 8 || toks[i + 1].size() == 4)) {
                std::string v; for (char c : toks[i + 1]) v += (char)toupper((unsigned char)c);
                lines.push_back({up, v}); i++; continue;
            }
            error = "not a code: " + k; return false;
        }
        for (auto& r : raw) if (!add_raw(r)) return false;
        if (lines.empty()) { if (raw.empty()) { error = "no code"; return false; } return true; }
        bool all12 = std::all_of(lines.begin(), lines.end(), [](auto& l) { return l.second.size() == 4; });
        bool all16 = std::all_of(lines.begin(), lines.end(), [](auto& l) { return l.second.size() == 8; });
        if (!all12 && !all16) { error = "mixed code lengths"; return false; }
        std::vector<std::pair<uint32_t, uint32_t>> v;
        for (auto& l : lines) v.push_back({(uint32_t)strtoul(l.first.c_str(), nullptr, 16), (uint32_t)strtoul(l.second.c_str(), nullptr, 16)});
        if (all12) { if (dev != AUTO && dev != CB) { error = "12-digit codes are CodeBreaker"; return false; } dev = CB; }
        else if (dev == CB) { error = "CodeBreaker codes have 12 digits"; return false; }
        if (dev == AUTO) dev = guess(v);
        device = dev;
        reset_state();
        for (auto& [a, b] : v) {
            bool ok = dev == CB ? add_cb(a, (uint16_t)b) : (dev == GS || dev == GS_RAW) ? add_gs(a, b, dev == GS) : add_ar(a, b, dev == AR);
            if (!ok) { if (error.empty()) error = "unsupported code line"; return false; }
        }
        if (block_ >= 0) end_block();
        return true;
    }
    Device device = AUTO;

    // ---- the cipher (TEA) shared by GameShark v1/v2 and Action Replay v3
    static void tea_decrypt(uint32_t& a, uint32_t& b, const uint32_t s[4]) {
        uint32_t sum = 0xC6EF3720;
        for (int i = 0; i < 32; i++) {
            b -= ((a << 4) + s[2]) ^ (a + sum) ^ ((a >> 5) + s[3]);
            a -= ((b << 4) + s[0]) ^ (b + sum) ^ ((b >> 5) + s[1]);
            sum -= 0x9E3779B9;
        }
    }
    static void tea_encrypt(uint32_t& a, uint32_t& b, const uint32_t s[4]) {
        uint32_t sum = 0;
        for (int i = 0; i < 32; i++) {
            sum += 0x9E3779B9;
            a += ((b << 4) + s[0]) ^ (b + sum) ^ ((b >> 5) + s[1]);
            b += ((a << 4) + s[2]) ^ (a + sum) ^ ((a >> 5) + s[3]);
        }
    }
    static constexpr uint32_t kGsSeeds[4] = {0x09F4FBBD, 0x9681884A, 0x352027E9, 0xF3DEE5A7};
    static constexpr uint32_t kArSeeds[4] = {0x7AA9648F, 0x7FAE6994, 0xC0EFAAD5, 0x42712C57};

private:
    uint32_t rom_size_ = 0x2000000;
    uint32_t seeds_[4]{};
    int pending_ = -1;           // op waiting for its second line
    int pending_list_ = 0;       // remaining addresses / halfwords for list codes
    int pending_patch_ = -1;     // AR patch waiting for its value line
    int block_ = -1;             // AR block condition being filled
    // CodeBreaker encryption state
    uint32_t cb_master_ = 0, cb_rng_ = 0, cb_seeds_[4]{};
    uint8_t cb_table_[0x30]{};

    void reset_state() { seeds_[0] = seeds_[1] = seeds_[2] = seeds_[3] = 0; pending_ = -1; pending_list_ = 0; pending_patch_ = -1; block_ = -1; cb_master_ = 0; }

    bool add_raw(const std::string& s) {
        size_t c = s.find(':');
        std::string a = s.substr(0, c), v = s.substr(c + 1);
        if (a.size() != 8 || v.empty() || v.size() > 8) { error = "raw codes look like 02024EA4:63"; return false; }
        CheatOp o; o.addr = (uint32_t)strtoul(a.c_str(), nullptr, 16); o.operand = (uint32_t)strtoul(v.c_str(), nullptr, 16);
        o.width = v.size() <= 2 ? 1 : v.size() <= 4 ? 2 : 4;
        ops.push_back(o); return true;
    }

    // ---- plausibility, used to tell GameShark from Action Replay and encrypted from plain
    int real(uint32_t a) const {
        uint32_t r = a >> 24, o = a & 0xFFFFFF;
        if (r == 2) return o < 0x40000 ? 0x20 : -0x20;
        if (r == 3) return o < 0x8000 ? 0x20 : -0x20;
        if (r == 4) return o < 0x400 ? 0x10 : -0x20;
        if (r == 5 || r == 7) return o < 0x400 ? 0x10 : -0x20;
        if (r == 6) return o < 0x18000 ? 0x10 : -0x20;
        if (r >= 8 && r <= 0xD) return (a & 0x1FFFFFF) < rom_size_ ? 0x10 : -0x20;
        return -0x40;
    }
    static uint32_t par_addr(uint32_t x) { return (x & 0xFFFFF) | ((x << 4) & 0x0F000000); }
    int gs_score(uint32_t a, uint32_t b) const {
        if (b == 0x001DC0DE) return 0x100;
        if (a == 0xDEADFACE) return 0x80;
        uint32_t ad = a & 0x0FFFFFFF;
        switch (a >> 28) {
        case 0: return 0x20 - ((b & 0xFFFFFF00) ? 0x10 : 0) + real(ad);
        case 1: return 0x20 - ((b & 0xFFFF0000) ? 0x10 : 0) + real(ad);
        case 2: return 0x20 + real(ad);
        case 3: return 0x10 - ((a & 0x0FFF0000) ? 0x20 : 0);
        case 6: return 0x20 - ((b & 0xCFFF0000) ? 0x10 : 0) + ((a & 0x0F000000) ? -0x20 : 0);
        case 8: return 0x10;
        case 0xD: return 0x20 - ((b & 0xFFCF0000) ? 0x10 : 0) + real(ad);
        case 0xE: return 0x20 + real(b) - ((a & 0x0F000000) ? 0x10 : 0);
        case 0xF: return 0x20 - ((b & 0xFFFF0000) ? 0x10 : 0);
        }
        return -0x40;
    }
    int ar_score(uint32_t a, uint32_t b) const {
        if (b == 0x001DC0DE) return 0x100;
        if (a == 0xDEADFACE && !(b & 0xFFFF0000)) return 0x100;
        if (!a) {
            switch (b & 0xFE000000) {
            case 0x80000000: case 0x82000000: case 0x84000000: return 0x40 + real(par_addr(b));
            case 0x18000000: case 0x1A000000: case 0x1C000000: case 0x1E000000: return 0x40;
            case 0x00000000: case 0x08000000: case 0x10000000: case 0x12000000: case 0x14000000: case 0x40000000: case 0x60000000:
                return (b & 0x01000000) ? 0 : 0x40;
            }
            return 0;
        }
        if ((a >> 24) == 0xC4) return 0x30;
        int wbits = (int)((a & 0x06000000) >> 22); // 0, 8, 16, 24 -> 8/16/32/false
        if (a & 0x38000000) {
            if (wbits >= 24) return 0;
            return 0x20 - ((b & ~((1u << (8 << ((a >> 25) & 3))) - 1)) && wbits < 16 ? 0x10 : 0) + real(par_addr(a));
        }
        if ((a & 0x01000000) && (a & 0xFE000000) != 0xC6000000) return -0x40;
        if ((a & 0xC0000000) == 0xC0000000) return 0x10;
        return 0x20 + real(par_addr(a));
    }
    Device guess(const std::vector<std::pair<uint32_t, uint32_t>>& v) const {
        long long sc[4] = {0, 0, 0, 0}; // GS, GS_RAW, AR, AR_RAW
        for (auto [a, b] : v) {
            uint32_t x = a, y = b; tea_decrypt(x, y, kGsSeeds); sc[0] += gs_score(x, y);
            sc[1] += gs_score(a, b);
            x = a; y = b; tea_decrypt(x, y, kArSeeds); sc[2] += ar_score(x, y);
            sc[3] += ar_score(a, b);
        }
        // ties: Action Replay v3 (the format most Gen 3 code lists use) wins
        const Device order[4] = {AR, GS, AR_RAW, GS_RAW}; const int idx[4] = {2, 0, 3, 1};
        Device best = AR; long long bs = -(1LL << 40);
        for (int k = 0; k < 4; k++) if (sc[idx[k]] > bs) { bs = sc[idx[k]]; best = order[k]; }
        return best;
    }

    CheatOp& push(CheatOp::Kind k, int w, uint32_t addr, uint32_t operand) {
        CheatOp o; o.kind = k; o.width = (uint8_t)w; o.addr = addr; o.operand = operand;
        ops.push_back(o); return ops.back();
    }
    static uint32_t mask(int w) { return w >= 4 ? 0xFFFFFFFFu : ((1u << (w * 8)) - 1); }

    // ---- GameShark v1/v2
    static void gs_reseed(uint32_t* s, uint16_t params, const uint8_t* t1, const uint8_t* t2) {
        int s0 = params >> 8, s1 = params & 0xFF;
        for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) s[y] = (s[y] << 8) | (uint8_t)(t1[(s0 + x) & 0xFF] + t2[(s1 + y) & 0xFF]);
    }
    bool add_gs(uint32_t a, uint32_t b, bool enc) {
        if (seeds_[0] == 0 && seeds_[1] == 0) std::copy(kGsSeeds, kGsSeeds + 4, seeds_);
        if (enc) tea_decrypt(a, b, seeds_);
        if (pending_list_ > 0) { // 3-type list: more addresses
            uint32_t val = ops[pending_].operand;
            for (uint32_t ad : {a, b}) if (pending_list_ > 0) { push(CheatOp::ASSIGN, 4, ad, val); pending_list_--; }
            return true;
        }
        if (b == 0x001DC0DE) return true; // game id
        uint32_t ad = a & 0x0FFFFFFF;
        switch (a >> 28) {
        case 0: push(CheatOp::ASSIGN, 1, ad, b & 0xFF); return true;
        case 1: push(CheatOp::ASSIGN, 2, ad, b & 0xFFFF); return true;
        case 2: push(CheatOp::ASSIGN, 4, ad, b); return true;
        case 3: { // 3000cccc vvvvvvvv, then the addresses two per line
            CheatOp o; o.kind = CheatOp::NOP; o.operand = b; ops.push_back(o); // holds the value for the next lines
            pending_ = (int)ops.size() - 1; pending_list_ = (int)(a & 0xFFFF);
            return true;
        }
        case 6: patches.push_back({0x08000000u | ((a & 0xFFFFFF) << 1), (uint16_t)b}); return true;
        case 8: error = "GameShark button codes are not supported"; return false;
        case 0xD: {
            if (a == 0xDEADFACE) { gs_reseed(seeds_, (uint16_t)b, kGsT1, kGsT2); return true; }
            static const CheatOp::Kind k[4] = {CheatOp::IF_EQ, CheatOp::IF_NE, CheatOp::IF_LE, CheatOp::IF_GE};
            push(k[(b >> 20) & 3], 2, ad, b & 0xFFFF).skip = 1; return true;
        }
        case 0xE: push(CheatOp::IF_EQ, 2, b & 0x0FFFFFFF, a & 0xFFFF).skip = (int)((a >> 16) & 0xFF); return true;
        case 0xF: return true; // hook / master code
        }
        error = "unknown GameShark code type"; return false;
    }

    // ---- Action Replay v3
    void end_block() {
        CheatOp& c = ops[block_]; int size = (int)ops.size() - block_ - 1;
        if (c.skip) c.else_skip = size - c.skip; else c.skip = size;
        block_ = -1;
    }
    bool add_ar(uint32_t a, uint32_t b, bool enc) {
        if (seeds_[0] == 0 && seeds_[1] == 0) std::copy(kArSeeds, kArSeeds + 4, seeds_);
        if (enc) tea_decrypt(a, b, seeds_);
        if (pending_patch_ >= 0) { patches[pending_patch_].value = (uint16_t)a; pending_patch_ = -1; return true; }
        if (pending_ >= 0) { // fill: value + steps
            CheatOp& o = ops[pending_];
            o.operand = a & mask(o.width);
            o.op_step = b >> 24; o.count = (b >> 16) & 0xFF; o.addr_step = (b & 0xFFFF) * o.width;
            if (!o.count) o.count = 1;
            pending_ = -1; return true;
        }
        if (b == 0x001DC0DE) return true;
        if (a == 0xDEADFACE) { gs_reseed(seeds_, (uint16_t)b, kArT1, kArT2); return true; }
        if (a == 0) { // specials
            switch (b & 0xFF000000) {
            case 0x00000000: return true; // end
            case 0x08000000: return true; // slowdown: ignored
            case 0x10000000: case 0x12000000: case 0x14000000: error = "Action Replay button codes are not supported"; return false;
            case 0x18000000: case 0x1A000000: case 0x1C000000: case 0x1E000000:
                patches.push_back({0x08000000u | ((b & 0xFFFFFF) << 1), 0}); pending_patch_ = (int)patches.size() - 1; return true;
            case 0x40000000: if (block_ >= 0) { end_block(); return true; } error = "ENDIF without IF"; return false;
            case 0x60000000: if (block_ >= 0) { ops[block_].skip = (int)ops.size() - block_ - 1; return true; } error = "ELSE without IF"; return false;
            case 0x80000000: case 0x82000000: case 0x84000000: {
                int w = 1 << ((b >> 25) & 3);
                push(CheatOp::ASSIGN, w, par_addr(b), 0); pending_ = (int)ops.size() - 1; return true;
            }
            }
            error = "unknown Action Replay special code"; return false;
        }
        if ((a >> 24) == 0xC4) return true; // hook (master code)
        int w = 1 << ((a >> 25) & 3);
        if (a & 0x38000000) { // condition
            uint32_t act = a & 0xC0000000;
            if (act == 0xC0000000) { error = "Action Replay 'disable' codes are not supported"; return false; }
            static const CheatOp::Kind k[8] = {CheatOp::NEVER, CheatOp::IF_EQ, CheatOp::IF_NE, CheatOp::IF_LT, CheatOp::IF_GT, CheatOp::IF_ULT, CheatOp::IF_UGT, CheatOp::IF_AND};
            CheatOp::Kind kind = w > 4 ? CheatOp::NEVER : k[(a >> 27) & 7];
            CheatOp& o = push(kind, w > 4 ? 0 : w, par_addr(a), b & mask(w > 4 ? 4 : w));
            if (act == 0) o.skip = 1;
            else if (act == 0x40000000) o.skip = 2;
            else { if (block_ >= 0) end_block(); o.skip = 0; block_ = (int)ops.size() - 1; }
            return true;
        }
        if ((a & 0x01000000) && (a & 0xFE000000) != 0xC6000000) { error = "unknown Action Replay code"; return false; }
        switch (a & 0xC0000000) {
        case 0x00000000: {
            CheatOp& o = push(CheatOp::ASSIGN, w, par_addr(a), b & mask(w));
            o.addr_step = w; if (w < 4) o.count = (b >> (w * 8)) + 1;
            return true;
        }
        case 0x40000000: {
            CheatOp& o = push(CheatOp::INDIRECT, w, par_addr(a), b & mask(w));
            if (w < 4) o.addr_step = (b >> (w * 8)) * w; // offset added to the pointer
            return true;
        }
        case 0x80000000: push(CheatOp::ADD_, w, par_addr(a), b & mask(w)); return true;
        default: { // C6/C7: I/O register writes
            int ww = (int)((a >> 24) & 1) + 1;
            push(CheatOp::ASSIGN, ww, 0x04000000u | (a & 0xFFFFFF), b & mask(ww)); return true;
        }
        }
    }

    // ---- CodeBreaker
    static void cb_load(uint8_t* buf, uint32_t a, uint16_t b) { buf[0] = a >> 24; buf[1] = a >> 16; buf[2] = a >> 8; buf[3] = a; buf[4] = b >> 8; buf[5] = (uint8_t)b; }
    static void cb_store(const uint8_t* buf, uint32_t& a, uint16_t& b) { a = (uint32_t)buf[0] << 24 | buf[1] << 16 | buf[2] << 8 | buf[3]; b = (uint16_t)(buf[4] << 8 | buf[5]); }
    void cb_decrypt(uint32_t& a, uint16_t& b) {
        uint8_t buf[6]; cb_load(buf, a, b);
        for (int i = 0x2F; i >= 0; i--) { // undo the bit shuffle
            int ox = i >> 3, oy = cb_table_[i] >> 3, bx = i & 7, by = cb_table_[i] & 7;
            int x = (buf[ox] >> bx) & 1, y = (buf[oy] >> by) & 1;
            buf[ox] = (uint8_t)((buf[ox] & ~(1 << bx)) | (y << bx));
            buf[oy] = (uint8_t)((buf[oy] & ~(1 << by)) | (x << by));
        }
        cb_store(buf, a, b); a ^= cb_seeds_[0]; b ^= (uint16_t)cb_seeds_[1];
        cb_load(buf, a, b);
        for (int i = 0; i < 5; i++) buf[i] ^= (uint8_t)((cb_master_ >> 8) ^ buf[i + 1]);
        buf[5] ^= (uint8_t)(cb_master_ >> 8);
        for (int i = 5; i > 0; i--) buf[i] ^= (uint8_t)(cb_master_ ^ buf[i - 1]);
        buf[0] ^= (uint8_t)cb_master_;
        cb_store(buf, a, b); a ^= cb_seeds_[2]; b ^= (uint16_t)cb_seeds_[3];
    }
    uint32_t cb_rand() {
        uint32_t r1 = cb_rng_ * 0x41C64E6D + 0x3039, r2 = r1 * 0x41C64E6D + 0x3039, r3 = r2 * 0x41C64E6D + 0x3039;
        cb_rng_ = r3;
        return ((r1 << 14) & 0xC0000000) | ((r2 >> 1) & 0x3FFF8000) | ((r3 >> 16) & 0x7FFF);
    }
    static uint32_t ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
    uint32_t cb_swap_index() { // a random number below 0x30, by the device's own long division
        uint32_t roll = cb_rand(), count = 0x30;
        if (roll == count) roll = 0;
        if (roll < count) return roll;
        uint32_t bit = 1;
        while (count < 0x10000000 && count < roll) { count <<= 4; bit <<= 4; }
        while (count < 0x80000000 && count < roll) { count <<= 1; bit <<= 1; }
        uint32_t m;
        for (;;) {
            m = 0;
            if (roll >= count) roll -= count;
            if (roll >= count >> 1) { roll -= count >> 1; m |= ror(bit, 1); }
            if (roll >= count >> 2) { roll -= count >> 2; m |= ror(bit, 2); }
            if (roll >= count >> 3) { roll -= count >> 3; m |= ror(bit, 3); }
            if (!roll || !(bit >> 4)) break;
            bit >>= 4; count >>= 4;
        }
        m &= 0xE0000000;
        if (!m || !(bit & 7)) return roll;
        if (m & ror(bit, 3)) roll += count >> 3;
        if (m & ror(bit, 2)) roll += count >> 2;
        if (m & ror(bit, 1)) roll += count >> 1;
        return roll;
    }
    void cb_reseed(uint32_t a, uint16_t b) {
        cb_rng_ = (b & 0xFF) ^ 0x1111;
        for (int i = 0; i < 0x30; i++) cb_table_[i] = (uint8_t)i;
        for (int i = 0; i < 0x50; i++) { uint32_t x = cb_swap_index(), y = cb_swap_index(); std::swap(cb_table_[x % 0x30], cb_table_[y % 0x30]); }
        cb_rng_ = 0x4EFAD1C3;
        for (uint32_t i = 0; i < ((a >> 24) & 0xF); i++) cb_rng_ = cb_rand();
        cb_seeds_[2] = cb_rand(); cb_seeds_[3] = cb_rand();
        cb_rng_ = (uint32_t)(b >> 8) ^ 0xF254;
        for (uint32_t i = 0; i < (uint32_t)(b >> 8); i++) cb_rng_ = cb_rand();
        cb_seeds_[0] = cb_rand(); cb_seeds_[1] = cb_rand();
        cb_master_ = a;
    }
    bool add_cb(uint32_t a, uint16_t b) {
        if (cb_master_) cb_decrypt(a, b);
        if (pending_ >= 0) {
            if (pending_list_ > 0) { // 5-type: halfwords (byte-swapped) written one after another
                auto sw = [](uint32_t h) { return ((h >> 8) | (h << 8)) & 0xFFFF; };
                uint32_t hw[3] = {a >> 16, a & 0xFFFF, b};
                for (uint32_t h : hw) {
                    if (pending_list_ <= 0) break;
                    CheatOp& last = ops[pending_];
                    if (last.count == 0) { last.operand = sw(h); last.count = 1; }
                    else { uint32_t nxt = last.addr + 2; push(CheatOp::ASSIGN, 2, nxt, sw(h)); pending_ = (int)ops.size() - 1; }
                    pending_list_--;
                }
                if (pending_list_ <= 0) pending_ = -1;
                return true;
            }
            CheatOp& o = ops[pending_]; // 4-type slide: count, address step, value step
            o.count = a & 0xFFFF; o.addr_step = b; o.op_step = a >> 16; pending_ = -1;
            if (!o.count) o.count = 1;
            return true;
        }
        uint32_t ad = a & 0x0FFFFFFF;
        switch (a >> 28) {
        case 0x0: case 0x1: return true; // game id / hook
        case 0x2: push(CheatOp::OR_, 2, ad, b); return true;
        case 0x3: push(CheatOp::ASSIGN, 1, ad, b & 0xFF); return true;
        case 0x4: push(CheatOp::ASSIGN, 2, ad, b); pending_ = (int)ops.size() - 1; return true;
        case 0x5: { CheatOp& o = push(CheatOp::ASSIGN, 2, ad, 0); o.count = 0; pending_ = (int)ops.size() - 1; pending_list_ = b; if (!b) { o.count = 1; pending_ = -1; } return true; }
        case 0x6: push(CheatOp::AND_, 2, ad, b); return true;
        case 0x7: push(CheatOp::IF_EQ, 2, ad, b).skip = 1; return true;
        case 0x8: push(CheatOp::ASSIGN, 2, ad & ~1u, b); return true;
        case 0x9: cb_reseed(a, b); return true;
        case 0xA: push(CheatOp::IF_NE, 2, ad, b).skip = 1; return true;
        case 0xB: push(CheatOp::IF_GT, 2, ad, b).skip = 1; return true;
        case 0xC: push(CheatOp::IF_LT, 2, ad, b).skip = 1; return true;
        case 0xD:
            if (ad == 0x20) { push(CheatOp::IF_NAND, 2, 0x04000130, b).skip = 1; return true; } // if these buttons are held
            error = "unsupported CodeBreaker D code"; return false;
        case 0xE: push(CheatOp::ADD_, 2, ad, b); return true;
        case 0xF: push(CheatOp::IF_AND, 2, ad, b).skip = 1; return true;
        }
        return false;
    }

    // reseed tables of the two TEA devices (from the devices' firmware, as documented by emulator authors)
    static const uint8_t kGsT1[256], kGsT2[256], kArT1[256], kArT2[256];
};

// Runs compiled cheats once per frame. Mem needs read(addr, width) and write(addr, width, value).
template <class Mem>
inline void run_cheat_ops(const std::vector<CheatOp>& ops, Mem& m) {
    size_t else_at = 0, end_at = 0; bool in_else = false;
    for (size_t i = 0; i < ops.size(); i++) {
        const CheatOp& c = ops[i];
        if (c.kind == CheatOp::NOP) continue;
        bool cond = true;
        if (c.cond()) {
            uint32_t v = c.width ? m.read(c.addr, c.width) : 0, o = c.operand;
            int32_t sv = c.width == 1 ? (int8_t)v : c.width == 2 ? (int16_t)v : (int32_t)v;
            int32_t so = c.width == 1 ? (int8_t)o : c.width == 2 ? (int16_t)o : (int32_t)o;
            switch (c.kind) {
            case CheatOp::IF_EQ: cond = v == o; break;
            case CheatOp::IF_NE: cond = v != o; break;
            case CheatOp::IF_LT: cond = sv < so; break;
            case CheatOp::IF_GT: cond = sv > so; break;
            case CheatOp::IF_LE: cond = sv <= so; break;
            case CheatOp::IF_GE: cond = sv >= so; break;
            case CheatOp::IF_ULT: cond = v < o; break;
            case CheatOp::IF_UGT: cond = v > o; break;
            case CheatOp::IF_AND: cond = (v & o) != 0; break;
            case CheatOp::IF_NAND: cond = (v & o) == 0; break;
            default: cond = false;
            }
        } else {
            uint32_t addr = c.addr, op = c.operand;
            if (c.kind == CheatOp::INDIRECT) { addr = m.read(c.addr, 4) + c.addr_step; m.write(addr, c.width, op); }
            else for (uint32_t n = 0; n < c.count; n++) {
                uint32_t v = op;
                if (c.kind == CheatOp::AND_) v = m.read(addr, c.width) & op;
                else if (c.kind == CheatOp::OR_) v = m.read(addr, c.width) | op;
                else if (c.kind == CheatOp::ADD_) v = m.read(addr, c.width) + op;
                m.write(addr, c.width, v);
                addr += c.addr_step; op += c.op_step;
            }
        }
        if (in_else && i == else_at) { i = end_at; in_else = false; continue; }
        if (c.cond()) {
            if (!cond) i += c.skip;
            else if (c.else_skip > 0) { else_at = i + c.skip; end_at = else_at + c.else_skip; in_else = true; }
        }
    }
}

} // namespace gba
