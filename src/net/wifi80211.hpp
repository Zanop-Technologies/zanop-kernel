#ifndef NET_WIFI80211_HPP
#define NET_WIFI80211_HPP

// IEEE 802.11 frame layer for the QCA6174 soft-MAC driver (docs/net/qca6174.md
// step 5).  Three jobs, each usable on the host:
//
//   - build/parse 802.11 data frames and wrap/unwrap the Ethernet SNAP header
//     (RFC 1042 LLC: aa aa 03 00 00 00 <ethertype>), so the Zanop IPv4 stack
//     sees plain Ethernet frames;
//   - build the management frames the association needs: probe request,
//     authentication (open), association request;
//   - WPA2-PSK AES-CCMP (CCMP header, nonce, AES-128-GCM payload, MIC) on
//     top of src/net/aesgcm.*, with the PBKDF2-SHA1 PMK derivation from
//     passphrase + SSID.
//
// The 4-way handshake that turns the PMK into the PTK is the next step
// (see the doc); the CCMP crypto here is complete and host-tested against
// a static vector.

#include "../types.hpp"
#include "aesgcm.hpp"

namespace Net {
namespace Wifi80211 {

// ---- 802.11 frame constants ------------------------------------------------
constexpr size_t MAC_LEN = 6;
constexpr size_t ADDR_LEN = 6;
constexpr size_t FC_LEN = 2;            // frame control
constexpr size_t DURATION_LEN = 2;
constexpr size_t HDR_DATA_LEN = 24;     // 3-address data header
constexpr size_t HDR_DATA4_LEN = 30;    // 4-address (WDS) header
constexpr size_t HDR_CTRL_LEN = 10;     // RTS/CTS style
constexpr size_t HDR_MGMT_LEN = 24;     // fixed management header
constexpr size_t LLC_SNAP_LEN = 8;      // aa aa 03 00 00 00 <ethertype>
constexpr size_t FCS_LEN = 4;

constexpr uint8_t FRAME_TYPE_MGMT = 0;
constexpr uint8_t FRAME_TYPE_CTRL = 1;
constexpr uint8_t FRAME_TYPE_DATA = 2;

constexpr uint8_t SUBTYPE_PROBE_REQ = 4;
constexpr uint8_t SUBTYPE_PROBE_RESP = 5;
constexpr uint8_t SUBTYPE_BEACON = 8;
constexpr uint8_t SUBTYPE_AUTH = 11;
constexpr uint8_t SUBTYPE_ASSOC_REQ = 0;
constexpr uint8_t SUBTYPE_ASSOC_RESP = 1;
constexpr uint8_t SUBTYPE_DATA = 0;

// Frame-control flags (little-endian 16-bit word) for data frames.
constexpr uint16_t FC_TO_DS   = 1u << 8;
constexpr uint16_t FC_FROM_DS = 1u << 9;
constexpr uint16_t FC_PROTECTED = 1u << 14;

constexpr uint8_t CCMP_HEADER_LEN = 8;  // priority(1) rsv(1) PN0(1) PN1(1) rsv(4)
constexpr uint8_t CCMP_PN_LEN = 6;
constexpr uint8_t CCMP_MIC_LEN = 8;

// A data frame decoded on receive, already stripped to its Ethernet payload.
struct EthernetFrame {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t ethertype;
    const uint8_t* payload;
    uint16_t payload_len;
};

// A decoded management frame header.
struct MgmtHeader {
    uint8_t type;
    uint8_t subtype;
    uint8_t dst[6];
    uint8_t src[6];
    uint8_t bssid[6];
    uint16_t seq;
    const uint8_t* body;
    uint16_t body_len;
};

// Parsed probe response / beacon fields needed by the scan cache.
struct BssInfo {
    uint8_t  bssid[6];
    char     ssid[32];
    uint8_t  ssid_len;
    uint16_t channel;
    uint8_t  rssi;
    uint16_t capability;
    uint16_t beacon_interval;    // 802.11 time units (1 TU = 1024 us)
};

// ---- frame helpers ---------------------------------------------------------

// Little-endian word readers/writers over 802.11 headers.
void write_le16(uint8_t* out, uint16_t value);
uint16_t read_le16(const uint8_t* in);

// Build the LLC/SNAP header for `ethertype` (host order).
void build_snap_header(uint8_t out[LLC_SNAP_LEN], uint16_t ethertype);

// Build a data frame: Ethernet frame (dst, src, ethertype, payload) with the
// SNAP header on top.  `out` must hold payload_len + LLC_SNAP_LEN + 24.
// `protected_` sets the Protected Frame bit (crypto is applied by the caller
// through ccmp_seal() after the header is built). Returns the total bytes
// written, or 0 when it does not fit in out_size.
//
// Addressing: to the AP (ToDS set): addr1 = BSSID, addr2 = STA, addr3 = dst.
uint32_t build_data_frame(uint8_t* out, uint32_t out_size,
                          const uint8_t bssid[6], const uint8_t sta[6],
                          const uint8_t dst[6], uint16_t ethertype,
                          const uint8_t* payload, uint16_t payload_len,
                          bool protected_);

// Build a management frame (24-byte fixed header + body).
uint32_t build_mgmt_frame(uint8_t* out, uint32_t out_size, uint8_t subtype,
                          const uint8_t dst[6], const uint8_t src[6],
                          const uint8_t bssid[6], const uint8_t* body,
                          uint16_t body_len);

// Probe request body: supported rates + (optional) SSID element.
uint32_t build_probe_request_body(uint8_t* out, uint32_t out_size,
                                  const char* ssid);

// Authentication body for open-system auth (algorithm 0, seq 1/2).
uint32_t build_auth_body(uint8_t* out, uint32_t out_size, uint16_t seq);

// Association request body: capability + listen interval + SSID + rates.
uint32_t build_assoc_request_body(uint8_t* out, uint32_t out_size,
                                  const char* ssid, uint16_t capability);

// Parse any 802.11 frame header.  Returns false when `len` is too short.
bool parse_mgmt_header(const uint8_t* frame, uint32_t len, MgmtHeader& out);
bool parse_data_header(const uint8_t* frame, uint32_t len, bool& to_ds,
                       bool& from_ds, bool& protected_, uint8_t* hdr_len);

// Extract an Ethernet frame from a 802.11 data frame (strips the 24-byte
// header + SNAP, no FCS).  `frame` must include the 802.11 header but not
// an FCS.  Returns false when it is not an LLC/SNAP data frame.
bool parse_data_to_ethernet(const uint8_t* frame, uint32_t len,
                            EthernetFrame& out,
                            uint8_t* ethernet, uint32_t ethernet_size);

// Fill BssInfo from a probe response / beacon (skipping the fixed 12-byte
// fields and parsing tagged IEs).  Returns false when the SSID/DS
// parameters are absent or the frame is not a response/beacon.
bool parse_bss_info(const uint8_t* body, uint32_t body_len, uint16_t seq,
                    BssInfo& out);

// ---- WPA2-PSK / CCMP -------------------------------------------------------

// PBKDF2-HMAC-SHA1 passphrase -> PMK (RFC 2898, 4096 iterations).
void derive_pmk(const char* passphrase, const uint8_t* ssid, uint8_t ssid_len,
                uint8_t pmk[32]);

// CCMP key block (ctx): a 16-byte key + the PTK-ordered PN.
struct CcmpKey {
    uint8_t key[Net::AesGcm::KEY_LEN];
    Net::AesGcm::KeySchedule schedule;
};

void ccmp_set_key(CcmpKey& key, const uint8_t key_material[Net::AesGcm::KEY_LEN]);

// Build the 8-byte CCMP header for packet number `pn` (6 bytes, little-endian
// order on the wire: PN0 PN1 PN2 PN3 PN4 PN5 as 1,1,1,1,2,0 octets; the
// 802.11 CCMP header packs PN0/PN1 in bytes 2-3, PN2-5 in 4-7, 0s in the
// reserved bytes).
void ccmp_header(uint8_t out[CCMP_HEADER_LEN], const uint8_t pn[6],
                 uint8_t priority);

// Construct the 13-byte CCMP nonce = priority(1) | A2(6) | PN5..PN0(6).
void ccmp_nonce(uint8_t out[Net::AesGcm::CCM_NONCE_LEN], uint8_t priority,
                const uint8_t a2[6], const uint8_t pn[6]);

// Encrypt a data payload in place with AES-CCMP: `data` is the 802.11 frame
// starting at the 24-byte data header, `data_len` its length, `payload_len`
// the length of the frame body after the header.  Writes the CCMP header at
// offset 24, encrypts the body in place and appends the 8-byte MIC; returns
// the new length (data_len + 8 + 8), or 0 when out_size is too small.
uint32_t ccmp_seal(CcmpKey& key, uint8_t* frame, uint32_t frame_size,
                   uint32_t payload_len, const uint8_t a2[6],
                   const uint8_t pn[6], uint8_t priority);

// Decrypt an CCMP-protected data frame in place: verifies the MIC and
// returns false (leaving the frame untouched) on mismatch; on success the
// body is decrypted and the CCMP header + MIC are conceptually removed:
// returns the number of body bytes after the 24-byte header.
bool ccmp_open(CcmpKey& key, uint8_t* frame, uint32_t frame_len,
               const uint8_t a2[6], uint32_t* body_len);

} // namespace Wifi80211
} // namespace Net

#endif
