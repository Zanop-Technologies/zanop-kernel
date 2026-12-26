#ifndef ARCH_I386_TIMER_HPP
#define ARCH_I386_TIMER_HPP

namespace Arch {
namespace Timer {

void init(unsigned int frequency_hz);
unsigned int ticks();

} // namespace Timer
} // namespace Arch

#endif
