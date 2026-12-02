#include "calculator.hpp"
#include "calculator_eval.hpp"
#include "../drivers/vga.hpp"
#include "../drivers/keyboard.hpp"
#include "../types.hpp"

namespace Calculator {

void run() {
    char buf[32];
    size_t pos = 0;
    memset(buf, 0, 32);

    VGA::println("Enter math (e.g., 12+5):");
    VGA::print("> ");

    while (true) {
        auto key = Drivers::Keyboard::read_char();
        if (!key.has_value()) continue;
        char c = key.value();

        if (c == 0x01) return;
        if (c == '\n') {
            VGA::print("\n= ");
            int res = 0;
            if (!evaluate(buf, res)) {
                VGA::println("Invalid expression or overflow");
            } else {
                char res_buf[16];
                int idx = 15;
                res_buf[idx--] = '\0';
                const bool neg = res < 0;
                unsigned magnitude = neg ? 0u - static_cast<unsigned>(res)
                                         : static_cast<unsigned>(res);
                do {
                    res_buf[idx--] = '0' + (magnitude % 10);
                    magnitude /= 10;
                } while (magnitude != 0);
                if (neg) res_buf[idx--] = '-';
                VGA::println(&res_buf[idx + 1]);
            }

            pos = 0;
            memset(buf, 0, 32);
            VGA::print("> ");
        } 
        else if (c == '\b') {
            if (pos > 0) { pos--; buf[pos] = '\0'; VGA::print("\b \b"); }
        }
        else if (pos < 31) {
            buf[pos++] = c;
            char str[2] = {c, '\0'};
            VGA::print(str);
        }
    }
}

} // namespace Calculator