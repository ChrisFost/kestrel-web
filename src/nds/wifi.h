// Nintendo DS wireless (ARM7 I/O at 04800000h). Our own implementation from public hardware descriptions
// (GBATEK "DS Wifi") and from watching what games' wireless drivers do. Consoles talk through a WifiAir
// that carries whole 802.11 frames stamped with their air time (microseconds since the link started).
// Linked consoles must be run in small lockstep slices (see NDS::step_to) so their air clocks agree.
#pragma once
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace nds {

class NDS;
struct Wifi;

struct WifiFrame {
    std::vector<uint8_t> data;    // IEEE header + body (no FCS)
    uint64_t start = 0, end = 0;  // air time of the first and last data bit (microseconds)
    int rate = 20;                // 100 kbit/s units (10 = 1 Mbit/s, 20 = 2 Mbit/s)
    int channel = 0;              // 0 = unknown (heard on every channel)
    int from = -1;                // sender's index on the air
    int aid = 0;                  // sender's multiplay slave number (replies)
    uint32_t id = 0;              // sender's frame counter (acknowledgements refer to it)
};

// The shared radio space. A frame (or acknowledgement) sent while the consoles run a slice becomes visible
// to the others only at the next slice boundary (deliver()), so the outcome does not depend on which
// console ran first, or on threads: linked consoles stay deterministic (needed for netplay).
struct WifiAir {
    std::vector<Wifi*> nodes;
    int attach(Wifi* w);
    void send(const WifiFrame& f);               // any thread
    void ack(int to, uint32_t id);               // any thread
    void deliver();                              // between slices only
private:
    std::mutex mu;
    std::vector<std::pair<int, WifiFrame>> pend;
    std::vector<std::pair<int, uint32_t>> pend_ack;
};

struct Wifi {
    NDS* sys = nullptr;
    WifiAir* air = nullptr; int air_id = -1;      // set by the frontend when linked
    uint16_t reg[0x800] = {};                     // 0000h-0FFFh as halfwords
    uint8_t ram[0x2000] = {};                     // MAC RAM 4000h-5FFFh
    uint8_t bb[0x100] = {};                       // baseband chip registers
    uint32_t rf[0x40] = {};                       // RF chip registers
    uint64_t usec = 0;                            // W_US_COUNT (48 bit microseconds)
    uint64_t air_us = 0;                          // microseconds since the link started (shared clock)
    int64_t sub = 0;                              // system clocks toward the next microsecond (x 1,000,000)
    int32_t wake_left = 0;                        // microseconds until the RF chip is awake
    uint32_t log = 0;                             // debug: KESTREL_WIFILOG (1 registers, 2 frames)
    uint16_t irq_level = 0;                       // last W_IF & W_IE (ARM7 IRQ on 0 -> non-zero)
    uint16_t seqno = 0;                           // W_TX_SEQNO
    int cmd_tick = 0;                             // 10 microsecond prescaler for W_CMD_COUNT

    // transmitter
    enum { TX_IDLE, TX_PRE, TX_DATA, TX_MPWAIT, TX_ACKPRE, TX_ACKDATA, TX_REPWAIT, TX_REPPRE, TX_REPDATA };
    int tx_phase = TX_IDLE;
    int tx_slot = 0;                              // 0 LOC1, 1 CMD, 2 LOC2, 3 LOC3, 4 BEACON
    uint16_t tx_addr = 0;                         // halfword address of the TX header
    uint64_t tx_next = 0;                         // air time of the next phase change
    int tx_retries = 0;
    uint32_t tx_count = 0, acked_id = 0;         // frames sent / last frame some console acknowledged
    uint16_t mp_mask = 0, mp_replied = 0;         // multiplay master: slaves asked / answered
    bool beacon_pending = false;
    WifiFrame tx_frame;                           // frame being sent

    // receiver
    std::deque<WifiFrame> rxq;                    // frames heard, waiting for their start time
    bool rx_busy = false; WifiFrame rx_cur;

    void reset();
    uint16_t read16(uint32_t a);
    void write16(uint32_t a, uint16_t v);
    void run(int sysclocks);
    void save(std::vector<uint8_t>& o) const;
    bool load(const uint8_t*& p, const uint8_t* e);

    int channel() const;
    // nothing timed is going on (no microsecond counter, wake-up, transfer): the emulator may skip ahead in big steps
    bool quiet() const { return !(R(0x0E8) & 1) && !wake_left && tx_phase == TX_IDLE && rxq.empty() && !rx_busy && !R(0x10C) && !((R(0x0EE) & 1) && R(0x118)); }
    bool would_accept(const WifiFrame& f) const;
    void hear(const WifiFrame& f) { rxq.push_back(f); }

private:
    uint16_t& R(uint32_t off) { return reg[(off & 0xFFE) >> 1]; }
    uint16_t R(uint32_t off) const { return reg[(off & 0xFFE) >> 1]; }
    uint16_t M16(uint32_t byte) const { return (uint16_t)(ram[byte & 0x1FFF] | ram[(byte + 1) & 0x1FFF] << 8); }
    void W16(uint32_t byte, uint16_t v) { ram[byte & 0x1FFF] = v & 0xFF; ram[(byte + 1) & 0x1FFF] = v >> 8; }
    bool powered() const { return !(R(0x03C) & 0x0200); }
    void irq(int bit);
    void update_irq();
    void usec_tick();
    void ms_tick();
    void beacon_irq(bool forced);
    void pre_beacon();
    void rf_write();
    uint16_t rxbuf_read();
    // transmit
    void tx_try_start();
    void tx_begin(int slot, uint16_t addr);
    void tx_phase_done();
    WifiFrame build_from_ram(uint16_t addr, bool seq_auto, bool beacon);
    void tx_send(WifiFrame& f);
    void tx_to_rx();
    // receive
    void rx_finish();
    bool rx_store(const WifiFrame& f);
};

} // namespace nds
