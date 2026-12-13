# Writes tests/data/degrade.bin: a synthetic tl-proto v1 stream for the VM health-score case (vm/post_start.supervisor).
# A lone 0x00 (so the start-up sync drops nothing but that byte), then 6000 sensor frames, seq 1..6000. Frames 2501..3500
# (by position) contain a noise burst: every 33rd one has its type byte flipped (CRC error), 30 frames in all. The rest is
# clean. Replayed by tl_rx -P, the gateway sees: frames_ok=5970 err_crc=30 seq_lost=30 sync_discarded=1.
# Usage: python scripts/make-degrade-capture.py [out]   (deterministic; prints the expected counts)
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tl_synth  # noqa: E402

out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'tests', 'data', 'degrade.bin')
data = bytearray(b'\x00')
bad = 0
for i in range(6000):
    w = tl_synth.sensor(i + 1, i * 10)
    if 2500 <= i < 3500 and (i - 2500) % 33 == 16:
        w = tl_synth.corrupt(w)
        bad += 1
    data += w
with open(out, 'wb') as f:
    f.write(data)
print(f'{out}: {len(data)} bytes, frames_ok={6000 - bad} err_crc={bad} seq_lost={bad} sync_discarded=1')
