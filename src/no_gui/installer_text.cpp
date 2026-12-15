// Text-mode (no-GUI) installer screen, driven by the `install` command in
// the ECMXS shell.
//
// The graphical installer lives in zanop-desktop-os/installer and is only
// linked into the desktop build. The server build (make no-gui) has no
// compositor/framebuffer stack, so this file provides the same Setup flow
// -- Welcome, License, Setup Type, User Information, Installing, Finish --
// drawn on the VGA text buffer with Terminal/VGA primitives only.
#include "installer_text.hpp"

#include "../terminal.hpp"
#include "../drivers/vga.hpp"
#include "../drivers/keyboard.hpp"
#include "../distro.hpp"

namespace no_gui_installer {
namespace {

constexpr std::uint8_t SC_ENTER = 0x1C;
constexpr std::uint8_t SC_ESC   = 0x01;
constexpr std::uint8_t SC_SPACE = 0x39;
constexpr std::uint8_t SC_1     = 0x02;
constexpr std::uint8_t SC_2     = 0x03;
constexpr std::uint8_t SC_3     = 0x04;

enum class Step { Welcome, License, SetupType, UserInfo, Installing, Finish };

bool license_agreed = false;
int  setup_type_choice = 1; // 1=Typical, 2=Custom, 3=Minimal
char username[32] = "User";
std::size_t username_len = 4;

// VGA::writer.write_byte() already honors put_at()-style colors through the
// writer's color state; we only need plain prints plus a centered header.
void center(const char* text, VGA::Color color) {
    // Compute the padding so short strings sit in the middle of the 80-col
    // text screen (VGA::WIDTH == 80).
    std::size_t n = 0;
    while (text[n]) ++n;
    const std::size_t pad = (VGA::WIDTH > n + 2) ? (VGA::WIDTH - n) / 2 : 0;
    for (std::size_t i = 0; i < pad; ++i) Terminal::put(' ');
    (void)color; // single-color text mode writer; kept for future themes
    Terminal::write(text);
    Terminal::put('\n');
}

void hr() {
    for (std::size_t i = 0; i < VGA::WIDTH; ++i) Terminal::put('-');
    Terminal::put('\n');
}

void out_line(const char* text);

// One Setup screen: clears the display, paints a header/footer frame and
// the body lines, then returns so the caller can wait on a key.
void draw_screen(const char* title, const char* const* body,
                 std::size_t body_count, const char* footer) {
    VGA::writer.clear_screen();
    Terminal::put('\n');
    center(title, VGA::Color::White);
    hr();
    Terminal::put('\n');
    for (std::size_t i = 0; i < body_count; ++i) {
        out_line(body[i]);
    }
    Terminal::put('\n');
    hr();
    center(footer, VGA::Color::LightGray);
}

// Small helper so draw_screen stays readable; prints through Terminal.
void out_line(const char* text) {
    Terminal::write(text);
    Terminal::put('\n');
}

std::uint8_t wait_key() {
    return Drivers::Keyboard::read_scancode();
}

// Single-line text field edited in place on the VGA text screen. Backspace
// works; Enter confirms. Echoes into the writer's current row.
void edit_field(char* buf, std::size_t max_len, std::size_t& len) {
    while (true) {
        const std::uint8_t sc = Drivers::Keyboard::read_scancode();
        if (sc == SC_ENTER) return;
        const auto ascii = Drivers::Keyboard::scancode_to_ascii(sc);
        if (!ascii) continue;
        const char c = *ascii;
        if (c == 0x08) { // backspace
            if (len > 0) {
                --len;
                buf[len] = '\0';
                VGA::writer.backspace();
            }
        } else if (c >= 0x20 && c < 0x7F && len < max_len - 1) {
            buf[len++] = c;
            buf[len] = '\0';
            VGA::writer.write_byte(c);
        }
    }
}

void screen_welcome() {
    static const char* const body[] = {
        "Welcome to the " ZANOP_DISTRO_NAME " Setup program.",
        "",
        "This program will install " ZANOP_DISTRO_NAME " on your computer.",
        "",
        "It is strongly recommended that you close any other",
        "programs before continuing.",
        "",
        "Press Enter to continue, or Esc to exit Setup.",
    };
    draw_screen(ZANOP_DISTRO_NAME " Setup", body,
                sizeof(body) / sizeof(body[0]),
                "[Enter] Next    [Esc] Cancel");
}

void screen_license() {
    const char* agree = license_agreed
        ? "[X] I Agree to the License Agreement"
        : "[ ] I Agree to the License Agreement";
    const char* body[] = {
        ZANOP_DISTRO_NAME " - SOFTWARE LICENSE AGREEMENT",
        "",
        "By continuing, you accept the terms of this agreement.",
        "Provided as-is, for development and testing purposes.",
        "See LICENSE for full terms.",
        "",
        agree,
        "",
        "Press Space to toggle agreement.",
    };
    draw_screen("License Agreement", body, sizeof(body) / sizeof(body[0]),
                license_agreed ? "[Enter] Next    [Esc] Back"
                               : "Space to agree first    [Esc] Back");
}

void screen_setup_type() {
    const char* c1 = setup_type_choice == 1
        ? "> 1. Typical  (most common options)"
        : "  1. Typical  (most common options)";
    const char* c2 = setup_type_choice == 2
        ? "> 2. Custom   (choose components)"
        : "  2. Custom   (choose components)";
    const char* c3 = setup_type_choice == 3
        ? "> 3. Minimal  (base system + shell only)"
        : "  3. Minimal  (base system + shell only)";
    const char* body[] = {
        "Choose the setup type that best suits your needs.",
        "",
        c1, c2, c3,
        "",
        "Press 1, 2, or 3 to select.",
    };
    draw_screen("Setup Type", body, sizeof(body) / sizeof(body[0]),
                "[Enter] Next    [Esc] Back");
}

void screen_user_info() {
    const char* body[] = {
        "Enter your name below, then press Enter.",
    };
    draw_screen("User Information", body, sizeof(body) / sizeof(body[0]),
                "Type your name, [Enter] to confirm    [Esc] Back");
    // Clear the prompt area and edit in place under the body text.
    Terminal::put('\n');
    Terminal::write("Name: ");
    edit_field(username, sizeof(username), username_len);
}

void screen_installing() {
    const char* body[] = {
        "Please wait while Setup copies files...",
    };
    draw_screen("Installing " ZANOP_DISTRO_NAME, body, 1,
                "Please wait...");

    Terminal::put('\n');
    // ASCII progress bar across the text screen, no timer needed -- the
    // loop itself is the delay, matching the GUI installer's approach.
    const std::size_t bar_width = VGA::WIDTH - 6;
    for (std::size_t pct = 0; pct <= bar_width; ++pct) {
        Terminal::write("[");
        for (std::size_t i = 0; i < bar_width; ++i)
            Terminal::put(i < pct ? '#' : '.');
        Terminal::write("]");
        VGA::writer.write_byte('\r');
        for (volatile int d = 0; d < 400000; ++d) {} // crude delay
    }
    Terminal::put('\n');
}

void screen_finish() {
    const char* body[] = {
        ZANOP_DISTRO_NAME " has been successfully installed.",
        "",
        "Press Enter to restart, or Esc to exit Setup.",
    };
    draw_screen("Setup Complete", body, sizeof(body) / sizeof(body[0]),
                "[Enter] Restart    [Esc] Exit");
}

} // namespace

void run_text_installer() {
    VGA::writer.clear_screen();

    Step step = Step::Welcome;

    while (true) {
        switch (step) {
            case Step::Welcome:    screen_welcome();     break;
            case Step::License:    screen_license();     break;
            case Step::SetupType:  screen_setup_type();  break;
            case Step::UserInfo:   screen_user_info();   break;
            case Step::Installing: screen_installing();  break;
            case Step::Finish:     screen_finish();      break;
        }

        if (step == Step::Installing) {
            step = Step::Finish;
            continue;
        }
        if (step == Step::UserInfo) {
            // edit_field already consumed the confirming Enter itself.
            step = Step::Installing;
            continue;
        }

        const std::uint8_t sc = wait_key();

        if (step == Step::License && sc == SC_SPACE) {
            license_agreed = !license_agreed;
            continue;
        }
        if (step == Step::SetupType) {
            if (sc == SC_1) { setup_type_choice = 1; continue; }
            if (sc == SC_2) { setup_type_choice = 2; continue; }
            if (sc == SC_3) { setup_type_choice = 3; continue; }
        }

        if (sc == SC_ENTER) {
            if (step == Step::License && !license_agreed) continue; // blocked
            if (step == Step::Finish) break; // done
            step = static_cast<Step>(static_cast<int>(step) + 1);
        } else if (sc == SC_ESC) {
            if (step == Step::Welcome) break; // cancel setup entirely
            step = static_cast<Step>(static_cast<int>(step) - 1);
        }
    }

    // Hand the clean prompt back to the shell.
    VGA::writer.clear_screen();
}

} // namespace no_gui_installer
