#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Journal replay after a crash mid-write (tests/fs/test_ext4 --crash-sweep):
# a series of journalled operations (create, append, mkdir, rename, unlink,
# rmdir) runs on a mke2fs-made ext4 image, and the power is cut after every
# single block write in turn. Each crashed image is replayed by the driver
# (lwext4) and, separately, by e2fsck; both results must pass e2fsck -fn,
# hold every operation that had returned and nothing half-applied, and agree
# with each other.
#
#   tools/ext4-journal-crash.sh [BLOCK_SIZE]     (default 4096)
#
# Needs mke2fs and e2fsck (e2fsprogs): lwext4's own mkfs makes no journal.
set -euo pipefail

cd "$(dirname "$0")/.."
TEST=tests/fs/test_ext4
BLOCK_SIZE=${1:-4096}
export LSAN_OPTIONS="suppressions=$PWD/tests/fs/lsan.supp"
[ -x "$TEST" ] || make "$TEST"

for tool in mke2fs e2fsck; do
    command -v "$tool" >/dev/null || { echo "ext4-journal-crash: $tool not found" >&2; exit 2; }
done

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mke2fs -q -F -t ext4 -b "$BLOCK_SIZE" "$work/base.img" 16M
"$TEST" --crash-sweep "$work/base.img" "$work"
