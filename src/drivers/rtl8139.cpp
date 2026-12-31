#include "rtl8139.hpp"
#include "serial.hpp"

namespace Drivers {
namespace RTL8139 {

// ---------------------------------------------------------------------------
// PCI configuration space access (ports 0xCF8 / 0xCFC)
// ---------------------------------------------------------------------------
namespace {

constexpr std::uint16_t PCI_ADDRESS_PORT = 0xCF8;
constexpr std::uint16_t PCI_DATA_PORT    = 0xCFC;

constexpr std::uint8_t  PCI_VENDOR_ID      = 0x00;
constexpr std::uint8_t  PCI_COMMAND        = 0x04;
constexpr std::uint8_t  PCI_BAR0           = 0x10;
constexpr std::uint8_t  PCI_INTERRUPT_LINE = 0x3C;

constexpr std::uint16_t RTL_VENDOR_ID = 0x10EC; // Realtek
constexpr std::uint16_t RTL_DEVICE_ID = 0x8139; // RTL8139 (QEMU default)

// ---------------------------------------------------------------------------
// Register map. The RTL8139 exposes its registers in an I/O port window:
// BAR0 is an I/O BAR, not MMIO, so every access is a port I/O of 1, 2 or
// 4 bytes.
// ---------------------------------------------------------------------------
constexpr std::uint16_t REG_MAC0      = 0x0000; // MAC bytes 0..5
constexpr std::uint16_t REG_MAR0      = 0x0008; // Multicast filter (8 bytes)
constexpr std::uint16_t REG_TXSTATUS0 = 0x0010; // 4 x 32-bit TX status (TSDn)
constexpr std::uint16_t REG_TXADDR0   = 0x0020; // 4 x 32-bit TX address (TSADn)
constexpr std::uint16_t REG_RXBUF     = 0x0030; // RBSTART: RX buffer base
constexpr std::uint16_t REG_COMMAND   = 0x0037; // CR (uint8)
constexpr std::uint16_t REG_CAPR      = 0x0038; // RX read pointer (uint16)
constexpr std::uint16_t REG_CBR       = 0x003A; // RX write pointer (uint16)
constexpr std::uint16_t REG_IMR       = 0x003C; // Interrupt mask (uint16)
constexpr std::uint16_t REG_ISR       = 0x003E; // Interrupt status (uint16)
constexpr std::uint16_t REG_TXCONFIG  = 0x0040; // TCR (uint32)
constexpr std::uint16_t REG_RXCONFIG  = 0x0044; // RCR (uint32)
constexpr std::uint16_t REG_CONFIG1   = 0x0052; // CONFIG1 (uint8)
constexpr std::uint16_t REG_MSR       = 0x0058; // Media status (uint8)

// COMMAND (CR) bits
constexpr std::uint8_t CMD_TE   = 1 << 2; // transmitter enable
constexpr std::uint8_t CMD_RE   = 1 << 3; // receiver enable
constexpr std::uint8_t CMD_RST  = 1 << 4; // software reset

// IMR/ISR bits
constexpr std::uint16_t INT_RXOVW   = 1 << 4;  // RX buffer overflow
constexpr std::uint16_t INT_LINKCHG = 1 << 13; // cable length change

// TX status (TSDn) bits: OWN=1 means the host owns the descriptor (idle,
// and the reset default). Writing the size with OWN=0 hands it to the card;
// the card returns OWN=1 when the frame has been sent.
constexpr std::uint32_t TSD_OWN       = 1u << 13;
constexpr std::uint32_t TSD_SIZE_MASK = 0x1FFFu; // bits 12..0

// RX configuration (RCR): accept broadcast, physical match and multicast
// frames, no wrap (the ring wraps inside the 8K+16 buffer), RX buffer
// 8K+16 (RBLEN=00), no RX FIFO threshold (start DMA once a whole frame is
// in the FIFO), unlimited DMA burst.
constexpr std::uint32_t RCR_ACCEPT_PHYSICAL  = 1u << 1;
constexpr std::uint32_t RCR_ACCEPT_MULTICAST = 1u << 2;
constexpr std::uint32_t RCR_ACCEPT_BROADCAST = 1u << 3;
constexpr std::uint32_t RCR_MXDMA_UNLIMITED  = 7u << 8;
constexpr std::uint32_t RCR_RBLEN_8K16       = 0u << 11;
constexpr std::uint32_t RCR_RXFTH_NONE       = 7u << 13;
constexpr std::uint32_t RCR_WRAP             = 0u;

// CONFIG1.DVRLOAD (bit 5): software sets it to 1 once the driver is loaded.
constexpr std::uint8_t CONFIG1_DVRLOAD = 1u << 5;

// MSR.LINKB (bit 5) reads 1 when the link is up.
constexpr std::uint8_t MSR_LINK_UP = 1u << 5;

// RX packet header, one little-endian 32-bit word at the start of each
// received block (datasheet 5.1):
//   bits 15..0  length, including the 4-byte CRC
//   bits 31..16 status: bit 0 ROK, bit 1 FAE, bit 2 CRC, bit 3 TOO LARGE,
//               bit 4 RUNT, bit 5 ISE
// so in the four bytes on the wire, the length comes first and the status
// word follows.
constexpr std::uint16_t RX_STATUS_ROK  = 1u << 0;
constexpr std::uint16_t RX_STATUS_FAE  = 1u << 1;
constexpr std::uint16_t RX_STATUS_CRC  = 1u << 2;
constexpr std::uint16_t RX_STATUS_LONG = 1u << 3;
constexpr std::uint16_t RX_STATUS_RUNT = 1u << 4;
constexpr std::uint16_t RX_STATUS_ISE  = 1u << 5;
constexpr std::uint16_t RX_STATUS_ERR_MASK =
    RX_STATUS_FAE | RX_STATUS_CRC | RX_STATUS_LONG | RX_STATUS_RUNT |
    RX_STATUS_ISE;

// Ring geometry: RBLEN=00 selects the 8K+16 byte receive buffer. CAPR is
// the read pointer minus 16 (the card adds 16 to it), which is why the
// buffer carries the extra 16 bytes. With WRAP=0 the card wraps DMA writes
// at the end of the whole 8K+16 buffer.
constexpr std::uint16_t RX_BUF_SIZE  = 8192 + 16;
constexpr std::uint16_t RX_RING_SIZE = RX_BUF_SIZE;

constexpr std::uint16_t TX_DESC_COUNT = 4;
// TSD[12:0] carries the frame size; the datasheet limits it to 1792 bytes.
constexpr std::uint16_t TX_BUF_SIZE   = 1792;

// ---------------------------------------------------------------------------
// Port I/O helpers
// ---------------------------------------------------------------------------
inline void outb(std::uint16_t port, std::uint8_t value) {
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}
inline void outw(std::uint16_t port, std::uint16_t value) {
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}
inline void outl(std::uint16_t port, std::uint32_t value) {
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}
inline std::uint8_t inb(std::uint16_t port) {
    std::uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
inline std::uint16_t inw(std::uint16_t port) {
    std::uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
inline std::uint32_t inl(std::uint16_t port) {
    std::uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

std::uint32_t pci_read(std::uint8_t bus, std::uint8_t slot,
                       std::uint8_t func, std::uint8_t offset) {
    const std::uint32_t address =
        (static_cast<std::uint32_t>(bus) << 16) |
        (static_cast<std::uint32_t>(slot) << 11) |
        (static_cast<std::uint32_t>(func) << 8) |
        (offset & 0xFC) | 0x80000000u;
    outl(PCI_ADDRESS_PORT, address);
    return inl(PCI_DATA_PORT);
}

void pci_write(std::uint8_t bus, std::uint8_t slot, std::uint8_t func,
               std::uint8_t offset, std::uint32_t value) {
    const std::uint32_t address =
        (static_cast<std::uint32_t>(bus) << 16) |
        (static_cast<std::uint32_t>(slot) << 11) |
        (static_cast<std::uint32_t>(func) << 8) |
        (offset & 0xFC) | 0x80000000u;
    outl(PCI_ADDRESS_PORT, address);
    outl(PCI_DATA_PORT, value);
}

// Print a small non-negative integer in decimal.
void serial_write_dec(std::uint32_t value) {
    char digits[10];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0 && count < 10);
    while (count > 0) {
        serial::write(digits[--count]);
    }
}

// ---------------------------------------------------------------------------
// Device state
// ---------------------------------------------------------------------------
struct Device {
    std::uint8_t  bus;
    std::uint8_t  slot;
    std::uint8_t  func;
    std::uint16_t io_base;
    std::uint8_t  irq_line;
    bool present;
    bool initialized;
};

Device device = {};
Stats device_stats = {};

// DMA buffers live in the higher-half kernel image: the card needs the
// physical (bus) address, which is the virtual one minus KERNEL_VMA.
constexpr std::uint64_t KERNEL_VMA = 0xFFFFFFFF80000000ull;

std::uint64_t dma_address(const void* p) {
    const std::uint64_t va = reinterpret_cast<std::uint64_t>(p);
    return va >= KERNEL_VMA ? va - KERNEL_VMA : va;
}

struct __attribute__((aligned(4096))) RxRing {
    std::uint8_t data[RX_BUF_SIZE];
};
struct __attribute__((aligned(4096))) TxRing {
    std::uint8_t buffers[TX_DESC_COUNT][TX_BUF_SIZE];
};

RxRing rx_ring;
TxRing tx_ring;

std::uint16_t rx_offset = 0; // software read position in the RX ring
std::uint16_t tx_current = 0; // next TX descriptor to try (0..3)

// Byte at `offset` in the RX ring, wrapping inside the 8K+16 buffer.
inline std::uint8_t rx_byte(std::uint16_t offset) {
    return rx_ring.data[offset % RX_BUF_SIZE];
}

// Read the 4-byte block header at the software read position.
void rx_read_header(std::uint16_t& length, std::uint16_t& status) {
    const std::uint16_t b0 = rx_byte(rx_offset);
    const std::uint16_t b1 = rx_byte(static_cast<std::uint16_t>(rx_offset + 1));
    const std::uint16_t b2 = rx_byte(static_cast<std::uint16_t>(rx_offset + 2));
    const std::uint16_t b3 = rx_byte(static_cast<std::uint16_t>(rx_offset + 3));
    length = static_cast<std::uint16_t>(b0 | (b1 << 8));
    status = static_cast<std::uint16_t>(b2 | (b3 << 8));
}

// Move the software read position forward by `count` bytes (rounded up to a
// 4-byte boundary) and tell the card by writing CAPR (= offset - 16).
void rx_advance(std::uint16_t count) {
    std::uint16_t step = static_cast<std::uint16_t>((count + 3u) & ~3u);
    rx_offset = static_cast<std::uint16_t>((rx_offset + step) % RX_RING_SIZE);
    outw(device.io_base + REG_CAPR,
         static_cast<std::uint16_t>(rx_offset - 16));
}

} // namespace

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------
void init() {
    device.present = false;
    device.initialized = false;

    // Scan every PCI bus/function for 10EC:8139. The vendor/device pair is
    // the low/high halves of the dword at config offset 0x00.
    for (std::uint16_t bus = 0; bus < 256 && !device.present; ++bus) {
        for (std::uint8_t slot = 0; slot < 32 && !device.present; ++slot) {
            const std::uint8_t pci_bus = static_cast<std::uint8_t>(bus);
            const std::uint32_t id = pci_read(pci_bus, slot, 0, PCI_VENDOR_ID);
            const std::uint16_t vendor = static_cast<std::uint16_t>(id & 0xFFFF);
            if (vendor == 0xFFFF) continue;
            const std::uint32_t header = pci_read(pci_bus, slot, 0, 0x0C);
            const std::uint8_t functions = (header & 0x00800000u) != 0 ? 8 : 1;
            for (std::uint8_t func = 0; func < functions; ++func) {
                const std::uint32_t function_id =
                    func == 0 ? id : pci_read(pci_bus, slot, func, PCI_VENDOR_ID);
                const std::uint16_t function_vendor =
                    static_cast<std::uint16_t>(function_id & 0xFFFF);
                const std::uint16_t device_id =
                    static_cast<std::uint16_t>(function_id >> 16);
                if (function_vendor != RTL_VENDOR_ID ||
                    device_id != RTL_DEVICE_ID) {
                    continue;
                }
                device.bus = pci_bus;
                device.slot = slot;
                device.func = func;
                device.present = true;
                break;
            }
        }
    }
    if (!device.present) {
        serial::write_string("rtl8139: no Realtek 8139 (10EC:8139) found\n");
        return;
    }

    // Enable I/O space and bus mastering so the card can DMA.
    const std::uint32_t command =
        pci_read(device.bus, device.slot, device.func, PCI_COMMAND);
    pci_write(device.bus, device.slot, device.func, PCI_COMMAND,
              command | 0x01 | 0x04); // I/O | BUSMASTER

    // BAR0 is an I/O port window: mask the low flag bits off.
    const std::uint32_t bar0 =
        pci_read(device.bus, device.slot, device.func, PCI_BAR0);
    device.io_base = static_cast<std::uint16_t>(bar0 & 0xFFFFFFFCu);

    device.irq_line = static_cast<std::uint8_t>(
        pci_read(device.bus, device.slot, device.func, PCI_INTERRUPT_LINE) & 0xFF);

    // Driver loaded: CONFIG1 is byte-wide, and the card clears DVRLOAD once
    // bus mastering is enabled.
    outb(device.io_base + REG_CONFIG1,
         static_cast<std::uint8_t>(inb(device.io_base + REG_CONFIG1) | CONFIG1_DVRLOAD));

    // -- Software reset (CR.RST) --
    outb(device.io_base + REG_COMMAND, CMD_RST);
    for (int attempt = 0; attempt < 100000; ++attempt) {
        if ((inb(device.io_base + REG_COMMAND) & CMD_RST) == 0) break;
    }

    // -- MAC address from the six MAC registers --
    for (std::uint8_t i = 0; i < 6; ++i) {
        device_stats.mac[i] = inb(device.io_base + REG_MAC0 + i);
    }

    // -- RX buffer --
    for (std::uint16_t i = 0; i < RX_BUF_SIZE; ++i) {
        rx_ring.data[i] = 0;
    }
    outl(device.io_base + REG_RXBUF,
         static_cast<std::uint32_t>(dma_address(&rx_ring.data[0])));
    rx_offset = 0;
    outw(device.io_base + REG_CAPR, 0);

    // Multicast filter: accept every multicast frame.
    outl(device.io_base + REG_MAR0, 0xFFFFFFFFu);
    outl(device.io_base + REG_MAR0 + 4, 0xFFFFFFFFu);

    // Receivers: broadcast + physical match + multicast, 8K+16 ring with no
    // wrap, no FIFO threshold, unlimited DMA burst.
    outl(device.io_base + REG_RXCONFIG,
         RCR_ACCEPT_BROADCAST | RCR_ACCEPT_PHYSICAL | RCR_ACCEPT_MULTICAST |
         RCR_RBLEN_8K16 | RCR_RXFTH_NONE | RCR_MXDMA_UNLIMITED | RCR_WRAP);

    // -- TX: four static descriptors --
    for (std::uint16_t i = 0; i < TX_DESC_COUNT; ++i) {
        outl(device.io_base + REG_TXADDR0 + i * 4,
             static_cast<std::uint32_t>(dma_address(&tx_ring.buffers[i][0])));
        // OWN=1 marks the descriptor as host-owned (idle).
        outl(device.io_base + REG_TXSTATUS0 + i * 4, TSD_OWN);
    }
    tx_current = 0;
    // TX config: default inter-frame gap and early transmit threshold; bit 16
    // (CRC) stays 0 so the card appends the FCS itself.
    outl(device.io_base + REG_TXCONFIG, 0);

    // -- Enable transmitter and receiver --
    outb(device.io_base + REG_COMMAND, CMD_TE | CMD_RE);

    // Interrupts: the stack polls, so only the overflow counter and the link
    // change are of interest.
    outw(device.io_base + REG_IMR, INT_RXOVW | INT_LINKCHG);
    outw(device.io_base + REG_ISR, inw(device.io_base + REG_ISR));

    // Initial link state from the media status register.
    device_stats.link_up = (inb(device.io_base + REG_MSR) & MSR_LINK_UP) != 0;

    device.initialized = true;
    serial::write_string("rtl8139: Realtek 8139 (10EC:8139) initialized, I/O ");
    serial_write_dec(device.io_base);
    serial::write_string(", IRQ ");
    serial_write_dec(device.irq_line);
    serial::write_string("\n");
}

bool is_present() {
    return device.present && device.initialized;
}

const Stats& stats() {
    return device_stats;
}

// ---------------------------------------------------------------------------
// Transmit
// ---------------------------------------------------------------------------
bool send_packet(const std::uint8_t* data, std::uint16_t length) {
    if (!is_present() || data == nullptr) return false;
    if (length == 0 || length > TX_BUF_SIZE) return false;

    // Pick a descriptor the host owns again (OWN=1): idle after reset or
    // returned by the card once the frame left the wire.
    std::uint16_t descriptor = tx_current;
    std::uint32_t status = 0;
    bool found = false;
    for (std::uint16_t i = 0; i < TX_DESC_COUNT; ++i) {
        status = inl(device.io_base + REG_TXSTATUS0 + descriptor * 4);
        if ((status & TSD_OWN) != 0) {
            found = true;
            break;
        }
        descriptor = static_cast<std::uint16_t>((descriptor + 1) % TX_DESC_COUNT);
    }
    if (!found) {
        device_stats.tx_dropped++;
        return false; // every descriptor is still owned by the card
    }

    std::uint8_t* buffer = &tx_ring.buffers[descriptor][0];
    for (std::uint16_t i = 0; i < length; ++i) {
        buffer[i] = data[i];
    }

    // Writing the size with OWN=0 hands the descriptor to the card; the size
    // excludes the FCS, which the card appends.
    outl(device.io_base + REG_TXSTATUS0 + descriptor * 4,
         static_cast<std::uint32_t>(length) & TSD_SIZE_MASK);
    tx_current = static_cast<std::uint16_t>((descriptor + 1) % TX_DESC_COUNT);
    device_stats.tx_packets++;
    return true;
}

// ---------------------------------------------------------------------------
// Receive (polled from the kernel idle loop)
// ---------------------------------------------------------------------------
std::uint16_t poll_receive(std::uint8_t* buffer, std::uint16_t buffer_size) {
    if (!is_present() || buffer == nullptr || buffer_size == 0) return 0;

    // CBR reflects the total number of bytes written into the RX ring since
    // reset (it is not offset by 16 like CAPR). The card has nothing for us
    // when the write position equals the software read position.
    const std::uint16_t cbr = inw(device.io_base + REG_CBR);
    if (static_cast<std::uint16_t>(cbr % RX_RING_SIZE) ==
        static_cast<std::uint16_t>(rx_offset % RX_RING_SIZE)) {
        return 0;
    }

    std::uint16_t length = 0;
    std::uint16_t status = 0;
    rx_read_header(length, status);

    // The block must be complete and good; anything else is not a frame.
    if (length < 4 || (status & RX_STATUS_ROK) == 0 ||
        (status & RX_STATUS_ERR_MASK) != 0) {
        return 0;
    }

    // The length covers the frame and its 4-byte CRC, which is stripped.
    const std::uint16_t frame_length = static_cast<std::uint16_t>(length - 4);
    const std::uint16_t copy_length =
        (frame_length < buffer_size) ? frame_length : buffer_size;
    const std::uint16_t data_start =
        static_cast<std::uint16_t>((rx_offset + 4) % RX_BUF_SIZE);
    for (std::uint16_t i = 0; i < copy_length; ++i) {
        buffer[i] = rx_ring.data[(data_start + i) % RX_BUF_SIZE];
    }

    rx_advance(static_cast<std::uint16_t>(length + 4));
    device_stats.rx_packets++;
    return copy_length;
}

} // namespace RTL8139
} // namespace Drivers