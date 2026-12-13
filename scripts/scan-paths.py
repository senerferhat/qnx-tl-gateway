#!/usr/bin/env python3
"""Find (and with --fix replace) machine-specific paths in text files, for the public-release check.

Usage (host Python 3, no dependencies):
    python scripts/scan-paths.py [--fix] [--history] [paths...]
Default paths: docs/runs and src (the run logs and the source headers; the documented defaults elsewhere are the documented defaults of scripts/tl-env.ps1 and the build recipes). --history scans every blob of every commit instead (read only, never rewrites history).

The placeholders: <SDP>, <VM_DIR>, <VM_DIR_COPILOT>, <COPILOT_STAGE>, <repo>, <workspace>, <secret_scan.py>, <python>, <git-bash>,
<cache>, <qnx-doc-library>, <user-home>, <wsl-home>. The gate itself prints the subset that scripts/tl-env.ps1 Protect-Path
knows (<SDP>, <VM_DIR>, <VM_DIR_COPILOT>, <repo>, <python>, <git-bash>, <secret_scan.py>); run this tool with --fix on a log
before it is committed. A file that is not valid UTF-8 is skipped, never rewritten. Matches print as file:line.

The rules name no machine's own folders beyond the documented example defaults of scripts/tl-env.ps1: <repo> is the checkout
this script runs from and <workspace> the top-level folder that holds it (both worked out at run time); a virtual
environment's Python and the external scanner are matched by their last path parts. Any other absolute path is still
reported (and left as it is), so the exit code is 1 until a person has dealt with it.
"""
import re
import subprocess
import sys
from pathlib import Path

# One path segment, and "any directories" in either slash style.
SEG = r"[^\\/\s\"'`<>|:*?]+"
WIN_DIRS = r"[A-Za-z]:[\\/](?:" + SEG + r"[\\/])*"
MNT_DIRS = r"/mnt/[a-z]/(?:[^/\s\"'`<>|]+/)*"


def checkout_rules():
    """Rules worked out from where this script lives: its checkout (and a sibling "<name>-ai" worktree) -> <repo>, and
    the top-level folder that holds the checkout -> <workspace>; each as a drive path and as its WSL mount."""
    parts = Path(__file__).resolve().parent.parent.parts
    drive, dirs = "", ()
    if len(parts) > 1 and re.fullmatch(r"[A-Za-z]:[\\/]", parts[0]):
        drive, dirs = parts[0][0], parts[1:]
    elif len(parts) > 3 and parts[1] == "mnt" and len(parts[2]) == 1:
        drive, dirs = parts[2], parts[3:]
    if not dirs:
        return []
    end = r"(?![\w.-])"
    win, mnt = drive + r":[\\/]", "/mnt/" + drive + "/"
    rules = [
        (win + r"[\\/]".join(re.escape(d) for d in dirs) + "(?:-ai)?" + end, "<repo>"),
        (mnt + "/".join(re.escape(d) for d in dirs) + "(?:-ai)?" + end, "<repo>"),
    ]
    if len(dirs) > 1 and dirs[0].lower() not in ("users", "home", "tools", "program files"):
        rules += [(win + re.escape(dirs[0]) + end, "<workspace>"), (mnt + re.escape(dirs[0]) + end, "<workspace>")]
    return rules


TOOLS = r"(?:[A-Za-z]:|/mnt/[a-z])[\\/]Tools[\\/]qnx[\\/]"
CHECKOUT = checkout_rules()
# order matters: the longest, most specific path first; every rule is matched without regard to letter case
RULES = [
    (TOOLS + r"sdp800", "<SDP>"),
    (TOOLS + r"vm[\\/]qnx-tl-copilot", "<VM_DIR_COPILOT>"),
    (TOOLS + r"vm[\\/]qnx-tl-gateway", "<VM_DIR>"),
    (TOOLS + r"copilot[\\/]stage", "<COPILOT_STAGE>"),
    (r"[A-Za-z]:[\\/]Library[\\/]qnx[\\/]md[\\/]sdp80", "<qnx-doc-library>"),
] + CHECKOUT[:2] + [
    # any virtual environment's Python, any copy of the external scanner
    (WIN_DIRS + r"Scripts[\\/]python\.exe", "<python>"),
    (WIN_DIRS + r"secret_scan\.py", "<secret_scan.py>"),
    (MNT_DIRS + r"secret_scan\.py", "<secret_scan.py>"),
    (r"[A-Za-z]:[\\/]Cache(?=[\\/]|\b)", "<cache>"),
    (r"[Cc]:[\\/]Program Files[\\/]Git[\\/]bin[\\/]bash\.exe", "<git-bash>"),
    (r"[Cc]:[\\/]Users[\\/][^\\/\s]+", "<user-home>"),
    (r"/home/[a-z][a-z0-9_-]*(?=/)", "<wsl-home>"),
] + CHECKOUT[2:]
# A hit is ANY absolute drive path (a drive letter, a colon, one slash of either style and a name; not the "//" of a URL),
# any WSL drive-mount path and any WSL home path, whether a rule can rewrite it or not: a path no rule knows stays a hit and the exit code stays 1.
DETECT = re.compile(r"(?:(?<![A-Za-z0-9])[A-Za-z]:[\\/](?![\\/])[\w.~-]|/mnt/[a-z]/|/home/[a-z]+/)")
TEXT_EXT = {".md", ".txt", ".c", ".h", ".ps1", ".py", ".sh", ".xml", ".conf", ".json", ".yml", ".yaml", ".custom", ".gitignore"}


def is_text(p: Path) -> bool:
    return p.suffix.lower() in TEXT_EXT or p.name.startswith("post_start") or p.name in ("LICENSE", ".gitignore")


def scrub(line: str) -> str:
    for pat, rep in RULES:
        line = re.sub(pat, lambda m, r=rep: r, line, flags=re.IGNORECASE)
    # the rest of the path after a placeholder: one separator style
    line = re.sub(r"(<[A-Za-z_.-]+>)([^\s\"'`<>)]*)", lambda m: m.group(1) + m.group(2).replace(chr(92), "/"), line)
    return line


def scan_tree(paths, fix):
    hits = 0
    files = 0
    for root in paths:
        root = Path(root)
        items = [root] if root.is_file() else sorted(q for q in root.rglob("*") if q.is_file())
        for f in items:
            if ".git" in f.parts or "build" in f.parts or not is_text(f):
                continue
            try:
                raw = f.read_bytes()
            except OSError:
                continue
            try:
                text = raw.decode("utf-8")
            except UnicodeDecodeError:
                print(f"{f.as_posix()}: not UTF-8, skipped")
                continue
            lines = text.split("\n")
            changed = False
            for i, ln in enumerate(lines):
                if DETECT.search(ln):
                    hits += 1
                    print(f"{f.as_posix()}:{i + 1}: {ln.strip()[:160]}")
                    new = scrub(ln)
                    if fix and new != ln:
                        lines[i] = new
                        changed = True
            if changed:
                f.write_bytes("\n".join(lines).encode("utf-8"))
                files += 1
    print(f"scan-paths: {hits} line(s) with a machine path, {files} file(s) rewritten")
    return hits


def scan_history():
    revs = subprocess.run(["git", "rev-list", "--all"], capture_output=True, text=True, check=True).stdout.split()
    seen = set()
    blobs = subprocess.run(["git", "rev-list", "--objects", "--all"], capture_output=True, text=True, check=True).stdout.splitlines()
    n = 0
    hit_blobs = 0
    for entry in blobs:
        parts = entry.split(" ", 1)
        sha = parts[0]
        name = parts[1] if len(parts) > 1 else ""
        if sha in seen or not is_text(Path(name)):
            continue
        seen.add(sha)
        data = subprocess.run(["git", "cat-file", "blob", sha], capture_output=True)
        if data.returncode != 0:
            continue
        n += 1
        if DETECT.search(data.stdout.decode("utf-8", errors="replace")):
            hit_blobs += 1
            print(f"  {name}@{sha[:8]}")
    print(f"scan-paths --history: {len(revs)} commit(s), {n} distinct text blob(s) scanned, {hit_blobs} with a machine path")


def main(argv):
    fix = "--fix" in argv
    hist = "--history" in argv
    paths = [a for a in argv if not a.startswith("--")] or ["docs/runs", "src"]
    if hist:
        scan_history()
        return 0
    hits = scan_tree(paths, fix)
    if fix:
        print("scan-paths: after --fix:")
        hits = scan_tree(paths, False)  # what no rule could rewrite: exit 1, never a silent pass
    return 0 if hits == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
