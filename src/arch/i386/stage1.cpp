using u16 = unsigned short;
using u32 = unsigned int;

static_assert(sizeof(u16) == 2);
static_assert(sizeof(u32) == 4);

static volatile u16* const vga_text = reinterpret_cast<volatile u16*>(0xB8000);
static constexpr u32 multiboot2_boot_magic = 0x36d76289;
static constexpr u16 text_attribute = 0x0f00;

static void clear_screen()
{
    for (u32 i = 0; i < 80 * 25; ++i) {
        vga_text[i] = text_attribute | ' ';
    }
}

static void write_text(const char* text)
{
    for (u32 i = 0; text[i] != '\0' && i < 80 * 25; ++i) {
        vga_text[i] = text_attribute | static_cast<unsigned char>(text[i]);
    }
}

extern "C" [[noreturn]] void i386_stage1_main(u32 boot_magic, u32 boot_info)
{
    (void)boot_info;
    clear_screen();

    if (boot_magic == multiboot2_boot_magic) {
        write_text("Zanop i386 Stage 1 booted via Multiboot2.");
    } else {
        write_text("Zanop i386 Stage 1: invalid Multiboot2 boot magic.");
    }

    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}
