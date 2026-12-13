#!/bin/bash
# Gate helper (WSL): a synthetic board on QEMU COM2 for the gate's pipe case (gate.ps1, vm/post_start.pipe).
# Creates unique FIFOs /tmp/tlgw-c2-<pid>.in and .out, prints 'PIPE_FIFO=/tmp/tlgw-c2-<pid>' (the base for
# '-chardev pipe,id=c2,path=<base>'), then runs scripts/com2-pipe-feed.py synth on them: tl-proto v1 sensor frames with a
# continuous sequence at RATE bytes/s for at most SECS seconds after QEMU opens the pipe, no reset.
# Usage: gate-com2-pipe.sh [RATE B/s, default 1770] [SECS, default 420] [PAUSE s, default 0]
# PAUSE > 0 (input stall case, vm/post_start.stall): a 'P' written by the guest to COM2 makes the feeder send nothing for
# PAUSE seconds and then go on (com2-pipe-feed.py pause_s); the echo file then holds the guest's request bytes.
# .out (guest -> "board") is drained by the feeder's own reader thread into <base>.echo, so QEMU's pipe chardev never blocks
# on it; the byte count is printed at the end as 'PIPE_ECHO bytes=<n>' (tl_gw only reads, so it should be 0).
# Bounded: the feeder runs under 'timeout' (SECS + 300 s, covering the wait for QEMU to open the FIFOs during the image
# build), and it stops earlier on a broken pipe when QEMU exits. On exit, TERM, INT or HUP the trap stops the feeder and
# removes the FIFOs and the echo file. gate.ps1 also sends TERM to this pid (from the FIFO name) after the VM run.
set -u
RATE=${1:-1770}
SECS=${2:-420}
PAUSE=${3:-0}
HERE=$(cd "$(dirname "$0")" && pwd)
BASE=/tmp/tlgw-c2-$$
FEED=""

cleanup() {
    if [ -n "$FEED" ]; then
        kill -TERM "$FEED" 2>/dev/null
        wait "$FEED" 2>/dev/null
    fi
    if [ -e "$BASE.echo" ]; then
        echo "PIPE_ECHO bytes=$(stat -c %s "$BASE.echo")"
    else
        echo "PIPE_ECHO bytes=0 (guest never opened the pipe)"
    fi
    rm -f "$BASE.in" "$BASE.out" "$BASE.echo"
}
trap cleanup EXIT
trap 'exit 143' TERM INT HUP

rm -f "$BASE.in" "$BASE.out" "$BASE.echo"
mkfifo "$BASE.in" "$BASE.out" || { echo "PIPE_FIFO_FAILED"; exit 2; }
echo "PIPE_FIFO=$BASE"

# timeout forwards TERM to python; -k 5 kills it if it does not end.
# reset_at -1 = no reset; PAUSE 0 = no pause on request.
timeout -k 5 $((SECS + 300)) python3 -u "$HERE/com2-pipe-feed.py" synth "$BASE" "$RATE" "$SECS" "$BASE.echo" -1 "$PAUSE" &
FEED=$!
wait "$FEED"
RC=$?
FEED=""
echo "PIPE_FEED_RC=$RC"
exit 0
