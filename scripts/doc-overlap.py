#!/usr/bin/env python3
"""Look for QNX documentation text copied into this repository (public-release check).

Usage: python scripts/doc-overlap.py <doc-library-dir> [--history]
    <doc-library-dir>  the local Markdown copy of the QNX documentation (read only; never copied anywhere)
    --history          scan every distinct text blob of every commit instead of the working tree

Method: every run of WORDS consecutive words (case and white space normalised) from every library page is hashed; every text
file of the repository is cut into the same word windows and looked up. A hit is a window of WORDS words that appears in both,
i.e. a verbatim run, not a topic or an API name. Findings print "file: N windows match <library page>" (counts and paths, never
the text). Short, unavoidable quotes (a function signature, an error string, a name) are below the window size by design.
"""
import re
import subprocess
import sys
from pathlib import Path

WORDS = 14  # verbatim words in a row; a signature or a one-line error message is shorter
TEXT_EXT = {".md", ".txt", ".c", ".h", ".ps1", ".py", ".sh", ".xml", ".conf", ".json", ".custom", ".patch"}
WORD = re.compile(r"[A-Za-z0-9_]+")


def windows(text):
    w = [x.lower() for x in WORD.findall(text)]
    for i in range(0, max(0, len(w) - WORDS + 1)):
        yield hash(tuple(w[i:i + WORDS]))


def build_index(lib):
    idx = {}
    n = 0
    for page in Path(lib).rglob("*.md"):
        try:
            text = page.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        n += 1
        for h in windows(text):
            idx.setdefault(h, page.relative_to(lib).as_posix())
    return idx, n


def check(name, text, idx, out):
    hits = {}
    for h in windows(text):
        page = idx.get(h)
        if page:
            hits[page] = hits.get(page, 0) + 1
    for page, c in sorted(hits.items(), key=lambda kv: -kv[1]):
        out.append((name, c, page))


def is_text(name):
    p = Path(name)
    return p.suffix.lower() in TEXT_EXT or p.name.startswith("post_start")


def main(argv):
    if not argv or argv[0].startswith("--"):
        print(__doc__)
        return 2
    lib = argv[0]
    hist = "--history" in argv
    idx, pages = build_index(lib)
    print(f"doc-overlap: {pages} library page(s), {len(idx)} distinct {WORDS}-word window(s) indexed")
    out = []
    scanned = 0
    if hist:
        seen = set()
        for entry in subprocess.run(["git", "rev-list", "--objects", "--all"], capture_output=True, text=True, check=True).stdout.splitlines():
            sha, _, name = entry.partition(" ")
            if sha in seen or not name or not is_text(name):
                continue
            seen.add(sha)
            blob = subprocess.run(["git", "cat-file", "blob", sha], capture_output=True)
            if blob.returncode == 0:
                scanned += 1
                check(f"{name}@{sha[:8]}", blob.stdout.decode("utf-8", errors="ignore"), idx, out)
    else:
        for f in sorted(Path(".").rglob("*")):
            if f.is_file() and ".git" not in f.parts and "build" not in f.parts and is_text(f.name):
                scanned += 1
                check(f.as_posix(), f.read_text(encoding="utf-8", errors="ignore"), idx, out)
    for name, c, page in out:
        print(f"  {name}: {c} window(s) match {page}")
    print(f"doc-overlap: {scanned} text file(s)/blob(s) scanned, {len(out)} file/page pair(s) with a verbatim run of {WORDS}+ words")
    return 0 if not out else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
