# Write tests/data/restart-splice.bin: the recorded board stream with a board reset spliced in, for the VM gate
# (vm/post_start.custom, sender restart case) and checked byte for byte by tests/test_tl_ring.c (restart_capture()).
# Layout: the first 3000 frames of tests/data/board-2026-12-06-110s.bin (17 bytes each), the first 8 bytes of the next
# frame (cut by the reset), a lone 0x00, a hello frame (type 0x01, seq 0, payload "test"), a boot frame (type 0x04, seq 1,
# reset cause flags 0x00000001 = pin, previous-boot fault 0, reason 0, uptime 0), then 2000 sensor frames (type 0x02,
# seq 2..2001). Wire format: docs/tl-proto-v1.md. Usage: python scripts/make-restart-capture.py (from the repo root).
# It also writes tests/data/restart-nohello.bin: the same bytes with the first 's' of the hello payload changed to 'r', so
# the hello fails its CRC (the hello is lost; tests/test_tl_ring.c restart_capture(..., corrupt_hello = 1)).
import binascii
import struct

KEEP = 3000
AFTER = 2000


def cobs(record):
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


def frame(ftype, seq, payload):
    rec = bytes([1, ftype]) + struct.pack('>HB', seq & 0xFFFF, len(payload)) + payload
    rec += struct.pack('>H', binascii.crc_hqx(rec, 0xFFFF))
    return cobs(rec) + b'\x00'


with open('tests/data/board-2026-12-06-110s.bin', 'rb') as f:
    cap = f.read()
out = bytearray(cap[:KEEP * 17 + 8])
out += b'\x00'
hello_at = len(out)
out += frame(0x01, 0, b'test')
out += frame(0x04, 1, bytes([0, 0, 0, 1, 0]) + bytes(8))
for i in range(AFTER):
    out += frame(0x02, 2 + i, struct.pack('>I', i) + bytes([0x09, 0x29, 0x0C, 0xE4]))
with open('tests/data/restart-splice.bin', 'wb') as f:
    f.write(out)
print('wrote tests/data/restart-splice.bin', len(out), 'bytes')
lost = bytearray(out)
lost[lost.index(b's', hello_at)] ^= 0x01
with open('tests/data/restart-nohello.bin', 'wb') as f:
    f.write(lost)
print('wrote tests/data/restart-nohello.bin', len(lost), 'bytes')
