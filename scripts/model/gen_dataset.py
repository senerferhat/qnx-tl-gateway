# Dataset generator for the tiny link-failure model (lib/tl_model.h). Synthetic only: a stand-in node sends tl-proto v1
# sensor frames (scripts/tl_synth.py) with a fixed number of frames per sample ("tick", one tl_policy sample; the constant in this file), and faults are injected per frame or per tick. Every scenario is generated from its own seed, so the files are
# reproducible. Battery values play no part; nothing here is a measurement.
#
# Output (binary "tick file", read by tools/tl_model_dump.c and by src/tl_fakenode.c):
#   b'TLTK1\n', then records:  b'S' id:u16 family:u8 split:u8   scenario start (split 0 = train, 1 = test)
#                              b'T' len:u32 bytes[len]          the bytes the gateway receives in one tick (0 = silent tick)
#                              b'E'                             end of file
# Big-endian integers.
#
# Families (what happens; the model must tell 2 apart from 1, 5 and 6 BEFORE the failure). A failure is a SILENCE (a sample
# with no frame, then the input-stall alarm); CRITICAL health is not a failure label (it is the rule's own output).
#   0 healthy         clean, rare single CRC errors
#   1 burst_benign    1-3 short CRC/drop bursts, no failure after
#   2 degrade_stall   1-2 episodes: mild CRC errors and drops ramp up for 6-20 ticks while the node's frame rate thins
#                     (it sends fewer frames per tick, its main loop slowing down), then the node goes silent (stall)
#                     6-16 ticks, then resumes or restarts (hello + boot). The errors stay mild enough that health is
#                     normally still OK or DEGRADED when the silence starts.
#   3 sudden_stall    silent with no warning sign (a failure nobody can predict from the counters)
#   4 restart_only    a board restart (hello + boot), no stall
#   5 slow_recover    errors ramp up like 2, the rate may thin too, but it recovers without a stall
#   6 drops_benign    whole frames dropped for a while (seq gaps) or a thinned rate, no stall
# Every tick sends 52 frames plus or minus 2 (jitter: a sample does not hold an exact number of frames).
#
# ASSUMPTION (synthetic, unverified on the board): a node about to hang first thins its frame rate. If real failures
# give no such sign, the model has nothing to learn from but the error counters (docs/model-eval.md says this).
#
# Usage: python scripts/model/gen_dataset.py <out> <split 0|1> <first seed> <count per family>
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import tl_synth  # noqa: E402

PER_TICK = 52
FAMILIES = ['healthy', 'burst_benign', 'degrade_stall', 'sudden_stall', 'restart_only', 'slow_recover', 'drops_benign']


class Node:
    def __init__(self):
        self.seq = 1
        self.uptime = 0

    def tick(self, rng, crc=0.0, drop=0.0, silent=False, restart=False, thin=0.0):
        """Bytes for one 500 ms sample. thin: fraction of the nominal frames the node does not send (rate thinning)."""
        out = bytearray()
        if restart:
            out += tl_synth.restart()
            self.seq = 2
            self.uptime = 0
        if silent:
            self.uptime += 500
            return bytes(out)
        count = PER_TICK + rng.randint(-2, 2)
        count = max(1, int(round(count * (1.0 - thin))))
        for _ in range(count):
            w = tl_synth.sensor(self.seq, self.uptime)
            self.seq = (self.seq + 1) & 0xFFFF
            self.uptime += 10
            if rng.random() < drop:
                continue  # lost whole: the next frame shows the gap
            if rng.random() < crc:
                w = tl_synth.corrupt(w)
            out += w
        return bytes(out)


def ramp(i, n, lo, hi):
    return lo + (hi - lo) * min(1.0, i / max(1, n - 1))


def scenario(family, rng):
    node = Node()
    ticks = [b'\x00' + node.tick(rng)]  # lone 0x00 first: the start-up sync drops only that byte

    def clean(n, crc=0.0):
        for _ in range(n):
            ticks.append(node.tick(rng, crc=crc))

    if family == 0:
        clean(rng.randint(120, 200), crc=rng.choice([0.0, 0.0001, 0.0003]))
    elif family == 1:
        clean(rng.randint(30, 60))
        for _ in range(rng.randint(1, 3)):
            crc = rng.uniform(0.01, 0.08)
            drop = rng.uniform(0.0, 0.02)
            for _ in range(rng.randint(2, 8)):
                ticks.append(node.tick(rng, crc=crc, drop=drop))
            clean(rng.randint(15, 40))
    elif family in (2, 5):
        clean(rng.randint(40, 80))
        for ep in range(rng.randint(1, 2)):
            n = rng.randint(6, 20)
            cmax = rng.uniform(0.004, 0.025)
            dmax = rng.uniform(0.0, 0.015)
            tmax = rng.uniform(0.10, 0.45) if (family == 2 or rng.random() < 0.5) else 0.0
            for i in range(n):
                ticks.append(node.tick(rng, crc=ramp(i, n, 0.0, cmax), drop=ramp(i, n, 0.0, dmax),
                                       thin=ramp(i, n, 0.0, tmax)))
            if family == 2:
                for _ in range(rng.randint(6, 16)):
                    ticks.append(node.tick(rng, silent=True))
                if rng.random() < 0.5:
                    ticks.append(node.tick(rng, restart=True))
            else:
                for _ in range(rng.randint(3, 10)):
                    ticks.append(node.tick(rng, crc=cmax, drop=dmax, thin=tmax))
                for i in range(n):
                    ticks.append(node.tick(rng, crc=ramp(i, n, cmax, 0.0), drop=ramp(i, n, dmax, 0.0),
                                           thin=ramp(i, n, tmax, 0.0)))
            clean(rng.randint(30, 50))
    elif family == 3:
        clean(rng.randint(40, 80))
        for _ in range(rng.randint(6, 16)):
            ticks.append(node.tick(rng, silent=True))
        clean(rng.randint(30, 60))
    elif family == 4:
        clean(rng.randint(40, 80))
        ticks.append(node.tick(rng, restart=True))
        clean(rng.randint(40, 80))
    elif family == 6:
        clean(rng.randint(30, 60))
        for _ in range(rng.randint(1, 2)):
            drop = rng.uniform(0.01, 0.05) if rng.random() < 0.6 else 0.0
            thin = rng.uniform(0.10, 0.40) if drop == 0.0 else 0.0
            for _ in range(rng.randint(5, 20)):
                ticks.append(node.tick(rng, drop=drop, thin=thin))
            clean(rng.randint(30, 60))
    return ticks


def main():
    out, split, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
    sid = 0
    with open(out, 'wb') as f:
        f.write(b'TLTK1\n')
        for fam in range(len(FAMILIES)):
            for k in range(count):
                rng = random.Random(first + fam * 100000 + k)
                f.write(b'S' + struct.pack('>HBB', sid, fam, split))
                for t in scenario(fam, rng):
                    f.write(b'T' + struct.pack('>I', len(t)) + t)
                sid += 1
        f.write(b'E')
    print(f'{out}: {sid} scenarios ({count} per family, split {split}, seeds from {first})')


if __name__ == '__main__':
    main()
