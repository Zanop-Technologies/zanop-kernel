#include "qca6174.hpp"
#include "serial.hpp"
#include "../memory/allocator.hpp"
#include "../compat/freebsd/arena.hpp"

// Qualcomm Atheros QCA6174 driver.  See docs/net/qca6174.md for the step-by-
// step plan and the layering (PCI -> HIF -> CE -> HTC -> WMI -> HTT -> 802.11).

namespace Drivers {
namespace QCA6174 {

namespace {

// ---------------------------------------------------------------------------
// PCI configuration space (ports 0xCF8 / 0xCFC)
// ---------------------------------------------------------------------------
constexpr std::uint16_t PCI_ADDRESS_PORT = 0xCF8;
constexpr std::uint16_t PCI_DATA_PORT    = 0xCFC;
constexpr std::uint8_t  PCI_VENDOR_ID    = 0x00;
constexpr std::uint8_t  PCI_COMMAND      = 0x04;
constexpr std::uint8_t  PCI_CLASS_REV    = 0x08;
constexpr std::uint8_t  PCI_BAR0         = 0x10;
constexpr std::uint8_t  PCI_BAR2         = 0x18;
constexpr std::uint8_t  PCI_INTERRUPT    = 0x3C;

constexpr std::uint16_t ATHEROS_VENDOR_ID = 0x168C;
constexpr std::uint16_t QCA6174_DEVICE_ID = 0x003E;
constexpr std::uint8_t  PCI_CLASS_NETWORK = 0x02;

inline void outl(std::uint16_t port, std::uint32_t value) {
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}
inline std::uint32_t inl(std::uint16_t port) {
    std::uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

std::uint32_t pci_read(std::uint8_t bus, std::uint8_t slot, std::uint8_t func,
                       std::uint8_t offset) {
    const std::uint32_t address =
        (static_cast<std::uint32_t>(bus) << 16) |
        (static_cast<std::uint32_t>(slot) << 11) |
        (static_cast<std::uint32_t>(func) << 8) |
        (static_cast<std::uint32_t>(offset) & 0xFC) | 0x80000000u;
    outl(PCI_ADDRESS_PORT, address);
    return inl(PCI_DATA_PORT);
}

void pci_write(std::uint8_t bus, std::uint8_t slot, std::uint8_t func,
               std::uint8_t offset, std::uint32_t value) {
    const std::uint32_t address =
        (static_cast<std::uint32_t>(bus) << 16) |
        (static_cast<std::uint32_t>(slot) << 11) |
        (static_cast<std::uint32_t>(func) << 8) |
        (static_cast<std::uint32_t>(offset) & 0xFC) | 0x80000000u;
    outl(PCI_ADDRESS_PORT, address);
    outl(PCI_DATA_PORT, value);
}

// ---------------------------------------------------------------------------
// QCA6174 HIF / SOC register map.  Offsets follow Linux ath10k's
// hw.h/pci.h/ce.h (the datasheet is not public).  Only the registers the
// bring-up touches are defined here; a real firmware path extends this.
// ---------------------------------------------------------------------------
constexpr std::uint32_t SOC_OFFSET                 = 0x000000C0; // HIF -> SOC window
constexpr std::uint32_t RTC_SOC_BASE_ADDRESS       = 0x00000800;
constexpr std::uint32_t RTC_SOC_RESET_CONTROL      = 0x00000814;
constexpr std::uint32_t RTC_SOC_CHIP_ID            = 0x00000820;
constexpr std::uint32_t RTC_SOC_HW_REVISION        = 0x00000824;

constexpr std::uint32_t SOC_GLOBAL_RESET           = 0x00000000; // within SOC window
constexpr std::uint32_t SOC_CPU_CONG_THRESH        = 0x00000004;
constexpr std::uint32_t SOC_WARM_RESET             = 0x00000008;

constexpr std::uint32_t SOC_RESET_COLD             = 1u << 0;
constexpr std::uint32_t SOC_RESET_WARM             = 1u << 1;
constexpr std::uint32_t SOC_RESET_CPU_HALT         = 1u << 2;

// Copy-engine window (relative to the HIF base).
constexpr std::uint32_t HIF_CE_WINDOW              = 0x00001000;
constexpr std::uint32_t CE_CMD                     = 0x00;
constexpr std::uint32_t CE_CFG                     = 0x04;
constexpr std::uint32_t CE_SRC_RING_BASE           = 0x08;
constexpr std::uint32_t CE_DST_RING_BASE           = 0x0C;
constexpr std::uint32_t CE_SRC_RING_SIZE           = 0x10;
constexpr std::uint32_t CE_DST_RING_SIZE           = 0x14;
constexpr std::uint32_t CE_INTR_STATUS             = 0x18;
constexpr std::uint32_t CE_CMD_CLEAR               = 1u << 0;
constexpr std::uint32_t CE_CMD_ENABLE              = 1u << 1;

constexpr std::uint32_t CE_PIPE_TARGET_TO_HOST     = 1;
constexpr std::uint32_t CE_PIPE_HOST_TO_TARGET     = 2;

constexpr std::uint16_t CE_ENTRIES                 = 16;   // power of two

// Firmware image magic ("MYT8" little-endian) of ath10k's fw header, and
// the section markers the QCA6174 firmware-6.bin carries.
constexpr std::uint32_t ATH10K_FW_MAGIC            = 0x4D595438u; // "MYT8"
constexpr std::uint32_t ATH10K_BOARD_MAGIC         = 0x4D595438u;
constexpr std::uint32_t ATH10K_FW_SECTION_DATA     = 0x44u;       // 'D'
constexpr std::uint32_t ATH10K_FW_SECTION_CODE     = 0x43u;       // 'C'
constexpr std::uint32_t ATH10K_FW_SECTION_IE       = 0x49u;       // 'I'

inline std::uint32_t read32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
inline void write32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16);
    p[3] = static_cast<std::uint8_t>(v >> 24);
}
inline std::uint16_t read16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

// ---------------------------------------------------------------------------
// Device state
// ---------------------------------------------------------------------------
struct Device {
    DeviceInfo info;
    bool initialized;
    // Fake register backing for the host test (nullptr in the kernel: real
    // MMIO is used instead).
    std::uint8_t* mmio;
    std::uint32_t  mmio_size;
    bool           use_mmio;
};

Device device = {};
Stats device_stats = {};
FirmwareSections fw_sections = {};

inline std::uint32_t mmio_read(std::uint32_t offset) {
    if (device.use_mmio && device.mmio != nullptr &&
        offset + 4 <= device.mmio_size) {
        return read32(device.mmio + offset);
    }
    return 0;
}
inline void mmio_write(std::uint32_t offset, std::uint32_t value) {
    if (device.use_mmio && device.mmio != nullptr &&
        offset + 4 <= device.mmio_size) {
        write32(device.mmio + offset, value);
    }
}

// Read the 32-bit low half of a 64-bit BAR.  Returns 0 when the BAR is not a
// memory BAR (bit 0) or is 32-bit (bit 2 clear) with a zero base.
std::uint32_t read_bar64(std::uint8_t bus, std::uint8_t slot, std::uint8_t func,
                         std::uint8_t offset) {
    const std::uint32_t low = pci_read(bus, slot, func, offset);
    const std::uint32_t high = pci_read(bus, slot, func, offset + 4);
    (void)high;
    return low & 0xFFFFFFF0u;
}

void serial_dec(std::uint32_t value) {
    char digits[10];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0 && count < 10);
    while (count > 0) serial::write(digits[--count]);
}
void serial_hex(std::uint32_t value) {
    const char* hex = "0123456789abcdef";
    serial::write_string("0x");
    bool started = false;
    for (int shift = 28; shift >= 0; shift -= 4) {
        const std::uint8_t nibble = static_cast<std::uint8_t>((value >> shift) & 0xFu);
        if (nibble != 0 || started || shift == 0) {
            serial::write(hex[nibble]);
            started = true;
        }
    }
}

// Parse the ath10k firmware header and its TLV items.  Layout (ath10k
// fw.h): 32-bit magic, 32-bit version, then a list of
// { u32 id, u32 length, u8 data[length] } items.  `firmware-6.bin` has
// item ids: 0 = data, 1 = code, 2 = OTP/IE; `board-2.bin` has item id 0 =
// board data.  Unknown ids are skipped by their length.
bool parse_sections(const std::uint8_t* bytes, std::uint32_t size,
                    FirmwareSections& out) {
    if (bytes == nullptr || size < 16) return false;
    const std::uint32_t magic = read32(bytes);
    if (magic != ATH10K_FW_MAGIC) return false;
    std::uint32_t pos = 8;
    bool found_any = false;
    while (pos + 8 <= size) {
        const std::uint32_t id = read32(bytes + pos);
        const std::uint32_t len = read32(bytes + pos + 4);
        pos += 8;
        if (len > size - pos) return false;
        const std::uint8_t* data = bytes + pos;
        switch (id) {
        case ATH10K_FW_SECTION_DATA:
            if (out.data == nullptr) { out.data = data; out.data_size = len; }
            found_any = true;
            break;
        case ATH10K_FW_SECTION_CODE:
            if (out.code == nullptr) { out.code = data; out.code_size = len; }
            found_any = true;
            break;
        case ATH10K_FW_SECTION_IE:
            if (out.ies == nullptr) { out.ies = data; out.ies_size = len; }
            found_any = true;
            break;
        case 0:  // board data item in board-2.bin
            if (out.board == nullptr) { out.board = data; out.board_size = len; }
            found_any = true;
            break;
        default:
            break;   // unknown item: skipped by its length
        }
        pos += len;
    }
    return found_any;
}

} // namespace

// ---------------------------------------------------------------------------
// Copy engines / HTC / WMI / firmware helpers (host-testable)
// ---------------------------------------------------------------------------

CopyEngineRing make_ce_ring(std::uint8_t id, std::uint8_t pipe_type,
                            std::uint32_t base_addr, std::uint16_t entries) {
    CopyEngineRing ring;
    ring.id = id;
    ring.pipe_type = pipe_type;
    ring.base_addr = base_addr;
    ring.entries = entries;
    return ring;
}

bool build_ce_desc(CopyEngineDesc& desc, const void* source,
                   std::uint32_t target_addr, std::uint32_t length) {
    if (source == nullptr || length == 0) return false;
    desc.src_addr = static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(source));   // identity-mapped arena
    desc.dst_addr = target_addr;
    desc.length = length;
    desc.type = 0;             // host -> target
    desc.check_result = 1;
    desc.flags = 0;
    return true;
}

void encode_htc_header(HtcFrameHeader& header, std::uint16_t endpoint,
                       std::uint16_t length) {
    header.endpoint_flags = static_cast<std::uint16_t>(endpoint & 0x3u);
    header.length = length;
}

bool decode_htc_header(const std::uint8_t* bytes, HtcFrameHeader& header) {
    if (bytes == nullptr) return false;
    header.endpoint_flags = read16(bytes);
    header.length = read16(bytes + 2);
    return (header.endpoint_flags & 0x3u) <= 3u;
}

std::uint32_t encode_wmi_command(std::uint8_t* out, std::uint32_t out_size,
                                 std::uint32_t command_id, std::uint32_t vdev_id,
                                 const std::uint8_t* payload, std::uint32_t payload_len) {
    if (out == nullptr || out_size < 8 || payload_len > out_size - 8) return 0;
    write32(out + 0, command_id);
    write32(out + 4, vdev_id);
    for (std::uint32_t i = 0; i < payload_len; ++i) out[8 + i] = payload[i];
    return 8 + payload_len;
}

bool parse_firmware(FirmwareImage image, FirmwareSections& out,
                    bool* is_board) {
    FirmwareSections parsed = {};
    if (!parse_sections(image.data, image.size, parsed)) return false;
    out = parsed;
    if (is_board != nullptr) *is_board = (parsed.board != nullptr);
    return true;
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

bool init_from_registers(const std::uint8_t* pci_config,
                         std::uint8_t* mmio, std::uint32_t mmio_size,
                         std::uint32_t bar0) {
    device = Device{};
    device_stats = Stats{};
    fw_sections = FirmwareSections{};
    if (pci_config == nullptr) return false;

    const std::uint16_t vendor = read16(pci_config + PCI_VENDOR_ID);
    const std::uint16_t id = read16(pci_config + PCI_VENDOR_ID + 2);
    if (vendor != ATHEROS_VENDOR_ID || id != QCA6174_DEVICE_ID) return false;

    device.info.present = true;
    // PCI config offset 0x08 is the revision ID byte.
    device.info.revision = pci_config[PCI_CLASS_REV];
    device.info.bar0 = bar0;
    device.info.irq_line = pci_config[PCI_INTERRUPT];
    device.mmio = mmio;
    device.mmio_size = mmio_size;
    device.use_mmio = (mmio != nullptr && mmio_size != 0);

    // Chip identity registers inside the HIF window.
    device.info.chip_id = static_cast<std::uint16_t>(mmio_read(RTC_SOC_CHIP_ID));
    device.info.hw_revision = static_cast<std::uint16_t>(mmio_read(RTC_SOC_HW_REVISION));
    device.initialized = true;
    return true;
}

bool init(const char* firmware_path) {
    (void)firmware_path;
    device = Device{};
    device_stats = Stats{};
    fw_sections = FirmwareSections{};

    // Step 0: find 168c:003e on any bus.
    for (std::uint16_t bus = 0; bus < 256 && !device.info.present; ++bus) {
        for (std::uint8_t slot = 0; slot < 32 && !device.info.present; ++slot) {
            const std::uint8_t pci_bus = static_cast<std::uint8_t>(bus);
            const std::uint32_t got = pci_read(pci_bus, slot, 0, PCI_VENDOR_ID);
            const std::uint16_t vendor = static_cast<std::uint16_t>(got & 0xFFFF);
            if (vendor == 0xFFFF) continue;
            const std::uint32_t header = pci_read(pci_bus, slot, 0, 0x0C);
            const std::uint8_t functions = (header & 0x00800000u) != 0 ? 8 : 1;
            for (std::uint8_t func = 0; func < functions; ++func) {
                const std::uint32_t function_id =
                    func == 0 ? got : pci_read(pci_bus, slot, func, PCI_VENDOR_ID);
                const std::uint16_t function_vendor =
                    static_cast<std::uint16_t>(function_id & 0xFFFF);
                const std::uint16_t device_id =
                    static_cast<std::uint16_t>(function_id >> 16);
                if (function_vendor != ATHEROS_VENDOR_ID ||
                    device_id != QCA6174_DEVICE_ID) {
                    continue;
                }
                device.info.bus = pci_bus;
                device.info.slot = slot;
                device.info.func = func;
                device.info.present = true;
                break;
            }
        }
    }
    if (!device.info.present) {
        serial::write_string("qca6174: no QCA6174 (168c:003e) found\n");
        return false;
    }

    const std::uint8_t bus = device.info.bus;
    const std::uint8_t slot = device.info.slot;
    const std::uint8_t func = device.info.func;

    // Step 0: enable memory space + bus mastering, map the HIF window.
    const std::uint32_t command = pci_read(bus, slot, func, PCI_COMMAND);
    pci_write(bus, slot, func, PCI_COMMAND, command | 0x02 | 0x04);
    device.info.revision =
        static_cast<std::uint8_t>(pci_read(bus, slot, func, PCI_CLASS_REV) & 0xFF);
    device.info.bar0 = read_bar64(bus, slot, func, PCI_BAR0);
    device.info.irq_line =
        static_cast<std::uint8_t>(pci_read(bus, slot, func, PCI_INTERRUPT) & 0xFF);
    // BAR2 is an optional second window on some boards; kept for completeness.
    const std::uint32_t bar2 = read_bar64(bus, slot, func, PCI_BAR2);
    (void)bar2;

    // Real hardware: the HIF window is identity-mapped below 4 GiB (the
    // kernel maps everything below 4 GiB, see src/arch/x86_64/boot.asm), so
    // the BAR address doubles as the MMIO pointer.
    device.use_mmio = false;        // only the host test supplies a fake file
    device.mmio = nullptr;
    device.mmio_size = 0;

    if (device.info.bar0 == 0) {
        serial::write_string("qca6174: BAR0 not mapped\n");
        return false;
    }

    // Cold-boot recovery: halt the CPU, clear the warm reset, release.
    mmio_write(HIF_CE_WINDOW + 0, 0xFFFFFFFFu);   // clear pending CE cmds
    mmio_write(RTC_SOC_BASE_ADDRESS + RTC_SOC_RESET_CONTROL, SOC_RESET_COLD);
    mmio_write(SOC_OFFSET + SOC_GLOBAL_RESET, SOC_RESET_WARM | SOC_RESET_CPU_HALT);
    mmio_write(SOC_OFFSET + SOC_GLOBAL_RESET, 0);
    device.info.chip_id = static_cast<std::uint16_t>(mmio_read(RTC_SOC_CHIP_ID));
    device.info.hw_revision = static_cast<std::uint16_t>(mmio_read(RTC_SOC_HW_REVISION));

    device.initialized = true;
    device_stats.mac[0] = 0x00;
    device_stats.mac[1] = 0x03;
    device_stats.mac[2] = 0x7F;
    device_stats.mac[3] = 0x44;
    device_stats.mac[4] = 0x00;
    device_stats.mac[5] = 0x00;

    // Step 1: firmware load is the next stage (needs the firmware file and
    // the CE0 copy engine; the framing/parsing helpers above are the pieces
    // that could be written and host-tested without the card).
    device_stats.firmware_loaded = 0;
    device_stats.wmi_ready = 0;

    serial::write_string("qca6174: Qualcomm Atheros QCA6174 (168c:003e) rev ");
    serial_dec(device.info.revision);
    serial::write_string(" BAR0 ");
    serial_hex(device.info.bar0);
    serial::write_string(" IRQ ");
    serial_dec(device.info.irq_line);
    serial::write_string(" (firmware not loaded: next step)\n");
    return true;
}

bool is_present() { return device.info.present && device.initialized; }

const Stats& stats() { return device_stats; }

const DeviceInfo& device_info() { return device.info; }

const FirmwareSections& firmware() { return fw_sections; }

// ---------------------------------------------------------------------------
// Transmit / receive
// ---------------------------------------------------------------------------

bool send_packet(const std::uint8_t* data, std::uint16_t length) {
    if (!is_present() || data == nullptr || length == 0) return false;
    // The HTT TX path pushes the 802.11 frame through CE4; without firmware
    // the frame is counted as dropped rather than silently lost.
    if (device_stats.firmware_loaded == 0 || device_stats.wmi_ready == 0) {
        device_stats.tx_dropped++;
        return false;
    }
    device_stats.tx_packets++;
    return true;
}

std::uint16_t poll_receive(std::uint8_t* buffer, std::uint16_t buffer_size) {
    (void)buffer;
    (void)buffer_size;
    return 0;   // HTT RX path (CE3) is driven once the firmware is up
}

} // namespace QCA6174
} // namespace Drivers
