# tl-proto v1 synthetic stream builder shared by the host-side generators (degrade capture, model dataset).
# Frame format: docs/tl-proto-v1.md (COBS(record) 0x00; record = version 0x01, type, seq u16 BE, len, payload, CRC-16/CCITT-FALSE).
# The sensor payload matches scripts/com2-pipe-feed.py synth (uptime ms u32, die temperature i16, VREF u16); values are
# synthetic. Pure Python, deterministic for a given random.Random seed.
import binascii
import struct


def cobs(record):
    out = bytearray()
    block = bytearray()
    for b in record:
        if b == 0:
            out += bytes([len(block) + 1]) + block
            block = bytearray()
        else:
            block.append(b)
            if len(block) == 254:
                out += bytes([255]) + block
                block = bytearray()
    out += bytes([len(block) + 1]) + block
    return bytes(out)


def frame(ftype, seq, payload):
    rec = bytes([1, ftype]) + struct.pack('>HB', seq & 0xFFFF, len(payload)) + payload
    rec += struct.pack('>H', binascii.crc_hqx(rec, 0xFFFF))
    return cobs(rec) + b'\x00'


def sensor(seq, uptime_ms):
    return frame(0x02, seq, struct.pack('>IhH', uptime_ms & 0xFFFFFFFF, 2345, 3300))


def corrupt(wire):
    """Flip the record type byte (third byte on the wire, as tl_gw -F does): the frame fails its CRC."""
    b = bytearray(wire)
    b[2] ^= 0x5A
    return bytes(b)


def restart(boot_cause=0x01):
    """What a board reset sends: a lone 0x00, hello (seq 0), boot (seq 1, reset cause flags). Next sensor seq is 2."""
    return b'\x00' + frame(0x01, 0, b'synth') + frame(0x04, 1, struct.pack('>IB', boot_cause, 0) + bytes(8))


# Battery frames (type 0x03, docs/tl-proto-v1.md): a synthetic replay of four fixed packs, the same table as
# src/tl_fakenode.c -B (k_bat). Entry 0 is the protocol example; 1 repeats it; 2 clears the alarm bits; 3 raises under_v.
BATTERY_PACKS = (
    (51200, -12500, 32, 2150, 0x0005),
    (51200, -12500, 32, 2150, 0x0005),
    (51456, 2000, 33, 2200, 0x0000),
    (50176, -10000, 31, 2100, 0x0004),
)


def battery_payload(mv, ma, soc, temp_cdeg, alarm_bits):
    return struct.pack('>IiBhH', mv, ma, soc, temp_cdeg, alarm_bits)


def battery(seq, k):
    """Battery frame k of the synthetic replay (k cycles through BATTERY_PACKS)."""
    return frame(0x03, seq, battery_payload(*BATTERY_PACKS[k % len(BATTERY_PACKS)]))


def battery_edges(count):
    """Alarm bits that rise over the first `count` battery frames, starting from all bits 0 (what tl_gw counts)."""
    prev, edges = 0, 0
    for k in range(count):
        bits = BATTERY_PACKS[k % len(BATTERY_PACKS)][4]
        edges += bin(bits & ~prev).count('1')
        prev = bits
    return edges


def golden_check():
    # G1 from docs/tl-proto-v1.md
    assert frame(0x02, 0x1234, b'ab') == bytes.fromhex('0A0102123402616 27EB100'.replace(' ', ''))
    # example battery payload from docs/tl-proto-v1.md
    assert battery_payload(*BATTERY_PACKS[0]) == bytes.fromhex('0000C800FFFFCF2C2008660005')
    assert battery_edges(1) == 2 and battery_edges(4) == 3 and battery_edges(8) == 5


golden_check()


if __name__ == '__main__':
    # python scripts/tl_synth.py battery <out file> <sensor frames> <battery every n>: a sensor stream (seq from 0) with a
    # battery frame after every n-th sensor frame; prints the counts tl_gw must report for it.
    import sys

    if len(sys.argv) != 5 or sys.argv[1] != 'battery':
        sys.exit('usage: tl_synth.py battery <out file> <sensor frames> <battery every n>')
    n_sensor, every = int(sys.argv[3]), int(sys.argv[4])
    if n_sensor < 1 or every < 1:
        sys.exit('tl_synth.py: counts must be >= 1')
    # a lone 0x00 first: the gateway's start-up sync drops everything up to the first delimiter (as in restart())
    out, seq, n_bat = bytearray(b'\x00'), 0, 0
    for i in range(n_sensor):
        out += sensor(seq, i * 10)
        seq += 1
        if (i + 1) % every == 0:
            out += battery(seq, n_bat)
            seq += 1
            n_bat += 1
    with open(sys.argv[2], 'wb') as f:
        f.write(out)
    print('TL_SYNTH battery frames_ok=%d sync_discarded=1 bat_frames=%d bat_alarm_edges=%d'
          % (seq, n_bat, battery_edges(n_bat)))
