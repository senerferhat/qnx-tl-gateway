# Train and evaluate the tiny link-failure model (lib/tl_model.h). Host only; needs numpy and WSL gcc.
#
#   python scripts/model/train.py            train, write lib/tl_model_weights.h, evaluate, write docs/model-eval.md
#   python scripts/model/train.py --eval     evaluate the committed weights only (no training, header unchanged)
#
# Steps: (1) scripts/model/gen_dataset.py writes a training set and a held-out test set (different seeds) into
# build/model/; (2) tools/tl_model_dump.c, built in WSL with the lib/ sources, replays both through the C decoder, monitor,
# health score and model and prints one row per 500 ms sample; (3) labels: a sample is positive if a failure (a SILENCE: a
# sample with no frame, the first sample of every stall, or the input-stall flag) starts within the next TL_MODEL_HORIZON
# samples. CRITICAL health is not a failure label: it is the rule's own output, and predicting it would restate the
# error counters the rule already scores; only samples where tl_model_eligible() holds (full window, health OK or DEGRADED, frames in the newest sample,
# no stall) are used, so the model never gets credit for restating a failure that is already on; (4) logistic regression (standardised features, balanced class weights, L2), threshold chosen on the
# training set only; (5) the header is written, the dump is rebuilt and the TEST set is graded with the C probabilities.
# Reported as counts (TP/FP/FN/TN per sample, failures warned before onset, lead in frames), next to the rule
# "health is DEGRADED now". No timing figures.
import csv
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
OUT = os.path.join(ROOT, 'build', 'model')
HEADER = os.path.join(ROOT, 'lib', 'tl_model_weights.h')
REPORT = os.path.join(ROOT, 'docs', 'model-eval.md')
def _horizon():
    with open(os.path.join(ROOT, 'lib', 'tl_model.h')) as f:
        for line in f:
            if line.startswith('#define TL_MODEL_HORIZON'):
                return int(line.split()[2].rstrip('u'))
    raise SystemExit('TL_MODEL_HORIZON not found in lib/tl_model.h')


HORIZON = _horizon()  # one value for the labels here and the live grader (lib/tl_track.c)
NFEAT = 9
FAMILIES = ['healthy', 'burst_benign', 'degrade_stall', 'sudden_stall', 'restart_only', 'slow_recover', 'drops_benign']
TRAIN_SEED, TRAIN_N = 1000, 40
TEST_SEED, TEST_N = 900000, 20
FEATURE_NAMES = ['bad %', 'bad newest 2 (log2)', 'bad trend (log2)', 'empty samples', 'empty newest 2',
                 'rate drop newest 2', 'restarts', 'overrun', 'lost whole %']


def wsl_path(p):
    return subprocess.check_output(['wsl', '-e', 'wslpath', '-a', p.replace('\\', '/')], text=True).strip()


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stdout + r.stderr)
        raise SystemExit(f'failed: {cmd}')
    return r.stdout


def dump(ticks, csv_path):
    root = wsl_path(ROOT)
    run(['wsl', '-e', 'bash', '-lc',
         f"cd '{root}' && gcc -std=c11 -Wall -Wextra -Werror -O2 -Ilib -o /tmp/tl_model_dump tools/tl_model_dump.c lib/*.c "
         f"&& /tmp/tl_model_dump '{wsl_path(ticks)}' > '{wsl_path(csv_path)}'"])


def load(csv_path):
    with open(csv_path, newline='') as f:
        rows = list(csv.DictReader(f))
    scen = {}
    for r in rows:
        scen.setdefault(int(r['scen']), []).append(r)
    return scen


def label(scen):
    """Per scenario: arrays of features, eligibility, label, failure-onset flags, frames, p (from C)."""
    out = []
    for sid, rows in scen.items():
        fail = np.array([int(r['stall']) == 1 or int(r['empty']) == 1 for r in rows])
        elig = np.array([int(r['eligible']) == 1 for r in rows])
        n = len(rows)
        y = np.zeros(n, dtype=bool)
        for t in range(n):
            y[t] = fail[t + 1:t + 1 + HORIZON].any()
        onset = np.zeros(n, dtype=bool)
        for t in range(n):
            onset[t] = fail[t] and (t == 0 or not fail[t - 1])
        x = np.array([[float(r[f'f{i}']) for i in range(NFEAT)] for r in rows])
        out.append(dict(id=sid, family=int(rows[0]['family']), x=x, elig=elig, y=y, fail=fail, onset=onset,
                        frames=np.array([int(r['frames_ok']) for r in rows]),
                        level=np.array([int(r['level']) for r in rows]),
                        p=np.array([float(r['p']) for r in rows])))
    return out


def train(scen, drop=()):
    X = np.concatenate([s['x'][s['elig']] for s in scen])
    X = X.copy()
    for i in drop:
        X[:, i] = 0.0  # ablation: the feature carries no information
    y = np.concatenate([s['y'][s['elig']] for s in scen]).astype(float)
    mean = X.mean(axis=0)
    scale = X.std(axis=0)
    scale[scale < 1e-6] = 1.0
    Z = (X - mean) / scale
    pos = y.sum()
    neg = len(y) - pos
    wt = np.where(y > 0, len(y) / (2 * pos), len(y) / (2 * neg))
    w = np.zeros(NFEAT)
    b = 0.0
    lam = 1e-3
    for _ in range(6000):
        z = np.clip(Z @ w + b, -30, 30)
        p = 1 / (1 + np.exp(-z))
        g = (p - y) * wt
        w -= 0.1 * (Z.T @ g / len(y) + lam * w)
        b -= 0.1 * g.mean()
    p = 1 / (1 + np.exp(-np.clip(Z @ w + b, -30, 30)))
    best = (0.5, -1.0)
    for th in np.arange(0.05, 0.96, 0.01):
        pr = p >= th
        tp = (pr & (y > 0)).sum()
        fp = (pr & (y == 0)).sum()
        fn = (~pr & (y > 0)).sum()
        f1 = 2 * tp / max(1, 2 * tp + fp + fn)
        if f1 > best[1]:
            best = (float(th), float(f1))
    return mean, scale, w, b, best[0], int(pos), int(neg)


def write_header(mean, scale, w, b, th):
    def arr(a):
        return ', '.join(f'{v:.6f}f' for v in a)
    with open(HEADER, 'w', newline='\n') as f:
        f.write('/* Generated by scripts/model/train.py from synthetic data (scripts/model/gen_dataset.py, training seeds '
                f'{TRAIN_SEED}+, {TRAIN_N} per family). Do not edit by hand.\n'
                ' * Logistic regression over lib/tl_model.h features: p = 1 / (1 + e^-(BIAS + sum(w[i] * (f[i] - mean[i]) '
                '/ scale[i]))). */\n')
        f.write('#ifndef TL_MODEL_WEIGHTS_H\n#define TL_MODEL_WEIGHTS_H\n\n')
        f.write(f'#define TL_MODEL_BIAS ({b:.6f}f)\n#define TL_MODEL_THRESHOLD ({th:.2f}f)\n')
        f.write(f'static const float k_tl_model_mean[9] = {{{arr(mean)}}};\n')
        f.write(f'static const float k_tl_model_scale[9] = {{{arr(scale)}}};\n')
        f.write(f'static const float k_tl_model_w[9] = {{{arr(w)}}};\n\n#endif\n')


def read_threshold():
    with open(HEADER) as f:
        for line in f:
            if 'TL_MODEL_THRESHOLD' in line and '(' in line:
                return float(line.split('(')[1].split('f')[0])
    raise SystemExit('no threshold in header')


def grade(scen, th):
    """Counts for the model (C probability >= th) and for the rule (level DEGRADED now), on eligible samples."""
    res = {}
    for name in ('model', 'rule'):
        c = dict(tp=0, fp=0, fn=0, tn=0, onsets=0, warned=0, lead=[], benign_scen=0, benign_alarmed=0,
                 onsets_from_ok=0, onsets_from_degraded=0, onsets_from_critical=0, warned_fam2=0, onsets_fam2=0,
                 fam={f: [0, 0, 0, 0] for f in range(len(FAMILIES))})
        for s in scen:
            pred = (s['p'] >= th) if name == 'model' else (s['level'] == 2)
            pred = pred & s['elig']
            e = s['elig']
            y = s['y']
            tp = int((pred & y & e).sum())
            fp = int((pred & ~y & e).sum())
            fn = int((~pred & y & e).sum())
            tn = int((~pred & ~y & e).sum())
            c['tp'] += tp
            c['fp'] += fp
            c['fn'] += fn
            c['tn'] += tn
            fc = c['fam'][s['family']]
            fc[0] += tp
            fc[1] += fp
            fc[2] += fn
            fc[3] += tn
            for t in np.nonzero(s['onset'])[0]:
                c['onsets'] += 1
                before = s['level'][t - 1] if t > 0 else 0
                if before == 3:
                    c['onsets_from_critical'] += 1
                elif before == 2:
                    c['onsets_from_degraded'] += 1
                else:
                    c['onsets_from_ok'] += 1
                if s['family'] == 2:
                    c['onsets_fam2'] += 1
                lo = max(0, t - HORIZON)
                hits = [k for k in range(lo, t) if pred[k]]
                if hits:
                    c['warned'] += 1
                    if s['family'] == 2:
                        c['warned_fam2'] += 1
                    c['lead'].append(int(s['frames'][t] - s['frames'][hits[0]]))
            if not s['fail'].any():
                c['benign_scen'] += 1
                if pred.any():
                    c['benign_alarmed'] += 1
        res[name] = c
    return res


def ablation(tr, te, drop):
    """Python-only ablation: train without the features in drop, grade the test set with the Python probabilities."""
    mean, scale, w, b, th, _, _ = train(tr, drop)
    for s_ in te:
        x = s_['x'].copy()
        for i in drop:
            x[:, i] = 0.0
        z = np.clip(((x - mean) / scale) @ w + b, -30, 30)
        s_['p'] = 1 / (1 + np.exp(-z))
    return grade(te, th)['model']


def table(res):
    lines = ['| | model | rule (DEGRADED now) |', '|---|---|---|']
    m, r = res['model'], res['rule']
    for k, label_ in (('tp', 'TP (warned, failure followed)'), ('fp', 'FP (warned, no failure followed)'),
                      ('fn', 'FN (silent, failure followed)'), ('tn', 'TN (silent, no failure)')):
        lines.append(f'| {label_} | {m[k]} | {r[k]} |')
    lines.append(f'| stall onsets warned before they started (of {m["onsets"]}) | {m["warned"]} | {r["warned"]} |')
    lines.append(f'| of these, degrade-then-stall onsets warned (of {m["onsets_fam2"]}) | {m["warned_fam2"]} | '
                 f'{r["warned_fam2"]} |')
    lines.append(f'| health just before the stall onsets: OK / DEGRADED / CRITICAL | {m["onsets_from_ok"]} / '
                 f'{m["onsets_from_degraded"]} / {m["onsets_from_critical"]} | (same) |')
    for name, c in (('model', m), ('rule', r)):
        c['lead_txt'] = (f'min {min(c["lead"])}, median {int(np.median(c["lead"]))}, max {max(c["lead"])}'
                         if c['lead'] else 'none')
    lines.append(f'| lead before onset, frames (first warning in the horizon) | {m["lead_txt"]} | {r["lead_txt"]} |')
    lines.append(f'| scenarios with no failure that got any warning (of {m["benign_scen"]}) | {m["benign_alarmed"]} | '
                 f'{r["benign_alarmed"]} |')
    return '\n'.join(lines)


def fam_table(res):
    lines = ['| family | model TP/FP/FN/TN | rule TP/FP/FN/TN |', '|---|---|---|']
    for f, name in enumerate(FAMILIES):
        m = res['model']['fam'][f]
        r = res['rule']['fam'][f]
        lines.append(f'| {f} {name} | {"/".join(map(str, m))} | {"/".join(map(str, r))} |')
    return '\n'.join(lines)


def main():
    eval_only = '--eval' in sys.argv
    os.makedirs(OUT, exist_ok=True)
    gen = os.path.join(HERE, 'gen_dataset.py')
    tr_ticks = os.path.join(OUT, 'train.ticks')
    te_ticks = os.path.join(OUT, 'test.ticks')
    run([sys.executable, gen, tr_ticks, '0', str(TRAIN_SEED), str(TRAIN_N)])
    run([sys.executable, gen, te_ticks, '1', str(TEST_SEED), str(TEST_N)])
    tr_csv = os.path.join(OUT, 'train.csv')
    te_csv = os.path.join(OUT, 'test.csv')
    if not eval_only:
        dump(tr_ticks, tr_csv)
        mean, scale, w, b, th, pos, neg = train(label(load(tr_csv)))
        write_header(mean, scale, w, b, th)
        print(f'trained on {pos} positive / {neg} negative eligible samples; threshold {th:.2f}')
    th = read_threshold()
    dump(tr_ticks, tr_csv)
    dump(te_ticks, te_csv)
    train_res = grade(label(load(tr_csv)), th)
    test_res = grade(label(load(te_csv)), th)
    abl = ablation(label(load(tr_csv)), label(load(te_csv)), (5,))
    abl_txt = (f"Trained and graded in Python with feature 5 (rate drop) removed, same data and procedure: stalls warned "
               f"{abl['warned']} of {abl['onsets']} (degrade-then-stall {abl['warned_fam2']} of {abl['onsets_fam2']}), "
               f"false-warning samples {abl['fp']}, no-failure scenarios with any warning {abl['benign_alarmed']} of "
               f"{abl['benign_scen']}.")
    m, r = test_res['model'], test_res['rule']
    def cmp(a, b, more, fewer):
        return 'the same' if a == b else (more if a > b else fewer)

    med = {k: (int(np.median(c['lead'])) if c['lead'] else 0) for k, c in test_res.items()}
    verdict = (
        f"stalls warned before onset {m['warned']} vs {r['warned']} ({cmp(m['warned'], r['warned'], 'more', 'fewer')}); "
        f"false-warning samples {m['fp']} vs {r['fp']} ({cmp(m['fp'], r['fp'], 'more', 'fewer')}); "
        f"no-failure scenarios with any warning {m['benign_alarmed']} vs {r['benign_alarmed']} "
        f"({cmp(m['benign_alarmed'], r['benign_alarmed'], 'more', 'fewer')}); "
        f"median lead {med['model']} vs {med['rule']} frames ({cmp(med['model'], med['rule'], 'earlier', 'later')}). ")
    if m['warned'] <= r['warned']:
        verdict += ('Plainly: the model warns before no more stalls than the rule. '
                    'Where it differs is when and how often it warns, as listed; treat it as a cross-check on the rule, '
                    'not as a better detector.')
    else:
        verdict += ('The model warns before more stalls than the rule; the other counts above still apply, and the '
                    'lead may rest on the synthetic rate-thinning assumption (see Data).')
    with open(HEADER) as f:
        header_txt = f.read()
    w_line = [l for l in header_txt.splitlines() if 'k_tl_model_w' in l][0]
    weights = [float(v.strip().rstrip('f')) for v in w_line.split('{')[1].split('}')[0].split(',')]
    wt = '\n'.join(f'| {i} | {FEATURE_NAMES[i]} | {weights[i]:+.3f} |' for i in range(NFEAT))
    report = f"""# Link-failure model: evaluation (counts only)

Generated by `scripts/model/train.py` (do not edit by hand). Model: logistic regression with {NFEAT} weights and a bias
(`lib/tl_model.h`, weights in `lib/tl_model_weights.h`), plain C inside `tl_policy`, no runtime.

**What it predicts.** Whether the node goes SILENT within the next {HORIZON} samples (one sample is one read of the
`/dev/tl` line by tl_policy; the synthetic node sends a fixed number of frames per sample). A failure is
a silent sample (no frame in a whole sample: the start of every stall) or the input-stall flag (no byte for more than
2 s). CRITICAL health is NOT a failure label: it is the rule's own output from the error counters, and an earlier version
of this model was found to predict mostly that crossing, which restates the counters (review of 2026-12-08). The model is
only asked while health is OK or DEGRADED, the window is full, frames arrived in the newest sample and no stall is on, so
it cannot score by restating a failure that is already on.

**Data.** Synthetic only (`scripts/model/gen_dataset.py`): a stand-in node at the board's frame rate with injected faults
(CRC noise, frames lost whole, a thinning frame rate, silences, board restarts) in seven scenario families, 52 frames per
sample plus or minus 2. Every positive example is an injected fault; the families that end in a stall after a ramp of
errors and a thinning rate were written that way by us, so the learnable warning signs are the ones the generator puts
in. In particular the generator ASSUMES that a node about to hang first sends fewer frames; the health score does not use
the frame rate, so any lead the model has over the rule may come from that assumption alone. The real board has shown no
such degradation, so nothing here says the model would warn on a real fault. Training: seeds {TRAIN_SEED}+ ({TRAIN_N} per family); test: seeds {TEST_SEED}+ ({TEST_N} per
family), never used for training or for the threshold ({th:.2f}, chosen on the training set).

**Graded by the C code.** Every probability below comes from `tools/tl_model_dump.c`, which replays the bytes through the
same `lib/` decoder, monitor, health score and model that run on QNX.

## Held-out test set ({sum(1 for _ in range(len(FAMILIES))) * TEST_N} scenarios)

Per eligible sample: positive = a failure starts within the next {HORIZON} samples. The rule is "health is DEGRADED now".

{table(test_res)}

Model vs rule on the test set: {verdict}

Per family (test):

{fam_table(test_res)}

**Ablation (how much rests on the rate-thinning assumption).** {abl_txt} Compare with the model row above: the
difference is what the synthetic frame-rate precursor buys. A lead of 0 frames means the warning came on the last sample
before the silence (no frame arrived in between).

`sudden_stall` (family 3) has no warning sign in the counters by construction: neither the model nor the rule can warn
before it, and its failures count as FN for both. Lead is counted from the first warning within the {HORIZON} samples
before the onset (the live grader `lib/tl_track.c` counts it the same way).

## Training set (for comparison; the threshold was chosen here)

{table(train_res)}

## Weights (standardised features)

| i | feature | weight |
|---|---|---|
{wt}
"""
    with open(REPORT, 'w', newline='\n') as f:
        f.write(report)
    print(table(test_res))
    print('Model vs rule:', verdict)
    print('Ablation:', abl_txt)
    print(f'wrote {REPORT}')


if __name__ == '__main__':
    main()
