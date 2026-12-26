#include "pic.hpp"

using u8 = unsigned char;
using u16 = unsigned short;

namespace {

inline void outb(u16 port, u8 value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

inline void io_wait()
{
    outb(0x80, 0);
}

} // namespace

namespace Arch {
namespace PIC {
namespace {

constexpr u16 pic1_command = 0x20;
constexpr u16 pic1_data = 0x21;
constexpr u16 pic2_command = 0xa0;
constexpr u16 pic2_data = 0xa1;

} // namespace

void init()
{
    outb(pic1_command, 0x11);
    io_wait();
    outb(pic2_command, 0x11);
    io_wait();
    outb(pic1_data, 0x20);
    io_wait();
    outb(pic2_data, 0x28);
    io_wait();
    outb(pic1_data, 0x04);
    io_wait();
    outb(pic2_data, 0x02);
    io_wait();
    outb(pic1_data, 0x01);
    io_wait();
    outb(pic2_data, 0x01);
    io_wait();

    outb(pic1_data, 0xfe);
    outb(pic2_data, 0xff);
}

void send_eoi(u8 irq)
{
    if (irq >= 8) {
        outb(pic2_command, 0x20);
    }
    outb(pic1_command, 0x20);
}

} // namespace PIC
} // namespace Arch
