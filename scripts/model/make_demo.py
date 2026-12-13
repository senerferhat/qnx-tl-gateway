# Writes tests/data/model-demo-ticks.bin (tick-file format; .bin so scripts/qnx-vm.ps1 puts it into the image): ONE degrade_stall scenario for the VM model case (vm/post_start.supervisor, MODEL).
# It is picked, not random: the first held-out test seed of family 2 (degrade_stall) whose host replay through the C code
# (tools/tl_model_dump.c, committed weights) shows (a) no model warning during its clean start and (b) a warning before the
# failure starts. The VM case therefore checks that the QNX build of tl_policy reproduces that host result on a real
# gateway stream (integration), NOT how often the model is right: that is docs/model-eval.md, on all held-out scenarios.
# Usage: python scripts/model/make_demo.py   (needs WSL gcc; prints the chosen seed and the host replay's verdict)
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_dataset  # noqa: E402
import train  # noqa: E402

OUT = os.path.join(train.ROOT, 'tests', 'data', 'model-demo-ticks.bin')
TMP = os.path.join(train.OUT, 'demo-try.ticks')


def write(path, ticks):
    with open(path, 'wb') as f:
        f.write(b'TLTK1\n')
        f.write(b'S' + struct.pack('>HBB', 0, 2, 1))
        for t in ticks:
            f.write(b'T' + struct.pack('>I', len(t)) + t)
        f.write(b'E')


def main():
    os.makedirs(train.OUT, exist_ok=True)
    th = train.read_threshold()
    for k in range(train.TEST_N):
        seed = train.TEST_SEED + 2 * 100000 + k  # the same seeds gen_dataset uses for family 2 in the test set
        ticks = gen_dataset.scenario(2, random.Random(seed))
        write(TMP, ticks)
        csv_path = os.path.join(train.OUT, 'demo-try.csv')
        train.dump(TMP, csv_path)
        s = train.label(train.load(csv_path))[0]
        onsets = [t for t in range(len(s['onset'])) if s['onset'][t]]
        if not onsets:
            continue
        o = onsets[0]
        warn = (s['p'] >= th) & s['elig']
        first_warn = [t for t in range(len(warn)) if warn[t]]
        if not first_warn or first_warn[0] >= o or first_warn[0] < o - train.HORIZON:
            continue  # no warning before the onset, or one more than the horizon early (the live grader would call it false)
        write(OUT, ticks)
        print(f'{OUT}: seed {seed}, {len(ticks)} ticks, first failure at sample {o}, host replay first warning at sample '
              f'{first_warn[0]} (frames {s["frames"][first_warn[0]]} -> {s["frames"][o]} at the onset)')
        return
    raise SystemExit('no suitable scenario among the test seeds')


if __name__ == '__main__':
    main()
