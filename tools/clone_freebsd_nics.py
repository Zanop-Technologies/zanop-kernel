#!/usr/bin/env python3
"""Clone every FreeBSD NIC (network interface card) driver source tree into
src/drivers/freebsd/<driver>/ -- upstream, unmodified.

Skips e1000 (per project decision: the native Zanop E1000 driver + compat
layer already cover that family) and clearly non-NIC directories (storage,
USB core, DRM, ACPI, ...). Wireless drivers are included: they are NICs.

The driver list below is the network-relevant subset of sys/dev; anything
that exposes a NIC via DRIVER_MODULE/DRIVER_MODULE_ORDERED lands here.
"""
import json
import os
import shutil
import subprocess
import sys
import urllib.request

RAW = "https://raw.githubusercontent.com/freebsd/freebsd-src/main/sys/dev"
API = "https://api.github.com/repos/freebsd/freebsd-src/contents/sys/dev"

DEST = os.path.join(os.path.dirname(__file__), "src", "drivers", "freebsd")

SKIP = {
    "e1000",  # excluded on purpose: native Zanop driver covers the family
    # non-NIC device classes (storage, platform buses, core frameworks...)
    "aac", "aacraid", "acpi_apple", "acpi_support", "acpica", "adb", "agp",
    "ahci", "aic7xxx", "alpm", "amd_ecc_inject", "amdgpio", "amdpm", "amdsbwd",
    "amdsmb", "amdsmn", "amdsmu", "amdtemp", "apex", "arcmsr", "asmc", "ata",
    "atkbdc", "atopcase", "backlight", "bhnd", "cadence", "cardbus", "cesa",
    "cfe", "cfi", "chromebook_platform", "ciss", "clk", "coreboot", "coretemp",
    "cpuctl", "cpufreq", "cyapa", "dcons", "dialog", "dpaa", "dpaa2", "dpms",
    "drm2", "dwc", "dwwdt", "efidev", "eqos", "evdev", "exca", "fb", "fdc",
    "fdt", "filemon", "firewire", "firmware", "flash", "ftgpio", "ftwd",
    "gasket", "gpio", "hdmi", "hid", "hpt27xx", "hptiop", "hptmv", "hptnr",
    "hptrr", "hwpmc", "hwreset", "hwt", "hyperv", "ichiic", "ichsmb", "ichwd",
    "ida", "iicbus", "imcsmb", "intel", "intpm", "io", "ioat", "iommu",
    "ipmi", "ips", "isci", "iscsi", "iser", "isl", "ismt", "isp", "ispfw",
    "itwd", "jedec_dimm", "kbd", "kbdmux", "ksyms", "kvm_clock", "led",
    "liquidio", "mailbox", "malo", "mbox", "md", "mdio", "mem", "mfi",
    "mlx", "mlx4", "mlx5", "mlxfw", "mmc", "mmcnull", "mpi3mr", "mpr", "mps",
    "mpt", "mrsas", "mthca", "nctgpio", "ncthwm", "netmap", "nfsmb", "nmdm",
    "ntb", "ntsync", "null", "nvd", "nvdimm", "nvme", "nvmem", "nvmf",
    "nvram", "ocs_fc", "ofw", "ow", "p2sb", "pccard", "pccbb", "pci", "phy",
    "pms", "powermac_nvram", "ppbus", "ppc", "proto", "psci", "pty", "puc",
    "pwm", "qat", "qat_c2xxx", "qcom_clk", "qcom_dwc3", "qcom_ess_edma",
    "qcom_gcc", "qcom_mdio", "qcom_qup", "qcom_rnd", "qcom_tcsr", "qcom_tlmm",
    "qlnx", "qlxgb", "qlxgbe", "qlxge", "quicc", "rccgpio", "random",
    "regulator", "rndtest", "rtsx", "safe", "safexcel", "scc", "sdhci",
    "sdio", "sec", "sff", "siis", "smbios", "smbus", "snp", "sound",
    "speaker", "spibus", "sram", "superio", "sym", "syscon", "syscons",
    "tcp_log", "thunderbolt", "ti", "tpm", "tws", "uart", "ufshci", "usb",
    "veriexec", "viapm", "viawd", "video", "videomode", "vkbd", "vmd",
    "vmgenc", "vmm", "vmware", "watchdog", "wbwd", "wdatwd", "xdma", "xen",
    "xilinx", "xz", "zlib", "smsc", "u3g", "uark", "uart", "uark", "nmdm",
    "smartpqi", "sume", "otus", "rsu", "rtwn", "otus", "mvs", "mgb",
}

SKIP |= {n for n in SKIP if False}


def list_dir(path):
    try:
        with urllib.request.urlopen(path, timeout=30) as r:
            return json.load(r)
    except Exception as e:
        print(f"  !! listing failed: {e}")
        return []


def fetch(url, out):
    try:
        with urllib.request.urlopen(url, timeout=60) as r, open(out, "wb") as f:
            f.write(r.read())
        return True
    except Exception:
        return False


def main():
    os.makedirs(DEST, exist_ok=True)
    dirs = [d["name"] for d in list_dir(API)]
    print(f"{len(dirs)} sys/dev directories")

    nic_dirs = [d for d in dirs if d not in SKIP]
    print(f"{len(nic_dirs)} NIC driver dirs to clone")

    total_files = 0
    for d in sorted(nic_dirs):
        entries = list_dir(f"{API}/{d}")
        if not entries:
            print(f"SKIP {d} (unlistable)")
            continue
        outdir = os.path.join(DEST, d)
        os.makedirs(outdir, exist_ok=True)
        n = 0
        for e in entries:
            if e["type"] != "file":
                continue
            name = e["name"]
            # Only source, headers and licence/readme files.
            if not name.endswith((".c", ".h", ".cc", ".opt", ".m", ".txt")) \
               and name.upper() not in ("LICENSE", "README", "README.TXT"):
                continue
            if fetch(f"{RAW}/{d}/{name}", os.path.join(outdir, name)):
                n += 1
        total_files += n
        if n:
            print(f"{d}: {n} files")
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    print(f"TOTAL {total_files} files")


if __name__ == "__main__":
    main()
