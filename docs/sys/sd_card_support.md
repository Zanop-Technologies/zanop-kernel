# SD card support

Zanop supports standard SD memory cards attached to a PCI SD Host Controller
Interface (SDHCI) controller. The driver discovers PCI mass-storage controllers
with the SD-host class code, initializes one-bit SD memory mode, and transfers
512-byte sectors through the controller's programmed-I/O data register.

Detected cards are registered as `sd0`, `sd1`, and so on. Partitioned cards
expose their MBR/GPT partitions as `sd0p1`, `sd0p2`, etc. Cards without a
partition table also expose the legacy FAT volume window at `sd0v1` and, in
ext4 builds, the ext4 window beginning at LBA 2048 as `sd0e`. Supported FAT or
ext4 volumes can be mounted during startup alongside ATA disks.

The initial implementation polls the controller and supports standard-capacity
and high-capacity SD memory cards. It does not support SDIO, SPI-connected
readers, MMC/eMMC, UHS/high-speed modes, DMA, hot-plug detection, or multiple
slots behind one PCI function. PCI BARs above the kernel's 4 GiB identity map
are not supported.

QEMU can emulate an SDHCI PCI controller for testing:

```sh
qemu-system-x86_64 \
  -drive if=none,id=sdcard,file=sdcard.img,format=raw \
  -device sdhci-pci,id=sdhost \
  -device sd-card,drive=sdcard
```
