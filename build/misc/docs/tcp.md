# TCP (Transmission Control Protocol)

> Implementation lives in `src/net/tcp.{hpp,cpp}`. Based on RFC 793,
> simplified. IPv4 protocol number **6**.

## WARNING

> **TCP is connection-oriented and stateful.** Every byte sent must be
> acknowledged by the peer; a lost segment is retransmitted. Unlike UDP,
> there is no fire-and-forget — a half-open or stuck connection occupies a
> slot in the connection table until it is reset.

## Segment Format

> _A TCP header is 20 bytes (no options), sitting inside an IPv4 payload._

| Offset | Field                                       | Size |
| ------ | ------------------------------------------- | ---- |
| 0      | Source Port                                 | 2    |
| 2      | Destination Port                            | 2    |
| 4      | Sequence Number                             | 4    |
| 8      | Acknowledgment Number                       | 4    |
| 12     | Data Offset (header length / 4, top nibble) | 1    |
| 13     | Flags                                       | 1    |
| 14     | Window Size                                 | 2    |
| 16     | Checksum                                    | 2    |
| 18     | Urgent Pointer                              | 2    |

**Flags:** `FIN 0x01`, `SYN 0x02`, `RST 0x04`, `PSH 0x08`, `ACK 0x10`,
`URG 0x20`.

**Checksum:** covers a **pseudo-header** (src IP, dst IP, zero, protocol 6,
TCP length) plus the whole segment — unlike UDP, computing it is mandatory.

**Sequence numbers:** 32-bit and **wrap-safe** — comparisons are done by
subtracting and looking at the sign (`seq_less()` in `tcp.cpp`), never with
plain `<`.

## How Zanop implements it

### Connection table

A fixed array of `MAX_CONNECTIONS` (8) `Connection` slots, each with:

- 4-tuple (remote IP, remote port, local port) + current `State`
- `seq_local` / `seq_remote` — next sequence to send / expect to receive
- `tx[2048]` — unacknowledged send buffer (go-back-N window)
- `rx[2048]` — received data waiting for the application
- retransmit deadline (ms) + retry counter

### Handshake (SYN → SYN+ACK → ACK)

`Tcp::connect()` fills a free slot, picks an ephemeral local port, derives
an ISN by mixing the tick counter with the port (toy-grade, not
cryptographic), sends **SYN**, and advances `seq_local` by 1 because the
SYN consumes a sequence number.

The reply is processed in `SynSent`: a valid **SYN+ACK** (with ACK ≥ our
ISN+1) completes the handshake — `seq_remote = seq+1`, `seq_local = ack`,
an ACK goes out, and the connection is `Established`.

A **RST** in `SynSent` frees the slot.

### Data transfer

`Tcp::send()` appends to `tx` and puts the whole unacked window on the wire
(PSH|ACK). Incoming segments are processed in `handle_segment()`:

- **ACK** advances the unacked window; the tx buffer is compacted from the
  front, the retry counter resets. When everything is acked the window is
  fully compacted and empty.
- **Data** is accepted only if it arrives **in order** (`seq ==
seq_remote`); it is copied into `rx` and immediately ACKed.
- Out-of-order / duplicate data is not buffered — we simply re-ACK the
  current expectation, and the peer retransmits.

### Retransmission

`Tcp::periodic()` (called ~1 ms from the shell loop) is the driver:

- A segment is retransmitted when the deadline (initial **1 s**) expires.
- Each retry doubles the timeout (1 s → 2 s → 4 s → …), exponential
  backoff, up to **5 retries**, after which the connection is reset.
- Applies to SYN, data and FIN alike.

### Teardown

- **Close** on an `Established` connection: send **FIN|ACK**, state
  `FinWait`; on ACK → `TimeWait` (held ~4 s so late retransmits are
  answered), then the slot is freed.
- **Close** while in `CloseWait` (peer already sent FIN): send our FIN →
  `LastAck`; released once the peer's ACK arrives.
- Incoming **FIN** during `Established`: ACK it, state `CloseWait`, and
  wait for the application to `close()`.
- **RST** aborts immediately from any state.

## Limits

> [!IMPORTANT]
> _Read this before writing a client on top of it._

- **No `listen()`** — Zanop is a TCP client only. An incoming SYN to an
  unbound port is answered with RST+ACK.
- **No fragmentation** of segments larger than the 2048-byte buffer; large
  writes are chunked by the window compaction, not split optimally.
- **No MSS option, no window scaling, no SACK, no RTT estimation** — the
  RTO is a fixed 1 s base with doubling, which is fine for QEMU/LAN and
  miserable on a real WAN.
- **Out-of-order data is dropped**, relying on peer retransmission.
- **The checksum is verified, but flow control is a fixed 2048 window** —
  the peer can overrun `rx` if it ignores our advertised window.

## Testing it

```text
sy tsk
```

TCP has no dedicated shell command yet; the API is `Tcp::connect()` /
`Tcp::send()` / `Tcp::receive()` / `Tcp::close()` from kernel code. A
shell-level `curl --int` (COMMANDLIST.md) needs this stack — it is
recognized but reports "not implemented yet" until an HTTP client is
written on top.
