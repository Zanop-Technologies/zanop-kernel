#include "wifi80211.hpp"

// IEEE 802.11 frame build/parse + WPA2-PSK CCMP (see wifi80211.hpp).

namespace Net {
namespace Wifi80211 {

namespace {

void copy6(uint8_t* dst, const uint8_t* src) {
    for (int i = 0; i < 6; ++i) dst[i] = src[i];
}

// 802.11i CCMP AAD: the masked header the MIC covers.
uint32_t build_ccmp_aad(const uint8_t* frame, uint8_t* aad) {
    aad[0] = static_cast<uint8_t>(frame[0] & 0xC7);   // subtype masked
    aad[1] = static_cast<uint8_t>(frame[1] & 0x8F);   // subtype/retry/pwr/moredata masked
    aad[2] = 0; aad[3] = 0;                           // duration masked to 0
    for (int i = 4; i < 22; ++i) aad[i] = frame[i];   // A1, A2, A3
    aad[22] = static_cast<uint8_t>(frame[22] & 0x0F); // seq ctrl: fragment number only
    aad[23] = 0;
    return 24;
}

// ---- SHA-1 (FIPS 180-4), streaming -----------------------------------------
struct Sha1 {
    uint32_t h[5];
    uint64_t total_bits;
    uint8_t  block[64];
    uint32_t block_len;
    bool     finalized;

    void init() {
        h[0] = 0x67452301u; h[1] = 0xEFCDAB89u; h[2] = 0x98BADCFEu;
        h[3] = 0x10325476u; h[4] = 0xC3D2E1F0u;
        total_bits = 0;
        block_len = 0;
        finalized = false;
    }

    void compress(const uint8_t* b) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(b[i * 4]) << 24) |
                   (static_cast<uint32_t>(b[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(b[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(b[i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            const uint32_t v = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = (v << 1) | (v >> 31);
        }
        uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20)      { f = (bb & c) | (~bb & d); k = 0x5A827999u; }
            else if (i < 40) { f = bb ^ c ^ d;           k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (bb & c) | (bb & d) | (c & d); k = 0x8F1BBCDCu; }
            else             { f = bb ^ c ^ d;           k = 0xCA62C1D6u; }
            const uint32_t temp = ((a << 5) | (a >> 27)) + f + e + k + w[i];
            e = d; d = c; c = (bb << 30) | (bb >> 2); bb = a; a = temp;
        }
        h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e;
    }

    void update(const uint8_t* data, size_t len) {
        if (finalized) return;
        total_bits += static_cast<uint64_t>(len) * 8;
        while (len > 0) {
            const uint32_t take = (64 - block_len) < len ? (64 - block_len)
                                                         : static_cast<uint32_t>(len);
            for (uint32_t i = 0; i < take; ++i) block[block_len + i] = data[i];
            block_len += take;
            data += take;
            len -= take;
            if (block_len == 64) { compress(block); block_len = 0; }
        }
    }

    void final(uint8_t out[20]) {
        if (!finalized) {
            const uint64_t bits = total_bits;
            uint8_t pad = 0x80;
            update(&pad, 1);
            pad = 0x00;
            while (block_len != 56) update(&pad, 1);
            uint8_t len_be[8];
            for (int i = 0; i < 8; ++i) len_be[i] = static_cast<uint8_t>(bits >> (56 - i * 8));
            // Write the length without counting it in total_bits.
            for (int i = 0; i < 8; ++i) block[block_len + i] = len_be[i];
            block_len = 64;
            compress(block);
            block_len = 0;
            finalized = true;
        }
        for (int i = 0; i < 5; ++i) {
            out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
            out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
            out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
            out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
        }
    }
};

void hmac_sha1(const uint8_t* key, size_t key_len, const uint8_t* data,
               size_t data_len, uint8_t out[20]) {
    uint8_t k[64];
    for (int i = 0; i < 64; ++i) k[i] = 0;
    if (key_len > 64) {
        Sha1 s; s.init();
        s.update(key, key_len);
        uint8_t digest[20];
        s.final(digest);
        for (int i = 0; i < 20; ++i) k[i] = digest[i];
    } else {
        for (size_t i = 0; i < key_len; ++i) k[i] = key[i];
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
        opad[i] = static_cast<uint8_t>(k[i] ^ 0x5C);
    }
    Sha1 inner; inner.init();
    inner.update(ipad, 64);
    inner.update(data, data_len);
    uint8_t inner_digest[20];
    inner.final(inner_digest);
    Sha1 outer; outer.init();
    outer.update(opad, 64);
    outer.update(inner_digest, 20);
    outer.final(out);
}

} // namespace

// ---- basic writers ---------------------------------------------------------

void write_le16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>(value >> 8);
}
uint16_t read_le16(const uint8_t* in) {
    return static_cast<uint16_t>(in[0] | (in[1] << 8));
}

void build_snap_header(uint8_t out[LLC_SNAP_LEN], uint16_t ethertype) {
    out[0] = 0xAA; out[1] = 0xAA; out[2] = 0x03;
    out[3] = 0x00; out[4] = 0x00; out[5] = 0x00;
    out[6] = static_cast<uint8_t>(ethertype >> 8);        // big-endian on the wire
    out[7] = static_cast<uint8_t>(ethertype & 0xFF);
}

// ---- frame construction ----------------------------------------------------

uint32_t build_data_frame(uint8_t* out, uint32_t out_size,
                          const uint8_t bssid[6], const uint8_t sta[6],
                          const uint8_t dst[6], uint16_t ethertype,
                          const uint8_t* payload, uint16_t payload_len,
                          bool protected_) {
    const uint32_t total = HDR_DATA_LEN + LLC_SNAP_LEN + payload_len;
    if (out == nullptr || out_size < total) return 0;
    // Frame control: type 2 (data), subtype 0, ToDS (station -> AP).
    uint16_t fc = static_cast<uint16_t>(FRAME_TYPE_DATA << 2);
    fc |= FC_TO_DS;
    if (protected_) fc |= FC_PROTECTED;
    write_le16(out + 0, fc);
    write_le16(out + 2, 0);              // duration
    copy6(out + 4, bssid);               // addr1: BSSID (RA)
    copy6(out + 10, sta);                // addr2: SA
    copy6(out + 16, dst);                // addr3: DA
    write_le16(out + 22, 0);             // sequence control
    build_snap_header(out + HDR_DATA_LEN, ethertype);
    for (uint16_t i = 0; i < payload_len; ++i) {
        out[HDR_DATA_LEN + LLC_SNAP_LEN + i] = payload[i];
    }
    return total;
}

uint32_t build_mgmt_frame(uint8_t* out, uint32_t out_size, uint8_t subtype,
                          const uint8_t dst[6], const uint8_t src[6],
                          const uint8_t bssid[6], const uint8_t* body,
                          uint16_t body_len) {
    const uint32_t total = HDR_MGMT_LEN + body_len;
    if (out == nullptr || out_size < total) return 0;
    const uint16_t fc = static_cast<uint16_t>((subtype & 0x0F) << 4 |
                                               (FRAME_TYPE_MGMT << 2));
    write_le16(out + 0, fc);
    write_le16(out + 2, 0);
    copy6(out + 4, dst);
    copy6(out + 10, src);
    copy6(out + 16, bssid);
    write_le16(out + 22, 0);
    for (uint16_t i = 0; i < body_len; ++i) out[HDR_MGMT_LEN + i] = body[i];
    return total;
}

uint32_t build_probe_request_body(uint8_t* out, uint32_t out_size,
                                  const char* ssid) {
    uint32_t ssid_len = 0;
    while (ssid != nullptr && ssid[ssid_len] != '\0' && ssid_len < 32) ++ssid_len;
    if (out == nullptr || out_size < 2 + ssid_len + 2 + 8 + 2 + 1) return 0;
    uint32_t len = 0;
    out[len++] = 0;                         // element id 0: SSID
    out[len++] = static_cast<uint8_t>(ssid_len);
    for (uint32_t i = 0; i < ssid_len; ++i) out[len++] = static_cast<uint8_t>(ssid[i]);
    out[len++] = 1;                         // supported rates
    out[len++] = 8;
    for (int i = 0; i < 8; ++i) out[len++] = static_cast<uint8_t>(2 + i * 2); // 2,4..16
    out[len++] = 3;                         // DS parameter set (channel 0 = any)
    out[len++] = 1;
    out[len++] = 0;
    return len;
}

uint32_t build_auth_body(uint8_t* out, uint32_t out_size, uint16_t seq) {
    if (out == nullptr || out_size < 6) return 0;
    write_le16(out + 0, 0);                 // algorithm: open system
    write_le16(out + 2, seq);               // transaction sequence
    write_le16(out + 4, 0);                 // status code: success
    return 6;
}

uint32_t build_assoc_request_body(uint8_t* out, uint32_t out_size,
                                  const char* ssid, uint16_t capability) {
    uint32_t ssid_len = 0;
    while (ssid != nullptr && ssid[ssid_len] != '\0' && ssid_len < 32) ++ssid_len;
    if (out == nullptr || out_size < 4 + 2 + ssid_len + 2 + 8) return 0;
    uint32_t len = 0;
    write_le16(out + len, capability); len += 2;
    write_le16(out + len, 10);             // listen interval (10 TUs)
    len += 2;
    out[len++] = 0;                         // SSID element
    out[len++] = static_cast<uint8_t>(ssid_len);
    for (uint32_t i = 0; i < ssid_len; ++i) out[len++] = static_cast<uint8_t>(ssid[i]);
    out[len++] = 1;                         // supported rates
    out[len++] = 8;
    for (int i = 0; i < 8; ++i) out[len++] = static_cast<uint8_t>(2 + i * 2);
    return len;
}

// ---- frame parsing ---------------------------------------------------------

bool parse_mgmt_header(const uint8_t* frame, uint32_t len, MgmtHeader& out) {
    if (frame == nullptr || len < HDR_MGMT_LEN) return false;
    const uint16_t fc = read_le16(frame);
    out.type = static_cast<uint8_t>((fc >> 2) & 0x3);
    out.subtype = static_cast<uint8_t>((fc >> 4) & 0xF);
    if (out.type != FRAME_TYPE_MGMT) return false;
    for (int i = 0; i < 6; ++i) {
        out.dst[i] = frame[4 + i];
        out.src[i] = frame[10 + i];
        out.bssid[i] = frame[16 + i];
    }
    out.seq = read_le16(frame + 22);
    out.body = frame + HDR_MGMT_LEN;
    out.body_len = static_cast<uint16_t>(len - HDR_MGMT_LEN);
    return true;
}

bool parse_data_header(const uint8_t* frame, uint32_t len, bool& to_ds,
                       bool& from_ds, bool& protected_, uint8_t* hdr_len) {
    if (frame == nullptr || len < HDR_DATA_LEN) return false;
    const uint16_t fc = read_le16(frame);
    if (((fc >> 2) & 0x3) != FRAME_TYPE_DATA) return false;
    to_ds = (fc & FC_TO_DS) != 0;
    from_ds = (fc & FC_FROM_DS) != 0;
    protected_ = (fc & FC_PROTECTED) != 0;
    *hdr_len = static_cast<uint8_t>((to_ds && from_ds) ? HDR_DATA4_LEN : HDR_DATA_LEN);
    if (len < *hdr_len) return false;
    return true;
}

bool parse_data_to_ethernet(const uint8_t* frame, uint32_t len,
                            EthernetFrame& out,
                            uint8_t* ethernet, uint32_t ethernet_size) {
    bool to_ds = false, from_ds = false, protected_ = false;
    uint8_t hdr = 0;
    if (!parse_data_header(frame, len, to_ds, from_ds, protected_, &hdr)) return false;
    if (protected_) return false;           // must be CCMP-opened first
    if (len < static_cast<uint32_t>(hdr) + LLC_SNAP_LEN) return false;
    const uint8_t* snap = frame + hdr;
    if (snap[0] != 0xAA || snap[1] != 0xAA || snap[2] != 0x03) return false;
    const uint16_t ethertype = static_cast<uint16_t>((snap[6] << 8) | snap[7]);
    const uint32_t payload_len = len - hdr - LLC_SNAP_LEN;
    if (ethernet_size < 14 + payload_len) return false;

    // Address mapping for the 3-address data header:
    //   ToDS (STA -> AP):   SA = addr2, DA = addr3
    //   FromDS (AP -> STA): DA = addr1, SA = addr3
    // (4-address WDS frames keep their own layout.)
    const uint8_t* a1 = frame + 4;
    const uint8_t* a2 = frame + 10;
    const uint8_t* a3 = frame + 16;
    const uint8_t* src = from_ds ? a3 : a2;
    const uint8_t* dst = from_ds ? a1 : a3;
    (void)to_ds;
    for (int i = 0; i < 6; ++i) {
        out.src[i] = src[i];
        out.dst[i] = dst[i];
        ethernet[i] = dst[i];
        ethernet[6 + i] = src[i];
    }
    ethernet[12] = static_cast<uint8_t>(ethertype >> 8);
    ethernet[13] = static_cast<uint8_t>(ethertype & 0xFF);
    for (uint32_t i = 0; i < payload_len; ++i) {
        ethernet[14 + i] = frame[hdr + LLC_SNAP_LEN + i];
    }
    out.ethertype = ethertype;
    out.payload = ethernet + 14;
    out.payload_len = static_cast<uint16_t>(payload_len);
    return true;
}

bool parse_bss_info(const uint8_t* body, uint32_t body_len, uint16_t seq,
                    BssInfo& out) {
    (void)seq;
    if (body == nullptr || body_len < 12) return false;
    out.capability = read_le16(body + 0);
    out.beacon_interval = read_le16(body + 2);
    out.ssid_len = 0;
    out.channel = 0;
    out.ssid[0] = '\0';
    uint32_t pos = 12;
    while (pos + 2 <= body_len) {
        const uint8_t id = body[pos];
        const uint8_t len = body[pos + 1];
        pos += 2;
        if (len > body_len - pos) break;
        if (id == 0) {                       // SSID
            out.ssid_len = len > 32 ? 32 : len;
            for (uint8_t i = 0; i < out.ssid_len; ++i) out.ssid[i] = static_cast<char>(body[pos + i]);
            out.ssid[out.ssid_len] = '\0';
        } else if (id == 3 && len >= 1) {    // DS parameter set
            out.channel = body[pos];
        }
        pos += len;
    }
    return out.ssid_len != 0;
}

// ---- WPA2-PSK / CCMP -------------------------------------------------------

void derive_pmk(const char* passphrase, const uint8_t* ssid, uint8_t ssid_len,
                uint8_t pmk[32]) {
    size_t pass_len = 0;
    while (passphrase != nullptr && passphrase[pass_len] != '\0' && pass_len < 64) ++pass_len;
    // PBKDF2-HMAC-SHA1 (RFC 2898): the 32-byte PMK is T_1[0..20) followed
    // by T_2[0..12).  Each T_i is the XOR of 4096 U-chains.
    uint32_t written = 0;
    for (uint32_t block = 1; written < 32; ++block) {
        // U1 = HMAC-SHA1(passphrase, ssid || INT(block))
        uint8_t salt_ssid[32 + 4];
        size_t n = 0;
        for (uint8_t i = 0; i < ssid_len && i < 32; ++i) salt_ssid[n++] = ssid[i];
        salt_ssid[n++] = static_cast<uint8_t>(block >> 24);
        salt_ssid[n++] = static_cast<uint8_t>(block >> 16);
        salt_ssid[n++] = static_cast<uint8_t>(block >> 8);
        salt_ssid[n++] = static_cast<uint8_t>(block);
        uint8_t u[20], t[20];
        hmac_sha1(reinterpret_cast<const uint8_t*>(passphrase), pass_len,
                  salt_ssid, n, u);
        for (int i = 0; i < 20; ++i) t[i] = u[i];
        for (int iter = 1; iter < 4096; ++iter) {
            uint8_t next[20];
            hmac_sha1(reinterpret_cast<const uint8_t*>(passphrase), pass_len,
                      u, 20, next);
            for (int i = 0; i < 20; ++i) {
                u[i] = next[i];
                t[i] = static_cast<uint8_t>(t[i] ^ next[i]);
            }
        }
        for (int i = 0; i < 20 && written < 32; ++i) pmk[written++] = t[i];
    }
}

void ccmp_set_key(CcmpKey& key, const uint8_t key_material[Net::AesGcm::KEY_LEN]) {
    for (size_t i = 0; i < Net::AesGcm::KEY_LEN; ++i) key.key[i] = key_material[i];
    Net::AesGcm::key_expand(key.schedule, key.key);
}

void ccmp_header(uint8_t out[CCMP_HEADER_LEN], const uint8_t pn[6],
                 uint8_t priority) {
    // 802.11i CCMP header: PN0 | PN1 | Reserved | KeyID/priority, then
    // PN2..PN5 in bytes 4..7 (the priority lives in byte 3, key id bits 6-7).
    out[0] = pn[0];
    out[1] = pn[1];
    out[2] = 0x00;                        // reserved
    out[3] = static_cast<uint8_t>(0x20 | (priority & 0x03)); // ExtIV + key id
    out[4] = pn[2];
    out[5] = pn[3];
    out[6] = pn[4];
    out[7] = pn[5];
}

void ccmp_nonce(uint8_t out[Net::AesGcm::CCM_NONCE_LEN], uint8_t priority,
                const uint8_t a2[6], const uint8_t pn[6]) {
    // Nonce = Priority(1) | A2(6) | PN5 PN4 PN3 PN2 PN1 PN0 (6 bytes).
    out[0] = priority;
    for (int i = 0; i < 6; ++i) out[1 + i] = a2[i];
    for (int i = 0; i < 6; ++i) out[7 + i] = pn[5 - i];
}

uint32_t ccmp_seal(CcmpKey& key, uint8_t* frame, uint32_t frame_size,
                   uint32_t payload_len, const uint8_t a2[6],
                   const uint8_t pn[6], uint8_t priority) {
    // `frame` on entry: 24-byte data header followed by `payload_len` bytes
    // of plaintext body (at offset 24). On return: header, 8-byte CCMP
    // header, ciphertext body, 8-byte MIC. Returns the new total length.
    if (frame == nullptr) return 0;
    if (frame_size < HDR_DATA_LEN + CCMP_HEADER_LEN + payload_len + CCMP_MIC_LEN)
        return 0;
    uint8_t body[2048];
    if (payload_len > sizeof(body)) return 0;
    for (uint32_t i = 0; i < payload_len; ++i) body[i] = frame[HDR_DATA_LEN + i];
    ccmp_header(frame + HDR_DATA_LEN, pn, priority);
    for (uint32_t i = 0; i < payload_len; ++i) {
        frame[HDR_DATA_LEN + CCMP_HEADER_LEN + i] = body[i];
    }

    uint8_t nonce[Net::AesGcm::CCM_NONCE_LEN];
    ccmp_nonce(nonce, priority, a2, pn);

    // AAD: the masked 24-byte header (802.11i 8.3.3.3.3).
    uint8_t aad[24];
    uint32_t aad_len = build_ccmp_aad(frame, aad);

    uint8_t mic[CCMP_MIC_LEN];
    Net::AesGcm::ccm_seal(key.schedule, nonce, aad, aad_len,
                          frame + HDR_DATA_LEN + CCMP_HEADER_LEN,
                          payload_len, mic);
    for (int i = 0; i < CCMP_MIC_LEN; ++i) {
        frame[HDR_DATA_LEN + CCMP_HEADER_LEN + payload_len + i] = mic[i];
    }
    return HDR_DATA_LEN + CCMP_HEADER_LEN + payload_len + CCMP_MIC_LEN;
}

bool ccmp_open(CcmpKey& key, uint8_t* frame, uint32_t frame_len,
               const uint8_t a2[6], uint32_t* body_len) {
    if (frame == nullptr ||
        frame_len < HDR_DATA_LEN + CCMP_HEADER_LEN + CCMP_MIC_LEN) return false;
    const uint8_t* ccmp = frame + HDR_DATA_LEN;
    const uint8_t priority = static_cast<uint8_t>(ccmp[3] & 0x03);
    uint8_t pn[6];
    pn[0] = ccmp[0]; pn[1] = ccmp[1];
    pn[2] = ccmp[4]; pn[3] = ccmp[5]; pn[4] = ccmp[6]; pn[5] = ccmp[7];
    const uint32_t body_bytes =
        frame_len - HDR_DATA_LEN - CCMP_HEADER_LEN - CCMP_MIC_LEN;

    uint8_t nonce[Net::AesGcm::CCM_NONCE_LEN];
    ccmp_nonce(nonce, priority, a2, pn);
    uint8_t aad[24];
    uint32_t aad_len = build_ccmp_aad(frame, aad);

    uint8_t mic[CCMP_MIC_LEN];
    for (int i = 0; i < CCMP_MIC_LEN; ++i) {
        mic[i] = frame[HDR_DATA_LEN + CCMP_HEADER_LEN + body_bytes + i];
    }
    if (!Net::AesGcm::ccm_open(key.schedule, nonce, aad, aad_len,
                               frame + HDR_DATA_LEN + CCMP_HEADER_LEN,
                               body_bytes, mic)) {
        return false;
    }
    if (body_len != nullptr) *body_len = body_bytes;
    return true;
}

} // namespace Wifi80211
} // namespace Net
