# DNS Client (Domain Name System)

> Implementation lives in `src/net/dns.{hpp,cpp}`. Based on RFC 1035.
> Transport: UDP port 53 (see docs/dhcp.md for how the server address is
> learned — DHCP option 6).

## What the client does

Zanop is a DNS **stub resolver**: it forwards one query to the configured
recursive server and waits for the final answer. It does not iterate over
authoritative servers itself.

## Query Format

> _The query is a 12-byte header, then the encoded name, then type/class._

**Header:**

| Offset | Field   | Zanop sets                                           |
| ------ | ------- | ---------------------------------------------------- |
| 0      | ID      | caller-supplied (shell uses an incrementing counter) |
| 2      | Flags   | `0x0100` — RD=1, recurse desired                     |
| 4      | QDCOUNT | `1`                                                  |
| 6      | ANCOUNT | `0`                                                  |
| 8      | NSCOUNT | `0`                                                  |
| 10     | ARCOUNT | `0`                                                  |

**QNAME:** the name in **DNS wire format** — each label is prefixed by its
length byte (1–63), terminated by a zero byte. `example.com` becomes
`7 e x a m p l e 3 c o m 0`.

**QTYPE:** `1` (A — IPv4 address).

**QCLASS:** `1` (IN — Internet).

## Response Parsing

The reply carries the same header. Zanop:

1. Matches the **ID** — a mismatched reply is ignored (this is the only
   anti-spoof measure; see WARNING below).
2. Checks **RCODE** (low 4 bits of flags) — anything non-zero is `Failed`.
3. Skips the **question section** (`QDCOUNT` names, each followed by 4
   bytes of type/class).
4. Walks **answers** looking for the first record with
   `type == A` (1) and `rdlength == 4` — those 4 bytes are the answer.

### Name compression

> [!IMPORTANT]
> _After the first name, DNS replies usually use compression: a 2-byte
> pointer `0xC0xx` that refers to a name earlier in the message._

`skip_name()` handles both forms: plain labels are skipped by length, and
a `0xC0` pointer is skipped as 2 bytes. Since we only need to **skip**
names to reach the fixed part of each RR, the pointer is never followed.

## State machine

One query at a time (`current.active`):

| State     | Meaning                                                                                  |
| --------- | ---------------------------------------------------------------------------------------- |
| `Pending` | query sent, waiting for a response                                                       |
| `Ok`      | answer parsed, `resolved_ip()` is valid                                                  |
| `Failed`  | RCODE error, malformed reply, or no A record (e.g. CNAME-only — CNAMEs are not followed) |
| `Timeout` | no reply within **5 s** (`Dns::periodic()`, driven by the shell loop)                    |

## Limits

- **One outstanding query** — a second `query()` while one is pending is
  rejected.
- **A records only** — AAAA (IPv6), MX, TXT, CNAME-chasing are not
  implemented.
- **No EDNS0, no DNSSEC, no TCP fallback** for truncated responses
  (TC flag is not checked).
- **The ID is sequential**, not random, and UDP responses are accepted
  from any source — a spoofed reply on the same port wins (classic DNS
  spoofing caveat, see RFC 5452 for what real resolvers do about it).

## Testing it

From the Zanop shell (ECMXS):

```
nslookup example.com
```

The server queried is the one DHCP handed us (option 6); with QEMU
user-mode networking that is `10.0.2.3`.
