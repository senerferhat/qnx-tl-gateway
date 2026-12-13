# Write vm/copilot/crc-noise.bin for the copilot evaluation (vm/copilot/eval.sh, "crc" window): the first 4000 frames of the
# recorded board stream tests/data/board-2026-12-06-110s.bin (wire format docs/tl-proto-v1.md) with one record byte flipped
# (XOR 0x01) in 13 of them, frames 300, 600, ..., 3900, like line noise on the cable. Each damaged frame is COBS-decoded,
# one payload byte of the record is flipped (never to 0x00), and the record is COBS-encoded again WITHOUT a new CRC, so it
# stays a well-formed frame that fails only its CRC (not a COBS or length error). tl_gw counts err_crc and the missing
# sequence number as seq_lost. Usage: python scripts/make-noise-capture.py (from the repo root). Deterministic.
import hashlib

FRAMES = 4000
EVERY = 300
PAYLOAD_AT = 5  # record bytes: version, type, seq (2), len, payload..., crc (2)


def cobs_encode(record):
    out = bytearray()
    block = bytearray()
    for b in record:
        if b == 0:
            out += bytes([len(block) + 1]) + block
            block = bytearray()
        else:
            block.append(b)
    out += bytes([len(block) + 1]) + block
    return bytes(out)


def cobs_decode(enc):
    out = bytearray()
    i = 0
    while i < len(enc):
        code = enc[i]
        out += enc[i + 1:i + code]
        i += code
        if i < len(enc):
            out.append(0)
    return bytes(out)


with open('tests/data/board-2026-12-06-110s.bin', 'rb') as f:
    frames = f.read().split(b'\x00')[:FRAMES]
# frames[0] is a partial frame (the recording starts mid-frame; tl_gw counts it as sync_discarded) and is kept as is.
assert len(frames) == FRAMES and all(frames), 'capture has fewer than FRAMES non-empty pieces'
hit = 0
for n in range(EVERY, FRAMES, EVERY):
    rec = bytearray(cobs_decode(frames[n]))
    assert cobs_encode(bytes(rec)) == frames[n], 'frame %d does not round-trip' % n
    i = PAYLOAD_AT + 3 if rec[PAYLOAD_AT + 3] ^ 0x01 else PAYLOAD_AT + 4
    rec[i] ^= 0x01
    assert rec[i] != 0
    frames[n] = cobs_encode(bytes(rec))
    assert cobs_decode(frames[n]) == bytes(rec) and len(frames[n]) == len(cobs_encode(cobs_decode(frames[n]))), n
    hit += 1
out = b''.join(fr + b'\x00' for fr in frames)
with open('vm/copilot/crc-noise.bin', 'wb') as f:
    f.write(out)
print('wrote vm/copilot/crc-noise.bin', len(out), 'bytes, damaged frames', hit, 'sha256', hashlib.sha256(out).hexdigest())
