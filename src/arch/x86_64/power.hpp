// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- power off.
#ifndef ARCH_X86_64_POWER_HPP
#define ARCH_X86_64_POWER_HPP

namespace Arch {
namespace Power {

// Flushes and unmounts every volume (FS::unmount), then powers the machine
// off. Zanop has no ACPI interpreter, so this uses the fixed sleep ports of
// QEMU, Bochs and VirtualBox; on other hardware it halts with a message that
// it is safe to switch off. Never returns.
[[noreturn]] void shutdown();

// The last step of every path that stops the machine: flushes and unmounts
// every volume and halts the CPU without powering off.
[[noreturn]] void halt();

} // namespace Power
} // namespace Arch

#endif
