# ICMP (Internet Control Message Protocol)

> Implementation lives in `src/net/icmp.{hpp,cpp}`. Based on RFC 792.

## What ICMP is for

ICMP rides on top of IPv4 (protocol number **1**) and is the network's
control channel: error reporting and, most famously, **ping**.

## Packet Format

> _An ICMP message is a 4-byte header followed by message-specific data,
> and it sits directly inside an IPv4 payload (no ports, no handshake)._

**Type:** `1` byte — what kind of message this is.

**Code:** `1` byte — subtype of the type.

**Checksum:** `2` bytes — one's-complement checksum over the **whole**
ICMP message (header + data), big endian.

**Rest of header:** `4` bytes — meaning depends on the type.

### Echo Request / Echo Reply (the ping pair)

| Offset | Field                             | Size |
| ------ | --------------------------------- | ---- |
| 0      | Type: `8` (request) / `0` (reply) | 1    |
| 1      | Code: `0`                         | 1    |
| 2      | Checksum                          | 2    |
| 4      | Identifier                        | 2    |
| 6      | Sequence Number                   | 2    |
| 8      | Data (arbitrary)                  | n    |

The reply **must** echo the identifier, sequence number and data back
verbatim — that's how the pinger matches replies to pings.

## How Zanop implements it

**Sending a ping (`Icmp::ping`):** builds an Echo Request with the fixed
identifier `0x5A4E` ("ZN"), the caller's sequence number and up to 1400
bytes of payload, checksums it, and hands it to the IPv4 layer.

**Receiving (`Icmp::on_packet`):** verifies the checksum over the whole
message, then dispatches on type:

- **Echo Request** → answered automatically with an Echo Reply that swaps
  src/dst, sets type `0`, and copies identifier + sequence + data.
- **Echo Reply** → counted only if the identifier matches ours; this is
  what the shell's `frt` command polls.
- **Destination Unreachable (type 3)** → logged to serial with its code.

## Limits

> [!WARNING]
> _The checksum is verified, but only the subset of types above is
> handled — everything else (Redirect, Time Exceeded, Source Quench…) is
> silently dropped._

- No rate limiting on replies: an echo flood generates an echo per packet.
- Payload larger than 1400 bytes is truncated on send.
- No timestamps option (RFC 792 §3.3) — the shell measures round-trip in
  busy-wait loop iterations, not real milliseconds.

## Testing it

From the Zanop shell (ECMXS):

```
frt -i -p 4 10.0.2.2
```

`10.0.2.2` is the QEMU user-mode networking gateway, which answers pings.
