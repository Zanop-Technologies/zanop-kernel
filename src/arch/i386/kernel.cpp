#include "idt.hpp"
#include "pic.hpp"
#include "timer.hpp"

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;

static_assert(sizeof(u8) == 1);
static_assert(sizeof(u16) == 2);
static_assert(sizeof(u32) == 4);

namespace {

constexpr u32 multiboot2_boot_magic = 0x36d76289;
constexpr u16 text_attribute = 0x0f00;
volatile u16* const vga_text = reinterpret_cast<volatile u16*>(0xB8000);
u32 cursor = 0;

void write_at(u32 row, u32 column, const char* text)
{
    u32 offset = row * 80 + column;
    while (text[offset - row * 80 - column] != '\0' && column < 80) {
        vga_text[offset++] = text[0] == '\0'
            ? static_cast<u16>(text_attribute | ' ')
            : static_cast<u16>(text[0]);
        ++text;
        ++column;
    }
}

void clear_screen()
{
    for (u32 i = 0; i < 80 * 25; ++i) {
        vga_text[i] = text_attribute | ' ';
    }
}

void write_text(const char* text)
{
    while (*text != '\0' && cursor < 80 * 25) {
        vga_text[cursor++] = text_attribute | static_cast<u8>(*text++);
    }
}

void write_hex(u32 value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    write_text("0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        const char digit[2] = {digits[(value >> shift) & 0x0f], '\0'};
        write_text(digit);
    }
}

void halt()
{
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

} // namespace

extern "C" [[noreturn]] void i386_exception_handler(u32 vector)
{
    clear_screen();
    cursor = 0;
    write_text("Zanop i386 kernel: CPU exception ");
    write_hex(vector);
    halt();
}

extern "C" [[noreturn]] void i386_kernel_main(u32 boot_magic, u32 boot_info)
{
    clear_screen();
    cursor = 0;
    write_text("Zanop i386 kernel");

    if (boot_magic != multiboot2_boot_magic) {
        cursor = 80;
        write_text("Invalid Multiboot2 boot magic: ");
        write_hex(boot_magic);
        halt();
    }

    Arch::IDT::init();
    Arch::PIC::init();
    Arch::Timer::init(100);

    cursor = 80;
    write_text("Multiboot2 handoff: OK");
    cursor = 160;
    write_text("Boot information: ");
    write_hex(boot_info);
    cursor = 240;
    write_text("Protected mode, IDT, PIC, and PIT initialized");
    cursor = 320;
    write_text("Timer ticks: 0");

    __asm__ volatile("sti" : : : "memory");
    u32 displayed_ticks = 0;
    for (;;) {
        __asm__ volatile("hlt");
        const u32 current_ticks = Arch::Timer::ticks();
        if (current_ticks != displayed_ticks) {
            displayed_ticks = current_ticks;
            cursor = 331;
            write_hex(displayed_ticks);
        }
    }
}
