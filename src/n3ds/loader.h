// 3DS game images: NCSD (.3ds/.cci), NCCH (.cxi), and ELF test programs.
// Encrypted retail NCCH content is decrypted on the fly with AES-128-CTR using the player's own keys
// (aes_keys.txt). Formats from 3dbrew.org (NCSD, NCCH, ExHeader, ExeFS, RomFS/IVFC).
#pragma once
#include "n3ds.h"
#include <cstdint>
#include <string>
#include <vector>

namespace n3ds {

struct AesKey { uint8_t b[16]; bool ok = false; };

struct Rom {
    ~Rom();
    bool open(const std::string& path, const std::string& keys_file, std::string& err);

    std::string path;
    bool is_elf = false;
    ExHeaderInfo exh;
    std::vector<uint8_t> code;          // text + ro + data, page aligned, ready to map (NCCH)
    struct Seg { uint32_t vaddr, memsz; std::vector<uint8_t> data; uint32_t flags; };
    std::vector<Seg> elf_segs; uint32_t elf_entry = 0;

    // RomFS (IVFC level 3 data, as the game's SelfNCCH archive presents it)
    bool has_romfs = false;
    uint64_t romfs_size = 0;
    bool read_romfs(uint64_t off, void* dst, uint64_t n);
    std::vector<uint8_t> exefs_file(const std::string& name);
    std::string product_code;
    uint64_t program_id = 0;
    bool encrypted = false;
    // write a decrypted copy of the executable NCCH (header, ExHeader, ExeFS; RomFS left out) for debugging
    bool dump_decrypted(const std::string& out, std::string& err);

  private:
    int fd = -1;
    uint64_t ncch_off = 0;              // byte offset of the main NCCH in the file
    uint8_t ncch_hdr[0x200] = {};
    uint8_t exheader[0x800] = {};
    uint64_t exefs_off = 0, exefs_size = 0;   // absolute file offsets
    uint64_t romfs_off = 0, romfs_total = 0;  // absolute
    uint64_t romfs_l3 = 0;                    // absolute offset of level 3 data
    AesKey key_primary, key_secondary;
    uint8_t ctr_base[16] = {};
    bool pread_all(uint64_t off, void* dst, uint64_t n);
    bool read_crypt(uint64_t abs_off, void* dst, uint64_t n, uint64_t region_off, int type, const AesKey& key);
    bool load_ncch(std::string& err, const std::string& keys_file);
    bool load_elf(std::string& err);
};

bool blz_decompress(std::vector<uint8_t>& buf);

} // namespace n3ds
