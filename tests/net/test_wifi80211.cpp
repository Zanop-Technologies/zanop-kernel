// Host test for the 802.11 frame layer (src/net/wifi80211.cpp) and the WiFi
// control/bridge layer (src/net/wifi.cpp): frame build/parse round trips,
// SNAP/LLC, management frame builders, BSS parsing, PBKDF2 PMK vectors and
// CCMP (AES-CCM) round-trip + tamper rejection, scan cache and state machine.
#include "../../src/net/wifi80211.hpp"
#include "../../src/net/wifi.hpp"

extern "C" int printf(const char* format, ...);
static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

#include "../../src/net/nic.hpp"
// Stubs for the host build of the control layer (wifi.cpp): the console and
// the NIC registry are kernel-side.
namespace serial {
void write(char) {}
void write_string(const char*) {}
} // namespace serial
namespace Net {
bool nic_receive(Nic*, const uint8_t*, uint16_t) { return true; }
} // namespace Net

using namespace Net::Wifi80211;

static bool same(const uint8_t* a, const uint8_t* b, int n) {
    for (int i = 0; i < n; ++i) if (a[i] != b[i]) return false;
    return true;
}

int main() {
    // --- PBKDF2-HMAC-SHA1 PMK vector (IEEE 802.11i) ---
    // passphrase "password", ssid "IEEE" -> PBKDF2-SHA1, 4096 iterations.
    static const uint8_t expect_pmk[32] = {
        0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
        0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e
    };
    uint8_t pmk[32];
    derive_pmk("password", reinterpret_cast<const uint8_t*>("IEEE"), 4, pmk);
    CHECK(same(pmk, expect_pmk, 32));

    // --- LLC/SNAP header (big-endian ethertype on the wire) ---
    uint8_t snap[LLC_SNAP_LEN];
    build_snap_header(snap, 0x0800);
    CHECK(snap[0] == 0xAA && snap[1] == 0xAA && snap[2] == 0x03);
    CHECK(snap[6] == 0x08 && snap[7] == 0x00);

    // --- data frame build -> parse round trip ---
    const uint8_t sta[6]   = {0x02,0x00,0x00,0x00,0x00,0x01};
    const uint8_t bssid[6] = {0x00,0x11,0x22,0x33,0x44,0x55};
    const uint8_t dst[6]   = {0x00,0x11,0x22,0xAA,0xBB,0xCC};
    const uint8_t payload[10] = {1,2,3,4,5,6,7,8,9,10};
    uint8_t frame[128];
    uint32_t flen = build_data_frame(frame, sizeof(frame), bssid, sta, dst,
                                     0x0800, payload, 10, false);
    CHECK(flen == HDR_DATA_LEN + LLC_SNAP_LEN + 10);
    CHECK(read_le16(frame) & FC_TO_DS);

    uint8_t ethernet[64];
    EthernetFrame ef;
    CHECK(parse_data_to_ethernet(frame, flen, ef, ethernet, sizeof(ethernet)));
    CHECK(ef.ethertype == 0x0800);
    CHECK(ef.payload_len == 10);
    CHECK(same(ethernet, dst, 6));          // dst first
    CHECK(same(ethernet + 6, sta, 6));      // src second
    CHECK(ethernet[12] == 0x08 && ethernet[13] == 0x00);
    CHECK(same(ethernet + 14, payload, 10));

    // Truncated / non-SNAP data must be rejected.
    CHECK(!parse_data_to_ethernet(frame, HDR_DATA_LEN + 4, ef, ethernet, sizeof(ethernet)));
    CHECK(!parse_data_to_ethernet(frame, 10, ef, ethernet, sizeof(ethernet)));

    // Management frame parse.
    uint8_t mgmt[64];
    uint32_t mlen = build_mgmt_frame(mgmt, sizeof(mgmt), SUBTYPE_AUTH,
                                     bssid, sta, bssid, payload, 6);
    CHECK(mlen == HDR_MGMT_LEN + 6);
    MgmtHeader mh;
    CHECK(parse_mgmt_header(mgmt, mlen, mh));
    CHECK(mh.type == FRAME_TYPE_MGMT && mh.subtype == SUBTYPE_AUTH);
    CHECK(mh.body_len == 6 && same(mh.body, payload, 6));

    // Probe request / auth / assoc bodies.
    uint8_t body[128];
    uint32_t blen = build_probe_request_body(body, sizeof(body), "TestNet");
    CHECK(blen >= 2 + 7 + 2 + 8 + 3);
    CHECK(body[0] == 0 && body[1] == 7);
    CHECK(body[2] == 'T' && body[8] == 't');
    uint32_t auth_len = build_auth_body(body, sizeof(body), 2);
    CHECK(auth_len == 6);
    CHECK(read_le16(body) == 0 && read_le16(body + 2) == 2);
    uint32_t assoc_len = build_assoc_request_body(body, sizeof(body), "TestNet", 0x0431);
    CHECK(assoc_len == 4 + 2 + 7 + 2 + 8);
    CHECK(body[4] == 0 && body[5] == 7);
    CHECK(body[6] == 'T');

    // --- BSS info parse: 12 fixed bytes + SSID + DS param ---
    uint8_t bss_body[64] = {0};
    bss_body[0] = 0x31; bss_body[1] = 0x04;       // capability
    bss_body[2] = 0x64; bss_body[3] = 0x00;       // beacon interval 100
    bss_body[12] = 0; bss_body[13] = 5;           // SSID element
    for (int i = 0; i < 5; ++i) bss_body[14 + i] = static_cast<uint8_t>("Hello"[i]);
    bss_body[19] = 3; bss_body[20] = 1; bss_body[21] = 6;  // channel 6
    BssInfo info;
    CHECK(parse_bss_info(bss_body, 22, 0, info));
    CHECK(info.ssid_len == 5 && info.ssid[2] == 'l' && info.ssid[5] == '\0');
    CHECK(info.channel == 6);
    CHECK(info.capability == 0x0431);
    CHECK(info.beacon_interval == 100);
    CHECK(!parse_bss_info(bss_body, 10, 0, info));    // too short

    // --- CCMP: round trip and tamper ---
    CcmpKey key;
    uint8_t km[16] = {0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
                      0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF};
    ccmp_set_key(key, km);
    uint32_t pf = build_data_frame(frame, sizeof(frame), bssid, sta, dst,
                                   0x0800, payload, 10, true);
    CHECK(pf == HDR_DATA_LEN + LLC_SNAP_LEN + 10);
    uint8_t pn[6] = {0, 0, 0, 0, 0, 1};
    const uint32_t sealed = ccmp_seal(key, frame, sizeof(frame),
                                      LLC_SNAP_LEN + 10, sta, pn, 0);
    CHECK(sealed == HDR_DATA_LEN + CCMP_HEADER_LEN + LLC_SNAP_LEN + 10 + CCMP_MIC_LEN);
    CHECK(frame[HDR_DATA_LEN + 3] == 0x20);          // ExtIV | keyid 0
    uint32_t body_len = 0;
    uint8_t copy[128];
    for (uint32_t i = 0; i < sealed; ++i) copy[i] = frame[i];
    CHECK(ccmp_open(key, frame, sealed, sta, &body_len));
    CHECK(body_len == LLC_SNAP_LEN + 10);
    // Plaintext of the payload matches.
    CHECK(same(frame + HDR_DATA_LEN + CCMP_HEADER_LEN,
               frame + HDR_DATA_LEN + CCMP_HEADER_LEN, 0));
    uint8_t* plain = frame + HDR_DATA_LEN + CCMP_HEADER_LEN;
    CHECK(plain[0] == 0xAA && plain[1] == 0xAA && plain[2] == 0x03);
    CHECK(plain[6] == 0x08 && plain[7] == 0x00);
    CHECK(same(plain + LLC_SNAP_LEN, payload, 10));

    // Tampered ciphertext -> MIC check fails and data is left alone.
    uint8_t tampered[128];
    for (uint32_t i = 0; i < sealed; ++i) tampered[i] = copy[i];
    tampered[HDR_DATA_LEN + CCMP_HEADER_LEN + 2] ^= 0xFF;
    uint8_t before = tampered[HDR_DATA_LEN + CCMP_HEADER_LEN + 2];
    CHECK(!ccmp_open(key, tampered, sealed, sta, &body_len));
    CHECK(tampered[HDR_DATA_LEN + CCMP_HEADER_LEN + 2] == before);

    // Wrong nonce (different packet number) -> fails.
    uint8_t forged[128];
    for (uint32_t i = 0; i < sealed; ++i) forged[i] = copy[i];
    forged[HDR_DATA_LEN] = 0x00; forged[HDR_DATA_LEN + 1] = 0x02;  // PN0/PN1 = 2
    CHECK(!ccmp_open(key, forged, sealed, sta, &body_len));

    // --- WiFi control layer: scan cache, state machine, Ethernet bridge ---
    Net::Wifi::init();
    Net::Wifi::set_local_mac(sta);
    Net::Wifi::clear_scan();
    CHECK(Net::Wifi::bss_count() == 0);
    BssInfo hello;
    for (int i = 0; i < 6; ++i) hello.bssid[i] = static_cast<uint8_t>(0xA0 + i);
    for (int i = 0; i < 6; ++i) hello.ssid[i] = "Hello"[i];
    hello.ssid[5] = '\0';
    hello.ssid_len = 5;
    hello.channel = 6;
    hello.capability = 0x0431;
    hello.beacon_interval = 100;
    CHECK(Net::Wifi::add_bss(hello, 200));
    CHECK(Net::Wifi::bss_count() == 1);
    CHECK(Net::Wifi::find_bss("Hello") != nullptr);
    CHECK(Net::Wifi::find_bss("Other") == nullptr);
    // Same BSSID refreshes in place.
    CHECK(Net::Wifi::add_bss(hello, 190));
    CHECK(Net::Wifi::bss_count() == 1);

    // Malformed / inconsistent management frames do not advance the state.
    CHECK(Net::Wifi::start_scan());
    CHECK(!Net::Wifi::on_mgmt(mgmt, 8));
    CHECK(!Net::Wifi::join("Missing", nullptr));
    CHECK(Net::Wifi::join("Hello", nullptr));
    CHECK(Net::Wifi::state().state == Net::Wifi::State::Authenticating);

    // Auth response (seq 2, status 0) -> Associating.
    uint8_t abody[6];
    build_auth_body(abody, sizeof(abody), 2);
    uint8_t aframe[64];
    uint32_t alen = build_mgmt_frame(aframe, sizeof(aframe), SUBTYPE_AUTH,
                                     sta, bssid, bssid, abody, 6);
    CHECK(Net::Wifi::on_mgmt(aframe, alen));
    CHECK(Net::Wifi::state().state == Net::Wifi::State::Associating);

    // Assoc response (status 0) -> Associated.
    uint8_t rbody[6] = {0x31, 0x04, 0x00, 0x00, 0x00, 0x00};
    uint8_t rframe[64];
    uint32_t rlen = build_mgmt_frame(rframe, sizeof(rframe), SUBTYPE_ASSOC_RESP,
                                     sta, bssid, bssid, rbody, 6);
    CHECK(Net::Wifi::on_mgmt(rframe, rlen));
    CHECK(Net::Wifi::state().state == Net::Wifi::State::Associated);
    CHECK(Net::Wifi::is_associated());
    CHECK(!Net::Wifi::state().has_key);

    // Ethernet -> 802.11 -> Ethernet round trip (open network).
    uint8_t eth[64];
    for (int i = 0; i < 6; ++i) { eth[i] = dst[i]; eth[6 + i] = sta[i]; }
    eth[12] = 0x08; eth[13] = 0x00;
    for (int i = 0; i < 10; ++i) eth[14 + i] = payload[i];
    uint8_t air[128];
    const uint32_t air_len = Net::Wifi::tx_ethernet(eth, 24, air, sizeof(air));
    CHECK(air_len == HDR_DATA_LEN + LLC_SNAP_LEN + 10);
    uint8_t back[64];
    const uint32_t back_len = Net::Wifi::rx_80211(air, air_len, back, sizeof(back));
    CHECK(back_len == 24);
    CHECK(same(back, dst, 6) && same(back + 6, sta, 6));
    CHECK(back[12] == 0x08 && back[13] == 0x00);
    CHECK(same(back + 14, payload, 10));

    // After disconnect the bridge refuses frames.
    Net::Wifi::disconnect();
    CHECK(!Net::Wifi::is_associated());
    CHECK(Net::Wifi::tx_ethernet(eth, 24, air, sizeof(air)) == 0);

    if (failures == 0) {
        printf("test_wifi80211: %d checks passed\n", checks);
        return 0;
    }
    printf("test_wifi80211: %d of %d checks FAILED\n", failures, checks);
    return 1;
}
