# tl-proto v1

> This page is the node's wire-format specification as the gateway was written against it (copied on 2026-12-06 from the
> node firmware's own repository, `zephyr-canfd-node`, which is the maintainer's separate project and is not part of this
> repository). Only the wire format, the golden vectors and the decoder behaviour are normative here. Paths written
> `node:<path>` are files of the node's repository, not of this one; this repository's decoder is `lib/tl_proto.{h,c}`,
> written new against this page and tested in `tests/test_tl_proto.c`.

The framing layer between the firmware and the host tool. Code: `node:lib/tl_proto/tl_frame.{h,c}` on top of
`tl_cobs` and `tl_crc16`. Tests: `node:tests/protocol` (format and API) and `node:tests/fault` (fault injection).

## Wire format

```
[ COBS(record) ] [ 0x00 ]
```

The record is COBS-encoded, so it contains no `0x00`; a single `0x00` ends every frame. A receiver that joins
mid-stream, or that has just seen garbage, is back in step at the next `0x00`.

Record layout, multi-byte fields big-endian:

| Offset  | Size | Field   | Notes                                                           |
|---------|------|---------|-----------------------------------------------------------------|
| 0       | 1    | version | `0x01`                                                          |
| 1       | 1    | type    | application-defined                                             |
| 2       | 2    | seq     | sender's frame counter, wraps `0xFFFF` -> `0x0000`              |
| 4       | 1    | len     | payload length, 0 to 240                                        |
| 5       | len  | payload |                                                                 |
| 5 + len | 2    | crc     | CRC-16/CCITT-FALSE over bytes `0 .. 4 + len`                    |

CRC-16/CCITT-FALSE: polynomial `0x1021`, initial value `0xFFFF`, no reflection, no final XOR
(check value `0x29B1` for `"123456789"`).

Sizes: record 7 to 247 bytes; COBS adds exactly 1 byte at these sizes; the largest frame on the wire is
249 bytes including the delimiter (`TL_FRAME_WIRE_MAX`).

## Golden vectors

Produced outside this code base (Python `binascii.crc_hqx(record, 0xFFFF)` and a separate COBS routine) and
checked byte for byte in `node:tests/protocol`.

| Name | type   | seq      | payload          | crc      | Record                                | Wire                                        |
|------|--------|----------|------------------|----------|---------------------------------------|---------------------------------------------|
| G0   | `0x01` | `0x0000` | (empty)          | `0xCDE9` | `01 01 00 00 00 CD E9`                | `03 01 01 01 01 03 CD E9 00`                |
| G1   | `0x02` | `0x1234` | `61 62`          | `0x7EB1` | `01 02 12 34 02 61 62 7E B1`          | `0A 01 02 12 34 02 61 62 7E B1 00`          |
| G2   | `0x10` | `0xFFFF` | `00 11 00 00 22` | `0xC68E` | `01 10 FF FF 05 00 11 00 00 22 C6 8E` | `06 01 10 FF FF 05 02 11 01 04 22 C6 8E 00` |

## Frame types

| type   | Name   | Payload                                                                                   |
|--------|--------|-------------------------------------------------------------------------------------------|
| `0x01` | hello  | firmware version, ASCII, no terminator. Sent once after boot with `seq` 0, after a lone `0x00` |
| `0x02` | sensor | 8 bytes, big-endian: `uptime_ms` u32, die temperature in 0.01 degC i16, VREF in mV u16     |
| `0x03` | battery | 13 bytes, big-endian, optional, about once a second: pack voltage in mV u32, current in mA i32 (negative while discharging), state of charge in percent u8, temperature in 0.01 degC i16, alarm bits u16 (bit 0 battery silent, 1 over-voltage, 2 under-voltage, 3 over-temperature, 4 under-temperature, 5 over-current) |
| `0x05` | CAN test | 13 bytes, big-endian, once after the boot frame when the self-test is built in: frames sent u16, frames received intact u16, frames rejected u16, CAN frames dropped u16, bus state u8 (0 error-active, 1 warning, 2 passive, 3 bus-off, 4 stopped, 255 unknown), transmit and receive error counters u8 each, negative errno i16 if the link did not start |
| `0x04` | boot   | 13 bytes, big-endian, sent once after hello: reset cause flags u32 (bit 0 pin, 1 software, 2 brown-out, 3 power-on, 4 watchdog), previous-boot fault flag u8, its kernel reason code u32, its uptime in ms u32 |
| `0x06` | clock check | 13 bytes, big-endian: kernel tick uptime in ms u32, LSE seconds counted u32, tick uptime in ms latched at that LSE second u32, flags u8 (bit 0 LSE valid; other bits reserved, sent as 0). No firmware sends it yet (see below) |
| `0x7F` | fault  | 3 bytes: where (1 = sensor init, 2 = sensor read, 3 = health init), then the negative errno as big-endian i16 |

Example battery payload: 51.200 V, -12.500 A, 32 %, 21.50 degC, battery silent and under-voltage is
`00 00 C8 00 FF FF CF 2C 20 08 66 00 05`. Example CAN test payload: 1000 sent, 998 intact, 2 rejected, 0 dropped,
error-warning, TEC 96, REC 0, status 0 is `03 E8 03 E6 00 02 00 00 01 60 00 00 00`. Both are checked in
`node:tests/telemetry` and in `node:host/`.

The battery frame is this project's own layout. Today the firmware fills it from a synthetic replay
(`node:app/src/battery.c`, invented values); decoding a real battery's CAN messages is not written. The host raises
two alarms from it: low state of charge (below 20 % unless `--low-soc` says otherwise) and battery silent.

Example boot payload: reset by the watchdog after a kernel oops 20 s into the previous boot is
`00 00 00 10 01 00 00 00 03 00 00 4E 20` (checked in `node:tests/telemetry` and in `node:host/`).

Example sensor payload: uptime `0x01020304` ms, -12.34 degC, 3300 mV is `01 02 03 04 FB 2E 0C E4`
(checked in `node:tests/telemetry` and in `node:host/`).

The clock check frame compares the kernel tick clock with the board's 32.768 kHz crystal (LSE), so the board can
measure its own tick rate with no host clock in the loop (`node:docs/clock-disagreement.md`, test 3). Fields:

| Offset | Size | Field            | Notes                                                              |
|--------|------|------------------|--------------------------------------------------------------------|
| 0      | 4    | `tick_uptime_ms` | kernel tick uptime when the frame was built                         |
| 4      | 4    | `lse_seconds`    | LSE seconds counted since the count started                         |
| 8      | 4    | `tick_at_lse_ms` | kernel tick uptime latched at the moment `lse_seconds` last stepped |
| 12     | 1    | flags            | bit 0 (`TL_CLOCK_CHECK_LSE_VALID`): the LSE runs and the two LSE fields are meaningful |

Example payload: tick uptime 600 123 ms, 594 LSE seconds, tick 599 940 ms latched at that second, LSE valid is
`00 09 28 3B 00 00 02 52 00 09 27 84 01` (checked in `node:tests/protocol` and in `node:host/`). C: `tl_msg_clock_check_pack()`
and `tl_msg_clock_check_unpack()`, which refuses any length but 13.

`tl-host soak` prints the last clock check frame and the tick-versus-LSE ratio: tick time over LSE time between the
first and the last sample of the current boot that has the LSE valid bit set, both taken from the latched tick at an
LSE second edge, so `(tick_at_lse_ms[last] - tick_at_lse_ms[first]) / (1000 * (lse_seconds[last] - lse_seconds[first]))`.
Above 1 means the tick clock runs fast against the crystal. It prints no ratio, and says why, when there are fewer
than two valid samples, when the LSE second count did not advance, or when the LSE count or the latched tick went
backwards between two valid samples. A hello frame starts a new series. Clock check frames do not change the soak
verdict; a clock check payload of the wrong length counts as an unknown frame and fails it.

**Firmware status:** only the wire format, the C encoder and decoder and the host side exist. The firmware variant
that runs the LSE and sends this frame is not written, and nothing of it has run on the board.

A hello frame tells the receiver that the sender restarted: the receiver takes it as the new sequence
reference instead of counting a loss. The lone `0x00` before it ends whatever frame the reset cut in half.
The boot frame is sent only right after the hello, so a valid boot frame with no hello just before it also
marks a sender restart (the hello was lost, for example corrupted); the receiver handles it the same way.

## Transports

- **UART** (board: USART3, the ST-LINK virtual COM port, 115200 8N1): the wire bytes as they are. The UART
  carries nothing else; console and log output are off on the board build.
- **CAN-FD** (`node:app/src/can_link`): the same byte stream, cut into CAN-FD frames of up to 64 data bytes on one
  standard identifier. CAN-FD only allows some lengths above 8 bytes, so the last CAN frame of a tl-proto frame
  is padded with `0x00`, which a receiver reads as idle delimiters. There is no fragment header; a lost CAN
  frame costs one tl-proto frame, or two when it carried the delimiter (`node:tests/can` injects both cases).

## Host tool

`node:host/` is a Rust crate with its own decoder, written separately from the C code and checked against the same
golden vectors. `tl-host soak --frames N <device or file>` passes when N sensor frames arrive from one boot with
no rejected frame and no sequence gap. `node:host/sim-soak.sh` runs the real application on `native_sim` into it.

## Encoder

`tl_frame_encode(type, seq, payload, payload_len, out, out_cap, &out_len)` writes one frame with its delimiter.
It refuses a payload over 240 bytes and an output buffer smaller than the worst case for that payload, and in
both cases leaves the buffer untouched. It builds the record on the stack (about 250 bytes).

## Decoder

`tl_decoder_feed(&dec, byte)` takes one received byte and returns:

| Status                | Meaning                                                              |
|-----------------------|----------------------------------------------------------------------|
| `TL_DEC_CONT`         | nothing to report yet (also returned for an idle `0x00`)             |
| `TL_DEC_FRAME`        | valid frame; read it with `tl_decoder_frame()` before the next feed  |
| `TL_DEC_ERR_OVERSIZE` | more than 248 bytes arrived between two delimiters                   |
| `TL_DEC_ERR_COBS`     | a COBS block runs past the end of the frame                          |
| `TL_DEC_ERR_SHORT`    | record shorter than 7 bytes                                          |
| `TL_DEC_ERR_CRC`      | CRC mismatch                                                         |
| `TL_DEC_ERR_VERSION`  | CRC valid, version is not `0x01`                                     |
| `TL_DEC_ERR_LENGTH`   | CRC valid, `len` does not match the record size                      |

Each frame attempt ends in exactly one status and one counter in `tl_decoder_stats()`. The checks run in the
order of the table, so version and length are only judged once the CRC says the header is what the sender wrote.

The decoder is one fixed 248-byte buffer plus counters (no heap). It decodes COBS in place, and the frame it
hands out points into that buffer, which is why the frame is only valid until the next feed.

Sequence tracking: after the first valid frame, each valid frame is compared with the valid frame before it.
A forward step of `d` (1 to `0x8000`) adds `d - 1` to `seq_lost`; the same number again, or a step of more than
`0x8000`, adds one to `seq_unexpected`. Rejected frames do not move the reference; an unexpected frame does
become the new reference (so a restarted sender is followed at once).

## Fault behaviour (measured)

`node:tests/fault` sends four frames A, B, C, D as one stream, damages only B, and checks three things: no frame is
accepted that differs from a frame that was sent; A and D always arrive; C is lost only when the damage removes
B's delimiter, which glues B and C into one bad frame. Guard bytes around the decoder catch writes outside the
struct, and a separate test pins the internal buffer bound at exactly 248 bytes. Results are identical on `native_sim/native/64` and `qemu_cortex_m3` (Zephyr v4.5.0):

| Injected fault                                                          | Cases  | Wrongly accepted |
|-------------------------------------------------------------------------|--------|------------------|
| Every single bit of B flipped, delimiter included (payload 0/1/7/64/240) | 2 856  | 0                |
| B cut at every offset: tail lost, tail lost but delimiter kept, head lost | 1 041  | 0                |
| Every wrong CRC value on one frame                                      | 65 535 | 0                |
| Every single bit of a 39-byte record flipped under COBS                 | 312    | 0                |
| `0x00` inserted at every position inside B (payload 1/7/64/240)         | 340    | 0                |
| Random damage, 1 to 3 of flip / replace / delete / insert, seed `0x2026C0DE` | 2 000  | 0                |

In the random run B was rejected 1 998 times and survived twice (the damage left it readable), and C was lost
45 times to a merged delimiter. Also covered: a 241-byte payload with a valid CRC, a 100 000-byte run with no
delimiter (one oversize error, then normal reception), COBS blocks that overrun the frame, records of 0 to 6
bytes, and wrong version or `len` with a valid CRC.

## Limits

- A 16-bit CRC cannot detect everything. It catches every error burst of up to 16 bits in the record, but one
  flipped bit on the wire can move a COBS block boundary and change more of the record than that. For damage
  that amounts to random data, about 1 in 65 536 bad frames would pass. The table above is a measurement on the
  listed cases, not a proof for all inputs.
- There is no acknowledgement or retransmission: a damaged frame is counted and dropped.
- `seq_lost` is a count from sequence numbers on a link that keeps order (UART). A gap of `0x8000` frames or
  more is not recognised as loss, and after a late (reordered) frame the next in-order frame over-counts loss.
- The statistics counters are 32-bit and wrap.
- The C decoder (`lib/tl_proto.c`) takes a hello, or a boot frame with no hello just before it, as a sender
  restart and counts it in `sender_restarts`, not as loss. If both the hello and the boot frame are lost, the
  restart is not recognised and the jump to the new sequence counts as loss or as unexpected.
- The frame returned by `tl_decoder_frame()` points into the decoder. Feed and read from one context, or copy
  the payload before the next feed.
