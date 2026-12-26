#include "timer.hpp"
#include "pic.hpp"

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;

namespace Arch {
namespace Timer {
namespace {

constexpr u16 pit_channel0 = 0x40;
constexpr u16 pit_command = 0x43;
constexpr u32 pit_base_hz = 1193182;
volatile u32 tick_count = 0;

inline void outb(u16 port, u8 value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

} // namespace

void init(u32 frequency_hz)
{
    if (frequency_hz == 0) {
        frequency_hz = 100;
    }
    if (frequency_hz > pit_base_hz) {
        frequency_hz = pit_base_hz;
    }
    if (frequency_hz < 19) {
        frequency_hz = 19;
    }

    const u32 divisor = pit_base_hz / frequency_hz;
    outb(pit_command, 0x36);
    outb(pit_channel0, static_cast<u8>(divisor & 0xff));
    outb(pit_channel0, static_cast<u8>((divisor >> 8) & 0xff));
}

u32 ticks()
{
    return tick_count;
}

extern "C" void i386_timer_irq()
{
    ++tick_count;
    PIC::send_eoi(0);
}

} // namespace Timer
} // namespace Arch
