#!/bin/bash
# Boot the tl_copilot QNX image headless in WSL and wait for a marker line. QEMU as in scripts/qnx-vm-run.sh except: always
# TWO vCPUs (-smp 2; extra args cannot change it: vm/copilot/gate.sh's starve case runs two CPU burners at priority 15, one
# per CPU, so it shows the copilot at priority 1 gets no CPU even on a machine with a second core) and 2 GiB of memory (the
# model and its context).
# Usage: copilot-vm-run.sh <vm dir (WSL path)> <timeout s> <pass marker> <end marker> [extra qemu args...]
# Stops as soon as the end marker (printed last by the post-start script) or the pass marker is seen, or at the timeout.
# Exit 0 = pass marker seen. Console: <vm dir>/output/qemu.out. Stderr: <vm dir>/output/qemu.stderr (not shared /tmp).
VM=${1:?vm dir}; TIMEOUT=${2:-600}; MARKER=${3:?marker}; END=${4:?end marker}; shift 4; EXTRA="$*"
QD=${TL_QEMU_DIR:-$HOME/qemu-x86}; case $QD in "~") QD=$HOME ;; "~"/*) QD=$HOME/${QD#"~/"} ;; /*) ;; *) echo "TL_QEMU_DIR must be absolute or start with ~/: $QD"; exit 2 ;; esac
Q=$QD/root/usr/bin/qemu-system-x86_64
[ -x "$Q" ] || { echo "QEMU not found at $Q (set TL_QEMU_DIR or run ops/qnx/setup-qemu-x86.sh)"; exit 2; }
export QEMU_MODULE_DIR=$QD/root/usr/lib/x86_64-linux-gnu/qemu
cd "$VM" || exit 2
rm -f output/qemu.out
ACCEL="--cpu max"; [ -w /dev/kvm ] && ACCEL="--enable-kvm --cpu host"
# shellcheck disable=SC2086
timeout "$TIMEOUT" "$Q" -L "$QD/root/usr/share/qemu" -L "$QD/root/usr/share/seabios" \
  -smp 2 $ACCEL -m 2G -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 -display none -kernel output/ifs.bin \
  -serial file:output/qemu.out -monitor none \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 $EXTRA </dev/null >output/qemu.stderr 2>&1 &
P=$!
while kill -0 $P 2>/dev/null; do
  sleep 2
  if grep -aqF -e "$END" output/qemu.out 2>/dev/null; then sleep 1; break; fi
done
kill $P 2>/dev/null; wait $P 2>/dev/null
echo "accel: $ACCEL"
grep -a -v '^\s*$' output/qemu.stderr | grep -v 'terminating on signal' | head -5
# the operator view's frame with the copilot's summary row (vm/copilot/gate.sh prints it as COPILOT_DASH lines)
tr -d '\r' < output/qemu.out | grep -a '^COPILOT_DASH ' | sed 's/^/   console: /'
if grep -aqF -e "$MARKER" output/qemu.out 2>/dev/null; then echo "COPILOT VM PASSED (marker '$MARKER')"; exit 0; fi
echo "--- console (last 25 lines)"; tr -d '\r' < output/qemu.out | grep -a -v '^\s*$' | tail -25
echo "COPILOT VM FAILED (marker '$MARKER' not seen)"; exit 1
