#include "udp.hpp"
#include "net.hpp"
#include "../drivers/serial.hpp"

// UDP per RFC 768:
//   header: src_port(2) dst_port(2) length(2) checksum(2), all big endian.
//   Checksum covers a pseudo-header (src ip, dst ip, zero, proto, udp len)
//   followed by the UDP header and payload. A checksum of zero on the wire
//   means "not computed" (allowed for IPv4); we always compute on send and
//   verify on receive when non-zero.

namespace Net {
namespace Udp {

namespace {

constexpr size_t HEADER_SIZE = 8;

struct Listener {
    uint16_t port;
    Handler  handler;
    void*    user;
};

constexpr size_t MAX_LISTENERS = 8;
Listener listeners[MAX_LISTENERS];
uint16_t next_ephemeral = 49152;

} // anonymous namespace

void init() {
    for (size_t i = 0; i < MAX_LISTENERS; ++i) {
        listeners[i].port = 0;
        listeners[i].handler = nullptr;
        listeners[i].user = nullptr;
    }
    next_ephemeral = 49152;
    serial::write_string("udp: initialized\n");
}

bool send(uint16_t src_port, uint32_t dst_ip, uint16_t dst_port,
          const uint8_t* data, size_t len) {
    if (data == nullptr && len > 0) return false;
    if (len > 1500 - HEADER_SIZE) return false;

    uint8_t buf[HEADER_SIZE + 1500];
    write_be16(buf + 0, src_port);
    write_be16(buf + 2, dst_port);
    write_be16(buf + 4, static_cast<uint16_t>(HEADER_SIZE + len));
    write_be16(buf + 6, 0);
    for (size_t i = 0; i < len; ++i) buf[HEADER_SIZE + i] = data[i];

    // Pseudo-header checksum (RFC 768). Zero-padded odd payloads.
    const uint32_t src_ip = ip_address();
    uint8_t pseudo[12 + HEADER_SIZE + 1500];
    write_be32(pseudo + 0, src_ip);
    write_be32(pseudo + 4, dst_ip);
    pseudo[8] = 0;
    pseudo[9] = IPV4_PROTO_UDP;
    write_be16(pseudo + 10, static_cast<uint16_t>(HEADER_SIZE + len));
    for (size_t i = 0; i < HEADER_SIZE + len; ++i) {
        pseudo[12 + i] = buf[i];
    }
    pseudo[12 + HEADER_SIZE + len] = 0; // pad byte for odd lengths
    uint16_t sum = checksum(pseudo, 12 + HEADER_SIZE + len);
    if (sum == 0) sum = 0xFFFF;         // transmitted zero means "no checksum"
    write_be16(buf + 6, sum);

    return send_ipv4(dst_ip, IPV4_PROTO_UDP, buf, HEADER_SIZE + len);
}

bool bind(uint16_t local_port, Handler handler, void* user) {
    if (local_port == 0) return false;
    Listener* slot = nullptr;
    for (size_t i = 0; i < MAX_LISTENERS; ++i) {
        if (listeners[i].port == local_port) { slot = &listeners[i]; break; }
        if (listeners[i].handler == nullptr && slot == nullptr) slot = &listeners[i];
    }
    if (slot == nullptr) return false;
    slot->port = local_port;
    slot->handler = handler;
    slot->user = user;
    return true;
}

void on_packet(uint32_t src_ip, uint32_t dst_ip, const uint8_t* data, size_t len) {
    if (data == nullptr || len < HEADER_SIZE) return;

    const uint16_t src_port = read_be16(data + 0);
    const uint16_t dst_port = read_be16(data + 2);
    const uint16_t udp_len  = read_be16(data + 4);

    if (udp_len < HEADER_SIZE || udp_len > len) return;
    const size_t payload_len = udp_len - HEADER_SIZE;

    // Verify checksum when the sender computed one.
    const uint16_t wire_sum = read_be16(data + 6);
    if (wire_sum != 0) {
        uint8_t pseudo[12 + 8 + 1500];
        if (12 + udp_len > sizeof(pseudo)) return;
        write_be32(pseudo + 0, src_ip);
        write_be32(pseudo + 4, dst_ip);
        pseudo[8] = 0;
        pseudo[9] = IPV4_PROTO_UDP;
        write_be16(pseudo + 10, udp_len);
        for (size_t i = 0; i < udp_len; ++i) pseudo[12 + i] = data[i];
        if (12 + udp_len & 1) pseudo[12 + udp_len] = 0;
        if (checksum(pseudo, 12 + udp_len) != 0) return;
    }

    Handler handler = nullptr;
    void* user = nullptr;
    for (size_t i = 0; i < MAX_LISTENERS; ++i) {
        if (listeners[i].port == dst_port && listeners[i].handler != nullptr) {
            handler = listeners[i].handler;
            user = listeners[i].user;
            break;
        }
    }
    if (handler == nullptr) return; // no listener: datagram dropped

    handler(src_ip, src_port, data + HEADER_SIZE, payload_len, user);
}

uint16_t ephemeral_port() {
    uint16_t port = next_ephemeral;
    // Skip any port that is already bound.
    for (int tries = 0; tries < 16384; ++tries) {
        bool used = false;
        for (size_t i = 0; i < MAX_LISTENERS; ++i) {
            if (listeners[i].port == port) { used = true; break; }
        }
        if (!used) break;
        port = static_cast<uint16_t>(port + 1);
    }
    next_ephemeral = static_cast<uint16_t>(port + 1);
    return port;
}

} // namespace Udp
} // namespace Net
