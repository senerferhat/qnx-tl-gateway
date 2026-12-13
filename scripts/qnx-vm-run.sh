#!/bin/bash
# Boot a mkqnximage x86_64 QEMU image headless in WSL and wait for a marker line on the serial console.
# Usage: qnx-vm-run.sh <vm dir (WSL path)> [timeout s] [marker] [extra qemu args...]
# Exit 0 = marker seen. The console is kept in <vm dir>/output/qemu.out.
VM=${1:?vm dir}; TIMEOUT=${2:-240}; MARKER=${3:-SMOKE_RC=0}; shift 3 2>/dev/null; EXTRA="$*"
QD=${TL_QEMU_DIR:-$HOME/qemu-x86}; case $QD in "~") QD=$HOME ;; "~"/*) QD=$HOME/${QD#"~/"} ;; /*) ;; *) echo "TL_QEMU_DIR must be absolute or start with ~/: $QD"; exit 2 ;; esac
Q=$QD/root/usr/bin/qemu-system-x86_64
[ -x "$Q" ] || { echo "QEMU not found at $Q (set TL_QEMU_DIR or run ops/qnx/setup-qemu-x86.sh)"; exit 2; }
export QEMU_MODULE_DIR=$QD/root/usr/lib/x86_64-linux-gnu/qemu
cd "$VM" || exit 2
rm -f output/qemu.out
ACCEL="--cpu max"; [ -w /dev/kvm ] && ACCEL="--enable-kvm --cpu host"
# Two virtual CPUs unless the extra arguments choose their own count (the gate's supervisor boot uses '-smp 1').
SMP="-smp 2"; case " $EXTRA " in *" -smp "*) SMP="" ;; esac
# shellcheck disable=SC2086
timeout "$TIMEOUT" "$Q" -L "$QD/root/usr/share/qemu" -L "$QD/root/usr/share/seabios" \
  $SMP $ACCEL -m 1G -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 -display none -kernel output/ifs.bin \
  -serial file:output/qemu.out -monitor none \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 $EXTRA </dev/null >/tmp/qnx-vm.stderr 2>&1 &
P=$!
seen=1
while kill -0 $P 2>/dev/null; do
  sleep 2
  if grep -aqF "$MARKER" output/qemu.out 2>/dev/null; then seen=0; break; fi
done
kill $P 2>/dev/null; wait $P 2>/dev/null
grep -aqF "$MARKER" output/qemu.out 2>/dev/null && seen=0
echo "accel: $ACCEL ${SMP:-(smp from extra args)}"
grep -a -v '^\s*$' /tmp/qnx-vm.stderr | grep -v 'terminating on signal' | head -5
echo "--- console (last 15 lines)"; tr -d '\r' < output/qemu.out | grep -a -v '^\s*$' | tail -15
if [ $seen = 0 ]; then echo "VM SMOKE PASSED (marker '$MARKER')"; else echo "VM SMOKE FAILED (marker '$MARKER' not seen)"; fi
exit $seen
