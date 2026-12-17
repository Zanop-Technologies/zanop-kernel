# ext4 volumes

ext4 is Zanop's default filesystem. The kernel looks for it in the **ext4
window** of every ATA disk (`ataNe`), which starts at **LBA 2048** (1 MiB into
the disk, the usual partition alignment) and runs to the end of the disk. A disk
that still carries a FAT volume at LBA 1 is mounted as FAT instead (see
`mount_disk()` in `src/fs/fs.cpp`).

## Formatting from Zanop: `makefs`

```text
makefs --type <disk>        e.g. makefs --type ata0
makefs --type ext4 <disk>
makefs -r <disk>            e.g. makefs -r 0
```

`makefs` erases the disk. It writes a fresh, journalled ext4 volume into the
window with lwext4's mkfs (`src/fs/ext4/ext4_mkfs.c`), then clears the FAT boot
sector at LBA 1 so the disk mounts as ext4 from then on. The last MiB of the disk
is left alone, for a GPT backup header. When the root lived on that disk, or in
RAM because there was no usable disk, the new volume becomes the root at once
(with the system tree seeded); a root on another disk stays where it is.
`makefs` is refused while the Bastion gate is sealed (see `bastion.md`) and
while the disk is mounted anywhere other than as the root.

What the formatter makes:

| | |
|---|---|
| block size | 1 KiB below 512 MiB, 4 KiB above |
| inodes | one per 4 blocks (16 KiB with 4 KiB blocks) |
| features | `has_journal dir_index filetype extent sparse_super large_file huge_file uninit_bg dir_nlink extra_isize` |
| journal | inode 8, 1024 to 16384 blocks (by volume size), one contiguous run |
| not used | `flex_bg`, `64bit`, `metadata_csum`, resize inode (no reserved GDT blocks) |

Like `mke2fs -E lazy_itable_init,lazy_journal_init`, it only zeroes the inode
table of group 0; lwext4 zeroes a group's inode table the first time it puts an
inode there. Every metadata block is streamed through one block-sized buffer, so
it needs a few KiB of the 100 KiB kernel heap whatever the size of the disk.
`e2fsck -fn` calls the result clean (checked by `make test-ext4` and
`tools/ci-ext4-interop.sh`).

## Fallback: preparing a disk on the host with mke2fs

To make the volume with e2fsprogs instead (for example to fill it from a
directory with `-d`), put an ext4 filesystem at byte offset 1048576 (LBA 2048)
of the disk image:

```sh
qemu-img create -f raw zanop-disk.img 10G

# The filesystem runs from 1 MiB in to 1 MiB before the end:
size_k=$(( $(stat -c %s zanop-disk.img) / 1024 - 2048 ))      # macOS: stat -f %z

mke2fs -t ext4 -O ^metadata_csum_seed -E offset=1048576 zanop-disk.img "${size_k}k"
# optional: add files from a directory tree
#   mke2fs ... -d ./rootfs ...

e2fsck -fn 'zanop-disk.img?offset=1048576'                    # check it
qemu-system-x86_64 -cdrom zanop.iso -drive file=zanop-disk.img,format=raw,if=ide -m 1024
```

- `-O ^metadata_csum_seed` matters: newer e2fsprogs can turn that incompat
  feature on by default, lwext4 does not implement it, and the mount fails.
- The filesystem must not be bigger than the window (disk size minus 1 MiB);
  the kernel rejects a superblock that claims more blocks than the window has.
- A GPT is optional (the kernel only looks at LBA 2048). With one, make the
  partition start at sector 2048, e.g.
  `printf 'label: gpt\nstart=2048, type=8300\n' | sfdisk zanop-disk.img`, and
  size the filesystem to the partition.
- Do not leave a FAT volume at LBA 1 on the same disk: it would be mounted
  instead. `make mkfs-ext4-image` runs these steps for a 10 GiB image (Linux,
  needs sfdisk).
