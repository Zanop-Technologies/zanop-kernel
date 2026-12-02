#include "../../src/drivers/mouse_packet.hpp"
#include <cstdio>
using namespace Drivers::MousePacket;
static int checks = 0, fails = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static bool feed3(Decoder& d, unsigned a, unsigned b, unsigned c, Decoded& o) {
    return !d.feed(a, o) && !d.feed(b, o) && d.feed(c, o);
}
static bool feed4(Decoder& d, unsigned a, unsigned b, unsigned c, unsigned w, Decoded& o) {
    return !d.feed(a, o) && !d.feed(b, o) && !d.feed(c, o) && d.feed(w, o);
}

int main() {
    Decoded o{};
    { // plain 3-byte packet
        Decoder d;
        CHECK(feed3(d, 0x09, 5, 3, o));
        CHECK(o.dx == 5 && o.dy == -3 && o.buttons == 1 && o.wheel == 0);
        CHECK(feed3(d, 0x08 | 0x10 | 0x20 | 0x02, 0xFB, 0xFD, o));   // -5, -3 (raw)
        CHECK(o.dx == -5 && o.dy == 3 && o.buttons == 2);
    }
    { // bytes before a valid first byte are dropped
        Decoder d;
        CHECK(!d.feed(0x00, o));
        CHECK(feed3(d, 0x0C, 1, 2, o));
        CHECK(o.buttons == 4);
    }
    { // overflow packets are discarded, decoder stays in sync
        Decoder d;
        CHECK(!d.feed(0x48, o)); CHECK(!d.feed(1, o)); CHECK(!d.feed(1, o));
        CHECK(feed3(d, 0x09, 1, 1, o));
    }
    { // wheel mode
        Decoder d;
        d.set_wheel_mode(true);
        CHECK(feed4(d, 0x08, 0, 0, 0x01, o)); CHECK(o.wheel == 1);
        CHECK(feed4(d, 0x08, 0, 0, 0x0F, o)); CHECK(o.wheel == -1);
        CHECK(feed4(d, 0x08, 0, 0, 0x07, o)); CHECK(o.wheel == 7);
        CHECK(feed4(d, 0x08, 0, 0, 0x08, o)); CHECK(o.wheel == -8);
        CHECK(feed4(d, 0x08, 0, 0, 0x00, o)); CHECK(o.wheel == 0);
        CHECK(feed4(d, 0x09, 2, 4, 0xF1, o)); // upper nibble (extra buttons) ignored
        CHECK(o.wheel == 1 && o.dx == 2 && o.dy == -4 && o.buttons == 1);
    }
    { // a 3-byte decoder ignores nothing extra: wheel stays 0
        Decoder d;
        CHECK(feed3(d, 0x08, 0, 0, o)); CHECK(o.wheel == 0);
    }
    { // switching mode drops a half-received packet
        Decoder d;
        d.feed(0x08, o); d.feed(1, o);
        d.set_wheel_mode(true);
        CHECK(feed4(d, 0x08, 0, 0, 2, o)); CHECK(o.wheel == 2);
    }
    std::printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
