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

// One CMOS register. The index and data ports are a pair, so nothing may run
// between the two accesses.
uint8_t cmos_read(uint8_t reg) {
    uint64_t flags;
    uint8_t value;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    __asm__ volatile("outb %0, %1" : : "a"(reg), "Nd"(static_cast<uint16_t>(0x70)));
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(static_cast<uint16_t>(0x71)));
    if (flags & 0x200) __asm__ volatile("sti" : : : "memory");
    return value;
}

constexpr uint8_t RTC_STATUS_A = 0x0A;   // bit 7: update in progress
constexpr uint8_t RTC_STATUS_B = 0x0B;   // bit 1: 24-hour mode, bit 2: binary values
// second, minute, hour, day, month, year
constexpr uint8_t RTC_FIELDS[6] = {0x00, 0x02, 0x04, 0x07, 0x08, 0x09};

void rtc_read(uint8_t (&field)[6]) {
    // An update takes about 2 ms; the bound only matters without an RTC.
    for (int i = 0; i < 100000 && (cmos_read(RTC_STATUS_A) & 0x80); ++i) {}
    for (int i = 0; i < 6; ++i) field[i] = cmos_read(RTC_FIELDS[i]);
}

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

uint32_t frequency() { return configured_hz; }

void wait_until(uint64_t tick) {
    while (tick_count < tick) __asm__ volatile("hlt");
}

uint64_t unix_time() {
    // Read until two passes agree, so that no update falls between fields.
    uint8_t now[6], again[6];
    rtc_read(now);
    for (int tries = 0; tries < 10; ++tries) {
        rtc_read(again);
        bool same = true;
        for (int i = 0; i < 6; ++i) {
            if (now[i] != again[i]) same = false;
            now[i] = again[i];
        }
        if (same) break;
    }
    const uint8_t mode = cmos_read(RTC_STATUS_B);
    const bool pm = !(mode & 0x02) && (now[2] & 0x80);
    if (!(mode & 0x02)) now[2] &= 0x7F;
    if (!(mode & 0x04))
        for (uint8_t& v : now) v = static_cast<uint8_t>((v & 0x0F) + (v >> 4) * 10);
    if (!(mode & 0x02)) now[2] = static_cast<uint8_t>(now[2] % 12 + (pm ? 12 : 0));
    if (now[0] > 59 || now[1] > 59 || now[2] > 23 || now[3] < 1 || now[3] > 31 ||
        now[4] < 1 || now[4] > 12 || now[5] > 99) return 0;

    // The RTC keeps two digits of the year; this century is assumed, in which
    // every fourth year is a leap year.
    static const uint16_t days_before_month[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const uint32_t year = now[5];
    uint64_t days = 10957 + year * 365 + (year + 3) / 4;   // 10957: 1970 to 2000
    days += days_before_month[now[4] - 1] + now[3] - 1u;
    if (year % 4 == 0 && now[4] > 2) ++days;
    return ((days * 24 + now[2]) * 60 + now[1]) * 60 + now[0];
}

void on_tick() {
    ++tick_count;
    // EOI before the scheduler runs: if the quantum expired and tick() ends
    // up switching processes, the interrupted handler's frame below never
    // unwinds, so a trailing send_eoi would never execute and the PIC would
    // stop delivering IRQ0 entirely.
    PIC::send_eoi(PIC_IRQ0);
    Process::tick();           // may context-switch on the interrupted stack
}

} // namespace Timer
} // namespace Arch
