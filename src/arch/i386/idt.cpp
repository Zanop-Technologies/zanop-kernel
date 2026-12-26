#include "idt.hpp"

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;

extern "C" void i386_timer_interrupt();
extern "C" void i386_exception_common();
extern "C" void (*const i386_exception_stubs[32])();

namespace Arch {
namespace IDT {
namespace {

struct __attribute__((packed)) IdtEntry {
    u16 offset_low;
    u16 selector;
    u8 zero;
    u8 type_attr;
    u16 offset_high;
};

struct __attribute__((packed)) IdtPointer {
    u16 limit;
    u32 base;
};

constexpr u32 idt_entries = 256;
IdtEntry idt[idt_entries] __attribute__((aligned(16)));

void set_gate(u32 vector, u32 handler)
{
    idt[vector].offset_low = static_cast<u16>(handler);
    idt[vector].selector = 0x08;
    idt[vector].zero = 0;
    idt[vector].type_attr = 0x8e;
    idt[vector].offset_high = static_cast<u16>(handler >> 16);
}

} // namespace

void init()
{
    for (u32 vector = 0; vector < idt_entries; ++vector) {
        idt[vector] = {};
    }
    for (u32 vector = 0; vector < 32; ++vector) {
        set_gate(vector, reinterpret_cast<u32>(i386_exception_stubs[vector]));
    }
    set_gate(32, reinterpret_cast<u32>(i386_timer_interrupt));

    const IdtPointer pointer = {
        static_cast<u16>(sizeof(idt) - 1),
        reinterpret_cast<u32>(idt)
    };
    __asm__ volatile("lidt %0" : : "m"(pointer));
}

} // namespace IDT
} // namespace Arch
