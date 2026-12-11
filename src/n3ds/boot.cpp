#include <cstdio>
#include <cstdlib>
// Loading a game into memory and starting its main thread, plus the config/shared pages.
#include "n3ds.h"
#include "gpu.h"
#include "dsp.h"
#include "loader.h"
#include <cstring>

namespace n3ds {

bool System::load(const std::string& path, std::string& err) {
    rom = std::make_unique<Rom>();
    if (!rom->open(path, keys_path, err)) return false;
    exh = rom->exh;
    if (const char* d = getenv("KESTREL_3DS_DUMPCODE")) { if (FILE* f = fopen(d, "wb")) { fwrite(rom->code.data(), 1, rom->code.size(), f); fclose(f); } }
    title_id = rom->program_id;
    game_code = rom->product_code;

    // application memory region size from the system mode the game asks for
    static const uint32_t o3ds_modes[6] = {0x04000000, 0x04000000, 0x06000000, 0x05000000, 0x04800000, 0x02000000};
    fcram_app_size = o3ds_modes[std::min<uint32_t>(exh.system_mode, 5)];
    if (new3ds && (exh.system_mode_ext == 1 || exh.system_mode_ext == 3)) fcram_app_size = 0x07C00000;
    if (new3ds && exh.system_mode_ext == 2) fcram_app_size = 0x0B200000;
    fcram_free.clear(); fcram_free.push_back({kFcramPA, fcram_app_size});
    linear_base_va = exh.kernel_version >= 0x022C ? 0x30000000 : 0x14000000;
    if (rom->is_elf) linear_base_va = 0x14000000;

    // code
    if (rom->is_elf) {
        for (auto& s : rom->elf_segs) {
            uint32_t va = s.vaddr & ~kPageMask, end = (s.vaddr + s.memsz + kPageMask) & ~kPageMask;
            for (uint32_t a = va; a < end; a += kPageSize) {
                if (page_table[a >> kPageBits]) continue;
                uint32_t pa = alloc_fcram(kPageSize, true);
                map(a, pa, kPageSize, 7, 0x09);
            }
            write_block(s.vaddr, s.data.data(), s.data.size());
        }
    } else {
        auto map_seg = [&](uint32_t va, const uint8_t* data, uint32_t file_size, uint32_t mem_size, uint32_t perm) {
            if (!mem_size) return;
            uint32_t size = (mem_size + kPageMask) & ~kPageMask;
            uint32_t pa = alloc_fcram(size, true);
            map(va, pa, size, perm, 0x09);
            if (file_size) std::memcpy(phys_ptr(pa), data, file_size);
        };
        const uint8_t* c = rom->code.data();
        uint32_t text_bytes = exh.text_pages * kPageSize, ro_bytes = exh.ro_pages * kPageSize;
        uint32_t data_bytes = std::min<uint32_t>((uint32_t)rom->code.size() - std::min<uint32_t>((uint32_t)rom->code.size(), text_bytes + ro_bytes), exh.data_pages * kPageSize);
        map_seg(exh.text_addr, c, std::min<uint32_t>(text_bytes, (uint32_t)rom->code.size()), text_bytes, 5);
        if (rom->code.size() > text_bytes) map_seg(exh.ro_addr, c + text_bytes, std::min<uint32_t>(ro_bytes, (uint32_t)rom->code.size() - text_bytes), ro_bytes, 1);
        map_seg(exh.data_addr, c + text_bytes + ro_bytes, data_bytes, exh.data_pages * kPageSize + exh.bss_size, 3);
    }
    // main thread stack (ends at 0x10000000)
    uint32_t stack = (std::max<uint32_t>(exh.stack_size, 0x4000) + kPageMask) & ~kPageMask;
    map(0x10000000 - stack, alloc_fcram(stack, true), stack, 3, 0x0B);
    // fixed mappings
    map(0x1F000000, kVramPA, kVramSize, 3, 0x07);
    map(0x1FF00000, kDspPA, kDspSize, 3, 0x07);
    map_host(0x1FF80000, config_page, 0x1000, 1, 0x07);
    map_host(0x1FF81000, shared_page, 0x1000, 1, 0x07);
    tls_area.reset(new uint8_t[0x10000]());
    map_host(0x1FF82000, tls_area.get(), 0x10000, 3, 0x07);

    // config page (kernel 2.56, firmware 11.x, retail)
    config_page[0x02] = 0; config_page[0x03] = 56; config_page[0x04] = 2;
    config_page[0x1C] = 1;                                  // ENVINFO: retail
    uint32_t memtype = fcram_app_size == 0x07C00000 ? 6 : fcram_app_size == 0x0B200000 ? 7 : 0;
    std::memcpy(config_page + 0x30, &memtype, 4);           // APPMEMTYPE
    std::memcpy(config_page + 0x40, &fcram_app_size, 4);    // APPMEMALLOC
    uint32_t sysmem = 0x02C00000, basemem = 0x01400000;
    std::memcpy(config_page + 0x44, &sysmem, 4); std::memcpy(config_page + 0x48, &basemem, 4);  // SYSMEMALLOC, BASEMEMALLOC
    config_page[0x61] = 0; config_page[0x62] = 56; config_page[0x63] = 2;
    // shared page
    shared_page[0x04] = 1;                                  // running on real hardware
    shared_page[0x08] = 2;                                  // MCU hw info
    float slider = 0.0f; std::memcpy(shared_page + 0x80, &slider, 4);
    shared_page[0x85] = 1;                                  // battery: charging / adapter
    update_shared_page();

    gpu = std::make_unique<Gpu>(*this);
    dsp = std::make_unique<Dsp>(*this);
    register_services();

    uint32_t entry = rom->is_elf ? rom->elf_entry : exh.text_addr;
    auto t = create_thread(entry, 0, 0x10000000, exh.priority ? exh.priority : 0x30, 0);
    t->name = "main";
    next_vblank = kFrameTicks;
    log("loaded %s (%s, title %016llx), code %u KB, app memory %u MB, RomFS %s", exh.name, game_code.c_str(),
        (unsigned long long)title_id, (unsigned)(rom->code.size() / 1024), fcram_app_size >> 20, rom->has_romfs ? "yes" : "no");
    return true;
}

// ---------------------------------------------------------------- library applets (HLE)

std::shared_ptr<AptState> apt_state(System& s);

void System::apt_send_to_applet(uint32_t src, uint32_t dst, uint32_t command, const std::vector<uint8_t>& data, KRef h) {
    log("APT: SendParameter %X -> %X command %u (%zu bytes)", src, dst, command, data.size());
    (void)h;
}

void System::apt_start_applet(uint32_t appid, const std::vector<uint8_t>& data, KRef h) {
    log("APT: StartLibraryApplet %X (%zu bytes)", appid, data.size());
    run_applet(appid, data, h);
}

void System::load_shared_font(uint32_t pa) { (void)pa; }

} // namespace n3ds
