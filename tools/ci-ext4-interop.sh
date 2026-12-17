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
#   Extended attributes go both ways too: debugfs ea_set puts some on the
#   image (in the inode, in a block, and one block shared by four inodes)
#   for the driver to read and change; the driver's are read back with
#   debugfs ea_list/ea_get, and e2fsck checks hashes, checksums, refcounts.
#   4. Heap budget of a mount on a small-block, many-group volume.
#   5. fcheck (src/fs/ext4_check.cpp) must call every image e2fsck calls clean
#      clean, and must catch a corrupted group descriptor and superblock.
#   6. lwext4's own mkfs (what the kernel's `makefs` runs): e2fsck must call
#      a fresh volume clean, and again after the driver has written to it.
#   7. Files written and then unmounted the way the kernel's `umount` and
#      shutdown do (issue #61): e2fsck -fn must report correct free counts and
#      the volume must not be left needing recovery. The same writes without
#      the unmount must be caught, so the check is known to bite.
#   8. Journal replay after a crash mid-write (tools/ext4-journal-crash.sh).
#
# Needs mke2fs (with -d), e2fsck and debugfs, so it only runs where e2fsprogs
# is installed (CI); nothing is changed on the host besides a temp directory.
set -euo pipefail

cd "$(dirname "$0")/.."
TEST=tests/fs/test_ext4
[ -x "$TEST" ] || make "$TEST"

for tool in mke2fs e2fsck debugfs dumpe2fs python3; do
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
# Same generator as text_pattern() in tests/fs/test_ext4.cpp.
text() { python3 -c '
import sys
size, seed = int(sys.argv[1]), int(sys.argv[2])
sys.stdout.write("".join(chr(97 + (i * 7 + seed) % 26) for i in range(size)))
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
# Extended attributes written by the host (see check_host_xattrs()).
text 700 1 > "$work/x_big"
text 300 2 > "$work/x_shared"
ea() { debugfs -w -R "$1" "$image" >/dev/null 2>&1; }
ea "ea_set /hello.txt user.host_small hi"
ea "ea_set -f $work/x_big /dir/nested.bin user.host_big"
ea "ea_set /many/f3 security.host sec"
ea "ea_set /many/f3 trusted.host tru"
ea "ea_set -f $work/x_shared /many/f1 user.shared"
acl=$(debugfs -R "stat /many/f1" "$image" 2>/dev/null | sed -n 's/.*File ACL: \([0-9][0-9]*\).*/\1/p')
[ -n "$acl" ] && [ "$acl" != 0 ] || { echo "ci-ext4-interop: no xattr block on /many/f1" >&2; exit 1; }
for f in f2 f4 f5; do ea "sif /many/$f file_acl $acl"; done
# Sharing by hand leaves h_refcount and i_blocks to e2fsck (exit 1: fixed).
e2fsck -fy "$image" >/dev/null || [ $? -eq 1 ]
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

echo "== 3b. extended attributes written by the driver, read back by debugfs"
ea_list() { debugfs -R "ea_list $1" "$image" 2>/dev/null; }
ea_get() { debugfs -R "ea_get -f $3 $1 $2" "$image" >/dev/null 2>&1; }
ea_list /added/xattrs | tee "$work/ea_list"
grep -q 'user.inode (5) = "small"' "$work/ea_list"
grep -q 'trusted.t (1) = "x"' "$work/ea_list"
grep -q 'user.block (600)' "$work/ea_list"
! grep -q 'user.gone' "$work/ea_list"
ea_get /added/xattrs user.block "$work/got"; text 600 7 > "$work/want"; cmp "$work/got" "$work/want"
ea_list /added | grep -q 'user.dir (1) = "d"'
ea_list /hello.txt | grep -q 'user.host_small (2) = "HI"'
ea_list /many/f2 | grep -q 'user.shared (7) = "changed"'
ea_get /many/f1 user.shared "$work/got"; cmp "$work/got" "$work/x_shared"
ea_get /many/f4 user.shared "$work/got"; cmp "$work/got" "$work/x_shared"
ea_get /many/f4 user.extra "$work/got"; text 300 5 > "$work/want"; cmp "$work/got" "$work/want"
[ "$(debugfs -R "stat /many/f4" "$image" 2>/dev/null | sed -n 's/.*File ACL: \([0-9][0-9]*\).*/\1/p')" != "$acl" ]

echo "== 3c. extended attributes on a volume made without ext_attr"
fresh="$work/fresh.img"
mke2fs -q -F -t ext4 -O ^ext_attr "$fresh" 32M
"$TEST" --xattr-image "$fresh"
e2fsck -fn "$fresh"
dumpe2fs -h "$fresh" 2>/dev/null | grep -q '^Filesystem features:.*ext_attr'
debugfs -R "ea_list /x" "$fresh" 2>/dev/null | grep -q 'user.a (1) = "1"'
debugfs -R "ea_list /y" "$fresh" 2>/dev/null | grep -q 'user.only_block (400)'
[ -z "$(debugfs -R "ea_list /z" "$fresh" 2>/dev/null | grep user)" ]
debugfs -R "ea_get -f $work/got /x user.b" "$fresh" >/dev/null 2>&1
text 300 4 > "$work/want"; cmp "$work/got" "$work/want"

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

echo "== 6. lwext4 mkfs images, checked by e2fsck before and after the driver writes"
# 64 MiB gets 1 KiB blocks, 520 MiB 4 KiB blocks (the size rule in ext4_mkfs.c).
for size in 64 520; do
    made="$work/mkfs_$size.img"
    "$TEST" --mkfs-image "$made" "$size"
    e2fsck -fn "$made"
    "$TEST" --write-probe "$made"
    e2fsck -fn "$made"
    debugfs -R "dump /write_probe.txt $work/probe_$size" "$made" >/dev/null 2>&1
    printf 'hello' | cmp - "$work/probe_$size"
    rm -f "$made"
done

echo "== 7. unmount writes back free counts and stops the journal"
# e2fsck -n exits 0 even when it finds wrong free counts or skips a journal
# replay, so its output and the superblock are checked as well.
unclean() {   # prints why the image was not left clean; silent when it was
    local report
    if ! report=$(e2fsck -fn "$1" 2>&1); then echo "e2fsck failed"; echo "$report"; return; fi
    if grep -qiE 'wrong|skipping journal recovery|Fix\?' <<<"$report"; then echo "$report"; fi
    dumpe2fs -h "$1" 2>/dev/null | grep -E '^Filesystem features:.*needs_recovery' || true
    dumpe2fs -h "$1" 2>/dev/null | grep -E '^Filesystem state:' | grep -vE ':[[:space:]]+clean$' || true
}
for mode in unmount no-unmount; do
    img="$work/$mode.img"
    mke2fs -q -F -t ext4 -d "$tree" "$img" 64M
    "$TEST" --$mode-image "$img"
    problems=$(unclean "$img")
    if [ "$mode" = unmount ] && [ -n "$problems" ]; then
        echo "volume not clean after unmount:"; echo "$problems"; exit 1
    fi
    if [ "$mode" = no-unmount ] && [ -z "$problems" ]; then
        echo "control failed: a volume left mounted passed as clean"; exit 1
    fi
done
e2fsck -fn "$work/unmount.img"
echo "== 8. journal replay after a crash at every block write (1 KiB blocks)"
# (make test-ext4 runs the same sweep with 4 KiB blocks.)
tools/ext4-journal-crash.sh 1024

echo "ci-ext4-interop: ok"
