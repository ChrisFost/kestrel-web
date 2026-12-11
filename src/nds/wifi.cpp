// DS wireless: see wifi.h
#include "wifi.h"
#include "nds.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nds {

// ------------------------------------------------------------------------------------------- the air
int WifiAir::attach(Wifi* w) {
    w->air = this; w->air_id = (int)nodes.size(); w->rxq.clear(); w->rx_busy = false;
    nodes.push_back(w);
    for (Wifi* n : nodes) n->air_us = 0;   // everyone starts the shared clock together
    return w->air_id;
}

void WifiAir::send(const WifiFrame& f) {
    std::lock_guard<std::mutex> g(mu);
    for (Wifi* n : nodes) if (n->air_id != f.from) pend.emplace_back(n->air_id, f);
}
void WifiAir::ack(int to, uint32_t id) {
    std::lock_guard<std::mutex> g(mu);
    pend_ack.emplace_back(to, id);
}
void WifiAir::deliver() {
    std::lock_guard<std::mutex> g(mu);
    for (auto& p : pend) nodes[p.first]->hear(p.second);
    for (auto& a : pend_ack) nodes[a.first]->acked_id = a.second;
    pend.clear(); pend_ack.clear();
}

// ------------------------------------------------------------------------------------------- helpers
static bool mac_eq(const uint8_t* a, const uint16_t* r) {
    for (int i = 0; i < 3; i++) if ((uint16_t)(a[i * 2] | a[i * 2 + 1] << 8) != r[i]) return false;
    return true;
}
static int popcount16(uint32_t v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }
static uint16_t fc_of(const WifiFrame& f) { return f.data.size() >= 2 ? (uint16_t)(f.data[0] | f.data[1] << 8) : 0; }

void Wifi::reset() {
    std::memset(reg, 0, sizeof reg); std::memset(ram, 0, sizeof ram); std::memset(bb, 0, sizeof bb); std::memset(rf, 0, sizeof rf);
    usec = 0; sub = 0; seqno = 0; cmd_tick = 0; irq_level = 0;
    R(0x000) = 0x1440;            // W_ID: original DS
    R(0x03C) = 0x0200;            // W_POWERSTATE: powered down
    R(0x214) = 9;                 // W_RF_STATUS: idle/off
    R(0x19C) = 0x0046;
    R(0x02C) = 0x0707;            // W_TX_RETRYLIMIT
    R(0x050) = 0x4000; R(0x052) = 0x4800;
    R(0x0D0) = 0x0401; R(0x0E0) = 0x0008; R(0x0BC) = 1;
    R(0x0B0) = 0x0010;
    wake_left = 0;
    tx_phase = TX_IDLE; tx_slot = 0; tx_addr = 0; tx_next = 0; tx_retries = 0; tx_count = 0; acked_id = 0;
    mp_mask = mp_replied = 0; beacon_pending = false;
    rxq.clear(); rx_busy = false;
    bb[0x00] = 0x6D;              // baseband chip id
    bb[0x5D] = 0x01;
    const char* e = getenv("KESTREL_WIFILOG"); log = e ? (uint32_t)atoi(e) : 0;
}

void Wifi::irq(int bit) { R(0x010) |= (uint16_t)(1u << bit); update_irq(); }
void Wifi::update_irq() {
    uint16_t lv = R(0x010) & R(0x012);
    if (lv && !irq_level) sys->raise_irq(false, 24);   // the ARM7 sees an edge only
    irq_level = lv;
}

int Wifi::channel() const {
    // our generated firmware puts 0x1C00+channel into RF[5] for every channel (see NDS::build_firmware)
    uint32_t v = rf[5];
    if ((v & 0xFF00) == 0x1C00 && (v & 0xFF) >= 1 && (v & 0xFF) <= 14) return (int)(v & 0xFF);
    return 0;
}

// ------------------------------------------------------------------------------------------- registers
uint16_t Wifi::read16(uint32_t a) {
    uint32_t off = a & 0x7FFE;
    if (off >= 0x4000 && off < 0x6000) { uint32_t i = off - 0x4000; return (uint16_t)(ram[i] | ram[i + 1] << 8); }
    bool mirror = off >= 0x1000;
    off &= 0xFFE;
    uint16_t v = R(off);
    switch (off) {
    case 0x15E: v = 0; break;              // W_BB_BUSY
    case 0x180: v = 0; break;              // W_RF_BUSY
    case 0x0F8: v = (uint16_t)usec; break; // W_US_COUNT0..3
    case 0x0FA: v = (uint16_t)(usec >> 16); break;
    case 0x0FC: v = (uint16_t)(usec >> 32); break;
    case 0x0FE: v = (uint16_t)(usec >> 48); break;
    case 0x044: v = (uint16_t)(rand() & 0x7FF); break; // W_RANDOM
    case 0x060: if (!mirror) v = rxbuf_read(); break;
    case 0x0B0: v = R(0x0B0) | 0x10; break;
    default:
        // statistics counters clear when read
        if (!mirror && ((off >= 0x1B0 && off <= 0x1BE) || off == 0x1C0 || off == 0x1C4 || (off >= 0x1D0 && off <= 0x1DE))) R(off) = 0;
        break;
    }
    if (log & 1) fprintf(stderr, "WIFI%d R %03X = %04X  pc7=%08X\n", air_id, off, v, sys->arm7().r[15]);
    return v;
}

uint16_t Wifi::rxbuf_read() {
    uint32_t addr = R(0x058) & 0x1FFE;
    uint16_t v = M16(addr);
    uint32_t end = R(0x052) & 0x1FFE, begin = R(0x050) & 0x1FFE;
    addr = (addr + 2) & 0x1FFE;
    if (addr == end) addr = begin;
    if (R(0x062) && addr == (R(0x062) & 0x1FFEu)) {
        addr += (R(0x064) & 0xFFF) * 2;
        if (addr >= end) addr += begin - end;
        addr &= 0x1FFE;
    }
    R(0x058) = (uint16_t)addr;
    if (R(0x05C)) { if (--R(0x05C) == 0) irq(9); }
    return v;
}

void Wifi::write16(uint32_t a, uint16_t v) {
    uint32_t off = a & 0x7FFE;
    if (off >= 0x4000 && off < 0x6000) { uint32_t i = off - 0x4000; ram[i] = v & 0xFF; ram[i + 1] = v >> 8; return; }
    if (off >= 0x1000) return;  // mirrors are read-only
    if (log & 1) fprintf(stderr, "WIFI%d W %03X = %04X  pc7=%08X t=%llu\n", air_id, off, v, sys->arm7().r[15], (unsigned long long)air_us);
    switch (off) {
    case 0x000: case 0x044: case 0x054: case 0x098: case 0x0B0: case 0x0B6: case 0x0B8:
    case 0x15C: case 0x15E: case 0x180: case 0x19C: case 0x214: case 0x268: return;  // read-only
    case 0x004: { // W_MODE_RST
        uint16_t old = R(off);
        if (v & 0x2000) { R(0x056) = 0; R(0x0C0) = 0; R(0x0C4) = 0; R(0x1A4) = 0; R(0x278) = 0x000F; }
        if (v & 0x4000) {
            R(0x006) = 0; R(0x008) = 0; R(0x00A) = 0; R(0x018) = 0; R(0x01A) = 0; R(0x01C) = 0;
            R(0x020) = 0; R(0x022) = 0; R(0x024) = 0; R(0x028) = 0; R(0x02A) = 0; R(0x02C) = 0x0707;
            R(0x02E) = 0; R(0x050) = 0x4000; R(0x052) = 0x4800; R(0x084) = 0; R(0x0BC) = 1; R(0x0D0) = 0x0401;
            R(0x0D4) = 1; R(0x0E0) = 8; R(0x0EC) = 0x3F03; R(0x194) = 0; R(0x198) = 0; R(0x1A2) = 1; R(0x224) = 3; R(0x230) = 0x47;
        }
        if ((v & 1) && !(old & 1)) { R(0x034) = 2; R(0x19C) = 0x46; R(0x214) = 9; R(0x27C) = 5; }
        if (!(v & 1) && (old & 1)) R(0x27C) = 0xA;
        R(off) = v & 0x9FFF;
        return;
    }
    case 0x010: R(0x010) &= ~v; update_irq(); return;     // W_IF acknowledge
    case 0x012: R(0x012) = v; update_irq(); return;
    case 0x21C: R(0x010) |= v & ~0x0400; update_irq(); return; // W_IF_SET
    case 0x030: // W_RXCNT
        if (v & 1) R(0x054) = R(0x056) & 0xFFF;
        if (v & 0x80) { R(0x098) = R(0x094); R(0x094) = 0; }
        R(off) = v & 0xFF0E;
        return;
    case 0x040: // W_POWERFORCE
        R(off) = v & 0x8001;
        if ((v & 0x8000) && (v & 1)) {
            R(0x034) = 2; R(0x03C) = 0x0200; R(0x0B0) = 0; R(0x214) = 9; R(0x19C) = 0x46; wake_left = 0;
            tx_phase = TX_IDLE; rx_busy = false;
        }
        return;
    case 0x03C: // W_POWERSTATE: bit 1 = wake up request; bit 9 (read) = powered down
        R(off) = (uint16_t)((R(off) & 0x0300) | (v & 0x0003));
        if ((v & 2) && (R(0x03C) & 0x0200)) wake_left = 100; // the RF chip takes a moment to come up
        return;
    case 0x056: R(off) = v & 0xFFF; return;
    case 0x058: R(off) = v & 0x1FFE; return;
    case 0x05A: R(off) = v & 0xFFF; return;
    case 0x062: R(off) = v & 0x1FFE; return;
    case 0x064: R(off) = v & 0xFFF; return;
    case 0x068: R(off) = v & 0x1FFE; return;
    case 0x074: R(off) = v & 0x1FFE; return;
    case 0x076: R(off) = v & 0xFFF; return;
    case 0x08C: R(off) = v & 0x3FF; return;
    case 0x090: // W_TXBUF_CMD: may be armed only while W_CMD_COUNT runs
        if ((v & 0x8000) && !R(0x118)) v &= 0x7FFF;
        R(off) = v; return;
    case 0x0AC: R(0x0B0) &= ~(v & 0xF); return;          // W_TXREQ_RESET
    case 0x0AE: R(0x0B0) |= v & 0xF; return;             // W_TXREQ_SET
    case 0x0B4: // W_TXBUF_RESET
        if (v & 1) R(0x0A0) &= 0x7FFF;
        if (v & 2) R(0x090) &= 0x7FFF;
        if (v & 4) R(0x0A4) &= 0x7FFF;
        if (v & 8) R(0x0A8) &= 0x7FFF;
        if (v & 0x40) R(0x098) &= 0x7FFF;
        if (v & 0x80) R(0x094) &= 0x7FFF;
        return;
    case 0x0EA: // W_US_COMPARECNT
        R(off) = v & 1;
        if (v & 2) beacon_irq(true);
        return;
    case 0x0F0: R(off) = v & 0xFC00; return;
    case 0x158: { // W_BB_CNT
        int idx = v & 0xFF, dir = v >> 12;
        if (dir == 5) { if (idx != 0 && idx != 0x5D) bb[idx] = (uint8_t)R(0x15A); }
        else if (dir == 6) R(0x15C) = bb[idx];
        R(off) = v; return;
    }
    case 0x17C: R(off) = v; rf_write(); return;          // W_RF_DATA2 starts the transfer
    case 0x060: return;
    case 0x0F8: usec = (usec & ~0xFFFFull) | v; return;
    case 0x0FA: usec = (usec & ~0xFFFF0000ull) | (uint64_t)v << 16; return;
    case 0x0FC: usec = (usec & ~0xFFFF00000000ull) | (uint64_t)v << 32; return;
    case 0x0FE: usec = (usec & 0xFFFFFFFFFFFFull) | (uint64_t)v << 48; return;
    case 0x070: { // W_TXBUF_WR_DATA
        uint32_t addr = R(0x068) & 0x1FFE;
        W16(addr, v);
        addr += 2;
        if (addr == (R(0x074) & 0x1FFEu)) addr += (R(0x076) & 0xFFF) * 2;
        R(0x068) = (uint16_t)(addr & 0x1FFE);
        if (R(0x06C)) { if (--R(0x06C) == 0) irq(8); }
        return;
    }
    default: R(off) = v; return;
    }
}

void Wifi::rf_write() {
    // W_RF_DATA2 (17Ch) holds data bits 16-17, index and the read flag; W_RF_DATA1 (17Eh) the low 16 bits
    uint32_t v = (uint32_t)R(0x17C) << 16 | R(0x17E);
    bool read = v & 0x800000; int idx = (v >> 18) & 0x1F;
    if (read) { R(0x17E) = (uint16_t)rf[idx]; R(0x17C) = (uint16_t)((R(0x17C) & 0xFFFC) | ((rf[idx] >> 16) & 3)); }
    else {
        rf[idx] = v & 0x3FFFF;
        if ((log & 2) && idx == 5) fprintf(stderr, "[wifi%d] channel %d\n", air_id, channel());
    }
}

// ------------------------------------------------------------------------------------------- time
void Wifi::run(int sysclocks) {
    // 33,513,982 Hz system clock -> microseconds
    sub += (int64_t)sysclocks * 1000000;
    while (sub >= 33513982) { sub -= 33513982; usec_tick(); }
}

void Wifi::usec_tick() {
    air_us++;
    if (wake_left && --wake_left == 0) {
        R(0x03C) &= ~0x0202;
        R(0x214) = 1;            // W_RF_STATUS: listening
        R(0x19C) = 0x0084;       // W_RF_PINS: transceiver on, receiving
        irq(11);                 // RF wake-up
    }
    if (R(0x0E8) & 1) {
        usec++;
        if ((usec & 0x3FF) == 0) ms_tick();
        else if (R(0x11C) && R(0x110) && (uint32_t)(R(0x11C) - 1) * 1024 + (1024 - (usec & 0x3FF)) == R(0x110)) pre_beacon();
    }
    if ((R(0x0EE) & 1) && R(0x118)) { if (++cmd_tick >= 10) { cmd_tick = 0; R(0x118)--; } }
    if (R(0x10C)) R(0x10C)--;

    // receiver
    if (!rx_busy && !rxq.empty() && rxq.front().start <= air_us) {
        WifiFrame f = std::move(rxq.front()); rxq.pop_front();
        bool txing = tx_phase == TX_PRE || tx_phase == TX_DATA || tx_phase == TX_ACKPRE || tx_phase == TX_ACKDATA ||
                     tx_phase == TX_REPPRE || tx_phase == TX_REPDATA;
        if (!txing && would_accept(f)) {
            // unicast frames addressed to us are acknowledged by the hardware
            if (air && f.data.size() >= 10 && mac_eq(&f.data[4], &reg[0x018 >> 1])) air->ack(f.from, f.id);
            rx_busy = true; rx_cur = std::move(f);
            irq(6);
            R(0x214) = 6;
            if (log & 2) fprintf(stderr, "[wifi%d] RXSTART t=%llu fc=%04X len=%zu\n", air_id, (unsigned long long)air_us, fc_of(rx_cur), rx_cur.data.size());
        } else if (log & 2) fprintf(stderr, "[wifi%d] ignored fc=%04X (txing=%d)\n", air_id, fc_of(f), txing);
    }
    if (rx_busy && air_us >= rx_cur.end) rx_finish();

    // transmitter
    if (tx_phase != TX_IDLE && air_us >= tx_next) tx_phase_done();
    if (tx_phase == TX_IDLE && powered() && !rx_busy) tx_try_start();
}

void Wifi::ms_tick() {
    if (R(0x11C)) {
        if (--R(0x11C) == 0) {
            if (!R(0x110)) pre_beacon();
            beacon_irq(false);
        }
    }
    if (R(0x134)) {
        if (--R(0x134) == 0) {
            irq(13);
            if (!(R(0x038) & 2)) { R(0x034) = 2; R(0x03C) |= 0x0200; R(0x19C) = 0x46; R(0x214) = 9; }
        }
    }
    if ((R(0x0EA) & 1)) {
        uint64_t cmp = (uint64_t)R(0x0F0) | (uint64_t)R(0x0F2) << 16 | (uint64_t)R(0x0F4) << 32 | (uint64_t)R(0x0F6) << 48;
        if ((usec >> 10) == (cmp >> 10)) beacon_irq(false);
    }
}

void Wifi::pre_beacon() {
    if (R(0x0EA) & 1) irq(15);
    if ((R(0x038) & 1) && !powered()) { R(0x03C) &= ~0x0200; R(0x214) = 1; R(0x19C) = 0x84; }  // auto wake-up
}

void Wifi::beacon_irq(bool forced) {
    if (!forced) R(0x11C) = R(0x08C) & 0x3FF;
    if (log & 4) fprintf(stderr, "[wifi%d] IRQ14 t=%llu forced=%d cmp=%d beacon=%04X pow=%d phase=%d rx=%d\n", air_id, (unsigned long long)air_us, forced, R(0x0EA), R(0x080), powered(), tx_phase, rx_busy);
    if ((R(0x0EA) & 1) || forced) {
        irq(14);
        R(0x134) = 0xFFFF;
        R(0x0B0) &= 0xFFF2;
        if (R(0x080) & 0x8000) { R(0x0B6) |= 0x10; beacon_pending = true; }
        if ((R(0x038) & 1) && !powered()) { R(0x03C) &= ~0x0200; R(0x214) = 1; R(0x19C) = 0x84; }
        if (R(0x088) == 0) R(0x088) = R(0x08E);
        if (R(0x088)) R(0x088)--;
    }
}

// ------------------------------------------------------------------------------------------- transmit
void Wifi::tx_try_start() {
    if (beacon_pending) {
        beacon_pending = false;
        if (R(0x080) & 0x8000) { tx_begin(4, R(0x080) & 0xFFF); return; }
        R(0x0B6) &= ~0x10;
    }
    if ((R(0x090) & 0x8000) && R(0x118)) { tx_begin(1, R(0x090) & 0xFFF); return; }
    if (!(R(0x004) & 1)) return;
    static const int order[3] = {3, 2, 0};          // LOC3 first, LOC1 last
    static const uint32_t locreg[4] = {0x0A0, 0, 0x0A4, 0x0A8};
    for (int s : order)
        if ((R(0x0B0) & (1 << s)) && (R(locreg[s]) & 0x8000)) { tx_begin(s, R(locreg[s]) & 0xFFF); return; }
}

void Wifi::tx_begin(int slot, uint16_t addr) {
    tx_slot = slot; tx_addr = addr & 0xFFF;
    tx_retries = R(0x02C) & 0xFF;
    uint32_t h = tx_addr * 2u;
    bool fast = ram[(h + 8) & 0x1FFF] == 0x14;
    int pre = (fast && (R(0x0BC) & 6)) ? 96 : 192;
    R(0x0B6) |= (uint16_t)(1u << slot);
    R(0x214) = 3; R(0x19C) = 0x46;
    tx_phase = TX_PRE; tx_next = air_us + pre;
}

WifiFrame Wifi::build_from_ram(uint16_t addr, bool seq_auto, bool beacon) {
    WifiFrame f;
    uint32_t h = (addr & 0xFFF) * 2u;
    int len = M16(h + 0xA) & 0x3FFF;
    f.rate = ram[(h + 8) & 0x1FFF] == 0x14 ? 20 : 10;
    int n = len > 4 ? len - 4 : 0;
    if (seq_auto && n >= 24) { W16(h + 12 + 22, (uint16_t)(seqno << 4)); seqno = (seqno + 1) & 0xFFF; }
    f.data.resize(n);
    for (int i = 0; i < n; i++) f.data[i] = ram[(h + 12 + i) & 0x1FFF];
    if (n >= 2) f.data[0] &= 0xFC;                       // protocol version forced to 0
    if (beacon && n >= 32) for (int i = 0; i < 8; i++) f.data[24 + i] = (uint8_t)(usec >> (i * 8));
    return f;
}

void Wifi::tx_send(WifiFrame& f) {
    f.start = air_us;
    f.end = air_us + (uint64_t)(f.data.size() + 4) * (f.rate == 20 ? 4 : 8);
    f.channel = channel(); f.from = air_id; f.aid = R(0x028) & 15;
    f.id = ++tx_count;
    if (air) air->send(f);
    if (log & 2) {
        fprintf(stderr, "[wifi%d] TX t=%llu ch%d fc=%04X len=%zu slot=%d :", air_id, (unsigned long long)air_us, f.channel,
                fc_of(f), f.data.size(), tx_slot);
        for (size_t i = 0; i < f.data.size() && i < ((log & 8) ? 600u : 40u); i++) fprintf(stderr, " %02X", f.data[i]);
        fprintf(stderr, "\n");
    }
    tx_frame = f;
}

void Wifi::tx_to_rx() {
    tx_phase = TX_IDLE;
    R(0x214) = 1; R(0x19C) = 0x84;
}

void Wifi::tx_phase_done() {
    uint32_t h = tx_addr * 2u;
    switch (tx_phase) {
    case TX_PRE: {
        irq(7); R(0x19C) |= 2;
        bool seq_auto;
        if (tx_slot == 4) seq_auto = true;
        else {
            uint32_t locreg = tx_slot == 1 ? 0x090 : tx_slot == 0 ? 0x0A0 : tx_slot == 2 ? 0x0A4 : 0x0A8;
            seq_auto = !(R(locreg) & 0x2000) && ram[(h + 4) & 0x1FFF] == 0 && !(R(0x194) & 4);
        }
        WifiFrame f = build_from_ram(tx_addr, seq_auto, tx_slot == 4);
        tx_send(f);
        tx_phase = TX_DATA; tx_next = tx_frame.end;
        return;
    }
    case TX_DATA:
        if (tx_slot == 4) {                                  // beacon
            if (R(0x008) & 0x8000) { R(0x0B8) = 0x0301; irq(1); }
            R(0x0B6) &= ~0x10;
            tx_to_rx();
            return;
        }
        if (tx_slot == 1) {                                  // multiplay command: wait for the replies
            if (R(0x008) & 0x4000) { R(0x0B8) = 0x0800; irq(1); }
            mp_mask = tx_frame.data.size() >= 28 ? (uint16_t)((tx_frame.data[26] | tx_frame.data[27] << 8) & 0xFFFE) : 0;
            mp_replied = 0;
            R(0x214) = 5; R(0x19C) = 0x84;
            tx_phase = TX_MPWAIT;
            tx_next = air_us + 16 + (uint64_t)(10 + R(0x0C4)) * popcount16(mp_mask);
            return;
        }
        {                                                    // LOC1..3
            bool group = !tx_frame.data.size() || (tx_frame.data.size() >= 5 && (tx_frame.data[4] & 1));
            bool ok = group || acked_id == tx_frame.id;
            irq(1);
            if (!ok) {
                if (R(0x1C0) < 0xFF) R(0x1C0)++;
                irq(3);
                if (R(0x1C0) > 0x7F) irq(5);
                if (tx_retries > 0) {
                    tx_retries--;
                    if (R(0x02C) & 0xFF) R(0x02C)--;
                    tx_phase = TX_PRE; tx_next = air_us + 192;
                    R(0x214) = 3; R(0x19C) = 0x46;
                    return;
                }
            }
            uint32_t locreg = tx_slot == 0 ? 0x0A0 : tx_slot == 2 ? 0x0A4 : 0x0A8;
            W16(h, ok ? 1 : 3); ram[(h + 5) & 0x1FFF] = 0;
            int idx = tx_slot == 0 ? 0 : tx_slot == 2 ? 1 : 2;
            R(0x0B8) = (uint16_t)(1 | (ok ? 0 : 2) | ((R(locreg) & 0x1000) ? 0x0700 : 0) | idx << 12);
            R(locreg) &= 0x7FFF;
            R(0x0B6) &= ~(uint16_t)(1u << tx_slot);
            tx_to_rx();
        }
        return;
    case TX_MPWAIT:
        R(0x214) = 8; R(0x19C) = 0x46;
        tx_phase = TX_ACKPRE; tx_next = air_us + 96;
        return;
    case TX_ACKPRE: {
        irq(7);
        WifiFrame f; f.rate = 20; f.data.assign(28, 0);
        f.data[0] = 0x18; f.data[1] = 0x02;                  // FC 0218h: data, from DS, CF-Ack
        const uint8_t da[6] = {0x03, 0x09, 0xBF, 0x00, 0x00, 0x03};
        std::memcpy(&f.data[4], da, 6);
        for (int i = 0; i < 3; i++) { f.data[10 + i * 2] = R(0x018 + i * 2) & 0xFF; f.data[11 + i * 2] = R(0x018 + i * 2) >> 8; }
        for (int i = 0; i < 3; i++) { f.data[16 + i * 2] = R(0x020 + i * 2) & 0xFF; f.data[17 + i * 2] = R(0x020 + i * 2) >> 8; }
        f.data[22] = (uint8_t)(seqno << 4); f.data[23] = (uint8_t)(seqno >> 4);
        f.data[24] = 0x46;
        uint16_t err = mp_mask & ~mp_replied;
        f.data[26] = err & 0xFF; f.data[27] = err >> 8;
        tx_send(f);
        tx_phase = TX_ACKDATA; tx_next = tx_frame.end;
        return;
    }
    case TX_ACKDATA: {
        if (R(0x008) & 0x2000) { R(0x0B8) = 0x0B01; irq(1); }
        uint16_t err = mp_mask & ~mp_replied;
        W16(h, err ? 5 : 1); W16(h + 2, err);
        R(0x0B6) &= ~2; R(0x090) &= 0x7FFF;
        seqno = (seqno + 1) & 0xFFF;
        tx_to_rx();
        irq(12);
        return;
    }
    case TX_REPWAIT:
        R(0x214) = 8; R(0x19C) = 0x46;
        tx_phase = TX_REPPRE; tx_next = air_us + 96;
        return;
    case TX_REPPRE: {
        irq(7);
        uint16_t r2 = R(0x098);
        WifiFrame f;
        if (r2 & 0x8000) f = build_from_ram(r2 & 0xFFF, !(R(0x194) & 4), false);
        else {                                               // nothing queued: empty reply
            f.rate = 20; f.data.assign(24, 0);
            f.data[0] = 0x58; f.data[1] = 0x01;              // FC 0158h: data, to DS, CF-Ack (no data)
            const uint8_t da[6] = {0x03, 0x09, 0xBF, 0x00, 0x00, 0x10};
            std::memcpy(&f.data[4], da, 6);
            for (int i = 0; i < 3; i++) { f.data[10 + i * 2] = R(0x018 + i * 2) & 0xFF; f.data[11 + i * 2] = R(0x018 + i * 2) >> 8; }
            for (int i = 0; i < 3; i++) { f.data[16 + i * 2] = R(0x020 + i * 2) & 0xFF; f.data[17 + i * 2] = R(0x020 + i * 2) >> 8; }
            f.data[22] = (uint8_t)(seqno << 4); f.data[23] = (uint8_t)(seqno >> 4);
        }
        tx_send(f);
        tx_phase = TX_REPDATA; tx_next = tx_frame.end;
        return;
    }
    case TX_REPDATA: {
        uint16_t r2 = R(0x098);
        if ((R(0x008) & 0x1000) && (r2 & 0x8000)) { R(0x0B8) = 0x0401; irq(1); }
        if (!(r2 & 0x8000)) seqno = (seqno + 1) & 0xFFF;
        tx_to_rx();
        return;
    }
    default: tx_phase = TX_IDLE; return;
    }
}

// ------------------------------------------------------------------------------------------- receive
bool Wifi::would_accept(const WifiFrame& f) const {
    if (!powered() || !(R(0x030) & 0x8000)) return false;
    if (f.data.size() < 10) return false;
    int c = channel();
    if (c && f.channel && c != f.channel) return false;
    const uint16_t* mac = &reg[0x018 >> 1];
    const uint16_t* bss = &reg[0x020 >> 1];
    const uint8_t* ra = &f.data[4];
    if (mac_eq(ra, mac)) return true;
    if (!(ra[0] & 1)) return false;                           // unicast to someone else
    uint16_t fc = fc_of(f);
    if (((fc >> 2) & 3) == 1) return false;                   // control frames to groups: ignore
    if (f.data.size() >= 22) {
        for (int i = 0; i < 3; i++) if (mac_eq(&f.data[4 + i * 6], bss)) return true;
    }
    return (R(0x0D0) & 1) != 0;
}

bool Wifi::rx_store(const WifiFrame& f) {
    uint32_t begin = R(0x050) & 0x1FFE, end = R(0x052) & 0x1FFE;
    if (end <= begin) return false;
    uint32_t wr = (R(0x054) & 0xFFF) * 2u, rd = (R(0x05A) & 0xFFF) * 2u;
    if (wr < begin || wr >= end) wr = begin;
    uint32_t len = (uint32_t)f.data.size();
    uint32_t need = 12 + ((len + 3) & ~3u);
    uint32_t freeb = wr >= rd ? (end - wr) + (rd >= begin ? rd - begin : 0) : rd - wr;
    if (rd < begin || rd >= end) freeb = end - begin;
    if (need >= freeb) { if (log & 2) fprintf(stderr, "[wifi%d] RX buffer full\n", air_id); return false; }
    uint16_t fc = fc_of(f);
    int type = (fc >> 2) & 3, subtype = (fc >> 4) & 15;
    uint16_t kind = 0;
    if (type == 0) kind = subtype == 8 ? 1 : 0;
    else if (type == 1) kind = 5;
    else {
        switch (fc & 0x03FC) {
        case 0x0228: kind = 0xC; break;
        case 0x0218: kind = 0xD; break;
        case 0x0118: kind = 0xE; break;
        case 0x0158: kind = 0xF; break;
        default: kind = len <= 24 ? 0xF : 8; break;
        }
    }
    bool bssid_match = false;
    for (int i = 0; i < 3 && f.data.size() >= 22; i++) if (mac_eq(&f.data[4 + i * 6], &reg[0x020 >> 1])) bssid_match = true;
    uint8_t hdr[12] = {};
    uint16_t flags = (uint16_t)(kind | 0x10 | (bssid_match ? 0x8000 : 0));
    hdr[0] = flags & 0xFF; hdr[1] = flags >> 8;
    hdr[2] = 0x40; hdr[3] = 0;
    hdr[6] = (uint8_t)f.rate; hdr[7] = 0;
    hdr[8] = len & 0xFF; hdr[9] = (len >> 8) & 0xFF;
    hdr[10] = 0x9F; hdr[11] = 0x80;                          // signal strength: strong
    uint32_t p = wr;
    auto put = [&](uint8_t b) { ram[p & 0x1FFF] = b; p++; if (p >= end) p = begin; };
    for (int i = 0; i < 12; i++) put(hdr[i]);
    for (uint32_t i = 0; i < len; i++) put(f.data[i]);
    uint32_t q = wr;
    for (uint32_t i = 0; i < need; i++) { q++; if (q >= end) q = begin; }
    R(0x054) = (uint16_t)((q / 2) & 0xFFF);
    if (R(0x1C4) < 0xFFFF) R(0x1C4)++;
    return true;
}

void Wifi::rx_finish() {
    rx_busy = false;
    WifiFrame& f = rx_cur;
    R(0x214) = 1;
    uint16_t fc = fc_of(f) & 0x03FC;
    bool stored = rx_store(f);
    if (log & 2) fprintf(stderr, "[wifi%d] RX t=%llu fc=%04X len=%zu %s\n", air_id, (unsigned long long)air_us, fc_of(f), f.data.size(), stored ? "stored" : "DROPPED");
    if (stored) irq(0);
    // multiplay master: note which slaves answered
    if ((fc == 0x0118 || fc == 0x0158) && tx_phase == TX_MPWAIT && f.aid) mp_replied |= (uint16_t)(1u << f.aid);
    // multiplay slave: a command for us means queue the reply into our time slot
    int aid = R(0x028) & 15;
    if (fc == 0x0228 && aid && f.data.size() >= 28) {
        uint16_t mask = (uint16_t)(f.data[26] | f.data[27] << 8);
        if (mask & (1u << aid)) {
            uint16_t old = R(0x098);
            if (old & 0x8000) { uint32_t oh = (old & 0xFFF) * 2u; ram[(oh + 1) & 0x1FFF] = ram[oh & 0x1FFF]; ram[oh & 0x1FFF] = 1; }
            R(0x098) = R(0x094); R(0x094) = 0;
            uint16_t r2 = R(0x098);
            if (r2 & 0x8000) {
                uint32_t nh = (r2 & 0xFFF) * 2u;
                if (ram[(nh + 4) & 0x1FFF] != 0xFF) ram[(nh + 4) & 0x1FFF]++;
                ram[(nh + 5) & 0x1FFF] = 0;   // (the sequence number advances when the reply is sent)
            }
            uint16_t per = (uint16_t)(f.data[24] | f.data[25] << 8);
            int k = popcount16(mask & ((1u << aid) - 1) & 0xFFFE);
            R(0x214) = 5;
            if (tx_phase == TX_IDLE) { tx_phase = TX_REPWAIT; tx_next = f.end + 16 + (uint64_t)k * (10 + per); }
        }
    }
}

// ------------------------------------------------------------------------------------------- states
void Wifi::save(std::vector<uint8_t>& o) const {
    auto put = [&](const void* p, size_t n) { const uint8_t* b = (const uint8_t*)p; o.insert(o.end(), b, b + n); };
    put("WIF2", 4);
    put(reg, sizeof reg); put(ram, sizeof ram); put(bb, sizeof bb); put(rf, sizeof rf); put(&usec, 8); put(&sub, 8); put(&wake_left, 4);
    put(&air_us, 8); put(&irq_level, 2); put(&seqno, 2); put(&cmd_tick, 4); put(&tx_phase, 4); put(&tx_slot, 4); put(&tx_addr, 2);
    put(&tx_next, 8); put(&tx_retries, 4); put(&mp_mask, 2); put(&mp_replied, 2); uint8_t bp = beacon_pending; put(&bp, 1);
}
bool Wifi::load(const uint8_t*& p, const uint8_t* e) {
    auto get = [&](void* d, size_t n) { if ((size_t)(e - p) < n) return false; std::memcpy(d, p, n); p += n; return true; };
    bool v2 = (size_t)(e - p) >= 4 && std::memcmp(p, "WIF2", 4) == 0;
    if (v2) p += 4;
    bool ok = get(reg, sizeof reg) && get(ram, sizeof ram) && get(bb, sizeof bb) && get(rf, sizeof rf) && get(&usec, 8) && get(&sub, 8) && get(&wake_left, 4);
    rxq.clear(); rx_busy = false;
    if (!ok || !v2) { tx_phase = TX_IDLE; return ok; }
    uint8_t bp = 0;
    ok = get(&air_us, 8) && get(&irq_level, 2) && get(&seqno, 2) && get(&cmd_tick, 4) && get(&tx_phase, 4) && get(&tx_slot, 4) && get(&tx_addr, 2) &&
         get(&tx_next, 8) && get(&tx_retries, 4) && get(&mp_mask, 2) && get(&mp_replied, 2) && get(&bp, 1);
    beacon_pending = bp;
    // a frame that was on the air is not in the state: restart that transmission
    if (tx_phase == TX_DATA || tx_phase == TX_ACKDATA || tx_phase == TX_REPDATA) { tx_phase = TX_IDLE; R(0x214) = 1; }
    return ok;
}

} // namespace nds
