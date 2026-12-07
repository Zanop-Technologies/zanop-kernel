#include "pic.hpp"
#include "idt.hpp"
#include "timer.hpp"

namespace Arch {

void init() {
    PIC::init();
    IDT::init();
    Timer::init(250);        // preemption clock: IRQ0 -> Process::tick()
    __asm__ volatile("sti" ::: "memory");
}

} // namespace Arch