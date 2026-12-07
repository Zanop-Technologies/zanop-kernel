#include "dhcp.hpp"
#include "net.hpp"
#include "arp.hpp"
#include "udp.hpp"
#include "nic.hpp"
#include "../drivers/serial.hpp"

// DHCP per RFC 2131 (and docs/dhcp.md):
//   Packet = BOOTP header (236 bytes) + magic cookie 0x63825363 + options.
//   DORA: DISCOVER -> OFFER -> REQUEST -> ACK, all broadcast on UDP
//   ports 67 (server) / 68 (client). Client identifies by chaddr (MAC) and
//   a random 32-bit xid. Options parsed: 1 mask, 3 router, 6 DNS,
//   51 lease time, 53 message type, 54 server identifier.

namespace Net {
namespace Dhcp {
namespace Arp { using Net::set_ip; using Net::announce; }

namespace {

constexpr uint16_t PORT_SERVER = 67;
constexpr uint16_t PORT_CLIENT = 68;

constexpr uint32_t MAGIC_COOKIE = 0x63825363u;

constexpr size_t BOOTP_HEADER = 236;
constexpr size_t PACKET_SIZE  = BOOTP_HEADER + 4 + 312; // header+cookie+options

// BOOTP op / htype / hlen
constexpr uint8_t OP_BOOTREQUEST = 1;
constexpr uint8_t OP_BOOTREPLY   = 2;
constexpr uint8_t HTYPE_ETHERNET = 1;

// DHCP message types (option 53)
constexpr uint8_t MSG_DISCOVER = 1;
constexpr uint8_t MSG_OFFER    = 2;
constexpr uint8_t MSG_REQUEST  = 3;
constexpr uint8_t MSG_DECLINE  = 4;
constexpr uint8_t MSG_ACK      = 5;
constexpr uint8_t MSG_NAK      = 6;

// Option tags
constexpr uint8_t OPT_NETMASK    = 1;
constexpr uint8_t OPT_ROUTER     = 3;
constexpr uint8_t OPT_DNS        = 6;
constexpr uint8_t OPT_LEASE_TIME = 51;
constexpr uint8_t OPT_MSG_TYPE   = 53;
constexpr uint8_t OPT_SERVER_ID  = 54;
constexpr uint8_t OPT_END        = 255;

constexpr uint64_t RETRY_MS = 4000;      // retransmit interval
constexpr uint8_t  MAX_RETRIES = 5;

State      current_state = State::Idle;
Lease      current_lease = {};
uint64_t   next_retry = 0;
uint8_t    retries = 0;
uint32_t   offered_ip = 0; // accepted offer, echoed in REQUEST option 50

// -- packet construction ----------------------------------------------------

void clear_packet(uint8_t* p) {
    for (size_t i = 0; i < PACKET_SIZE; ++i) p[i] = 0;
}

void build_common(uint8_t* p, uint32_t xid, uint8_t msg_type) {
    const uint8_t* mac = nic_mac();
    if (mac == nullptr) return;
    clear_packet(p);
    p[0] = OP_BOOTREQUEST;
    p[1] = HTYPE_ETHERNET;
    p[2] = 6;                       // hlen
    p[3] = 0;                       // hops
    write_be32(p + 4, xid);
    write_be16(p + 8, 0);           // secs
    write_be16(p + 10, 0x8000);     // flags: broadcast (QEMU answers either way)
    // ciaddr/siaddr/giaddr = 0 for discover/request from unconfigured state
    for (size_t i = 0; i < 6; ++i) p[28 + i] = mac[i];   // chaddr[16]

    uint8_t* cookie = p + BOOTP_HEADER;
    write_be32(cookie, MAGIC_COOKIE);

    // options: 53 msg type, 50 requested ip (request only), 55 param list,
    // 12 hostname, 255 end
    uint8_t* opt = cookie + 4;
    *opt++ = OPT_MSG_TYPE; *opt++ = 1; *opt++ = msg_type;

    if (msg_type == MSG_REQUEST && offered_ip != 0) {
        *opt++ = 50; *opt++ = 4;    // requested IP address
        write_be32(opt, offered_ip); opt += 4;
        *opt++ = OPT_SERVER_ID; *opt++ = 4;
        write_be32(opt, current_lease.server_id); opt += 4;
    }

    *opt++ = 55; *opt++ = 3;        // parameter request list
    *opt++ = OPT_NETMASK; *opt++ = OPT_ROUTER; *opt++ = OPT_DNS;

    *opt++ = OPT_END;
    // Pad to a minimum frame payload so some servers don't drop it.
    while (static_cast<size_t>(opt - p) < 300) *opt++ = 0;
}

bool send_msg(uint8_t msg_type) {
    uint8_t pkt[PACKET_SIZE];
    build_common(pkt, current_lease.xid, msg_type);
    // DISCOVER/REQUEST from 0.0.0.0 to 255.255.255.255 (docs/dhcp.md).
    return Udp::send(PORT_CLIENT, BROADCAST_IP, PORT_SERVER, pkt, PACKET_SIZE);
}

// -- option parsing ----------------------------------------------------------

const uint8_t* find_option(const uint8_t* opt, size_t len, uint8_t tag,
                           size_t& out_len) {
    while (len >= 2) {
        const uint8_t t = opt[0];
        const uint8_t l = opt[1];
        if (t == OPT_END) break;
        if (t == 0) { ++opt; --len; continue; } // pad
        if (static_cast<size_t>(2 + l) > len) break;
        if (t == tag) { out_len = l; return opt + 2; }
        opt += 2 + l;
        len -= 2 + l;
    }
    out_len = 0;
    return nullptr;
}

void apply_lease() {
    Net::set_ip_config(current_lease.ip, current_lease.netmask,
                       current_lease.gateway, current_lease.dns);
    Arp::set_ip(current_lease.ip);
    Arp::announce();
    current_state = State::Bound;
    serial::write_string("dhcp: bound\n");
}

void on_dhcp(uint32_t, uint16_t, const uint8_t* data, size_t len, void*) {
    if (len < BOOTP_HEADER + 4) return;
    if (data[0] != OP_BOOTREPLY) return;

    const uint32_t xid = read_be32(data + 4);
    if (xid != current_lease.xid) return; // not our transaction

    const uint8_t* cookie = data + BOOTP_HEADER;
    if (read_be32(cookie) != MAGIC_COOKIE) return;

    const uint8_t* opt = cookie + 4;
    size_t opt_len = len - BOOTP_HEADER - 4;

    size_t msg_len = 0;
    const uint8_t* msg = find_option(opt, opt_len, OPT_MSG_TYPE, msg_len);
    if (msg == nullptr || msg_len < 1) return;

    size_t l1 = 0, l3 = 0, l6 = 0, l51 = 0, l54 = 0;
    const uint8_t* o1  = find_option(opt, opt_len, OPT_NETMASK, l1);
    const uint8_t* o3  = find_option(opt, opt_len, OPT_ROUTER, l3);
    const uint8_t* o6  = find_option(opt, opt_len, OPT_DNS, l6);
    const uint8_t* o51 = find_option(opt, opt_len, OPT_LEASE_TIME, l51);
    const uint8_t* o54 = find_option(opt, opt_len, OPT_SERVER_ID, l54);

    const uint32_t your_ip = read_be32(data + 16); // yiaddr

    switch (*msg) {
    case MSG_OFFER:
        if (current_state != State::Discover) return;
        if (your_ip == 0) return;
        offered_ip = your_ip;
        current_lease.server_id = (o54 && l54 >= 4) ? read_be32(o54) : 0;
        current_lease.netmask = (o1 && l1 >= 4) ? read_be32(o1) : 0;
        current_lease.gateway = (o3 && l3 >= 4) ? read_be32(o3) : 0;
        current_lease.dns = (o6 && l6 >= 4) ? read_be32(o6) : 0;
        current_lease.lease_time = (o51 && l51 >= 4) ? read_be32(o51) : 3600;
        current_state = State::Request;
        retries = 0;
        next_retry = 0;
        serial::write_string("dhcp: offer received, requesting\n");
        send_msg(MSG_REQUEST);
        next_retry = next_retry ? next_retry : RETRY_MS;
        break;

    case MSG_ACK:
        if (current_state != State::Request) return;
        if (your_ip != offered_ip) return; // not the lease we asked for
        current_lease.ip = your_ip;
        current_lease.netmask = (o1 && l1 >= 4) ? read_be32(o1) : current_lease.netmask;
        current_lease.gateway = (o3 && l3 >= 4) ? read_be32(o3) : current_lease.gateway;
        current_lease.dns = (o6 && l6 >= 4) ? read_be32(o6) : current_lease.dns;
        current_lease.lease_time = (o51 && l51 >= 4) ? read_be32(o51) : 3600;
        current_lease.acquired = true;
        apply_lease();
        break;

    case MSG_NAK:
        serial::write_string("dhcp: NAK, restarting discovery\n");
        current_state = State::Idle;
        current_lease = Lease{};
        request();
        break;

    default:
        break;
    }
}

} // anonymous namespace

void init() {
    current_state = State::Idle;
    current_lease = Lease{};
    offered_ip = 0;
    retries = 0;
    next_retry = 0;
    Udp::bind(PORT_CLIENT, on_dhcp, nullptr);
    serial::write_string("dhcp: initialized\n");
}

void request() {
    if (!nic_present()) return;
    // Pseudo-random xid: mix the local MAC low bytes and tick-like state.
    static uint32_t xid_counter = 0x2A4E0000u;
    const uint8_t* mac = nic_mac();
    if (mac == nullptr) return;
    xid_counter += (static_cast<uint32_t>(mac[5]) << 16) ^ 0x9E3779B9u;
    current_lease.xid = xid_counter;
    current_lease.acquired = false;
    current_lease.ip = 0;
    offered_ip = 0;
    current_state = State::Discover;
    retries = 0;
    next_retry = RETRY_MS;
    send_msg(MSG_DISCOVER);
    serial::write_string("dhcp: discover sent\n");
}

const Lease& lease() { return current_lease; }
State state() { return current_state; }

void periodic() {
    if (current_state != State::Discover && current_state != State::Request) return;
    if (next_retry == 0) return;
    --next_retry;
    if (next_retry != 0) return;

    if (retries >= MAX_RETRIES) {
        serial::write_string("dhcp: no server, falling back to static config\n");
        current_state = State::Idle;
        // Keep the QEMU default static config already present in net.cpp.
        return;
    }
    ++retries;
    if (current_state == State::Discover) {
        send_msg(MSG_DISCOVER);
        serial::write_string("dhcp: discover retransmit\n");
    } else {
        send_msg(MSG_REQUEST);
        serial::write_string("dhcp: request retransmit\n");
    }
    next_retry = RETRY_MS;
}

} // namespace Dhcp
} // namespace Net
