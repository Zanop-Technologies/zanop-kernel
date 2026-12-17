#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Checks the ext4 driver against the reference tools (e2fsprogs), in both
# directions, using the host test binary (make tests/fs/test_ext4):
#
#   1. mke2fs builds a journalled ext4 image from a directory tree; the driver
#      must read every file back byte for byte.
#   2. The driver mounts that image read-write (journal start/stop, htree
#      directories, big files, truncation, unlink); e2fsck must call the result
#      clean.
#   3. Files the driver wrote are read back out with debugfs and must match.
#   5. fcheck (src/fs/ext4_check.cpp) must call every image e2fsck calls clean
#      clean, and must catch a corrupted group descriptor and superblock.
#
# (An image formatted by lwext4's own mkfs is deliberately not used: e2fsck
# rejects what that formatter produces, which says nothing about the driver.)
#
# Needs mke2fs (with -d), e2fsck and debugfs, so it only runs where e2fsprogs
# is installed (CI); nothing is changed on the host besides a temp directory.
set -euo pipefail

cd "$(dirname "$0")/.."
TEST=tests/fs/test_ext4
export LSAN_OPTIONS="suppressions=$PWD/tests/fs/lsan.supp"
[ -x "$TEST" ] || make "$TEST"

for tool in mke2fs e2fsck debugfs python3; do
    command -v "$tool" >/dev/null || { echo "ci-ext4-interop: $tool not found" >&2; exit 2; }
done

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Same generator as pattern() in tests/fs/test_ext4.cpp.
pattern() { python3 -c '
import sys
size, seed = int(sys.argv[1]), int(sys.argv[2])
sys.stdout.buffer.write(bytes((i * 131 + seed + (i >> 8) * 7) & 0xFF for i in range(size)))
' "$1" "$2"; }

tree="$work/tree"
mkdir -p "$tree/dir" "$tree/many"
printf 'hello from mke2fs\n' > "$tree/hello.txt"
pattern 200000 7 > "$tree/dir/nested.bin"
for i in $(seq 0 299); do pattern "$i" "$i" > "$tree/many/f$i"; done

echo "== 1. host-made image, read by the driver"
image="$work/host.img"
# metadata_csum_seed (on by default since e2fsprogs 1.47) is asked for
# explicitly so older e2fsprogs test it too: checksums then start from the seed
# stored in the superblock instead of one derived from the uuid.
mke2fs -q -F -t ext4 -O metadata_csum_seed -d "$tree" "$image" 64M
e2fsck -fn "$image"
"$TEST" --check-image "$image"
"$TEST" --verify-image "$image"

echo "== 2. host-made image, modified by the driver"
"$TEST" --modify-image "$image"
e2fsck -fn "$image"
"$TEST" --check-image "$image"

echo "== 3. files written by the driver, read back by debugfs"
debugfs -R "dump /hello.txt $work/hello" "$image" >/dev/null 2>&1
pattern 5000 22 > "$work/expect_hello"
cmp "$work/hello" "$work/expect_hello"
debugfs -R "dump /added/big $work/big" "$image" >/dev/null 2>&1
pattern $((1 << 20)) 21 > "$work/expect_big"
cmp "$work/big" "$work/expect_big"
debugfs -R "dump /added/file_number_399 $work/f399" "$image" >/dev/null 2>&1
pattern 399 399 > "$work/expect_f399"
cmp "$work/f399" "$work/expect_f399"

echo "== 4. small-heap budget on a 1 KiB-block, many-group volume"
small="$work/small.img"
mke2fs -q -F -t ext4 -b 1024 "$small" 200M
"$TEST" --write-probe "$small"

echo "== 5. fcheck against e2fsck on other layouts, and on corrupted images"
"$TEST" --check-image "$small"
layout="$work/layout.img"
for opts in "-t ext4 -b 4096" "-t ext4 -b 4096 -O ^metadata_csum,uninit_bg" \
            "-t ext4 -b 4096 -O ^metadata_csum,uninit_bg,^64bit" "-t ext4 -b 2048 -O ^flex_bg" \
            "-t ext3" "-t ext2 -b 4096"; do
    # shellcheck disable=SC2086
    mke2fs -q -F $opts "$layout" 300M
    e2fsck -fn "$layout"
    "$TEST" --check-image "$layout"
done
# One byte of group 1's descriptor (the table starts at byte 4096 with 4 KiB
# blocks; 64-byte descriptors), then one byte of the superblock's free count:
# both are covered by metadata_csum.
mke2fs -q -F -t ext4 -b 4096 -O ^metadata_csum_seed "$layout" 300M
python3 -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(4096+64+0x0C); b=f.read(1); f.seek(-1,1); f.write(bytes([b[0]^1]))' "$layout"
if e2fsck -fn "$layout" >/dev/null 2>&1; then echo "e2fsck missed the corrupted descriptor" >&2; exit 1; fi
"$TEST" --check-image --expect-errors "$layout"
mke2fs -q -F -t ext4 -b 4096 -O ^metadata_csum_seed "$layout" 300M
python3 -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(1024+0x0C); b=f.read(1); f.seek(-1,1); f.write(bytes([b[0]^1]))' "$layout"
"$TEST" --check-image --expect-errors "$layout"

echo "ci-ext4-interop: ok"
