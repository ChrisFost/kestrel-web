#include <cstdio>
#include "loader.h"
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include "aes128.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
// web build: the game file stays in the browser (a File/Blob read in a worker); "js:" paths read through this
EM_JS(int, js_3ds_read, (double off, int n, void* dst), { return Module.k3Read(off, n, dst); });
#endif
#include <sstream>
#include <unistd.h>

namespace n3ds {

static uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t le64(const uint8_t* p) { return le32(p) | ((uint64_t)le32(p + 4) << 32); }

Rom::~Rom() { if (fd >= 0) close(fd); }


bool Rom::pread_all(uint64_t off, void* dst, uint64_t n) {
    uint8_t* d = (uint8_t*)dst;
#ifdef __EMSCRIPTEN__
    if (fd == -2) {
        while (n) {
            int chunk = n > (1u << 24) ? (1 << 24) : (int)n;
            int got = js_3ds_read((double)off, chunk, d);
            if (got <= 0) return false;
            d += got; off += got; n -= got;
        }
        return true;
    }
#endif
    while (n) {
        ssize_t got = pread(fd, d, n, (off_t)off);
        if (got <= 0) return false;
        d += got; off += got; n -= got;
    }
    return true;
}

// ---------------------------------------------------------------- keys

static bool parse_hex(const std::string& s, uint8_t* out, int n) {
    if ((int)s.size() < n * 2) return false;
    for (int i = 0; i < n; i++) {
        unsigned v; if (sscanf(s.c_str() + i * 2, "%2x", &v) != 1) return false; out[i] = (uint8_t)v;
    }
    return true;
}

struct KeyFile {
    AesKey keyx[0x40], keyy[0x40], normal[0x40];
    AesKey generator;
    bool load(const std::string& path) {
        std::ifstream f(path);
        if (!f) return false;
        std::string line;
        while (std::getline(f, line)) {
            line.erase(std::remove_if(line.begin(), line.end(), [](char c) { return c == '\r' || c == ' ' || c == '\t'; }), line.end());
            if (line.empty() || line[0] == '#') continue;
            auto eq = line.find('='); if (eq == std::string::npos) continue;
            std::string name = line.substr(0, eq), val = line.substr(eq + 1);
            std::transform(name.begin(), name.end(), name.begin(), ::tolower);
            if (name == "generator") { generator.ok = parse_hex(val, generator.b, 16); continue; }
            unsigned slot; char kind[16] = {};
            if (sscanf(name.c_str(), "slot0x%2x%15s", &slot, kind) == 2 && slot < 0x40) {
                std::string k = kind;
                AesKey* dst = k == "keyx" ? &keyx[slot] : k == "keyy" ? &keyy[slot] : k == "keyn" ? &normal[slot] : nullptr;
                if (dst) dst->ok = parse_hex(val, dst->b, 16);
            }
        }
        return true;
    }
};

// 128-bit helpers, big-endian byte order as the hardware key scrambler uses
static void rol128(uint8_t* k, int n) {
    uint8_t t[16];
    int bytes = n / 8, bits = n % 8;
    for (int i = 0; i < 16; i++) {
        uint8_t a = k[(i + bytes) % 16], b = k[(i + bytes + 1) % 16];
        t[i] = bits ? (uint8_t)((a << bits) | (b >> (8 - bits))) : a;
    }
    std::memcpy(k, t, 16);
}
static void add128(uint8_t* a, const uint8_t* b) {
    int carry = 0;
    for (int i = 15; i >= 0; i--) { int s = a[i] + b[i] + carry; a[i] = (uint8_t)s; carry = s >> 8; }
}
// NormalKey = ROL((ROL(KeyX, 2) XOR KeyY) + C, 87)
static AesKey scramble(const AesKey& x, const AesKey& y, const AesKey& c) {
    AesKey k; std::memcpy(k.b, x.b, 16);
    rol128(k.b, 2);
    for (int i = 0; i < 16; i++) k.b[i] ^= y.b[i];
    add128(k.b, c.b);
    rol128(k.b, 87);
    k.ok = true;
    return k;
}

// ---------------------------------------------------------------- AES-CTR

static void ctr_add(uint8_t* ctr, uint64_t blocks) {
    for (int i = 15; i >= 0 && blocks; i--) {
        uint64_t s = (uint64_t)ctr[i] + (blocks & 0xFF);
        ctr[i] = (uint8_t)s;
        blocks = (blocks >> 8) + (s >> 8);
    }
}

bool Rom::read_crypt(uint64_t abs_off, void* dst, uint64_t n, uint64_t region_off, int type, const AesKey& key) {
    if (!encrypted) return pread_all(abs_off, dst, n);
    uint64_t rel = abs_off - region_off;
    uint64_t start = rel & ~15ull, pre = rel - start;
    std::vector<uint8_t> buf(pre + n + 16);
    uint64_t len = (pre + n + 15) & ~15ull;
    if (!pread_all(region_off + start, buf.data(), len)) {
        // the tail of the file may be shorter than the rounded length
        std::memset(buf.data(), 0, buf.size());
        if (!pread_all(region_off + start, buf.data(), pre + n)) return false;
    }
    uint8_t ctr[16]; std::memcpy(ctr, ctr_base, 16); ctr[8] = (uint8_t)type;
    ctr_add(ctr, start / 16);
    aes::ctr_xcrypt(key.b, ctr, buf.data(), (size_t)len);
    std::memcpy(dst, buf.data() + pre, n);
    return true;
}

// ---------------------------------------------------------------- BLZ (reverse LZSS) used for compressed .code

bool blz_decompress(std::vector<uint8_t>& buf) {
    size_t in_size = buf.size();
    if (in_size < 8) return false;
    uint32_t bottom = le32(&buf[in_size - 8]);
    uint32_t add = le32(&buf[in_size - 4]);
    uint32_t hdr = bottom >> 24, comp = bottom & 0xFFFFFF;
    if (comp > in_size || hdr > comp) return false;
    size_t out_size = in_size + add;
    buf.resize(out_size);
    size_t src = in_size - hdr, dst = out_size, stop = in_size - comp;
    while (src > stop) {
        uint8_t flags = buf[--src];
        for (int i = 0; i < 8; i++) {
            if (src <= stop) break;
            if (flags & 0x80) {
                if (src < 2) return false;
                src -= 2;
                uint32_t seg = buf[src] | (buf[src + 1] << 8);
                uint32_t len = (seg >> 12) + 3, disp = (seg & 0xFFF) + 3;
                for (uint32_t j = 0; j < len; j++) {
                    if (dst == 0 || dst + disp - 1 >= out_size) return false;
                    dst--; buf[dst] = buf[dst + disp];
                }
            } else {
                if (dst == 0) return false;
                buf[--dst] = buf[--src];
            }
            flags <<= 1;
        }
    }
    return true;
}

// ---------------------------------------------------------------- NCCH

bool Rom::open(const std::string& p, const std::string& keys_file, std::string& err) {
    path = p;
#ifdef __EMSCRIPTEN__
    if (p.rfind("js:", 0) == 0) fd = -2; else
#endif
    fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0 && fd != -2) { err = "cannot open " + p; return false; }
    uint8_t head[0x200];
    if (!pread_all(0, head, 0x200)) { err = "file too small"; return false; }
    if (std::memcmp(head, "\x7F" "ELF", 4) == 0) return load_elf(err);
    uint8_t ncsd[0x200];
    if (!pread_all(0, ncsd, 0x200)) { err = "read error"; return false; }
    if (std::memcmp(ncsd + 0x100, "NCSD", 4) == 0) {
        ncch_off = (uint64_t)le32(ncsd + 0x120) * 0x200;    // partition 0 = executable content
    } else if (std::memcmp(ncsd + 0x100, "NCCH", 4) == 0) {
        ncch_off = 0;
    } else { err = "not a 3DS game image (no NCSD/NCCH header)"; return false; }
    return load_ncch(err, keys_file);
}

bool Rom::load_ncch(std::string& err, const std::string& keys_file) {
    if (!pread_all(ncch_off, ncch_hdr, 0x200) || std::memcmp(ncch_hdr + 0x100, "NCCH", 4) != 0) { err = "bad NCCH header"; return false; }
    const uint8_t* flags = ncch_hdr + 0x188;
    program_id = le64(ncch_hdr + 0x118);
    product_code.assign((const char*)ncch_hdr + 0x150, strnlen((const char*)ncch_hdr + 0x150, 16));
    encrypted = !(flags[7] & 0x04);
    uint16_t version = ncch_hdr[0x112] | (ncch_hdr[0x113] << 8);
    // counter: partition id, big-endian, then content type at byte 8
    for (int i = 0; i < 8; i++) ctr_base[i] = ncch_hdr[0x108 + 7 - i];
    if (version == 1) { err = "NCCH version 1 (dev) images are not supported"; return false; }
    if (encrypted) {
        if (flags[7] & 0x20) { err = "this game uses seed encryption (needs seeddb); not supported yet"; return false; }
        if (flags[7] & 0x01) { err = "fixed-key (dev/system) encryption is not supported"; return false; }
        KeyFile kf;
        std::vector<std::string> tries;
        if (!keys_file.empty()) tries.push_back(keys_file);
        bool loaded = false;
        for (auto& t : tries) if (kf.load(t)) { loaded = true; break; }
        if (!loaded) { err = "this game is encrypted: put your aes_keys.txt next to Kestrel's 3DS folder (keys from your own 3DS)"; return false; }
        if (!kf.generator.ok) {
            // the key scrambler constant (3dbrew "AES Registers")
            static const uint8_t c[16] = {0x1F, 0xF9, 0xE9, 0xAA, 0xC5, 0xFE, 0x04, 0x08, 0x02, 0x45, 0x91, 0xDC, 0x5D, 0x52, 0x76, 0x8A};
            std::memcpy(kf.generator.b, c, 16); kf.generator.ok = true;
        }
        AesKey keyy; std::memcpy(keyy.b, ncch_hdr, 16); keyy.ok = true;
        if (!kf.keyx[0x2C].ok) { err = "aes_keys.txt has no slot0x2CKeyX"; return false; }
        key_primary = scramble(kf.keyx[0x2C], keyy, kf.generator);
        int slot2 = 0x2C;
        switch (flags[3]) { case 0x00: slot2 = 0x2C; break; case 0x01: slot2 = 0x25; break; case 0x0A: slot2 = 0x18; break; case 0x0B: slot2 = 0x1B; break; default: break; }
        if (!kf.keyx[slot2].ok) { char b[80]; snprintf(b, sizeof b, "aes_keys.txt has no slot0x%02XKeyX (needed by this game)", slot2); err = b; return false; }
        key_secondary = scramble(kf.keyx[slot2], keyy, kf.generator);
    }
    // ExHeader
    uint32_t exh_size = le32(ncch_hdr + 0x180);
    if (exh_size < 0x400) { err = "no ExHeader (not an executable)"; return false; }
    if (!read_crypt(ncch_off + 0x200, exheader, 0x800, ncch_off + 0x200, 1, key_primary)) { err = "cannot read ExHeader"; return false; }
    // sanity check: the decrypted exheader's program id must match the NCCH header
    if (le64(exheader + 0x200) != program_id && le64(exheader + 0x200) != 0) {
        err = "ExHeader did not decrypt correctly (wrong keys?)"; return false;
    }
    std::memcpy(exh.name, exheader, 8);
    exh.compressed = exheader[0x0D] & 1;
    exh.text_addr = le32(exheader + 0x10); exh.text_pages = le32(exheader + 0x14); exh.text_size = le32(exheader + 0x18);
    exh.stack_size = le32(exheader + 0x1C);
    exh.ro_addr = le32(exheader + 0x20); exh.ro_pages = le32(exheader + 0x24); exh.ro_size = le32(exheader + 0x28);
    exh.data_addr = le32(exheader + 0x30); exh.data_pages = le32(exheader + 0x34); exh.data_size = le32(exheader + 0x38);
    exh.bss_size = le32(exheader + 0x3C);
    exh.save_size = (uint32_t)le64(exheader + 0x1C0);
    exh.program_id = le64(exheader + 0x200);
    exh.system_mode_ext = exheader[0x20D] & 0xF;
    exh.system_mode = exheader[0x20E] >> 4;
    exh.priority = exheader[0x20F];
    exh.extdata_id = le64(exheader + 0x230);
    for (int i = 0; i < 28; i++) {
        uint32_t d = le32(exheader + 0x370 + i * 4);
        if ((d & 0xFE000000) == 0xFC000000) exh.kernel_version = d & 0xFFFF;
    }
    // ExeFS
    exefs_off = ncch_off + (uint64_t)le32(ncch_hdr + 0x1A0) * 0x200;
    exefs_size = (uint64_t)le32(ncch_hdr + 0x1A4) * 0x200;
    if (!exefs_size) { err = "no ExeFS"; return false; }
    code = exefs_file(".code");
    if (code.empty()) { err = "ExeFS has no .code (or it did not decrypt)"; return false; }
    if (exh.compressed && !blz_decompress(code)) { err = "could not decompress .code"; return false; }
    // RomFS
    uint32_t rf = le32(ncch_hdr + 0x1B0), rs = le32(ncch_hdr + 0x1B4);
    if (rf && rs && !(flags[7] & 0x02)) {
        romfs_off = ncch_off + (uint64_t)rf * 0x200; romfs_total = (uint64_t)rs * 0x200;
        uint8_t ivfc[0x60];
        if (read_crypt(romfs_off, ivfc, 0x60, romfs_off, 3, key_secondary) && std::memcmp(ivfc, "IVFC", 4) == 0) {
            uint32_t master = le32(ivfc + 0x08);
            uint64_t l3size = le64(ivfc + 0x44);
            uint32_t l3block = le32(ivfc + 0x4C);
            uint64_t bs = 1ull << l3block;
            romfs_l3 = romfs_off + ((0x60 + master + bs - 1) & ~(bs - 1));
            romfs_size = l3size;
            has_romfs = true;
        }
    }
    return true;
}

std::vector<uint8_t> Rom::exefs_file(const std::string& name) {
    std::vector<uint8_t> out;
    if (is_elf || !exefs_size) return out;
    uint8_t hdr[0x200];
    if (!read_crypt(exefs_off, hdr, 0x200, exefs_off, 2, key_primary)) return out;
    for (int i = 0; i < 10; i++) {
        const uint8_t* e = hdr + i * 16;
        char n[9] = {}; std::memcpy(n, e, 8);
        if (name != n) continue;
        uint32_t off = le32(e + 8), size = le32(e + 12);
        out.resize(size);
        // .code uses the secondary key; icon/banner/logo use the primary key
        const AesKey& k = (name == ".code") ? key_secondary : key_primary;
        if (!read_crypt(exefs_off + 0x200 + off, out.data(), size, exefs_off, 2, k)) out.clear();
        return out;
    }
    return out;
}

bool Rom::dump_decrypted(const std::string& out, std::string& err) {
    if (is_elf) { err = "not an NCCH image"; return false; }
    uint64_t rel_exefs = exefs_off - ncch_off;
    std::vector<uint8_t> img(rel_exefs + exefs_size, 0);
    std::memcpy(img.data(), ncch_hdr, 0x200);
    img[0x188 + 7] |= 0x04 | 0x02;                       // NoCrypto, NoRomFS
    std::memset(img.data() + 0x1B0, 0, 0x10);            // RomFS offset/size/hash size
    std::memcpy(img.data() + 0x200, exheader, 0x800);
    uint8_t hdr[0x200];
    if (!read_crypt(exefs_off, hdr, 0x200, exefs_off, 2, key_primary)) { err = "cannot read ExeFS header"; return false; }
    std::memcpy(img.data() + rel_exefs, hdr, 0x200);
    for (int i = 0; i < 10; i++) {
        const uint8_t* e = hdr + i * 16;
        if (!e[0]) continue;
        char n[9] = {}; std::memcpy(n, e, 8);
        uint32_t off = le32(e + 8), size = le32(e + 12);
        if (rel_exefs + 0x200 + off + size > img.size()) continue;
        std::vector<uint8_t> f = exefs_file(n);
        if (f.size() == size) std::memcpy(img.data() + rel_exefs + 0x200 + off, f.data(), size);
    }
    FILE* fp = fopen(out.c_str(), "wb");
    if (!fp) { err = "cannot write " + out; return false; }
    fwrite(img.data(), 1, img.size(), fp); fclose(fp);
    return true;
}

bool Rom::read_romfs(uint64_t off, void* dst, uint64_t n) {
    if (!has_romfs || off > romfs_size) return false;
    if (off + n > romfs_size) { std::memset((uint8_t*)dst + (romfs_size - off), 0, off + n - romfs_size); n = romfs_size - off; }
    return read_crypt(romfs_l3 + off, dst, n, romfs_off, 3, key_secondary);
}

// ---------------------------------------------------------------- ELF test programs

bool Rom::load_elf(std::string& err) {
    is_elf = true;
    uint8_t eh[52];
    if (!pread_all(0, eh, 52)) { err = "short ELF"; return false; }
    if (eh[4] != 1 || eh[18] != 40) { err = "not a 32-bit ARM ELF"; return false; }
    elf_entry = le32(eh + 24);
    uint32_t phoff = le32(eh + 28); uint16_t phentsize = eh[42] | (eh[43] << 8), phnum = eh[44] | (eh[45] << 8);
    for (int i = 0; i < phnum; i++) {
        uint8_t ph[32];
        if (!pread_all(phoff + i * phentsize, ph, 32)) { err = "bad program header"; return false; }
        if (le32(ph) != 1) continue; // PT_LOAD
        Seg s; s.vaddr = le32(ph + 8); s.memsz = le32(ph + 20); s.flags = le32(ph + 24);
        uint32_t filesz = le32(ph + 16), off = le32(ph + 4);
        s.data.resize(filesz);
        if (filesz && !pread_all(off, s.data.data(), filesz)) { err = "bad segment"; return false; }
        elf_segs.push_back(std::move(s));
    }
    std::strcpy(exh.name, "ELFTEST");
    exh.priority = 0x30; exh.stack_size = 0x10000; exh.program_id = 0x000400000FF00000ull;
    product_code = "CTR-P-TEST";
    program_id = exh.program_id;
    // homebrew RomFS: a file next to the ELF named <name>.romfs (raw level-3 image)
    std::string rpath = path.substr(0, path.rfind('.')) + ".romfs";
    int rfd = ::open(rpath.c_str(), O_RDONLY);
    if (rfd >= 0) {
        close(fd); fd = rfd; encrypted = false; romfs_l3 = 0; romfs_off = 0;
        romfs_size = (uint64_t)lseek(fd, 0, SEEK_END); has_romfs = true;
    }
    return true;
}

} // namespace n3ds
