#include "sdhci.hpp"
#include "serial.hpp"

namespace {

constexpr std::uint16_t PCI_ADDRESS = 0xCF8;
constexpr std::uint16_t PCI_DATA = 0xCFC;
constexpr std::uint8_t PCI_COMMAND = 0x04;
constexpr std::uint8_t PCI_BAR0 = 0x10;
constexpr std::uint8_t PCI_CLASS_REVISION = 0x08;
constexpr std::uint8_t PCI_HEADER_TYPE = 0x0E;
constexpr std::uint16_t PCI_COMMAND_MEMORY = 1u << 1;
constexpr std::uint16_t PCI_VENDOR_NONE = 0xFFFF;
constexpr std::uint8_t PCI_CLASS_MASS_STORAGE = 0x08;
constexpr std::uint8_t PCI_SUBCLASS_SD_HOST = 0x05;
constexpr std::size_t MAX_CONTROLLERS = 4;
constexpr std::uint32_t SECTOR_SIZE = 512;
constexpr std::uint32_t POLL_LIMIT = 1000000;
constexpr std::uint32_t MAX_SECTOR_COUNT = 0xFFFFFFFFu;

constexpr std::uint32_t REG_ARGUMENT = 0x08;
constexpr std::uint32_t REG_TRANSFER_MODE = 0x0C;
constexpr std::uint32_t REG_COMMAND = 0x0E;
constexpr std::uint32_t REG_RESPONSE0 = 0x10;
constexpr std::uint32_t REG_BUFFER = 0x20;
constexpr std::uint32_t REG_PRESENT_STATE = 0x24;
constexpr std::uint32_t REG_BLOCK_SIZE = 0x04;
constexpr std::uint32_t REG_BLOCK_COUNT = 0x06;
constexpr std::uint32_t REG_CLOCK_CONTROL = 0x2C;
constexpr std::uint32_t REG_SOFTWARE_RESET = 0x2F;
constexpr std::uint32_t REG_INTERRUPT_STATUS = 0x30;
constexpr std::uint32_t REG_ERROR_STATUS = 0x32;
constexpr std::uint32_t REG_INTERRUPT_ENABLE = 0x34;
constexpr std::uint32_t REG_ERROR_ENABLE = 0x36;
constexpr std::uint32_t REG_INTERRUPT_SIGNAL = 0x38;
constexpr std::uint32_t REG_ERROR_SIGNAL = 0x3A;
constexpr std::uint32_t REG_HOST_CONTROL = 0x28;
constexpr std::uint32_t REG_POWER_CONTROL = 0x29;
constexpr std::uint32_t REG_CAPABILITIES = 0x40;
constexpr std::uint32_t REG_HOST_VERSION = 0xFE;

constexpr std::uint16_t INT_COMMAND_COMPLETE = 1u << 0;
constexpr std::uint16_t INT_TRANSFER_COMPLETE = 1u << 1;
constexpr std::uint16_t INT_BUFFER_WRITE_READY = 1u << 4;
constexpr std::uint16_t INT_BUFFER_READ_READY = 1u << 5;
constexpr std::uint16_t INT_ERROR = 1u << 15;
constexpr std::uint16_t PRESENT_COMMAND_INHIBIT = 1u << 0;
constexpr std::uint16_t PRESENT_DATA_INHIBIT = 1u << 1;
constexpr std::uint32_t PRESENT_CARD_INSERTED = 1u << 16;
constexpr std::uint16_t CLOCK_INTERNAL_ENABLE = 1u << 0;
constexpr std::uint16_t CLOCK_STABLE = 1u << 1;
constexpr std::uint16_t CLOCK_CARD_ENABLE = 1u << 2;
constexpr std::uint32_t CMD_DATA_PRESENT = 1u << 5;
constexpr std::uint16_t TRANSFER_READ = 1u << 4;
constexpr std::uint16_t TRANSFER_BLOCK_COUNT_ENABLE = 1u << 1;

struct Controller {
    volatile std::uint8_t* registers;
    Drivers::SDHCI::DeviceInfo info;
    std::uint32_t base_clock_mhz;
    std::uint8_t spec_version;
    bool present;
};

Controller controllers[MAX_CONTROLLERS] = {};
std::size_t controller_count = 0;

std::uint32_t pci_address(std::uint8_t bus, std::uint8_t slot,
                          std::uint8_t function, std::uint8_t reg) {
    return 0x80000000u | (static_cast<std::uint32_t>(bus) << 16) |
           (static_cast<std::uint32_t>(slot) << 11) |
           (static_cast<std::uint32_t>(function) << 8) | (reg & 0xFC);
}

std::uint32_t pci_read(std::uint8_t bus, std::uint8_t slot,
                       std::uint8_t function, std::uint8_t reg) {
    const std::uint32_t address = pci_address(bus, slot, function, reg);
    __asm__ volatile("outl %0, %1" : : "a"(address), "Nd"(PCI_ADDRESS));
    std::uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(PCI_DATA));
    return value;
}

void pci_write16(std::uint8_t bus, std::uint8_t slot, std::uint8_t function,
                 std::uint8_t reg, std::uint16_t value) {
    const std::uint32_t address = pci_address(bus, slot, function, reg);
    __asm__ volatile("outl %0, %1" : : "a"(address), "Nd"(PCI_ADDRESS));
    const std::uint16_t port = PCI_DATA + (reg & 2);
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

std::uint16_t read16(const volatile std::uint8_t* base, std::uint32_t offset) {
    return static_cast<std::uint16_t>(base[offset]) |
           (static_cast<std::uint16_t>(base[offset + 1]) << 8);
}

std::uint32_t read32(const volatile std::uint8_t* base, std::uint32_t offset) {
    return static_cast<std::uint32_t>(base[offset]) |
           (static_cast<std::uint32_t>(base[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(base[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(base[offset + 3]) << 24);
}

void write16(volatile std::uint8_t* base, std::uint32_t offset, std::uint16_t value) {
    base[offset] = static_cast<std::uint8_t>(value);
    base[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void write32(volatile std::uint8_t* base, std::uint32_t offset, std::uint32_t value) {
    for (std::uint32_t byte = 0; byte < 4; ++byte) {
        base[offset + byte] = static_cast<std::uint8_t>(value >> (byte * 8));
    }
}

bool wait_clear(volatile std::uint8_t* regs, std::uint32_t offset,
                std::uint16_t mask) {
    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        if ((read16(regs, offset) & mask) == 0) return true;
        __asm__ volatile("pause");
    }
    return false;
}

bool set_clock(Controller& controller, std::uint32_t target_khz) {
    if (controller.base_clock_mhz == 0 || target_khz == 0) return false;
    volatile std::uint8_t* regs = controller.registers;
    std::uint16_t clock = read16(regs, REG_CLOCK_CONTROL);
    write16(regs, REG_CLOCK_CONTROL, clock & ~CLOCK_CARD_ENABLE);
    clock = read16(regs, REG_CLOCK_CONTROL) & 0x00FF;

    const std::uint32_t base_khz = controller.base_clock_mhz * 1000;
    std::uint32_t divisor = 1;
    const std::uint32_t max_divisor = controller.spec_version >= 3 ? 2046 : 256;
    while (base_khz / divisor > target_khz && divisor < max_divisor) {
        divisor <<= 1;
    }
    if (base_khz / divisor > target_khz) return false;

    const std::uint32_t encoded = divisor == 1 ? 0 : divisor / 2;
    clock |= CLOCK_INTERNAL_ENABLE;
    clock |= static_cast<std::uint16_t>((encoded & 0xFF) << 8);
    if (controller.spec_version >= 3) {
        clock |= static_cast<std::uint16_t>(((encoded >> 8) & 0x3) << 6);
    }
    write16(regs, REG_CLOCK_CONTROL, clock);
    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        if (read16(regs, REG_CLOCK_CONTROL) & CLOCK_STABLE) {
            write16(regs, REG_CLOCK_CONTROL, clock | CLOCK_CARD_ENABLE);
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

bool reset_controller(Controller& controller) {
    volatile std::uint8_t* regs = controller.registers;
    regs[REG_SOFTWARE_RESET] = 1;
    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        if ((regs[REG_SOFTWARE_RESET] & 1) == 0) return true;
        __asm__ volatile("pause");
    }
    return false;
}

void clear_status(volatile std::uint8_t* regs) {
    write16(regs, REG_INTERRUPT_STATUS, 0xFFFF);
    write16(regs, REG_ERROR_STATUS, 0xFFFF);
}

bool wait_command(volatile std::uint8_t* regs) {
    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        const std::uint16_t errors = read16(regs, REG_ERROR_STATUS);
        if (errors != 0) {
            write16(regs, REG_ERROR_STATUS, errors);
            return false;
        }
        const std::uint16_t status = read16(regs, REG_INTERRUPT_STATUS);
        if (status & INT_ERROR) {
            write16(regs, REG_INTERRUPT_STATUS, status);
            return false;
        }
        if (status & INT_COMMAND_COMPLETE) {
            write16(regs, REG_INTERRUPT_STATUS, INT_COMMAND_COMPLETE);
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

bool send_command(Controller& controller, std::uint8_t command,
                 std::uint32_t argument, std::uint16_t response_flags,
                 std::uint32_t response[4], bool wait_data) {
    volatile std::uint8_t* regs = controller.registers;
    std::uint16_t inhibit = PRESENT_COMMAND_INHIBIT;
    if (wait_data) inhibit |= PRESENT_DATA_INHIBIT;
    if (!wait_clear(regs, REG_PRESENT_STATE, inhibit)) return false;

    clear_status(regs);
    write32(regs, REG_ARGUMENT, argument);
    write16(regs, REG_COMMAND,
            static_cast<std::uint16_t>((command << 8) | response_flags));
    if (!wait_command(regs)) return false;

    if (response != nullptr && response_flags != 0) {
        std::uint32_t raw_response[4] = {};
        for (std::uint32_t word = 0; word < 4; ++word) {
            const std::uint32_t response_word =
                (response_flags & 0x3) == 1 ? 3 - word : word;
            raw_response[word] =
                read32(regs, REG_RESPONSE0 + response_word * 4);
        }
        if ((response_flags & 0x3) == 1) {
            for (std::uint32_t word = 0; word < 4; ++word) {
                response[word] = raw_response[word] << 8;
                if (word < 3) {
                    response[word] |= raw_response[word + 1] >> 24;
                }
            }
        } else {
            response[0] = raw_response[0];
        }
    }
    return true;
}

std::uint32_t csd_bits(const std::uint32_t response[4],
                       std::uint8_t most_significant,
                       std::uint8_t least_significant) {
    std::uint32_t value = 0;
    for (int bit = most_significant; bit >= least_significant; --bit) {
        const std::uint32_t word = static_cast<std::uint32_t>((127 - bit) / 32);
        const std::uint32_t word_lsb = 96 - word * 32;
        value = (value << 1) | ((response[word] >> (bit - word_lsb)) & 1u);
    }
    return value;
}

bool read_capacity(Controller& controller, std::uint64_t& sectors) {
    std::uint32_t response[4] = {};
    const std::uint32_t argument =
        static_cast<std::uint32_t>(controller.info.relative_address) << 16;
    if (!send_command(controller, 9, argument, 0x09, response, false)) {
        serial::write_string("sdhci: CMD9 failed\n");
        return false;
    }

    const std::uint32_t structure = csd_bits(response, 127, 126);
    if (structure == 1) {
        const std::uint32_t size = csd_bits(response, 69, 48);
        sectors = (static_cast<std::uint64_t>(size) + 1) * 1024;
        return sectors != 0;
    }
    if (structure != 0) return false;

    const std::uint32_t size = csd_bits(response, 73, 62);
    const std::uint32_t multiplier = csd_bits(response, 49, 47);
    const std::uint32_t read_block_length = csd_bits(response, 83, 80);
    if (read_block_length > 11) return false;
    const std::uint64_t blocks = (static_cast<std::uint64_t>(size) + 1) <<
                                 (multiplier + 2);
    const std::uint64_t bytes = blocks << read_block_length;
    sectors = bytes / SECTOR_SIZE;
    return sectors != 0;
}

bool initialize_card(Controller& controller) {
    volatile std::uint8_t* regs = controller.registers;
    if ((read32(regs, REG_PRESENT_STATE) & PRESENT_CARD_INSERTED) == 0) {
        serial::write_string("sdhci: no card is inserted\n");
        return false;
    }
    if (!reset_controller(controller)) {
        serial::write_string("sdhci: controller reset timed out\n");
        return false;
    }

    write16(regs, REG_INTERRUPT_ENABLE, 0xFFFF);
    write16(regs, REG_ERROR_ENABLE, 0xFFFF);
    write16(regs, REG_INTERRUPT_SIGNAL, 0);
    write16(regs, REG_ERROR_SIGNAL, 0);
    clear_status(regs);
    regs[REG_HOST_CONTROL] = 0;
    regs[REG_POWER_CONTROL] = 0x0F;

    if (!set_clock(controller, 400)) {
        serial::write_string("sdhci: could not set initialization clock\n");
        return false;
    }
    for (std::uint32_t delay = 0; delay < 10000; ++delay) {
        __asm__ volatile("pause");
    }

    std::uint32_t response[4] = {};
    if (!send_command(controller, 0, 0, 0, nullptr, false)) {
        serial::write_string("sdhci: CMD0 failed\n");
        return false;
    }
    const bool version2 = send_command(controller, 8, 0x1AA, 0x1A,
                                       response, false) &&
                          (response[0] & 0xFFF) == 0x1AA;

    bool ready = false;
    std::uint32_t ocr = 0;
    for (std::uint32_t attempt = 0; attempt < 1000; ++attempt) {
        if (!send_command(controller, 55, 0, 0x1A, response, false) ||
            !send_command(controller, 41,
                          0x00FF8000u | (version2 ? 0x40000000u : 0),
                          0x02, response, false)) {
            serial::write_string("sdhci: ACMD41 initialization failed\n");
            return false;
        }
        ocr = response[0];
        if ((ocr & 0x00FF8000u) == 0) {
            serial::write_string("sdhci: card reports unsupported voltage\n");
            return false;
        }
        if (ocr & 0x80000000u) {
            ready = true;
            break;
        }
        for (std::uint32_t delay = 0; delay < 1000; ++delay) {
            __asm__ volatile("pause");
        }
    }
    if (!ready) {
        serial::write_string("sdhci: card power-up timed out\n");
        return false;
    }
    controller.info.high_capacity = (ocr & 0x40000000u) != 0;

    if (!send_command(controller, 2, 0, 0x09, response, false) ||
        !send_command(controller, 3, 0, 0x1A, response, false)) {
        serial::write_string("sdhci: CID/RCA command failed\n");
        return false;
    }
    controller.info.relative_address = static_cast<std::uint16_t>(response[0] >> 16);
    if (controller.info.relative_address == 0) {
        serial::write_string("sdhci: card returned an invalid RCA\n");
        return false;
    }
    if (!read_capacity(controller, controller.info.sectors)) {
        serial::write_string("sdhci: CSD capacity read failed\n");
        return false;
    }
    if (!send_command(controller, 7,
                      static_cast<std::uint32_t>(controller.info.relative_address) << 16,
                      0x1B, response, true)) {
        serial::write_string("sdhci: card selection failed\n");
        return false;
    }
    if (!controller.info.high_capacity &&
        !send_command(controller, 16, SECTOR_SIZE, 0x1A, response, false)) {
        serial::write_string("sdhci: block length setup failed\n");
        return false;
    }

    if (!set_clock(controller, 25000)) {
        serial::write_string("sdhci: could not set transfer clock\n");
        return false;
    }
    return true;
}

bool find_registers(std::uint8_t bus, std::uint8_t slot, std::uint8_t function,
                    volatile std::uint8_t*& regs) {
    const std::uint32_t class_revision =
        pci_read(bus, slot, function, PCI_CLASS_REVISION);
    if ((class_revision >> 24) != PCI_CLASS_MASS_STORAGE ||
        ((class_revision >> 16) & 0xFF) != PCI_SUBCLASS_SD_HOST) {
        return false;
    }
    serial::write_string("sdhci: PCI host controller found\n");

    const std::uint32_t bar = pci_read(bus, slot, function, PCI_BAR0);
    if (bar == 0xFFFFFFFF || (bar & 1) != 0 || (bar & 0xFFFFFFF0u) == 0) {
        serial::write_string("sdhci: invalid memory BAR\n");
        return false;
    }
    std::uint64_t address = bar & 0xFFFFFFF0u;
    if ((bar & 0x6) == 0x4) {
        const std::uint32_t high = pci_read(bus, slot, function, PCI_BAR0 + 4);
        address |= static_cast<std::uint64_t>(high) << 32;
    }
    if (address > 0xFFFFFFFFu || address + 0x100 > 0x100000000ull) {
        serial::write_string("sdhci: BAR is outside the identity-mapped range\n");
        return false;
    }

    const std::uint16_t command = static_cast<std::uint16_t>(
        pci_read(bus, slot, function, PCI_COMMAND));
    pci_write16(bus, slot, function, PCI_COMMAND, command | PCI_COMMAND_MEMORY);
    regs = reinterpret_cast<volatile std::uint8_t*>(
        static_cast<std::uintptr_t>(address));
    return true;
}

bool attach_controller(std::uint8_t bus, std::uint8_t slot, std::uint8_t function) {
    if (controller_count >= MAX_CONTROLLERS) return false;
    volatile std::uint8_t* regs = nullptr;
    if (!find_registers(bus, slot, function, regs)) return false;

    Controller& controller = controllers[controller_count];
    controller.registers = regs;
    const std::uint32_t capabilities = read32(regs, REG_CAPABILITIES);
    controller.base_clock_mhz = (capabilities >> 8) & 0xFF;
    controller.spec_version = static_cast<std::uint8_t>(read16(regs, REG_HOST_VERSION));
    controller.info.controller = static_cast<std::uint8_t>(controller_count);
    if (controller.base_clock_mhz == 0 ||
        controller.spec_version == 0xFF) {
        serial::write_string("sdhci: invalid host capabilities\n");
        return false;
    }
    if (!initialize_card(controller)) {
        serial::write_string("sdhci: card initialization failed\n");
        return false;
    }
    controller.present = true;
    ++controller_count;
    serial::write_string("sdhci: SD card ready\n");
    return true;
}

bool transfer_sector(Controller& controller, std::uint32_t lba,
                     std::uint8_t* buffer, bool write) {
    if (buffer == nullptr) return false;
    if (!controller.info.high_capacity && lba > MAX_SECTOR_COUNT / SECTOR_SIZE) {
        return false;
    }
    const std::uint32_t argument = controller.info.high_capacity
        ? lba
        : lba * SECTOR_SIZE;
    volatile std::uint8_t* regs = controller.registers;
    if (!wait_clear(regs, REG_PRESENT_STATE,
                    PRESENT_COMMAND_INHIBIT | PRESENT_DATA_INHIBIT)) {
        return false;
    }

    clear_status(regs);
    write16(regs, REG_BLOCK_SIZE, SECTOR_SIZE);
    write16(regs, REG_BLOCK_COUNT, 1);
    write16(regs, REG_TRANSFER_MODE,
            TRANSFER_BLOCK_COUNT_ENABLE | (write ? 0 : TRANSFER_READ));
    write32(regs, REG_ARGUMENT, argument);
    write16(regs, REG_COMMAND,
            static_cast<std::uint16_t>((write ? 24 : 17) << 8) |
            static_cast<std::uint16_t>(CMD_DATA_PRESENT | 0x1A));

    if (!wait_command(regs)) return false;
    const std::uint16_t ready_mask =
        write ? INT_BUFFER_WRITE_READY : INT_BUFFER_READ_READY;
    bool ready = false;
    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        const std::uint16_t errors = read16(regs, REG_ERROR_STATUS);
        const std::uint16_t status = read16(regs, REG_INTERRUPT_STATUS);
        if (errors != 0 || (status & INT_ERROR) != 0) {
            if (errors != 0) write16(regs, REG_ERROR_STATUS, errors);
            if (status != 0) write16(regs, REG_INTERRUPT_STATUS, status);
            return false;
        }
        if (status & ready_mask) {
            write16(regs, REG_INTERRUPT_STATUS, ready_mask);
            ready = true;
            break;
        }
        __asm__ volatile("pause");
    }
    if (!ready) return false;

    for (std::uint32_t word = 0; word < SECTOR_SIZE / 4; ++word) {
        if (write) {
            const std::uint32_t value =
                static_cast<std::uint32_t>(buffer[word * 4]) |
                (static_cast<std::uint32_t>(buffer[word * 4 + 1]) << 8) |
                (static_cast<std::uint32_t>(buffer[word * 4 + 2]) << 16) |
                (static_cast<std::uint32_t>(buffer[word * 4 + 3]) << 24);
            auto* data = reinterpret_cast<volatile std::uint32_t*>(
                regs + REG_BUFFER);
            *data = value;
        } else {
            const auto* data = reinterpret_cast<volatile const std::uint32_t*>(
                regs + REG_BUFFER);
            const std::uint32_t value = *data;
            for (std::uint32_t byte = 0; byte < 4; ++byte) {
                buffer[word * 4 + byte] =
                    static_cast<std::uint8_t>(value >> (byte * 8));
            }
        }
    }

    for (std::uint32_t attempt = 0; attempt < POLL_LIMIT; ++attempt) {
        const std::uint16_t errors = read16(regs, REG_ERROR_STATUS);
        const std::uint16_t status = read16(regs, REG_INTERRUPT_STATUS);
        if (errors != 0 || (status & INT_ERROR) != 0) {
            if (errors != 0) write16(regs, REG_ERROR_STATUS, errors);
            if (status != 0) write16(regs, REG_INTERRUPT_STATUS, status);
            return false;
        }
        if (status & INT_TRANSFER_COMPLETE) {
            write16(regs, REG_INTERRUPT_STATUS, INT_TRANSFER_COMPLETE);
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

} // namespace

namespace Drivers {
namespace SDHCI {

void init() {
    controller_count = 0;
    for (std::uint16_t bus = 0; bus < 256 && controller_count < MAX_CONTROLLERS; ++bus) {
        for (std::uint8_t slot = 0; slot < 32 && controller_count < MAX_CONTROLLERS; ++slot) {
            const std::uint32_t id = pci_read(static_cast<std::uint8_t>(bus), slot, 0, 0);
            const std::uint32_t vendor = id & 0xFFFF;
            if (vendor == PCI_VENDOR_NONE) continue;
            const std::uint8_t header_type =
                static_cast<std::uint8_t>(pci_read(static_cast<std::uint8_t>(bus), slot, 0,
                                                   PCI_HEADER_TYPE) >> 16);
            const std::uint8_t functions = (header_type & 0x80) ? 8 : 1;
            for (std::uint8_t function = 0;
                 function < functions && controller_count < MAX_CONTROLLERS; ++function) {
                if (function != 0 &&
                    (pci_read(static_cast<std::uint8_t>(bus), slot, function, 0) & 0xFFFF) ==
                        PCI_VENDOR_NONE) {
                    continue;
                }
                attach_controller(static_cast<std::uint8_t>(bus), slot, function);
            }
        }
    }
}

std::size_t device_count() { return controller_count; }

const DeviceInfo* device_info(std::size_t index) {
    if (index >= controller_count) return nullptr;
    return &controllers[index].info;
}

bool read_sectors(std::size_t device, std::uint32_t lba, std::uint32_t count,
                  std::uint8_t* buffer) {
    if (device >= controller_count || count == 0 || buffer == nullptr) return false;
    Controller& controller = controllers[device];
    if (lba >= controller.info.sectors || count > controller.info.sectors - lba) return false;
    for (std::uint32_t sector = 0; sector < count; ++sector) {
        if (!transfer_sector(controller, lba + sector,
                             buffer + static_cast<std::size_t>(sector) * SECTOR_SIZE,
                             false)) {
            return false;
        }
    }
    return true;
}

bool write_sectors(std::size_t device, std::uint32_t lba, std::uint32_t count,
                   const std::uint8_t* buffer) {
    if (device >= controller_count || count == 0 || buffer == nullptr) return false;
    Controller& controller = controllers[device];
    if (lba >= controller.info.sectors || count > controller.info.sectors - lba) return false;
    for (std::uint32_t sector = 0; sector < count; ++sector) {
        if (!transfer_sector(controller, lba + sector,
                             const_cast<std::uint8_t*>(
                                 buffer + static_cast<std::size_t>(sector) * SECTOR_SIZE),
                             true)) {
            return false;
        }
    }
    return true;
}

} // namespace SDHCI
} // namespace Drivers
