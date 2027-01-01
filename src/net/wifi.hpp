#ifndef NET_WIFI_HPP
#define NET_WIFI_HPP

// WiFi control layer for the QCA6174 soft-MAC driver (docs/net/qca6174.md
// step 5).  It owns the host-side 802.11 state that the driver does not:
//
//   - a small scan cache (BSSID, SSID, channel, RSSI) fed from probe
//     responses / beacons;
//   - the association state machine: idle -> scanning -> authenticating ->
//     associating -> associated (-> connected with a CCMP key);
//   - the Ethernet <-> 802.11 bridge used by the Nic registry:
//       Wifi::tx_ethernet() wraps a Net:: Nic frame into an 802.11 data frame
//       (SNAP + optional CCMP) and Wifi::rx_80211() unwraps the opposite way;
//   - the open-system / WPA2-PSK hooks (PMK derivation, CCMP key install).
//
// Everything runs on the host-polled model the rest of the stack uses:
// Net::periodic() calls Wifi::poll(), which drains the driver's HTT rings
// and hands completed Ethernet frames to Net::nic_receive().

#include "../types.hpp"
#include "wifi80211.hpp"

namespace Net {
namespace Wifi {

constexpr int MAX_BSS = 16;

enum class State : uint8_t {
    Idle = 0,
    Scanning,
    Authenticating,
    Associating,
    Associated,
    Connected,
};

struct BssEntry {
    bool     valid;
    uint8_t  bssid[6];
    char     ssid[33];
    uint8_t  channel;
    uint8_t  rssi;
    uint16_t capability;
};

struct StateInfo {
    State state;
    uint8_t bssid[6];         // current AP
    uint8_t channel;
    char    ssid[33];
    bool    has_key;          // CCMP key installed
    int     bss_count;
};

// Initialize / reset the control layer (called from Net::init()).
void init();

// Scan cache.
void clear_scan();
// Add or refresh one BSS (same BSSID updates in place).
bool add_bss(const Wifi80211::BssInfo& info, uint8_t rssi);
const BssEntry* bss_by_index(int index);
int bss_count();
// Find a BSS by SSID (the first match, or nullptr).
const BssEntry* find_bss(const char* ssid);

// State.
const StateInfo& state();
bool is_associated();

// Start a scan (the driver sends probe requests when the firmware path is
// available; without firmware this only moves the state machine and keeps
// whatever the scan cache already has).
bool start_scan();

// Associate with a BSS.  `passphrase` may be nullptr for an open network;
// when given, the PMK is derived from it + the SSID (WPA2-PSK) and the CCMP
// key is installed once the association completes.  Returns false when the
// BSS is unknown.
bool join(const char* ssid, const char* passphrase = nullptr);

// Drop the association.
void disconnect();

// ---- data path bridge ------------------------------------------------------

// Ethernet frame -> 802.11 data frame (ToDS, SNAP, CCMP when a key is
// installed).  Returns the 802.11 frame length, 0 when not associated or the
// output does not fit.
uint32_t tx_ethernet(const uint8_t* ethernet, uint16_t ethernet_len,
                     uint8_t* out, uint32_t out_size);

// 802.11 frame -> Ethernet frame (strips the 802.11 header + SNAP, CCMP
// decrypts when protected).  Returns the Ethernet length (14 + payload), 0
// when the frame is not a data frame for us.
uint32_t rx_80211(const uint8_t* frame, uint32_t frame_len,
                  uint8_t* ethernet, uint32_t ethernet_size);

// The station / AP addresses are needed by both directions; `set_addresses`
// is called when the association completes.
void set_local_mac(const uint8_t mac[6]);

// ---- management frames -----------------------------------------------------

// Build a probe request for `ssid` and return its length (0 = out of space).
uint32_t build_probe_request(const uint8_t* sta_mac, const char* ssid,
                             uint8_t* out, uint32_t out_size);
// Build an open-system authentication frame (seq 1 or 2).
uint32_t build_auth_frame(const uint8_t* sta_mac, const uint8_t bssid[6],
                          uint16_t seq, uint8_t* out, uint32_t out_size);
// Build an association request frame.
uint32_t build_assoc_frame(const uint8_t* sta_mac, const uint8_t bssid[6],
                           const char* ssid, uint16_t capability,
                           uint8_t* out, uint32_t out_size);

// Handle a received management frame (beacon / probe response update the
// cache; auth / assoc responses advance the state machine).
bool on_mgmt(const uint8_t* frame, uint32_t frame_len);

// Poll the driver for received frames and hand completed Ethernet frames to
// the NIC registry (called from Net::periodic()).
void poll();

} // namespace Wifi
} // namespace Net

#endif
