#include "net.hpp"
#include "arp.hpp"
#include "icmp.hpp"
#include "udp.hpp"
#include "tcp.hpp"
#include "dhcp.hpp"
#include "dns.hpp"
#include "ipv4_addr.hpp"
#include "nic.hpp"
#include "nic_bus.hpp"
#include "freebsd_glue.hpp"
#include "wifi.hpp"
#include "../compat/freebsd/time.hpp"
#include "../drivers/e1000.hpp"
#include "../drivers/rtl8139.hpp"
#include "../drivers/qca6174.hpp"
#include "../drivers/serial.hpp"

// IPv4 / Ethernet layer. Frames arrive from Net::poll() (driven by the
// kernel idle loop) and are dispatched to ARP / ICMP / UDP / TCP. Outgoing
// frames are built here with an ARP-resolved destination MAC.

namespace Net {

namespace {

constexpr size_t IPV4_HEADER_SIZE = 20;
constexpr size_t MAX_FRAME = 1600; // standard MTU 1500 + headers, rounded up

// IP configuration (all host order). Defaults match QEMU user-mode
// networking so the stack works even before DHCP completes.
uint32_t cfg_ip       = (10u << 24) | (0u << 16) | (2u << 8) | 15u;
uint32_t cfg_netmask  = (255u << 24) | (255u << 16) | (255u << 8) | 0u;
uint32_t cfg_gateway  = (10u << 24) | (0u << 16) | (2u << 8) | 2u;
uint32_t cfg_dns      = (10u << 24) | (0u << 16) | (2u << 8) | 3u;
bool     cfg_ready    = false;

uint8_t frame_buf[MAX_FRAME];

} // anonymous namespace

// -- checksum ---------------------------------------------------------------

uint16_t checksum(const uint8_t* data, size_t length) {
    uint32_t sum = 0;
    size_t i = 0;
    while (i + 1 < length) {
        sum += read_be16(data + i);
        i += 2;
    }
    if (i < length) sum += static_cast<uint32_t>(data[i]) << 8; // odd last byte
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

// -- IP configuration -------------------------------------------------------

uint32_t ip_address()  { return cfg_ip; }
uint32_t ip_netmask()  { return cfg_netmask; }
uint32_t ip_gateway()  { return cfg_gateway; }
uint32_t ip_dns_server() { return cfg_dns; }
bool ip_configured()   { return cfg_ready; }

void set_ip_config(uint32_t ip, uint32_t netmask, uint32_t gateway,
                   uint32_t dns) {
    cfg_ip = ip;
    cfg_netmask = netmask;
    cfg_gateway = gateway;
    cfg_dns = dns;
    cfg_ready = true;
}

// -- IPv4 transmit ----------------------------------------------------------

static bool is_broadcast(uint32_t dst_ip) {
    return ipv4_is_broadcast(dst_ip, cfg_ip, cfg_netmask, cfg_ready);
}

bool send_ipv4(uint32_t dst_ip, uint8_t proto,
               const uint8_t* payload, size_t payload_len) {
    if (!nic_present() || payload == nullptr) return false;
    if (payload_len > MAX_FRAME - ETH_HEADER_SIZE - IPV4_HEADER_SIZE) return false;

    // If the destination is not on our subnet, send it to the gateway
    // instead (simplest possible routing; no ICMP redirects).
    uint32_t next_hop = dst_ip;
    if ((dst_ip & cfg_netmask) != (cfg_ip & cfg_netmask) &&
        !is_broadcast(dst_ip)) {
        next_hop = cfg_gateway;
    }

    // Broadcasts never need ARP: nobody owns 255.255.255.255, so asking who
    // does would just spam the LAN and drop the packet (DHCP DISCOVER would
    // never leave). Send straight to the Ethernet broadcast address.
    uint8_t mac[6];
    if (is_broadcast(dst_ip)) {
        for (size_t i = 0; i < 6; ++i) mac[i] = 0xFF;
    } else if (!resolve(next_hop, mac)) {
        return false; // ARP request sent; higher layer retransmits
    }

    const uint8_t* own_mac = nic_mac();
    if (own_mac == nullptr) return false;
    const size_t total = ETH_HEADER_SIZE + IPV4_HEADER_SIZE + payload_len;

    // Ethernet header
    for (size_t i = 0; i < 6; ++i) frame_buf[i] = mac[i];
    for (size_t i = 0; i < 6; ++i) frame_buf[6 + i] = own_mac[i];
    write_be16(frame_buf + 12, ETHERTYPE_IPV4);

    // IPv4 header (version 4, IHL 5, no options)
    uint8_t* ip = frame_buf + ETH_HEADER_SIZE;
    ip[0] = 0x45;
    ip[1] = 0x00;                       // DSCP/ECN
    write_be16(ip + 2, static_cast<uint16_t>(IPV4_HEADER_SIZE + payload_len));
    write_be16(ip + 4, 0);              // identification (no fragmentation support)
    write_be16(ip + 6, 0x4000);         // DF, no fragment offset
    ip[8] = 64;                         // TTL
    ip[9] = proto;
    write_be16(ip + 10, 0);             // checksum placeholder
    write_be32(ip + 12, ip_address());
    write_be32(ip + 16, dst_ip);
    write_be16(ip + 10, checksum(ip, IPV4_HEADER_SIZE));

    for (size_t i = 0; i < payload_len; ++i) {
        ip[IPV4_HEADER_SIZE + i] = payload[i];
    }

    if (!nic_send(frame_buf, static_cast<uint16_t>(total))) {
        serial::write_string("net: ipv4 transmit failed\n");
        return false;
    }
    return true;
}

// -- IPv4 receive -----------------------------------------------------------

namespace {

void on_ipv4(const uint8_t* ip, size_t len) {
    if (len < IPV4_HEADER_SIZE) return;

    const uint8_t version_ihl = ip[0];
    if ((version_ihl >> 4) != 4) return;            // only IPv4
    const size_t ihl = static_cast<size_t>(version_ihl & 0x0F) * 4;
    if (ihl < IPV4_HEADER_SIZE || len < ihl) return;

    const uint16_t total_len = read_be16(ip + 2);
    if (total_len < ihl || total_len > len) return;

    // Discard fragments (MF set or offset non-zero); we don't reassemble.
    const uint16_t flags_frag = read_be16(ip + 6);
    if ((flags_frag & 0x3FFF) != 0) return;

    const uint8_t proto = ip[9];
    const uint32_t src_ip = read_be32(ip + 12);
    const uint32_t dst_ip = read_be32(ip + 16);

    if (dst_ip != ip_address() && dst_ip != BROADCAST_IP) return;

    const uint8_t* payload = ip + ihl;
    const size_t payload_len = total_len - ihl;

    if (checksum(ip, ihl) != 0) return;             // header checksum

    switch (proto) {
    case IPV4_PROTO_ICMP:
        Icmp::on_packet(src_ip, payload, payload_len);
        break;
    case IPV4_PROTO_UDP:
        Udp::on_packet(src_ip, dst_ip, payload, payload_len);
        break;
    case IPV4_PROTO_TCP:
        Tcp::on_packet(src_ip, dst_ip, payload, payload_len);
        break;
    default:
        break; // unsupported protocol: silently drop
    }
}

} // anonymous namespace

// -- frame dispatch ---------------------------------------------------------

void on_frame(const uint8_t* frame, size_t len) {
    if (frame == nullptr || len < ETH_HEADER_SIZE) return;

    const uint16_t ethertype = read_be16(frame + 12);
    const uint8_t* payload = frame + ETH_HEADER_SIZE;
    const size_t payload_len = len - ETH_HEADER_SIZE;

    switch (ethertype) {
    case ETHERTYPE_ARP:
        on_receive(frame, len);
        break;
    case ETHERTYPE_IPV4:
        on_ipv4(payload, payload_len);
        break;
    default:
        break;
    }
}

// -- poll / periodic --------------------------------------------------------

void poll() {
    if (!nic_present()) return;
    // Drain up to a ring's worth of packets per call to avoid starving
    // anything else the idle loop does.
    for (int i = 0; i < 64; ++i) {
        const uint16_t len =
            nic_poll(frame_buf, static_cast<uint16_t>(MAX_FRAME));
        if (len == 0) break;
        on_frame(frame_buf, len);
    }
}

void periodic() {
    arp_periodic();
    Dhcp::periodic();
    Tcp::periodic();
    Dns::periodic();
    Wifi::poll();      // drain the QCA6174 802.11 RX path, if attached
    freebsd::tick();   // drive FreeBSD-compat callouts (link timers, tasks)
}

namespace {

// Native e1000 backend wrapped as a Nic. The native driver files stay
// untouched; this adapter publishes them through the same registry that
// FreeBSD-source-compatible drivers use (nic_bus_probe() above).
bool native_present(void) { return Drivers::E1000::is_present(); }
bool native_send(const uint8_t* frame, uint16_t len) {
    return Drivers::E1000::send_packet(frame, len);
}
uint16_t native_poll(uint8_t* buffer, uint16_t len) {
    return Drivers::E1000::poll_receive(buffer, len);
}
bool native_link(void) { return Drivers::E1000::stats().link_up; }
void native_stats(uint64_t& rx, uint64_t& tx, uint64_t& rxd, uint64_t& txd) {
    const Drivers::E1000::Stats& s = Drivers::E1000::stats();
    rx = s.rx_packets; tx = s.tx_packets;
    rxd = s.rx_dropped; txd = s.tx_dropped;
}

Nic native_nic;
Nic rtl_nic;
Nic wlan_nic;
Nic* registered_wlan = nullptr;

void register_native_drivers() {
    if (!Drivers::E1000::is_present()) return;
    const Drivers::E1000::Stats& s = Drivers::E1000::stats();
    native_nic.name = "e1000";
    native_nic.driver = "e1000 (native)";
    native_nic.present = native_present;
    native_nic.send = native_send;
    native_nic.poll_recv = native_poll;
    native_nic.link_up = native_link;
    native_nic.get_stats = native_stats;
    native_nic.mtu = 1500;
    native_nic.baudrate = 1000000000ull;
    for (int i = 0; i < 6; ++i) native_nic.mac[i] = s.mac[i];
    register_nic(native_nic);
}

// Native RTL8139 backend wrapped as a Nic, same adapter pattern as e1000.
bool rtl_present(void) { return Drivers::RTL8139::is_present(); }
bool rtl_send(const uint8_t* frame, uint16_t len) {
    return Drivers::RTL8139::send_packet(frame, len);
}
uint16_t rtl_poll(uint8_t* buffer, uint16_t len) {
    return Drivers::RTL8139::poll_receive(buffer, len);
}
bool rtl_link(void) { return Drivers::RTL8139::stats().link_up; }
void rtl_stats(uint64_t& rx, uint64_t& tx, uint64_t& rxd, uint64_t& txd) {
    const Drivers::RTL8139::Stats& s = Drivers::RTL8139::stats();
    rx = s.rx_packets; tx = s.tx_packets;
    rxd = s.rx_dropped; txd = s.tx_dropped;
}

void register_rtl8139_driver() {
    if (!Drivers::RTL8139::is_present()) return;
    const Drivers::RTL8139::Stats& s = Drivers::RTL8139::stats();
    rtl_nic.name = "rtl8139";
    rtl_nic.driver = "rtl8139 (native)";
    rtl_nic.present = rtl_present;
    rtl_nic.send = rtl_send;
    rtl_nic.poll_recv = rtl_poll;
    rtl_nic.link_up = rtl_link;
    rtl_nic.get_stats = rtl_stats;
    rtl_nic.mtu = 1500;
    rtl_nic.baudrate = 100000000ull;
    for (int i = 0; i < 6; ++i) rtl_nic.mac[i] = s.mac[i];
    register_nic(rtl_nic);
}

// Native QCA6174 backend wrapped as a Nic (`wlan0`, driver "qca6174").
// Frames cross the WiFi bridge (src/net/wifi.cpp): Ethernet in, 802.11 out.
bool wlan_present(void) { return Drivers::QCA6174::is_present(); }
bool wlan_send(const uint8_t* frame, uint16_t len) {
    if (!Drivers::QCA6174::is_present()) return false;
    uint8_t air[2048];
    const uint32_t air_len = Wifi::tx_ethernet(frame, len, air, sizeof(air));
    if (air_len == 0) return false;
    return Drivers::QCA6174::send_packet(air, static_cast<uint16_t>(air_len));
}
uint16_t wlan_poll(uint8_t* buffer, uint16_t len) {
    // Frames arrive through Wifi::poll() -> nic_receive() (the 802.11 header
    // has to be stripped first), so the registry's queue is the source.
    if (registered_wlan == nullptr) return 0;
    return Net::nic_dequeue(registered_wlan, buffer, len);
}
bool wlan_link(void) { return Wifi::is_associated(); }
void wlan_stats(uint64_t& rx, uint64_t& tx, uint64_t& rxd, uint64_t& txd) {
    const Drivers::QCA6174::Stats& s = Drivers::QCA6174::stats();
    rx = s.rx_packets; tx = s.tx_packets;
    rxd = s.rx_dropped; txd = s.tx_dropped;
}

void register_qca6174_driver() {
    if (!Drivers::QCA6174::is_present()) return;
    const Drivers::QCA6174::Stats& s = Drivers::QCA6174::stats();
    wlan_nic.name = "wlan0";
    wlan_nic.driver = "qca6174 (native)";
    wlan_nic.present = wlan_present;
    wlan_nic.send = wlan_send;
    wlan_nic.poll_recv = wlan_poll;
    wlan_nic.link_up = wlan_link;
    wlan_nic.get_stats = wlan_stats;
    wlan_nic.mtu = 1500;
    wlan_nic.baudrate = 433333333ull;   // 802.11ac 1x1 ~433 Mbit/s (2x2 867)
    for (int i = 0; i < 6; ++i) wlan_nic.mac[i] = s.mac[i];
    const int index = register_nic(wlan_nic);
    registered_wlan = index >= 0 ? nic_by_index(static_cast<size_t>(index)) : nullptr;
}

} // anonymous namespace

void init() {
    nic_init();
    Wifi::init();
    freebsd_glue::register_all(); // link upstream FreeBSD drivers into the registry
    nic_bus_probe();        // attach FreeBSD-source-compatible NIC drivers
    freebsd_glue::bring_up_bound(); // ifconfig up on every attached ifnet
    register_native_drivers(); // publish the native e1000 into the registry
    register_rtl8139_driver(); // publish the native rtl8139 into the registry
    register_qca6174_driver(); // publish the native qca6174 as wlan0
    arp_init();
    Icmp::init();
    Udp::init();
    Tcp::init();
    Dhcp::init();
    Dns::init();
    serial::write_string("net: ipv4 stack initialized\n");
}

} // namespace Net
