#!/bin/bash
# Boot a self-test ISO (make selftest) twice on one blank disk and check the
# serial console. The first boot must print "SELF-TEST PASSED" and then
# "PROCESS TEST PASSED" (multitasking, ELF loader, `run`); the second must
# also pass and report the marker the first boot left on the volume, which
# proves the data persisted across a reboot.
#
#   make selftest && tools/ci-selftest.sh zanop.iso
#
# The disk is a 64 MiB image with a FAT16 volume at sector 1 (see README.md,
# "disk.img"): on a blank disk the kernel falls back to a RAM disk, which
# would not persist anything.
#
# Needs qemu-system-x86_64, qemu-img and mtools. Used by .github/workflows/ci.yml.
set -u
iso=${1:?usage: ci-selftest.sh <selftest-iso> [timeout]}
limit=${2:-120}
dir=$(mktemp -d)
trap 'kill "$qemu" 2>/dev/null; wait "$qemu" 2>/dev/null; rm -rf "$dir"' EXIT
qemu-img create -q -f raw "$dir/disk.img" 64M
echo 50 | mformat -i "$dir/disk.img@@512" -h 16 -s 63 -t 64 :: >/dev/null

boot() {   # boot <n>: runs until the self-test prints its verdict or time runs out
    local serial="$dir/boot$1.ser"
    qemu-system-x86_64 -cdrom "$iso" -drive "file=$dir/disk.img,format=raw,if=ide" \
        -boot d -m 1024 -display none -serial "file:$serial" &
    qemu=$!
    for ((t = 0; t < limit; t += 2)); do
        sleep 2
        grep -aqE 'PROCESS TEST (PASSED|FAILED)|KERNEL EXCEPTION' "$serial" && break
    done
    kill "$qemu" 2>/dev/null; wait "$qemu" 2>/dev/null
    sleep 1   # let QEMU release the disk before the next boot
}

fail() { echo "FAIL: $1"; echo "--- boot $2 serial console ---"; cat "$dir/boot$2.ser"; exit 1; }

boot 1
grep -aq 'root volume: disk' "$dir/boot1.ser" || fail "the kernel did not mount the test disk" 1
grep -aq 'SELF-TEST PASSED' "$dir/boot1.ser" || fail "first boot did not pass the self-test" 1
grep -aq 'PROCESS TEST PASSED' "$dir/boot1.ser" || fail "first boot did not pass the process test" 1
grep -aE '(SELF-|PROCESS )TEST PASSED' "$dir/boot1.ser"

boot 2
grep -aq 'SELF-TEST PASSED' "$dir/boot2.ser" || fail "second boot did not pass the self-test" 2
grep -aq 'found from previous boot' "$dir/boot2.ser" || fail "second boot did not see the first boot's data" 2
grep -aq 'PROCESS TEST PASSED' "$dir/boot2.ser" || fail "second boot did not pass the process test" 2
grep -aE '(SELF-|PROCESS )TEST PASSED' "$dir/boot2.ser"
echo "PASS: self-test passed on both boots and the data persisted"
