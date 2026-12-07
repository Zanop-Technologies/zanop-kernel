#include "timer.hpp"
#include "pic.hpp"
#include "../../process.hpp"
#include "../../drivers/serial.hpp"

// Programmable Interval Timer (PIT) channel 0: the preemption clock.
//
// IRQ0 is remapped to vector 32 by PIC::init(); the stub in timer.asm calls
// on_tick(), which bumps the tick counter and hands the scheduler a chance
// to switch processes when the current one has used its quantum.

namespace Arch {
namespace Timer {

extern "C" void zanop_timer_dispatch() {
    on_tick();
}

namespace {

constexpr uint16_t PIT_CHANNEL0 = 0x40;
constexpr uint16_t PIT_COMMAND  = 0x43;
constexpr uint32_t PIT_BASE_HZ  = 1193182;   // 1.193182 MHz input clock

constexpr uint8_t PIC_IRQ0 = 0;

volatile uint64_t tick_count = 0;
uint32_t configured_hz = 0;

} // namespace

void init(uint32_t frequency_hz) {
    if (frequency_hz == 0) frequency_hz = 250;
    if (frequency_hz > PIT_BASE_HZ) frequency_hz = PIT_BASE_HZ;
    if (frequency_hz < 19) frequency_hz = 19;   // divisor maxes at 65536

    const uint32_t divisor = PIT_BASE_HZ / frequency_hz;
    configured_hz = frequency_hz;

    // Channel 0, lo/hi byte access, mode 3 (square wave, mode-3 is the
    // classic choice; mode 2 rate generator is equivalent for IRQ0).
    __asm__ volatile("outb %0, %1" : : "a"(static_cast<uint8_t>(0x36)), "Nd"(PIT_COMMAND));
    __asm__ volatile("outb %0, %1" : : "a"(static_cast<uint8_t>(divisor & 0xFF)), "Nd"(PIT_CHANNEL0));
    __asm__ volatile("outb %0, %1" : : "a"(static_cast<uint8_t>((divisor >> 8) & 0xFF)), "Nd"(PIT_CHANNEL0));

    serial::write_string("timer: PIT at ");
    {
        char digits[6];
        int n = 0;
        uint32_t v = frequency_hz;
        do { digits[n++] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
        while (n) serial::write(digits[--n]);
    }
    serial::write_string(" Hz (divisor ");
    // print divisor in decimal
    char digits[6];
    int n = 0;
    uint32_t v = divisor;
    do { digits[n++] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
    while (n) serial::write(digits[--n]);
    serial::write_string(")\n");

    PIC::enable_irq(PIC_IRQ0);
}

uint64_t ticks() { return tick_count; }

void on_tick() {
    ++tick_count;
    // Diagnostics: a dot every 128 ticks shows the interrupt path is alive.
    if ((tick_count & 127) == 0) serial::write('.');
    // EOI before the scheduler runs: if the quantum expired and tick() ends
    // up switching processes, the interrupted handler's frame below never
    // unwinds, so a trailing send_eoi would never execute and the PIC would
    // stop delivering IRQ0 entirely.
    PIC::send_eoi(PIC_IRQ0);
    Process::tick();           // may context-switch on the interrupted stack
}

} // namespace Timer
} // namespace Arch
