#ifndef ARCH_X86_64_TIMER_HPP
#define ARCH_X86_64_TIMER_HPP

#include "../../types.hpp"

namespace Arch {
namespace Timer {

// Programs the PIT (8253/8254) channel 0 and gates IRQ0 through the PIC.
// `frequency_hz` is clamped to [19, 1193181]; 250 Hz is a good scheduler
// tick for the Zanop quantum (4 ticks ~ 16 ms).
void init(uint32_t frequency_hz);

// Number of ticks since init(); read by the time code and diagnostics.
uint64_t ticks();

// Ticks per second, as programmed by init().
uint32_t frequency();

// Halts the CPU between interrupts until ticks() reaches `tick`. Needs
// interrupts enabled.
void wait_until(uint64_t tick);

// Seconds since 1970-01-01 from the battery-backed RTC, taken to run on UTC;
// 0 when it holds no valid date.
uint64_t unix_time();

// Called from the IRQ0 handler (vector 32): advances the tick counter and
// asks the scheduler to preempt if the quantum ran out.
void on_tick();

// Register the IRQ0 stub: called from IDT::init() wiring.
void set_idt_entry(void (*handler)());

} // namespace Timer
} // namespace Arch

#endif
