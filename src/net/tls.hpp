#ifndef NET_TLS_HPP
#define NET_TLS_HPP
// TLS 1.2 client (RFC 5246, see docs/net/tls.md) -- the S of `curl --int`.
//
// A complete ECDHE_RSA_WITH_AES_128_GCM_SHA256 handshake and record layer,
// implemented on the crypto already in the kernel:
//
//   * SHA-256 + HMAC      -- src/auth/sha256.{hpp,cpp}
//   * HMAC-DRBG           -- src/auth/auth_entropy.{hpp,cpp} (session keys)
//   * P-256 field math    -- src/net/p256.{hpp,cpp} (own code, no license
//                            constraints)
//
// Sessions run over the TCP stack (src/net/tcp.hpp); nothing here touches a
// NIC, so the layer is driver-agnostic by construction. Certificates are
// parsed far enough to extract the subject public key and SAN DNS names;
// chain validation and trust stores are NOT implemented (kernel builds opt
// in with ZANOP_TLS_TRUSTED_SPKI to pin one SPKI hash, otherwise the layer
// reports "unverified" and lets the caller decide).
//
// Limits (documented, deliberate): one session at a time, TLS 1.2 only (no
// 1.3, no renegotiation, no session resumption, no client certificates).
#include "../types.hpp"
namespace Net {
namespace Tls {

enum class State : uint8_t {
    Idle,           // nothing in progress
    Connecting,     // TCP connect in progress
    Handshake,      // ClientHello sent, waiting for ServerHello..Finished
    Established,    // application data flows encrypted
    Closed,         // clean close_notify sent and/or received
    Failed          // handshake or record error (see last_error())
};

// One TLS session bound to one TCP connection.
void init();
// Start a handshake to host:port. `host` is used for SNI. Returns false
// immediately if a session is already active.
bool connect(const char* host, uint16_t port);
// Poll the handshake/record state machine; call ~1/ms from the idle loop
// (drives TCP + the DNS lookup for `host`).
void periodic();
State state();
const char* last_error();   // "" while no error

// Application data API (only in Established).
size_t send(const uint8_t* data, size_t len);        // bytes accepted
size_t receive(uint8_t* out, size_t len);            // decrypted bytes, 0 if none
bool close();                                        // sends close_notify

} // namespace Tls
} // namespace Net
#endif
