#include "drivers/vga.hpp"
#include "drivers/keyboard.hpp"
#include "drivers/mouse.hpp"
#include "drivers/ata.hpp"
#include "drivers/sdhci.hpp"
#include "drivers/serial.hpp"
#include "drivers/e1000.hpp"
#include "drivers/rtl8139.hpp"
#include "drivers/qca6174.hpp"
#include "net/net.hpp"
#include "net/arp.hpp"
#include "net/dhcp.hpp"
#include "arch/x86_64/pic.hpp"
#include "arch/x86_64/idt.hpp"
#include "memory/allocator.hpp"
#include "framebuffer/framebuffer.hpp"
#include "framebuffer/multiboot.hpp"
#include "fs/fs.hpp"
#include "app_repos.hpp"
#include "auth/auth.hpp"
#include "auth/auth_storage.hpp"
#include "posix/posix.hpp"
#include "process.hpp"
#include "arch/x86_64/usermode.hpp"
#ifdef ZANOP_SELFTEST
#include "posix/selftest.hpp"
#include "posix/process_test.hpp"
#endif
#include "panic.hpp"
#include "arch/x86_64/power.hpp"
#include "distro.hpp"
#ifdef ZANOP_NO_GUI
#include "../../zanop-desktop-os/shell/src/legacy_shell.hpp"
#else
#include "../../zanop-desktop-os/installer/src/installer.hpp"
#include "../../zanop-desktop-os/compositor/src/surface.hpp"
#include "../../zanop-desktop-os/shell/src/mod.hpp"
#include "../../zanop-desktop-os/shell/src/legacy_shell.hpp"
#include "../../zanop-desktop-os/login/src/login_screen.hpp"
#include "../../zanop-desktop-os/boot/src/boot.hpp"
#endif

namespace {

static bool g_splash_drawn = false;

#ifdef ZANOP_NO_GUI
// Server build: no compositor surface, so all progress goes to VGA text.
void draw_boot_progress(bool, std::size_t percent, const char* status) {
    static bool text_initialized = false;
    if (!text_initialized) {
        VGA::writer.clear_screen();
        // Render the configured distro banner letters, two per row slot,
        // starting at column 2 on row 3 (layout preserved for wide banners).
        std::size_t column = 2;
        for (const char* p = ZANOP_BOOT_BANNER; *p != '\0' && column < 78; ++p) {
            if (*p != ' ') VGA::writer.put_at(column, 3, *p);
            ++column;
        }
        text_initialized = true;
    }
    for (std::size_t column = 0; column < 60; ++column) {
        VGA::writer.put_at(column + 10, 10, ' ');
        VGA::writer.put_at(column + 10, 12,
                           column < 60 * percent / 100 ? '#' : '-');
    }
    for (std::size_t index = 0; status[index] != '\0' && index < 60; ++index) {
        VGA::writer.put_at(index + 10, 10, status[index]);
    }
}
#else
// The splash is painted once; it is painted again when the frame buffer
// switches to double buffering (the new back buffer starts empty).

void draw_boot_progress(bool graphics, std::size_t percent, const char* status) {
    static bool text_initialized = false;

    if (graphics) {
        const std::size_t width = surface::pixel_width();
        const std::size_t height = surface::pixel_height();
        const std::size_t centre_y = height / 2;
        const std::size_t bar_width = width / 2;
        const std::size_t bar_x = (width - bar_width) / 2;
        const std::size_t bar_y = centre_y + 10;
        const auto text_width = [](const char* text, std::size_t scale) {
            std::size_t length = 0;
            while (text[length] != '\0') ++length;
            return length * 6 * scale;
        };
        if (!g_splash_drawn) {
            // Whole splash: dark background, accent strip, centred name.
            surface::fill_pixel_rect(0, 0, width, height, {12, 24, 36});
            surface::fill_pixel_rect(0, 0, width, 6, {83, 220, 206});
            const std::size_t name_w = text_width(ZANOP_BOOT_BANNER, 4);
            surface::draw_text(width > name_w ? (width - name_w) / 2 : 0, centre_y - 92,
                               ZANOP_BOOT_BANNER, {238, 245, 248}, 4);
            surface::fill_pixel_rect(bar_x, bar_y - 1, bar_width, 10, {50, 69, 78});
            g_splash_drawn = true;
        }
        // Status line (centred above the bar) and the filled part of the bar.
        surface::fill_pixel_rect(0, centre_y - 24, width, 14, {12, 24, 36});
        const std::size_t status_w = text_width(status, 1);
        surface::draw_text(width > status_w ? (width - status_w) / 2 : 0, centre_y - 22,
                           status, {165, 184, 193}, 1);
        surface::fill_pixel_rect(bar_x, bar_y - 1, bar_width * percent / 100, 10,
                                 {83, 220, 206});
        return;
    }

    if (!text_initialized) {
        VGA::writer.clear_screen();
        std::size_t column = 2;
        for (const char* p = ZANOP_BOOT_BANNER; *p != '\0' && column < 78; ++p) {
            if (*p != ' ') VGA::writer.put_at(column, 3, *p);
            ++column;
        }
        text_initialized = true;
    }
    for (std::size_t column = 0; column < 60; ++column) {
        VGA::writer.put_at(column + 10, 10, ' ');
        VGA::writer.put_at(column + 10, 12,
                           column < 60 * percent / 100 ? '#' : '-');
    }
    for (std::size_t index = 0; status[index] != '\0' && index < 60; ++index) {
        VGA::writer.put_at(index + 10, 10, status[index]);
    }
}
#endif

} // namespace

extern "C" {

// NOTE: signature changed -- now receives the Multiboot2 info pointer
// boot.asm passes in RDI (this is what the "mov edi, ebx" at the very
// start of _start ends up as by the time we're in 64-bit mode). This
// is REQUIRED for Framebuffer::init() to find the framebuffer tag --
// without this parameter, there's no way to locate it.
void kernel_main(std::uint64_t multiboot_info_addr) {
    serial::init();
    VGA::init();
    draw_boot_progress(false, 8, "SERIAL CONSOLE READY");

    Memory::init(multiboot_info_addr);   // the memory map bounds heap growth
    draw_boot_progress(false, 22, "MEMORY READY");
    Arch::init();
    draw_boot_progress(false, 38, "INTERRUPTS READY");
    Drivers::Keyboard::init();
    draw_boot_progress(false, 50, "KEYBOARD READY");
    Drivers::Mouse::init();
    draw_boot_progress(false, 62, "MOUSE READY");
    Drivers::ATA::init();
    Drivers::SDHCI::init();
    draw_boot_progress(false, 70, "STORAGE READY");
    Drivers::E1000::init();
    Drivers::RTL8139::init();
    Drivers::QCA6174::init();
    Net::init();
    Net::announce();
    Net::Dhcp::request(); // DORA in background; static QEMU config is fallback
    draw_boot_progress(false, 78, "NETWORK READY");
    FS::init();
    AppRepos::reload();    // /etc/apprepos.conf or the built-in default list
    auth::init_kernel();
    Process::init();       // scheduler: slot 0 = kernel, preemption clock ready
    posix::init_kernel();
    Arch::UserMode::init();
#ifdef ZANOP_SELFTEST
    posix::selftest();
    posix::process_test();
#endif
    draw_boot_progress(false, 84, "FILESYSTEM READY");

#ifdef ZANOP_NO_GUI
    // Server build: framebuffer and installer plumbing are not linked in.
    const bool has_gfx = false;
    const bool have_payload = false;
#else
    bool has_gfx = Framebuffer::init(multiboot_info_addr);
    installer::set_system_memory(multiboot::usable_memory_bytes(multiboot_info_addr));
    const auto payload = multiboot::find_module(multiboot_info_addr, "ZANOP_PAYLOAD");
    if (payload) installer::set_boot_payload((*payload).data, (*payload).size);
    const bool have_payload = payload.has_value();
#endif
    if (has_gfx) {
        draw_boot_progress(true, 92, "FRAMEBUFFER READY");
        // width()/height() reflect whatever was ACTUALLY granted --
        // may not be exactly 800x600 if that mode wasn't available.
        // Must happen AFTER the boot progress bar has been painted: once the
        // back buffer is on, every draw goes there and the display only
        // updates on present().
        Framebuffer::enable_double_buffer();
        g_splash_drawn = false;      // the back buffer is blank: redraw the whole splash
#ifndef ZANOP_NO_GUI
        // Boot animation: the bootloader logo fades in, pulses, fades out.
        boot::play_animation();
#endif
    } else {
        draw_boot_progress(false, 92, "VGA TEXT MODE READY");
    }

    draw_boot_progress(has_gfx, 100, "STARTING DESKTOP");
    if (has_gfx) Framebuffer::present();
    // FIRST BOOT: ask the user whether to try the live desktop or set up
    // immediately. Only offered until a choice is recorded on disk.
#ifndef ZANOP_NO_GUI
    if (has_gfx) {
        const boot::FirstBootChoice choice = boot::run_first_boot_menu();
        if (choice == boot::FirstBootChoice::Setup) {
            installer::run_graphical();   // straight into Setup on first boot
        }
        // TryIt (and every later boot) falls through to the login loop.
    }
#endif
    // Graphical desktop when a framebuffer was granted; the text shell
    // imported from zanop-kernel/src/shell as the fallback otherwise.
#ifdef ZANOP_NO_GUI
    // Wipe the boot banner and progress bar so the prompt starts on a clean screen.
    VGA::writer.clear_screen();
    legacy_shell::run();
#else
    while (true) {
        login_screen::run();
        login_screen::clear_relogin_request();
        // Desktop only when there is an actual payload to show. Without one
        // (plain `make run` in QEMU), a framebuffer alone would otherwise
        // swallow the boot: the desktop draws an empty screen and the
        // terminal prompt never appears. Fall back to the ECMXS text shell.
        if (has_gfx && have_payload) desktop_shell::run();
        else legacy_shell::run();
        auth::logout();
    }
#endif

    // The shell returned (logout on the server ISO): write the volumes back
    // before the CPU stops, or ext4 is left needing recovery.
    Arch::Power::halt();
}

void panic(const PanicInfo& info) {
    panic_handler(info);
}

}