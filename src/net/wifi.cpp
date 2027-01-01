#include "wifi.hpp"
#include "nic.hpp"
#include "../drivers/qca6174.hpp"
#include "../drivers/serial.hpp"

// WiFi control layer -- see wifi.hpp.  Host-testable: nothing here touches
// the QCA6174 directly, the bridge works on plain 802.11 / Ethernet frames.

namespace Net {
namespace Wifi {

namespace {

struct Context {
    BssEntry bss[MAX_BSS];
    int bss_count;
    StateInfo info;
    uint8_t sta_mac[6];
    uint8_t pn[6];                    // CCMP packet number (incremented per frame)
    uint8_t pmk[32];                  // WPA2-PSK PMK (used by the 4-way step)
    Wifi80211::CcmpKey key;
    bool active;
};

Context g;

void copy_bytes(uint8_t* dst, const uint8_t* src, int n) {
    for (int i = 0; i < n; ++i) dst[i] = src[i];
}
bool same_bytes(const uint8_t* a, const uint8_t* b, int n) {
    for (int i = 0; i < n; ++i) if (a[i] != b[i]) return false;
    return true;
}
bool same_string(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) return false;
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) return false;
        ++a; ++b;
    }
    return *a == *b;
}
void copy_string(char* dst, const char* src, int max) {
    int i = 0;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1 < max; ++i) dst[i] = src[i];
    }
    dst[i] = '\0';
}
void increment_pn(uint8_t pn[6]) {
    for (int i = 0; i < 6; ++i) {
        pn[i] = static_cast<uint8_t>(pn[i] + 1);
        if (pn[i] != 0) break;
    }
}
uint8_t string_len(const char* s) {
    uint8_t n = 0;
    if (s != nullptr) while (s[n] != '\0' && n < 32) ++n;
    return n;
}

} // anonymous namespace

void init() {
    g = Context{};
    g.info.state = State::Idle;
    g.sta_mac[0] = 0x02; g.sta_mac[1] = 0x00; g.sta_mac[2] = 0x00;
    g.sta_mac[3] = 0x00; g.sta_mac[4] = 0x00; g.sta_mac[5] = 0x00;
    g.active = true;
}

void set_local_mac(const uint8_t mac[6]) {
    copy_bytes(g.sta_mac, mac, 6);
}

void clear_scan() {
    for (int i = 0; i < MAX_BSS; ++i) g.bss[i].valid = false;
    g.bss_count = 0;
    g.info.bss_count = 0;
}

bool add_bss(const Wifi80211::BssInfo& info, uint8_t rssi) {
    for (int i = 0; i < g.bss_count; ++i) {
        if (g.bss[i].valid && same_bytes(g.bss[i].bssid, info.bssid, 6)) {
            copy_string(g.bss[i].ssid, info.ssid, 33);
            g.bss[i].channel = static_cast<uint8_t>(info.channel);
            g.bss[i].rssi = rssi;
            g.bss[i].capability = info.capability;
            return true;
        }
    }
    if (g.bss_count >= MAX_BSS) return false;
    BssEntry& e = g.bss[g.bss_count];
    e.valid = true;
    copy_bytes(e.bssid, info.bssid, 6);
    copy_string(e.ssid, info.ssid, 33);
    e.channel = static_cast<uint8_t>(info.channel);
    e.rssi = rssi;
    e.capability = info.capability;
    ++g.bss_count;
    g.info.bss_count = g.bss_count;
    return true;
}

const BssEntry* bss_by_index(int index) {
    if (index < 0 || index >= g.bss_count) return nullptr;
    return &g.bss[index];
}

int bss_count() { return g.bss_count; }

const BssEntry* find_bss(const char* ssid) {
    for (int i = 0; i < g.bss_count; ++i) {
        if (g.bss[i].valid && same_string(g.bss[i].ssid, ssid)) return &g.bss[i];
    }
    return nullptr;
}

const StateInfo& state() { return g.info; }

bool is_associated() {
    return g.info.state == State::Associated || g.info.state == State::Connected;
}

bool start_scan() {
    if (!g.active) return false;
    g.info.state = State::Scanning;
    // The driver's WMI scan would be issued here once the firmware path is
    // live; the probe-request builder is the frame the firmware sends.
    return true;
}

bool join(const char* ssid, const char* passphrase) {
    if (!g.active || ssid == nullptr) return false;
    const BssEntry* bss = find_bss(ssid);
    if (bss == nullptr) return false;
    copy_bytes(g.info.bssid, bss->bssid, 6);
    copy_string(g.info.ssid, bss->ssid, 33);
    g.info.channel = bss->channel;
    g.info.has_key = false;
    for (int i = 0; i < 32; ++i) g.pmk[i] = 0;
    if (passphrase != nullptr) {
        Wifi80211::derive_pmk(passphrase,
                              reinterpret_cast<const uint8_t*>(bss->ssid),
                              string_len(bss->ssid), g.pmk);
    }
    g.info.state = State::Authenticating;
    return true;
}

void disconnect() {
    g.info.state = State::Idle;
    g.info.has_key = false;
    g.info.ssid[0] = '\0';
    for (int i = 0; i < 6; ++i) g.info.bssid[i] = 0;
}

// ---------------------------------------------------------------------------
// Management frames
// ---------------------------------------------------------------------------

namespace {
// The CCMP temporal key (PTK) is installed by the 4-way handshake, which is
// the next step; for now the first 16 bytes of the PMK stand in so the
// encryption path can be exercised end to end once the handshake exists.
void install_ccmp_from_state() {
    Wifi80211::ccmp_set_key(g.key, g.pmk);
    g.info.has_key = true;
}
} // anonymous namespace

uint32_t build_probe_request(const uint8_t* sta_mac, const char* ssid,
                             uint8_t* out, uint32_t out_size) {
    uint8_t body[64];
    const uint32_t body_len = Wifi80211::build_probe_request_body(body, sizeof(body), ssid);
    if (body_len == 0) return 0;
    static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    return Wifi80211::build_mgmt_frame(out, out_size,
                                       Wifi80211::SUBTYPE_PROBE_REQ,
                                       broadcast, sta_mac, broadcast,
                                       body, static_cast<uint16_t>(body_len));
}

uint32_t build_auth_frame(const uint8_t* sta_mac, const uint8_t bssid[6],
                          uint16_t seq, uint8_t* out, uint32_t out_size) {
    uint8_t body[8];
    const uint32_t body_len = Wifi80211::build_auth_body(body, sizeof(body), seq);
    if (body_len == 0) return 0;
    return Wifi80211::build_mgmt_frame(out, out_size,
                                       Wifi80211::SUBTYPE_AUTH,
                                       bssid, sta_mac, bssid,
                                       body, static_cast<uint16_t>(body_len));
}

uint32_t build_assoc_frame(const uint8_t* sta_mac, const uint8_t bssid[6],
                           const char* ssid, uint16_t capability,
                           uint8_t* out, uint32_t out_size) {
    uint8_t body[80];
    const uint32_t body_len =
        Wifi80211::build_assoc_request_body(body, sizeof(body), ssid, capability);
    if (body_len == 0) return 0;
    return Wifi80211::build_mgmt_frame(out, out_size,
                                       Wifi80211::SUBTYPE_ASSOC_REQ,
                                       bssid, sta_mac, bssid,
                                       body, static_cast<uint16_t>(body_len));
}

bool on_mgmt(const uint8_t* frame, uint32_t frame_len) {
    Wifi80211::MgmtHeader hdr;
    if (!Wifi80211::parse_mgmt_header(frame, frame_len, hdr)) return false;

    if (hdr.subtype == Wifi80211::SUBTYPE_BEACON ||
        hdr.subtype == Wifi80211::SUBTYPE_PROBE_RESP) {
        // Body starts with timestamp(8) + beacon interval(2) + capability(2).
        if (hdr.body_len >= 12) {
            Wifi80211::BssInfo info;
            for (int i = 0; i < 6; ++i) info.bssid[i] = hdr.bssid[i];
            if (Wifi80211::parse_bss_info(hdr.body, hdr.body_len, hdr.seq, info)) {
                add_bss(info, 0);
                if (g.info.state == State::Scanning) {
                    // stay scanning until join() is called
                }
                return true;
            }
        }
        return false;
    }

    if (hdr.subtype == Wifi80211::SUBTYPE_AUTH) {
        if (g.info.state == State::Authenticating && hdr.body_len >= 4) {
            const uint16_t seq = Wifi80211::read_le16(hdr.body + 2);
            const uint16_t status = Wifi80211::read_le16(hdr.body + 4);
            if (seq == 2 && status == 0) g.info.state = State::Associating;
            return true;
        }
        return false;
    }

    if (hdr.subtype == Wifi80211::SUBTYPE_ASSOC_RESP) {
        if (g.info.state == State::Associating && hdr.body_len >= 4) {
            const uint16_t status = Wifi80211::read_le16(hdr.body + 2);
            if (status == 0) {
                g.info.state = State::Associated;
                // WPA2-PSK: with a PMK derived from the passphrase, the
                // 4-way handshake would install the PTK; until it exists the
                // PMK's first 16 bytes stand in so the CCMP path is exercised.
                bool have_pmk = false;
                for (int i = 0; i < 32; ++i) if (g.pmk[i] != 0) have_pmk = true;
                if (have_pmk) install_ccmp_from_state();
            }
            return true;
        }
        return false;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Data path bridge
// ---------------------------------------------------------------------------

uint32_t tx_ethernet(const uint8_t* ethernet, uint16_t ethernet_len,
                     uint8_t* out, uint32_t out_size) {
    if (!is_associated() || ethernet == nullptr || ethernet_len < 14) return 0;
    if (!g.info.has_key) {
        // Open network (or before the 4-way handshake): plain data frame.
        const uint16_t ethertype = static_cast<uint16_t>((ethernet[12] << 8) | ethernet[13]);
        return Wifi80211::build_data_frame(out, out_size, g.info.bssid, g.sta_mac,
                                           ethernet, ethertype, ethernet + 14,
                                           static_cast<uint16_t>(ethernet_len - 14),
                                           false);
    }
    const uint16_t ethertype = static_cast<uint16_t>((ethernet[12] << 8) | ethernet[13]);
    const uint32_t frame_len = Wifi80211::build_data_frame(
        out, out_size, g.info.bssid, g.sta_mac, ethernet, ethertype,
        ethernet + 14, static_cast<uint16_t>(ethernet_len - 14), true);
    if (frame_len == 0) return 0;
    // encrypt the SNAP + payload part (24 .. 24+8+(len-14))
    const uint32_t payload_len = 8u + static_cast<uint32_t>(ethernet_len - 14);
    increment_pn(g.pn);
    const uint32_t sealed = Wifi80211::ccmp_seal(g.key, out, out_size, payload_len,
                                                 g.sta_mac, g.pn, 0);
    return sealed;
}

uint32_t rx_80211(const uint8_t* frame, uint32_t frame_len,
                  uint8_t* ethernet, uint32_t ethernet_size) {
    if (frame == nullptr || frame_len < Wifi80211::HDR_DATA_LEN) return 0;
    bool to_ds = false, from_ds = false, protected_ = false;
    uint8_t hdr_len = 0;
    if (!Wifi80211::parse_data_header(frame, frame_len, to_ds, from_ds,
                                      protected_, &hdr_len)) return 0;

    uint8_t copy[2048];
    if (frame_len > sizeof(copy)) return 0;
    for (uint32_t i = 0; i < frame_len; ++i) copy[i] = frame[i];
    uint32_t body_len = 0;
    uint32_t total = frame_len;
    if (protected_) {
        if (!g.info.has_key) return 0;
        if (!Wifi80211::ccmp_open(g.key, copy, total, g.info.bssid, &body_len)) return 0;
        total = Wifi80211::HDR_DATA_LEN + Wifi80211::CCMP_HEADER_LEN + body_len;
    }
    // Data frame layout after decryption: header, CCMP header (when
    // protected), then SNAP + payload.  Rebuild a contiguous unprotected
    // frame so parse_data_to_ethernet strips it.
    uint8_t plain[2048];
    uint32_t plain_len = 0;
    if (protected_) {
        for (uint32_t i = 0; i < Wifi80211::HDR_DATA_LEN; ++i) plain[plain_len++] = copy[i];
        // Clear the Protected bit so the parser accepts it.
        plain[1] = static_cast<uint8_t>(plain[1] & ~(Wifi80211::FC_PROTECTED >> 8));
        for (uint32_t i = 0; i < body_len; ++i) {
            plain[plain_len++] = copy[Wifi80211::HDR_DATA_LEN + Wifi80211::CCMP_HEADER_LEN + i];
        }
    } else {
        for (uint32_t i = 0; i < total; ++i) plain[plain_len++] = copy[i];
    }

    Wifi80211::EthernetFrame ef;
    if (!Wifi80211::parse_data_to_ethernet(plain, plain_len, ef, ethernet,
                                           ethernet_size)) return 0;
    return static_cast<uint32_t>(14 + ef.payload_len);
}

// ---------------------------------------------------------------------------
// Poll
// ---------------------------------------------------------------------------

void poll() {
    if (!Drivers::QCA6174::is_present()) return;
    // Once the firmware + HTT path is live this drains CE3 into
    // Drivers::QCA6174::poll_receive(); until then there is nothing to pull.
    uint8_t frame[1600];
    const uint16_t len = Drivers::QCA6174::poll_receive(frame, sizeof(frame));
    if (len == 0) return;
    uint8_t ethernet[1600];
    const uint32_t elen = rx_80211(frame, len, ethernet, sizeof(ethernet));
    if (elen != 0) Net::nic_receive(nullptr, ethernet, static_cast<uint16_t>(elen));
}

} // namespace Wifi
} // namespace Net
