#!/bin/bash
# Boot an ISO in QEMU with one NIC model and check the serial console.
#
#   tools/ci-boot-smoke.sh <iso> <qemu-nic-device> [timeout-seconds]
#   tools/ci-boot-smoke.sh zanop-server.iso virtio-net-pci
#
# Passes when the shell's "terminal ready" line and "dhcp: bound" both appear and nothing
# that looks like a panic does. Used by .github/workflows/ci.yml; runs the
# same way on a developer machine (needs qemu-system-x86_64).
set -u
iso=${1:?usage: ci-boot-smoke.sh <iso> <nic-device> [timeout]}
nic=${2:?usage: ci-boot-smoke.sh <iso> <nic-device> [timeout]}
limit=${3:-90}
serial=$(mktemp)
trap 'kill "$qemu" 2>/dev/null; wait "$qemu" 2>/dev/null; rm -f "$serial"' EXIT

qemu-system-x86_64 -cdrom "$iso" -m 1024 -boot d -display none \
    -serial "file:$serial" -netdev user,id=n0 -device "$nic,netdev=n0" &
qemu=$!

ok=0
for ((t = 0; t < limit; t += 2)); do
    sleep 2
    if grep -aqiE 'panic|triple fault' "$serial"; then break; fi
    if grep -aq 'terminal ready' "$serial" && grep -aq 'dhcp: bound' "$serial"; then ok=1; break; fi
done

if [ "$ok" = 1 ]; then
    echo "PASS: $nic booted, terminal ready, dhcp bound"
    exit 0
fi
echo "FAIL: $nic did not reach 'terminal ready' + 'dhcp: bound' within ${limit}s (or panicked). Serial console:"
cat "$serial"
exit 1
