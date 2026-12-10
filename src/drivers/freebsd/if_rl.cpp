/*-
 * Copyright (c) 1997, 1998
 *	Bill Paul <wpaul@ctr.columbia.edu>.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by Bill Paul.
 * 4. Neither the name of the author nor the names of any co-contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY Bill Paul AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL Bill Paul OR THE VOICES IN HIS HEAD
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

// SPDX-License-Identifier: BSD-4-Clause AND BSD-drivers-exception
//
// Realtek 8139 PCI NIC driver, ported from FreeBSD's sys/dev/rl/if_rl.c
// (Bill Paul, Columbia University) onto the Zanop FreeBSD compatibility layer
// (src/compat/freebsd). This file keeps the original BSD licence: see
// LICENSES/exempt/BSD-drivers-exception.txt.
//
// What was kept from FreeBSD: the PCI id table and probe/attach shape, the
// register map (if_rlreg.h), reset and init sequence, the single shared
// receive ring (32 KiB here) with the 0xFFF0 "still copying" marker and wrap
// handling, the four transmit descriptors with 32-bit aligned buffers,
// zero-padding of short frames, CRC trimming and TX-threshold bumping.
//
// What was left out: miibus/PHY management (the 8139's PHY registers are read
// directly), interrupts (the Zanop stack polls; see docs/compat/freebsd_net.md),
// multicast filtering beyond "accept all multicast", WOL, suspend/resume, the
// 8129 (needs MII bit-banging) and the C+ descriptor mode.
//
// Only one 8139 is supported at a time: the Net::Nic contract uses plain
// function pointers, so the driver keeps a single static softc.

#include "../../compat/freebsd/types.hpp"
#include "../../compat/freebsd/bus.hpp"
#include "../../compat/freebsd/module.hpp"
#include "../../compat/freebsd/ifnet.hpp"
#include "../../compat/freebsd/errno.hpp"
#include "../../net/nic.hpp"
#include "../serial.hpp"
#include "if_rl.hpp"
#include "if_rlreg.h"

namespace {

// ---------------------------------------------------------------------------
// Port I/O (BAR0 of the 8139 is an I/O window)
// ---------------------------------------------------------------------------

inline uint8_t in8(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline uint16_t in16(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline uint32_t in32(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void out8(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
inline void out16(uint16_t port, uint16_t v) {
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}
inline void out32(uint16_t port, uint32_t v) {
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}

// The kernel image is linked in the higher half (physical + 0xFFFFFFFF80000000);
// the chip needs the physical address.
uint64_t to_phys(const void* p) {
    constexpr uint64_t HIGHER_HALF = 0xFFFFFFFF80000000ull;
    const uint64_t v = reinterpret_cast<uint64_t>(p);
    return v >= HIGHER_HALF ? v - HIGHER_HALF : v;
}

// DELAY(): a write to the unused POST port takes about a microsecond.
void rl_delay(int us) {
    for (int i = 0; i < us; ++i) out8(0x80, 0);
}

// ---------------------------------------------------------------------------
// Softc
// ---------------------------------------------------------------------------

constexpr int TX_BUF_SIZE = 2048;               // one descriptor's buffer
constexpr int RX_GUARD = 1536 + RL_RX_8139_BUF_RESERVE;

struct rl_softc {
    bool            attached;
    uint16_t        iobase;
    device_t        dev;
    struct ifnet    ifp;
    uint8_t         mac[6];

    // Receive ring (one static block, see rl_attach()).
    uint8_t*        rx_block;
    uint8_t*        rx_buf;                      // rx_block + RL_RX_8139_BUF_RESERVE
    uint32_t        cur_rx;                      // software read offset in the ring

    // Transmit: four descriptors, each with its own aligned buffer.
    uint8_t*        tx_block;
    bool            tx_pending[RL_TX_LIST_CNT];
    int             cur_tx;                      // next descriptor to fill
    int             last_tx;                     // oldest descriptor in flight
    int             txthresh;

    uint64_t        rx_packets, tx_packets, rx_errors, tx_errors;
    bool            link_state;
};

rl_softc g_sc;
alignas(4096) uint8_t g_rx_block[RL_RXBUFLEN + RX_GUARD + 4096];
alignas(4096) uint8_t g_tx_block[RL_TX_LIST_CNT * TX_BUF_SIZE];
Net::Nic g_nic;

inline uint8_t  CSR_READ_1(uint16_t off)  { return in8(g_sc.iobase + off); }
inline uint16_t CSR_READ_2(uint16_t off)  { return in16(g_sc.iobase + off); }
inline uint32_t CSR_READ_4(uint16_t off)  { return in32(g_sc.iobase + off); }
inline void CSR_WRITE_1(uint16_t off, uint8_t v)  { out8(g_sc.iobase + off, v); }
inline void CSR_WRITE_2(uint16_t off, uint16_t v) { out16(g_sc.iobase + off, v); }
inline void CSR_WRITE_4(uint16_t off, uint32_t v) { out32(g_sc.iobase + off, v); }

// ---------------------------------------------------------------------------
// FreeBSD: rl_reset()
// ---------------------------------------------------------------------------

void rl_reset() {
    CSR_WRITE_1(RL_COMMAND, RL_CMD_RESET);
    int i;
    for (i = 0; i < RL_TIMEOUT; ++i) {
        rl_delay(10);
        if (!(CSR_READ_1(RL_COMMAND) & RL_CMD_RESET)) break;
    }
    if (i == RL_TIMEOUT) serial::write_string("rl: reset never completed!\n");
}

// ---------------------------------------------------------------------------
// FreeBSD: rl_init_locked() (8139 path, polled: interrupts stay masked)
// ---------------------------------------------------------------------------

void rl_init() {
    rl_softc& sc = g_sc;

    rl_reset();

    // Program the station address ("config register write enable" first).
    CSR_WRITE_1(RL_EECMD, RL_EEMODE_WRITECFG);
    uint32_t eaddr[2] = {0, 0};
    memcpy(eaddr, sc.mac, 6);
    CSR_WRITE_4(RL_IDR0, eaddr[0]);
    CSR_WRITE_4(RL_IDR4, eaddr[1]);
    CSR_WRITE_1(RL_EECMD, RL_EEMODE_OFF);

    // Receive ring, transmit descriptors.
    CSR_WRITE_4(RL_RXADDR,
                static_cast<uint32_t>(to_phys(sc.rx_block)) + RL_RX_8139_BUF_RESERVE);
    sc.cur_rx = 0;
    memset(sc.rx_block, 0, RL_RXBUFLEN + RX_GUARD);
    for (int i = 0; i < RL_TX_LIST_CNT; ++i) sc.tx_pending[i] = false;
    sc.cur_tx = 0;
    sc.last_tx = 0;

    // Enable transmit and receive, then configure them (FreeBSD's order).
    CSR_WRITE_1(RL_COMMAND, RL_CMD_TX_ENB | RL_CMD_RX_ENB);
    CSR_WRITE_4(RL_TXCFG, RL_TXCFG_CONFIG);
    CSR_WRITE_4(RL_RXCFG, RL_RXCFG_CONFIG | RL_RXCFG_RX_INDIV | RL_RXCFG_RX_BROAD |
                          RL_RXCFG_RX_MULTI);

    // The stack polls, so no interrupts.
    CSR_WRITE_2(RL_IMR, 0);
    CSR_WRITE_2(RL_ISR, 0xFFFF);

    sc.txthresh = RL_TX_THRESH_INIT;
    CSR_WRITE_4(RL_MISSEDPKT, 0);
    CSR_WRITE_1(RL_COMMAND, RL_CMD_TX_ENB | RL_CMD_RX_ENB);
    CSR_WRITE_1(RL_8139_CFG1, RL_CFG1_DRVLOAD);
}

// ---------------------------------------------------------------------------
// FreeBSD: rl_txeof() -- reclaim finished descriptors
// ---------------------------------------------------------------------------

void rl_txeof() {
    rl_softc& sc = g_sc;
    while (sc.tx_pending[sc.last_tx]) {
        const uint32_t txstat = CSR_READ_4(RL_TXSTAT0 + sc.last_tx * 4);
        if (!(txstat & (RL_TXSTAT_TX_OK | RL_TXSTAT_TX_UNDERRUN | RL_TXSTAT_TXABRT)))
            break;

        // If there was a transmit underrun, bump the TX threshold, never
        // beyond the 63 * 32 bytes the 6-bit field can address.
        if ((txstat & RL_TXSTAT_TX_UNDERRUN) && sc.txthresh < 2016) sc.txthresh += 32;

        if (txstat & RL_TXSTAT_TX_OK) {
            ++sc.tx_packets;
            sc.ifp.if_opackets++;
        } else {
            ++sc.tx_errors;
            sc.ifp.if_oerrors++;
            if (txstat & (RL_TXSTAT_TXABRT | RL_TXSTAT_OUTOFWIN))
                CSR_WRITE_4(RL_TXCFG, RL_TXCFG_CONFIG);
        }
        sc.tx_pending[sc.last_tx] = false;
        sc.last_tx = (sc.last_tx + 1) % RL_TX_LIST_CNT;
    }
}

// ---------------------------------------------------------------------------
// Net::Nic contract
// ---------------------------------------------------------------------------

bool nic_present() { return g_sc.attached; }

bool nic_link_up() {
    if (!g_sc.attached) return false;
    // BMSR link bit; the bit latches "down", so read twice (as mii does).
    (void)CSR_READ_2(RL_BMSR);
    const bool up = (CSR_READ_2(RL_BMSR) & 0x0004) != 0;
    if (up != g_sc.link_state) {
        g_sc.link_state = up;
        if_link_state_change(&g_sc.ifp, up ? LINK_STATE_UP : LINK_STATE_DOWN);
    }
    return up;
}

// FreeBSD: rl_encap() + rl_start_locked(), for one flat frame.
bool nic_send(const uint8_t* frame, uint16_t len) {
    rl_softc& sc = g_sc;
    if (!sc.attached || frame == nullptr || len == 0 || len > 1514) return false;

    rl_txeof();
    if (sc.tx_pending[sc.cur_tx]) return false;      // all four busy

    // The chip wants a 32-bit aligned buffer, one fragment, no auto-pad.
    uint8_t* buf = sc.tx_block + sc.cur_tx * TX_BUF_SIZE;
    memcpy(buf, frame, len);
    uint32_t total = len;
    if (total < RL_MIN_FRAMELEN) {
        memset(buf + total, 0, RL_MIN_FRAMELEN - total);   // zero the pad area
        total = RL_MIN_FRAMELEN;
    }

    CSR_WRITE_4(RL_TXADDR0 + sc.cur_tx * 4,
                static_cast<uint32_t>(to_phys(buf)));
    CSR_WRITE_4(RL_TXSTAT0 + sc.cur_tx * 4,
                RL_TXTHRESH(sc.txthresh) | total);
    sc.tx_pending[sc.cur_tx] = true;
    sc.cur_tx = (sc.cur_tx + 1) % RL_TX_LIST_CNT;
    sc.ifp.if_obytes += total;
    return true;
}

// FreeBSD: rl_rxeof(), one packet per call.
uint16_t nic_poll(uint8_t* buffer, uint16_t buflen) {
    rl_softc& sc = g_sc;
    if (!sc.attached) return 0;
    rl_txeof();

    for (;;) {
        if (CSR_READ_1(RL_COMMAND) & RL_CMD_EMPTY_RXBUF) return 0;

        const uint32_t cur_rx = sc.cur_rx;
        uint32_t rxstat;
        memcpy(&rxstat, sc.rx_buf + cur_rx, sizeof(rxstat));

        // "When the Realtek chip is in the process of copying a packet into
        // RAM for you, the length will be 0xfff0. If you spot a packet header
        // with this value, you need to stop." (Bill Paul)
        uint32_t total_len = rxstat >> 16;
        if (total_len == RL_RXSTAT_UNFINISHED) return 0;

        if (!(rxstat & RL_RXSTAT_RXOK) || total_len < 64 || total_len > 1518 + 4) {
            // Bad packet: FreeBSD re-initialises the chip.
            ++sc.rx_errors;
            sc.ifp.if_ierrors++;
            rl_init();
            return 0;
        }

        // The chip includes the CRC with every frame; trim it.
        total_len -= 4;

        const uint32_t data_off = (cur_rx + sizeof(uint32_t)) % RL_RXBUFLEN;
        const uint32_t wrap = RL_RXBUFLEN - data_off;
        uint32_t next;
        const bool fits = total_len <= buflen;
        if (total_len > wrap) {
            if (fits) {
                memcpy(buffer, sc.rx_buf + data_off, wrap);
                memcpy(buffer + wrap, sc.rx_buf, total_len - wrap);
            }
            next = total_len - wrap + 4;
        } else {
            if (fits) memcpy(buffer, sc.rx_buf + data_off, total_len);
            next = cur_rx + total_len + 4 + 4;
        }

        // Round up to a 32-bit boundary and give the space back to the chip.
        next = (next + 3) & ~3u;
        next %= RL_RXBUFLEN;
        sc.cur_rx = next;
        CSR_WRITE_2(RL_CURRXADDR, static_cast<uint16_t>(next - 16));

        if (!fits) continue;                          // too big for the caller: drop
        ++sc.rx_packets;
        sc.ifp.if_ipackets++;
        sc.ifp.if_ibytes += total_len;
        return static_cast<uint16_t>(total_len);
    }
}

void nic_stats(uint64_t& rx, uint64_t& tx, uint64_t& rx_drop, uint64_t& tx_drop) {
    rx = g_sc.rx_packets;
    tx = g_sc.tx_packets;
    rx_drop = g_sc.rx_errors;
    tx_drop = g_sc.tx_errors;
}

// ---------------------------------------------------------------------------
// FreeBSD: rl_probe() / rl_attach()
// ---------------------------------------------------------------------------

const freebsd::pci_id rl_devs[] = {
    { RT_VENDORID, RT_DEVICEID_8139, 0, 0, 0 },   // RealTek 8139
};

int rl_probe(device_t dev) {
    if (g_sc.attached) return ENXIO;               // one 8139 only
    // I/O BAR required.
    const uint32_t bar0 = pci_read_config(dev, 0x10, 4);
    if ((bar0 & 1) == 0 || (bar0 & ~3u) == 0) return ENXIO;
    return 0;
}

int rl_attach(device_t dev) {
    rl_softc& sc = g_sc;
    memset(&sc, 0, sizeof(sc));
    sc.dev = dev;

    // Enable I/O space and bus mastering, as the PCI bus would.
    const uint32_t cmd = pci_read_config(dev, 0x04, 2);
    pci_write_config(dev, 0x04, cmd | 0x0005, 2);
    sc.iobase = static_cast<uint16_t>(pci_read_config(dev, 0x10, 4) & ~3u);

    // FreeBSD: rl_dma_alloc(). The compat layer's bus_dmamem_alloc() takes
    // memory from the kernel heap, which is only 100 KiB and lives above 4 GiB,
    // so it cannot back a 32-bit DMA ring. Like the e1000 driver, use static,
    // page aligned buffers in the kernel image (physical == virtual there).
    sc.rx_block = g_rx_block;
    sc.rx_buf = sc.rx_block + RL_RX_8139_BUF_RESERVE;
    sc.tx_block = g_tx_block;
    if (to_phys(sc.rx_block) + sizeof(g_rx_block) > 0x100000000ull ||
        to_phys(sc.tx_block) + sizeof(g_tx_block) > 0x100000000ull) {
        serial::write_string("rl: DMA buffers above 4 GiB, cannot use\n");
        return ENOMEM;
    }

    rl_reset();

    // Station address: the chip autoloaded it from its EEPROM at reset.
    const uint32_t id0 = CSR_READ_4(RL_IDR0);
    const uint32_t id4 = CSR_READ_4(RL_IDR4);
    memcpy(sc.mac, &id0, 4);
    sc.mac[4] = static_cast<uint8_t>(id4 & 0xFF);
    sc.mac[5] = static_cast<uint8_t>((id4 >> 8) & 0xFF);

    sc.ifp.if_softc = &sc;
    sc.ifp.if_baudrate = 100000000ull;
    if (if_attach_ifp(&sc.ifp, "rl", IFT_ETHER) != 0) return ENOMEM;

    rl_init();
    sc.attached = true;

    g_nic.name = sc.ifp.if_name;
    g_nic.driver = "rl (FreeBSD if_rl port)";
    for (int i = 0; i < 6; ++i) g_nic.mac[i] = sc.mac[i];
    g_nic.present = nic_present;
    g_nic.send = nic_send;
    g_nic.poll_recv = nic_poll;
    g_nic.link_up = nic_link_up;
    g_nic.get_stats = nic_stats;
    g_nic.mtu = 1500;
    g_nic.baudrate = 100000000ull;
    sc.ifp.if_nic = &g_nic;
    if (Net::register_nic(g_nic) < 0) {
        sc.attached = false;
        return ENOMEM;
    }

    serial::write_string("rl: ");
    serial::write_string(sc.ifp.if_name);
    serial::write_string(" RTL8139 attached, polled\n");
    return 0;
}

const freebsd::driver_entry rl_driver = {
    "rl", "if_rl", rl_devs, 1, rl_probe, rl_attach, nullptr
};

} // anonymous namespace

namespace Net {

// DRIVER_MODULE(rl, pci, ...): called once by nic_bus_probe().
void if_rl_register() { freebsd::driver_register(&rl_driver); }

} // namespace Net
