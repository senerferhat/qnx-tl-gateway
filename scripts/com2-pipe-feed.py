# Host-side stand-in for the board on QNX COM2 (VM experiments and demo rehearsals, not part of the gate). Writes a byte
# stream into a QEMU pipe chardev at the board's byte rate, non-blocking with a 4 KiB pipe: bytes the guest does not take
# are dropped, as a UART/USB bridge would drop them. Whatever the guest sends back to the "board" goes to echo_path (must
# stay empty: tl_rx only reads).
# Usage (WSL): mkfifo /tmp/c2.in /tmp/c2.out
#   python3 scripts/com2-pipe-feed.py <capture|synth> /tmp/c2 1770 <seconds> <echo_path> [reset_at_s] [pause_s]
# then: scripts/qnx-vm.ps1 -Smoke -PostStart <script> -ExtraQemu '-chardev pipe,id=c2,path=/tmp/c2 -serial chardev:c2'
# reset_at_s < 0 means no reset. pause_s > 0: when the guest writes a 'P' to COM2 (it arrives on <fifo>.out), the feeder
# sends nothing for pause_s seconds and then goes on where it stopped, at the same rate (no burst to catch up); prints
# 'pause at t=<s> for <pause_s> s' and 'resume at t=<s>'. Used by the gate's input stall case (vm/post_start.stall); the
# guest decides when, so the pause does not depend on how long the image build and boot take.
# <capture>: a recorded stream, repeated (its sequence numbers jump where it starts over).
# synth: tl-proto v1 sensor frames (docs/tl-proto-v1.md: type 0x02, 8-byte payload, 17 bytes on the wire) with a continuous
# sequence number, so a long run has no jump. With reset_at_s, at that second it sends what a board reset sends: a lone 0x00,
# a hello frame with seq 0, a boot frame with seq 1 (reset cause: pin), then sensor frames from seq 2 (synth only).
# Prints 't=<s> dropped=<bytes>' per second with drops, 'reset at t=<s>' and 'feed sent <n> dropped <n>' at the end.
# Linux only (F_SETPIPE_SZ).
import binascii
import fcntl
import os
import struct
import sys
import threading
import time

src, fifo, rate, secs, echo_path = sys.argv[1], sys.argv[2], int(sys.argv[3]), float(sys.argv[4]), sys.argv[5]
reset_at = float(sys.argv[6]) if len(sys.argv) > 6 else -1.0
pause_s = float(sys.argv[7]) if len(sys.argv) > 7 else 0.0
pause_req = threading.Event()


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


class Capture:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        self.off = 0

    def take(self, n):
        out = bytearray()
        while len(out) < n:
            part = self.data[self.off:self.off + n - len(out)]
            out += part
            self.off = (self.off + len(part)) % len(self.data)
        return bytes(out)


class Synth:
    def __init__(self):
        self.seq = 0
        self.buf = bytearray()
        self.t0 = time.monotonic()

    def reset(self):
        self.buf += b'\x00' + frame(0x01, 0, b'synth')
        # boot frame: reset cause flags 0x00000001 (pin), previous-boot fault 0, reason 0, uptime 0
        self.buf += frame(0x04, 1, bytes([0, 0, 0, 1, 0]) + bytes(8))
        self.seq = 2
        self.t0 = time.monotonic()

    def take(self, n):
        while len(self.buf) < n:
            up = int((time.monotonic() - self.t0) * 1000) & 0xFFFFFFFF
            self.buf += frame(0x02, self.seq, struct.pack('>IhH', up, 2345, 3300))
            self.seq = (self.seq + 1) & 0xFFFF
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out


source = Synth() if src == 'synth' else Capture(src)


def drain():
    with open(fifo + '.out', 'rb', buffering=0) as f, open(echo_path, 'wb') as o:
        while True:
            b = f.read(4096)
            if not b:
                break
            o.write(b)
            o.flush()
            if pause_s > 0 and b'P' in b:
                pause_req.set()


threading.Thread(target=drain, daemon=True).start()
w = os.open(fifo + '.in', os.O_WRONLY)
fcntl.fcntl(w, getattr(fcntl, 'F_SETPIPE_SZ', 1031), 4096)
fcntl.fcntl(w, fcntl.F_SETFL, fcntl.fcntl(w, fcntl.F_GETFL) | os.O_NONBLOCK)
t0 = time.monotonic()
sent = dropped = last = dsec = 0
did_reset = False
while time.monotonic() - t0 < secs:
    now = time.monotonic() - t0
    if pause_req.is_set():
        pause_req.clear()
        print(f'pause at t={int(now)} for {pause_s:g} s', flush=True)
        p0 = time.monotonic()
        time.sleep(pause_s)
        t0 += time.monotonic() - p0  # go on where it stopped: no catch-up burst
        now = time.monotonic() - t0
        print(f'resume at t={int(now)}', flush=True)
    if isinstance(source, Synth) and reset_at >= 0 and not did_reset and now >= reset_at:
        source.reset()
        did_reset = True
        print(f'reset at t={int(now)}', flush=True)
    due = int(now * rate)
    if due > sent:
        n = min(due - sent, 512)
        chunk = source.take(n)
        try:
            k = os.write(w, chunk)
        except BlockingIOError:
            k = 0
        except BrokenPipeError:
            break
        dropped += n - k
        dsec += n - k
        sent += n
    if int(now) != last:
        if dsec:
            print(f't={last} dropped={dsec}', flush=True)
        last = int(now)
        dsec = 0
    time.sleep(0.005)
print('feed sent', sent, 'dropped', dropped, flush=True)
