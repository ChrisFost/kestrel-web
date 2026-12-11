// fs:USER: archives (game RomFS, save data, extra data, SD card) backed by folders on the host.
// Command layouts from 3dbrew.org "Filesystem services" pages.
#include "services.h"
#include "loader.h"
#include <filesystem>
#include <fstream>

namespace fsys = std::filesystem;

namespace n3ds {

constexpr uint32_t ERR_NOT_FOUND = 0xC8804470, ERR_PATH_NOT_FOUND = 0xC8804478, ERR_EXISTS = 0xC82044BE,
                   ERR_ARCHIVE_NOT_FOUND = 0xC8A04478, ERR_NOT_FORMATTED = 0xC8A04554, ERR_INVALID = 0xE0E046BE;

static std::string utf16_to_utf8(const std::vector<uint16_t>& w) {
    std::string s;
    for (size_t i = 0; i < w.size(); i++) {
        uint32_t c = w[i];
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < w.size()) { c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00); i++; }
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
        else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    }
    return s;
}

struct FsPath {
    uint32_t type = 1;
    std::vector<uint8_t> bin;
    std::string str;   // ASCII/UTF-16 converted to UTF-8
    static FsPath read(System& sys, uint32_t type, uint32_t size, uint32_t addr) {
        FsPath p; p.type = type;
        p.bin.resize(size); if (size) sys.read_block(addr, p.bin.data(), size);
        if (type == 3) p.str.assign((const char*)p.bin.data(), strnlen((const char*)p.bin.data(), size));
        else if (type == 4) { std::vector<uint16_t> w(size / 2); std::memcpy(w.data(), p.bin.data(), w.size() * 2); p.str = utf16_to_utf8(w); }
        return p;
    }
    // safe relative host path (no "..", no leading slash)
    std::string rel() const {
        std::string out, part;
        auto flush = [&]() { if (!part.empty() && part != "." && part != "..") { if (!out.empty()) out += '/'; out += part; } part.clear(); };
        for (char c : str) { if (c == '/' || c == '\\') flush(); else part += c; }
        flush();
        return out;
    }
    uint32_t u32(int i) const { uint32_t v = 0; if (bin.size() >= (size_t)(i + 1) * 4) std::memcpy(&v, &bin[i * 4], 4); return v; }
};

// ---------------------------------------------------------------- archives

struct Archive {
    uint32_t id = 0;
    std::string root;        // host folder ("" = RomFS)
    bool romfs = false;
    bool read_only = false;
    uint32_t not_found = ERR_NOT_FOUND;
};

class FsFile : public Service {
  public:
    FsFile(System& s, std::string host, bool romfs, uint64_t sub_off = 0, uint64_t sub_size = UINT64_MAX)
        : Service(s, "fs-file"), path(std::move(host)), is_romfs(romfs), off0(sub_off), sub(sub_size) {}
    std::string path; bool is_romfs; uint64_t off0, sub;
    uint64_t size() {
        if (is_romfs) return std::min<uint64_t>(sub, sys.rom->romfs_size - off0);
        std::error_code ec; auto s = fsys::file_size(path, ec); return ec ? 0 : s;
    }
    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        switch (id) {
        case 0x0802: { // Read(offset, size, buffer)
            uint64_t off = cmd[1] | ((uint64_t)cmd[2] << 32); uint32_t n = cmd[3], addr = cmd[5];
            uint64_t sz = size();
            uint32_t got = off >= sz ? 0 : (uint32_t)std::min<uint64_t>(n, sz - off);
            std::vector<uint8_t> buf(got);
            if (got) {
                if (is_romfs) sys.rom->read_romfs(off0 + off, buf.data(), got);
                else { std::ifstream f(path, std::ios::binary); f.seekg((std::streamoff)off); f.read((char*)buf.data(), got); }
                sys.write_block(addr, buf.data(), got);
            }
            cmd[0] = ipc_hdr(0x802, 2, 2); cmd[1] = RES_OK; cmd[2] = got; cmd[3] = (n << 4) | 0xC; cmd[4] = addr;
            sys.fs_bytes += got;
            return true;
        }
        case 0x0803: { // Write(offset, size, flags, buffer)
            uint64_t off = cmd[1] | ((uint64_t)cmd[2] << 32); uint32_t n = cmd[3], addr = cmd[6];
            if (is_romfs) { cmd[0] = ipc_hdr(0x803, 2, 2); cmd[1] = 0xC8804465; cmd[2] = 0; return true; }
            std::vector<uint8_t> buf(n); sys.read_block(addr, buf.data(), n);
            { std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out); f.seekp((std::streamoff)off); f.write((const char*)buf.data(), n); }
            cmd[0] = ipc_hdr(0x803, 2, 2); cmd[1] = RES_OK; cmd[2] = n; cmd[3] = (n << 4) | 0xA; cmd[4] = addr;
            return true;
        }
        case 0x0804: { uint64_t s = size(); cmd[0] = ipc_hdr(0x804, 3, 0); cmd[1] = RES_OK; cmd[2] = (uint32_t)s; cmd[3] = (uint32_t)(s >> 32); return true; }
        case 0x0805: { // SetSize
            uint64_t s = cmd[1] | ((uint64_t)cmd[2] << 32);
            if (!is_romfs) { std::error_code ec; fsys::resize_file(path, s, ec); }
            cmd[0] = ipc_hdr(0x805, 1, 0); cmd[1] = RES_OK; return true;
        }
        case 0x0808: case 0x0809: case 0x080A: cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true; // Close / Flush / SetPriority
        case 0x080B: cmd[0] = ipc_hdr(0x80B, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return true;
        case 0x080C: { // OpenLinkFile
            auto f = std::make_shared<FsFile>(sys, path, is_romfs, off0, sub);
            auto s = std::make_shared<KClientSession>(); s->service = f;
            cmd[0] = ipc_hdr(0x80C, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_move_handles(1); cmd[3] = sys.add_handle(s); return true;
        }
        case 0x0801: { // OpenSubFile(offset, size)
            uint64_t o = cmd[1] | ((uint64_t)cmd[2] << 32), n = cmd[3] | ((uint64_t)cmd[4] << 32);
            auto f = std::make_shared<FsFile>(sys, path, is_romfs, off0 + o, n);
            auto s = std::make_shared<KClientSession>(); s->service = f;
            cmd[0] = ipc_hdr(0x801, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_move_handles(1); cmd[3] = sys.add_handle(s); return true;
        }
        default:
            sys.log("fs file: unhandled %08X", cmd[0]);
            cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true;
        }
    }
};

class FsDir : public Service {
  public:
    FsDir(System& s, std::string host) : Service(s, "fs-dir"), path(std::move(host)) {
        std::error_code ec;
        for (auto& e : fsys::directory_iterator(path, ec)) entries.push_back(e);
    }
    std::string path; std::vector<fsys::directory_entry> entries; size_t pos = 0;
    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        if (id == 0x0801) { // Read(count, buffer)
            uint32_t count = cmd[1], addr = cmd[3], n = 0;
            while (n < count && pos < entries.size()) {
                auto& e = entries[pos++];
                uint8_t ent[0x228] = {};
                std::string name = e.path().filename().string();
                // UTF-8 -> UTF-16 (ASCII subset is enough for saves made by games)
                for (size_t i = 0; i < name.size() && i < 0x105; i++) { ent[i * 2] = (uint8_t)name[i]; }
                std::string base = name.substr(0, name.find('.')), ext = name.find('.') != std::string::npos ? name.substr(name.find('.') + 1) : "";
                for (size_t i = 0; i < 8 && i < base.size(); i++) ent[0x20C + i] = (uint8_t)toupper(base[i]);
                for (size_t i = 0; i < 3 && i < ext.size(); i++) ent[0x216 + i] = (uint8_t)toupper(ext[i]);
                ent[0x21A] = 1;
                uint32_t attr = e.is_directory() ? 1 : 0; std::memcpy(ent + 0x21C, &attr, 4);
                std::error_code ec; uint64_t sz = e.is_directory() ? 0 : e.file_size(ec); std::memcpy(ent + 0x220, &sz, 8);
                sys.write_block(addr + n * 0x228, ent, 0x228);
                n++;
            }
            cmd[0] = ipc_hdr(0x801, 2, 2); cmd[1] = RES_OK; cmd[2] = n; cmd[3] = ((count * 0x228) << 4) | 0xC; cmd[4] = addr;
            return true;
        }
        cmd[0] = ipc_hdr(id, 1, 0); cmd[1] = RES_OK; return true; // Close
    }
};

class FsService : public Service {
  public:
    using Service::Service;
    std::map<uint64_t, Archive> archives;
    uint64_t next_arch = 0x100000001ull;
    uint32_t priority = 0;

    std::string base() { return sys.user_dir; }
    std::string tid_hex() { char b[20]; snprintf(b, sizeof b, "%016llx", (unsigned long long)sys.title_id); return b; }

    // returns result; fills archive
    uint32_t open_archive(uint32_t id, const FsPath& p, Archive& a) {
        a.id = id;
        switch (id) {
        case 0x3: a.romfs = true; a.read_only = true; return sys.rom && sys.rom->has_romfs ? RES_OK : ERR_ARCHIVE_NOT_FOUND;
        case 0x4: { // SaveData
            a.root = base() + "/save/" + tid_hex();
            if (!fsys::exists(a.root + "/.formatted")) return ERR_NOT_FORMATTED;
            a.root += "/data";
            return RES_OK;
        }
        case 0x6: case 0x7: { // ExtSaveData (media, lo, hi)
            char b[40]; snprintf(b, sizeof b, "%08x%08x", p.u32(2), p.u32(1));
            a.root = base() + "/extdata/" + b;
            if (!fsys::exists(a.root)) return ERR_ARCHIVE_NOT_FOUND;
            return RES_OK;
        }
        case 0x8: { char b[40]; snprintf(b, sizeof b, "%08x%08x", p.u32(0), p.u32(1)); a.root = base() + "/sysdata/" + b; fsys::create_directories(a.root); return RES_OK; }
        case 0x9: case 0xA: a.root = base() + "/sdmc"; a.not_found = ERR_PATH_NOT_FOUND; fsys::create_directories(a.root); return RES_OK;
        default:
            sys.log("fs: archive %08X not available", id);
            return ERR_ARCHIVE_NOT_FOUND;
        }
    }

    uint32_t open_file(Archive& a, const FsPath& p, uint32_t flags, uint32_t& handle) {
        std::shared_ptr<FsFile> f;
        if (a.romfs) {
            // SelfNCCH file path: binary, first word 0 = RomFS
            if (p.type == 2 && p.u32(0) != 0) { sys.log("fs: SelfNCCH file type %u unsupported", p.u32(0)); return ERR_NOT_FOUND; }
            f = std::make_shared<FsFile>(sys, "", true);
        } else {
            std::string hp = a.root + "/" + p.rel();
            if (!fsys::exists(hp) || fsys::is_directory(hp)) {
                if (flags & 4) { // create
                    fsys::create_directories(fsys::path(hp).parent_path());
                    std::ofstream(hp, std::ios::binary);
                } else return a.not_found;
            }
            f = std::make_shared<FsFile>(sys, hp, false);
        }
        auto s = std::make_shared<KClientSession>(); s->service = f; s->name = "file";
        handle = sys.add_handle(s);
        return RES_OK;
    }

    Archive* arch(uint32_t lo, uint32_t hi) { auto it = archives.find(lo | ((uint64_t)hi << 32)); return it == archives.end() ? nullptr : &it->second; }

    bool handle(Thread&, uint32_t* cmd, uint32_t) override {
        uint16_t id = cmd[0] >> 16;
        auto reply = [&](uint32_t res, uint32_t nout = 0) { cmd[0] = ipc_hdr(id, 1 + nout, 0); cmd[1] = res; };
        switch (id) {
        case 0x0801: case 0x0861: reply(RES_OK); return true; // Initialize / InitializeWithSdkVersion
        case 0x0802: { // OpenFile(transaction, archive lo/hi, path type, size, flags, attr, desc, ptr)
            Archive* a = arch(cmd[2], cmd[3]); if (!a) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[4], cmd[5], cmd[9]);
            uint32_t h = 0, r = open_file(*a, p, cmd[6], h);
            if (sys.verbose || r) sys.log("fs: OpenFile arch %X '%s' flags %X -> %08X", a->id, p.str.c_str(), cmd[6], r);
            cmd[0] = ipc_hdr(0x802, 1, 2); cmd[1] = r; cmd[2] = ipc_move_handles(1); cmd[3] = h; return true;
        }
        case 0x0803: { // OpenFileDirectly
            FsPath ap = FsPath::read(sys, cmd[3], cmd[4], cmd[10]);
            FsPath fp = FsPath::read(sys, cmd[5], cmd[6], cmd[12]);
            Archive a; uint32_t r = open_archive(cmd[2], ap, a);
            uint32_t h = 0;
            if (!r) r = open_file(a, fp, cmd[7], h);
            if (sys.verbose || r) sys.log("fs: OpenFileDirectly arch %X '%s' -> %08X", cmd[2], fp.str.c_str(), r);
            cmd[0] = ipc_hdr(0x803, 1, 2); cmd[1] = r; cmd[2] = ipc_move_handles(1); cmd[3] = h; return true;
        }
        case 0x0804: { // DeleteFile(transaction, archive, path type, size, desc, ptr)
            Archive* a = arch(cmd[2], cmd[3]); if (!a || a->read_only) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[4], cmd[5], cmd[7]);
            std::error_code ec; bool ok = fsys::remove(a->root + "/" + p.rel(), ec);
            reply(ok ? RES_OK : a->not_found); return true;
        }
        case 0x0805: { // RenameFile
            Archive* a = arch(cmd[2], cmd[3]); Archive* b = arch(cmd[6], cmd[7]); if (!a || !b) { reply(ERR_INVALID); return true; }
            FsPath p1 = FsPath::read(sys, cmd[4], cmd[5], cmd[11]), p2 = FsPath::read(sys, cmd[8], cmd[9], cmd[13]);
            std::error_code ec; fsys::rename(a->root + "/" + p1.rel(), b->root + "/" + p2.rel(), ec);
            reply(ec ? a->not_found : RES_OK); return true;
        }
        case 0x0806: case 0x0807: { // DeleteDirectory(Recursively)
            Archive* a = arch(cmd[2], cmd[3]); if (!a) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[4], cmd[5], cmd[7]);
            std::error_code ec;
            if (id == 0x0807) fsys::remove_all(a->root + "/" + p.rel(), ec); else fsys::remove(a->root + "/" + p.rel(), ec);
            reply(ec ? a->not_found : RES_OK); return true;
        }
        case 0x0808: { // CreateFile(transaction, archive, path type, size, attr, filesize lo/hi, desc, ptr)
            Archive* a = arch(cmd[2], cmd[3]); if (!a || a->read_only) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[4], cmd[5], cmd[10]);
            std::string hp = a->root + "/" + p.rel();
            if (fsys::exists(hp)) { reply(ERR_EXISTS); return true; }
            fsys::create_directories(fsys::path(hp).parent_path());
            { std::ofstream f(hp, std::ios::binary); }
            std::error_code ec; fsys::resize_file(hp, cmd[7] | ((uint64_t)cmd[8] << 32), ec);
            if (sys.verbose) sys.log("fs: CreateFile '%s' size %u", p.str.c_str(), cmd[7]);
            reply(RES_OK); return true;
        }
        case 0x0809: { // CreateDirectory
            Archive* a = arch(cmd[2], cmd[3]); if (!a || a->read_only) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[4], cmd[5], cmd[8]);
            std::string hp = a->root + "/" + p.rel();
            if (fsys::exists(hp)) { reply(0xC82044B9); return true; }
            fsys::create_directories(hp); reply(RES_OK); return true;
        }
        case 0x080A: { // RenameDirectory
            Archive* a = arch(cmd[2], cmd[3]); Archive* b = arch(cmd[6], cmd[7]); if (!a || !b) { reply(ERR_INVALID); return true; }
            FsPath p1 = FsPath::read(sys, cmd[4], cmd[5], cmd[11]), p2 = FsPath::read(sys, cmd[8], cmd[9], cmd[13]);
            std::error_code ec; fsys::rename(a->root + "/" + p1.rel(), b->root + "/" + p2.rel(), ec);
            reply(ec ? a->not_found : RES_OK); return true;
        }
        case 0x080B: { // OpenDirectory(archive, path type, size, desc, ptr)
            Archive* a = arch(cmd[1], cmd[2]); if (!a || a->romfs) { reply(ERR_INVALID); return true; }
            FsPath p = FsPath::read(sys, cmd[3], cmd[4], cmd[6]);
            std::string hp = a->root + "/" + p.rel();
            if (!fsys::is_directory(hp)) { cmd[0] = ipc_hdr(0x80B, 1, 2); cmd[1] = a->not_found; cmd[2] = 0; cmd[3] = 0; return true; }
            auto d = std::make_shared<FsDir>(sys, hp);
            auto s = std::make_shared<KClientSession>(); s->service = d;
            cmd[0] = ipc_hdr(0x80B, 1, 2); cmd[1] = RES_OK; cmd[2] = ipc_move_handles(1); cmd[3] = sys.add_handle(s); return true;
        }
        case 0x080C: { // OpenArchive(id, path type, size, desc, ptr)
            FsPath p = FsPath::read(sys, cmd[2], cmd[3], cmd[5]);
            Archive a; uint32_t r = open_archive(cmd[1], p, a);
            if (sys.verbose || r) sys.log("fs: OpenArchive %X -> %08X", cmd[1], r);
            if (r) { cmd[0] = ipc_hdr(0x80C, 1, 0); cmd[1] = r; return true; }
            uint64_t h = next_arch++;
            archives[h] = a;
            cmd[0] = ipc_hdr(0x80C, 3, 0); cmd[1] = RES_OK; cmd[2] = (uint32_t)h; cmd[3] = (uint32_t)(h >> 32); return true;
        }
        case 0x080D: reply(RES_OK); return true; // ControlArchive (commit save data)
        case 0x080E: archives.erase(cmd[1] | ((uint64_t)cmd[2] << 32)); reply(RES_OK); return true; // CloseArchive
        case 0x0812: { cmd[0] = ipc_hdr(0x812, 3, 0); cmd[1] = RES_OK; cmd[2] = 0x40000000; cmd[3] = 0; return true; } // GetFreeBytes
        case 0x0814: case 0x0815: { // GetSdmcArchiveResource / GetNandArchiveResource
            cmd[0] = ipc_hdr(id, 5, 0); cmd[1] = RES_OK; cmd[2] = 0x200; cmd[3] = 0x8000; cmd[4] = 0x80000; cmd[5] = 0x40000; return true;
        }
        case 0x0817: case 0x0818: cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return true; // IsSdmcDetected / Writable
        case 0x0821: cmd[0] = ipc_hdr(id, 2, 0); cmd[1] = RES_OK; cmd[2] = 2; return true; // CardSlotIsInserted? / GetMediaType: game card
        case 0x0845: { // GetFormatInfo(archive id, path type, size, desc, ptr) -> total size, dirs, files, duplicate
            // a save that was never formatted must say so: the game then formats it (answering "fine" made
            // Ultra Sun report "The saved game data is corrupted")
            uint32_t arch = cmd[1];
            std::string info;
            if (arch == 0x4) info = base() + "/save/" + tid_hex() + "/.formatted";
            else if (arch == 0x6 || arch == 0x7) {
                FsPath p = FsPath::read(sys, cmd[2], cmd[3], cmd[5]);
                char b[40]; snprintf(b, sizeof b, "%08x%08x", p.u32(2), p.u32(1));
                info = base() + "/extdata/" + b + "/.formatinfo";
                if (!fsys::exists(base() + "/extdata/" + b)) { reply(ERR_ARCHIVE_NOT_FOUND); return true; }
            }
            if (arch == 0x4 && !fsys::exists(info)) { reply(ERR_NOT_FORMATTED); return true; }
            uint32_t v[4] = {0x80000, 10, 10, 0};
            if (!info.empty()) { std::ifstream f(info); f >> v[0] >> v[1] >> v[2] >> v[3]; }
            cmd[0] = ipc_hdr(0x845, 5, 0); cmd[1] = RES_OK; cmd[2] = v[0]; cmd[3] = v[1]; cmd[4] = v[2]; cmd[5] = v[3] & 1; return true;
        }
        case 0x084C: { // FormatSaveData(archive id, path type, size, blocks, dirs, files, dir buckets, file buckets, duplicate, desc, ptr)
            std::string root = base() + "/save/" + tid_hex();
            std::error_code ec; fsys::remove_all(root + "/data", ec);
            fsys::create_directories(root + "/data");
            std::ofstream(root + "/.formatted") << cmd[4] * 512 << " " << cmd[5] << " " << cmd[6] << " " << (cmd[9] & 1) << "\n";
            sys.log("fs: formatted save data (%u blocks, %u dirs, %u files)", cmd[4], cmd[5], cmd[6]);
            reply(RES_OK); return true;
        }
        case 0x0851: { // CreateExtSaveData(info: media, lo, hi ...)
            char b[40]; snprintf(b, sizeof b, "%08x%08x", cmd[3], cmd[2]);
            fsys::create_directories(base() + "/extdata/" + b);
            sys.log("fs: created extdata %s", b);
            reply(RES_OK); return true;
        }
        case 0x0852: { char b[40]; snprintf(b, sizeof b, "%08x%08x", cmd[3], cmd[2]); std::error_code ec; fsys::remove_all(base() + "/extdata/" + b, ec); reply(RES_OK); return true; }
        case 0x0856: case 0x0857: reply(RES_OK); return true; // CreateSystemSaveData / Delete
        case 0x0862: priority = cmd[1]; reply(RES_OK); return true;
        case 0x0863: cmd[0] = ipc_hdr(0x863, 2, 0); cmd[1] = RES_OK; cmd[2] = priority; return true;
        case 0x0849: { // GetArchiveResource(media)
            cmd[0] = ipc_hdr(0x849, 5, 0); cmd[1] = RES_OK; cmd[2] = 0x200; cmd[3] = 0x8000; cmd[4] = 0x80000; cmd[5] = 0x40000; return true;
        }
        case 0x0830: { // ObsoletedGetExtSaveDataFormatInfo? answer not found
            reply(ERR_ARCHIVE_NOT_FOUND); return true;
        }
        default:
            sys.log("fs: unhandled %08X", cmd[0]);
            reply(RES_OK, 1); cmd[2] = 0; return true;
        }
    }
};

std::shared_ptr<Service> make_fs_service(System& s) { return std::make_shared<FsService>(s, "fs:USER"); }

} // namespace n3ds
