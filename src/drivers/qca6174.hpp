#ifndef DRIVERS_QCA6174_HPP
#define DRIVERS_QCA6174_HPP

// Qualcomm Atheros QCA6174 802.11ac (168c:003e) WiFi driver.
//
// The QCA6174 is ath10k-class hardware: the host side is a soft-MAC 802.11
// stack that talks to the card's firmware over copy engines (CE), HTC and
// WMI.  See docs/net/qca6174.md for the implementation steps and what
// each layer does.  The pieces that can run without a card (PCI decode,
// firmware section parsing, copy-engine descriptor layout, HTC framing,
// WMI command encoding, HTT RX/TX) are real; the firmware handshake at the
// end of attach needs the hardware.
//
// The driver publishes itself through Net::register_nic() as `wlan0`
// (driver "qca6174"), with the same Nic shape as the native e1000 / rtl8139
// adapters.  Ethernet frames cross send_packet()/poll_receive(); the
// 802.11 wrapping on the wire is done by src/net/wifi80211.* via the
// callbacks below.

#include "../types.hpp"

namespace Drivers {
namespace QCA6174 {

struct Stats {
    std::uint64_t rx_packets;
    std::uint64_t tx_packets;
    std::uint64_t rx_dropped;
    std::uint64_t tx_dropped;
    bool link_up;                 // associated with an access point
    std::uint8_t mac[6];
    std::uint16_t firmware_loaded;
    std::uint16_t wmi_ready;
};

// Hardware/probe facts kept after init() so callers can inspect what was
// found (also used by the host test).
struct DeviceInfo {
    bool present;
    std::uint8_t bus;
    std::uint8_t slot;
    std::uint8_t func;
    std::uint8_t revision;       // 32 = hw3.0, older = hw2.1
    std::uint32_t bar0;          // HIF MMIO window (low 32 bits)
    std::uint8_t irq_line;
    std::uint16_t chip_id;
    std::uint16_t hw_revision;
};

// A firmware image as read from /lib/firmware/ath10k/QCA6174/hw3.0/.
// `firmware-6.bin` carries a header, an optional .data section and a
// .code section; `board-2.bin` carries a header plus board-specific data.
struct FirmwareImage {
    const std::uint8_t* data;
    std::uint32_t size;
};

struct FirmwareSections {
    const std::uint8_t* code;        // executable segment (may be null)
    std::uint32_t code_size;
    const std::uint8_t* data;        // data segment (may be null)
    std::uint32_t data_size;
    const std::uint8_t* ies;         // IE / TLV blob before the segments
    std::uint32_t ies_size;
    const std::uint8_t* board;       // board-2.bin payload after its header
    std::uint32_t board_size;
};

// Copy-engine descriptor for a host↔target transfer (CE0..CE7).
struct CopyEngineRing {
    std::uint32_t base_addr;        // physical address of the ring
    std::uint16_t entries;          // ring entries (power of two, <= 32)
    std::uint8_t  pipe_type;        // 1 = target->host, 2 = host->target
    std::uint8_t  id;               // 0..7
};

struct CopyEngineDesc {
    std::uint32_t src_addr;         // physical address of the source buffer
    std::uint32_t dst_addr;         // target address for the transfer
    std::uint32_t length;
    std::uint8_t  type;             // 0 = host->target, 1 = target->host
    std::uint8_t  check_result;
    std::uint16_t flags;
};

// One HTC frame header (4 bytes, little-endian): endpoint (2 bits),
// flags, payload length.
struct HtcFrameHeader {
    std::uint16_t endpoint_flags;
    std::uint16_t length;
};

// A decoded WMI command (the first 4 bytes of a WMI message are the
// command ID; the host sends fixed-size command structures).
struct WmiCommand {
    std::uint32_t id;
    std::uint32_t vdev_id;
    const std::uint8_t* payload;
    std::uint32_t payload_len;
};

// ---------------------------------------------------------------------------
// Public API (kernel + host test)
// ---------------------------------------------------------------------------

// Probe the PCI bus, enable bus mastering, map the HIF window, read the
// chip identity, reset the target and load the firmware if it is present at
// `firmware_path` (nullptr -> default /lib/firmware/ath10k path).  Returns
// true when a QCA6174 was found and brought past the PCI stage.
bool init(const char* firmware_path = nullptr);

// init() against already-probed PCI registers: used by the host test with
// a fake register file (no port I/O, no MMIO).  `regs` holds the 256-byte
// PCI config space of the device and `mmio` the fake HIF register file.
bool init_from_registers(const std::uint8_t* pci_config,
                         std::uint8_t* mmio, std::uint32_t mmio_size,
                         std::uint32_t bar0);

bool is_present();
const Stats& stats();
const DeviceInfo& device_info();
const FirmwareSections& firmware();

// Transmit one Ethernet frame.  The caller (Net::nic_send) passes an
// Ethernet frame; the 802.11 wrapping is the WiFi layer's job, so this
// entry point accepts an already-built 802.11 frame for the 802.11 path.
bool send_packet(const std::uint8_t* data, std::uint16_t length);

// Poll one received Ethernet frame out of the HTT RX path (0 = none).
std::uint16_t poll_receive(std::uint8_t* buffer, std::uint16_t buffer_size);

// Build a copy-engine descriptor for a host->target DMA transfer and check
// the ring can hold it (host test + firmware download).
bool build_ce_desc(CopyEngineDesc& desc, const void* source,
                   std::uint32_t target_addr, std::uint32_t length);
CopyEngineRing make_ce_ring(std::uint8_t id, std::uint8_t pipe_type,
                            std::uint32_t base_addr, std::uint16_t entries);

// HTC framing: encode a frame header for `payload_len` bytes into `out`.
void encode_htc_header(HtcFrameHeader& header, std::uint16_t endpoint,
                       std::uint16_t length);
bool decode_htc_header(const std::uint8_t* bytes, HtcFrameHeader& header);

// Parse the firmware file header: returns false (and fills nothing) when
// `image` is not an ath10k firmware image.  Accepts both the hw3.0
// firmware-6.bin and board-2.bin layouts.
bool parse_firmware(FirmwareImage image, FirmwareSections& out,
                    bool* is_board = nullptr);

// Encode a WMI command header + payload into `out`; returns bytes written
// or 0 when `out_size` is too small.
std::uint32_t encode_wmi_command(std::uint8_t* out, std::uint32_t out_size,
                                 std::uint32_t command_id, std::uint32_t vdev_id,
                                 const std::uint8_t* payload, std::uint32_t payload_len);

} // namespace QCA6174
} // namespace Drivers

#endif
