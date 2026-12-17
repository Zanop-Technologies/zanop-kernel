// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- power off. See power.hpp.
#include "power.hpp"
#include "../../types.hpp"
#include "../../fs/fs.hpp"
#include "../../drivers/serial.hpp"
#include "../../drivers/vga.hpp"

namespace {

inline void outw(uint16_t port, uint16_t value) {
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

// Writes back every mounted volume. Without this lwext4 never writes the
// superblock (free counts, clean state) or stops the journal, so the volume
// stays marked needs_recovery (issue #61).
void flush_volumes() {
    const bool clean = FS::unmount();
    serial::write_string(clean ? "fs: volumes unmounted\n" : "fs: unmount reported an error\n");
    if (!clean) VGA::println("fs: unmount reported an error");
}

[[noreturn]] void stop() {
    while (true) __asm__ volatile("cli; hlt");
}

} // namespace

namespace Arch {
namespace Power {

void shutdown() {
    flush_volumes();
    VGA::println("Shutting down...");
    // SLP_TYP=S5 | SLP_EN on the PM1a control port of the machines Zanop is
    // tested on: QEMU's default pc machine (PIIX4, 0x604), QEMU q35 and Bochs
    // (0xB004) and VirtualBox (0x4004). Real hardware needs the FADT/DSDT.
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
    VGA::println("It is now safe to turn off your computer.");
    stop();
}

void halt() {
    flush_volumes();
    VGA::println("System halted. It is now safe to turn off your computer.");
    stop();
}

} // namespace Power
} // namespace Arch
