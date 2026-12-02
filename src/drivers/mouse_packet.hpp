// PS/2 mouse packet decoding, pure logic.
//
// No includes and no hardware access, so it compiles both freestanding (the
// kernel) and hosted (tests/mouse/test_mouse_packet.cpp).
//
// A standard PS/2 mouse sends 3-byte packets:
//   byte 0: bit0 left, bit1 right, bit2 middle, bit3 always 1,
//           bit4 X sign, bit5 Y sign, bit6 X overflow, bit7 Y overflow
//   byte 1: X movement   byte 2: Y movement
// A mouse switched to "IntelliMouse" mode (device ID 3) adds a 4th byte whose
// low 4 bits are the wheel movement as a signed number (-8..7; positive is
// wheel toward the user, i.e. scroll down).
#pragma once

namespace Drivers {
namespace MousePacket {

using u8 = __UINT8_TYPE__;

struct Decoded {
    int dx;
    int dy;       // screen direction: positive is down
    u8 buttons;   // bit0 left, bit1 right, bit2 middle
    int wheel;    // positive = scroll down, negative = scroll up
};

class Decoder {
public:
    // wheel_mode: the mouse sends 4-byte packets.
    void set_wheel_mode(bool on) { wheel_mode_ = on; index_ = 0; }
    bool wheel_mode() const { return wheel_mode_; }
    void reset() { index_ = 0; }

    // Feeds one byte from the mouse. Returns true when `out` holds a complete,
    // valid packet. Bytes that cannot start a packet (bit 3 clear) are dropped
    // so the decoder re-synchronises after a lost byte.
    bool feed(u8 value, Decoded& out) {
        if (index_ == 0 && (value & 0x08) == 0) return false;
        bytes_[index_++] = value;
        const u8 needed = wheel_mode_ ? 4 : 3;
        if (index_ < needed) return false;
        index_ = 0;
        if ((bytes_[0] & 0xC0) != 0) return false;     // overflow: discard
        int dx = bytes_[1];
        int dy = bytes_[2];
        if ((bytes_[0] & 0x10) != 0) dx -= 256;
        if ((bytes_[0] & 0x20) != 0) dy -= 256;
        int wheel = 0;
        if (wheel_mode_) {
            wheel = bytes_[3] & 0x0F;
            if (wheel >= 8) wheel -= 16;
        }
        out.dx = dx;
        out.dy = -dy;
        out.buttons = static_cast<u8>(bytes_[0] & 0x07);
        out.wheel = wheel;
        return true;
    }

private:
    u8 bytes_[4] = {0, 0, 0, 0};
    u8 index_ = 0;
    bool wheel_mode_ = false;
};

} // namespace MousePacket
} // namespace Drivers
