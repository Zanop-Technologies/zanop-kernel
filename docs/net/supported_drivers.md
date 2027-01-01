# Suported Network Drivers

**Last Updated:** November 22, 2026

**Author:** John Adman

## Intel E1000

**What is it?**
> The Intel e1000 (part of the Intel PRO/1000 line) refers to a family of Gigabit Ethernet network controllers and their corresponding Linux/Unix drivers. It is also widely emulated by virtual machines (such as QEMU, VirtualBox, and VMware) as a standard, broadly compatible virtual network card.

**Planned Support:**
> Please correct me in issues since I am not experienced in Networking.

- Gigabit Ethernet & DMA &rightarrow; Transfers transmit and receive packets directly to and from system RAM using Direct Memory Access (DMA) with circular descriptor rings.

- VLAN & Offload Support &rightarrow; Supports native VLAN tagging and hardware-based checksum offload to reduce host CPU overhead.

- Interrupt Throttling & NAPI &rightarrow; Supports interrupt rate limiting (`InterruptThrottleRate`) and Linux NAPI polling to prevent CPU overload under heavy packet bursts.

- Link & Power Management &rightarrow; Supports link bonding/teaming, Wake-on-LAN (WoL), multicast handling, and power-saving options via ethtool and driver parameters.

- Jumbo Frames &rightarrow; Supports MTU adjustments for jumbo frames (up to 9,216 bytes on supported configurations).

- Broad OS & Virtualization Compatibility &rightarrow; Supported natively across Linux (e1000 for PCI/PCI-X and e1000e for PCIe) and BSD/Unix systems, and commonly emulated in virtual machines for out-of-the-box driver compatibility.

**Warning:**
> Intel E1000 is only for our current VM support, if you want to suggest more drivers, please create an issue.

## FreeBSD driver compatibility

> Since November 2026 the kernel carries a FreeBSD network-driver
> compatibility layer (see [`docs/compat/freebsd_net.md`](../compat/freebsd_net.md)).
> Network drivers written against the FreeBSD kernel API (`ifnet`, `mbuf`,
> `bus_dma`, `DRIVER_MODULE` probe/attach) attach through
> `src/net/nic_bus.cpp` and publish themselves into the same interface table
> the native e1000 driver uses, so both kinds of backend coexist.

## Intel E1000e

**What is it?**
> The e1000e driver is a Linux kernel network driver for Intel PCI Express (PCIe) Gigabit Ethernet adapters, including the PRO/1000 (82563–82583) and I217–I219 series. It replaces the older e1000 driver for PCIe hardware.

**Planned Features:**

- Hardware Offloading —> Supports TCP Segmentation Offload (TSO), Generic Receive Offload (GRO), and hardware checksum offloading (RX/TX) to reduce CPU load during high-throughput transfers.

- Jumbo Frames —> Supports larger Maximum Transmission Units (MTU)—typically up to 8996 or 9216 bytes depending on the specific Intel controller—to improve bulk data transfer efficiency.

- VLANs & Channel Bonding —> Integrates natively with Linux 802.1Q VLAN tagging and network interface bonding/teaming for failover or link aggregation.

- NAPI Polling —> Uses the Linux NAPI (New API) framework to switch from interrupt-driven packet processing to polling under heavy traffic, preventing interrupt storms. (Note: This is from a google search.)

- Precision Time Protocol (PTP) —> Provides hardware timestamping (ptp module dependency) on supported chipsets for sub-microsecond clock synchronization.

**Warning:**
> Please be aware that this information is based off a google search. The driver for this is only for VMs and ethernet, not WIFI.

## Qualcomm Atheros QCA6174 (WiFi)

**What is it?**
> The QCA6174 is the 802.11ac 2x2 WiFi chip (168c:003e, ath10k family) found in many laptops. It is a soft-MAC device: the card's firmware runs the MAC/PHY/rate control and the host runs a small 802.11 stack over copy engines (CE), HTC and WMI.

**Implemented (`src/drivers/qca6174.cpp`, `src/net/wifi*.cpp`, plan in [`qca6174.md`](qca6174.md)):**

- PCI probe (168c:003e), BAR0 mapping, bus mastering, chip-id readout and the cold-boot reset sequence.
- Firmware image header parsing (`.data`/`.code`/IE sections, `board-2.bin`), HTC framing, WMI command encoding, copy-engine descriptor/ring layout.
- Host-side 802.11 layer: data/mgmt frame build and parse, LLC/SNAP, probe/auth/assoc builders, BSS info parsing.
- WPA2-PSK: PBKDF2-SHA1 PMK, CCMP (AES-CCM, 13-byte nonce, 8-byte MIC).
- WiFi control layer: scan cache, association state machine, Ethernet ↔ 802.11 bridge, published as `wlan0` in the NIC registry.

**Not yet:** the firmware download/CE/HTC/WMI handshake against real hardware (no QEMU model for the QCA6174), the WPA2 4-way handshake, and `icom --init` wiring.

## Realtek RTL8139

**What is it?**
> The RTL8139 is a PCI Fast Ethernet controller from Realtek, emulated by QEMU (`-device rtl8139`), VirtualBox and Bochs as a low-overhead alternative to the Intel 82540EM.

**Implemented features (`src/drivers/rtl8139.cpp`):**

- I/O-port register window (BAR0) with PCI bus-master DMA.
- 8K+16 byte receive ring in C mode, polled from the kernel idle loop like the other NICs here; frames larger than the buffer or with error flags are dropped.
- Four 2K static transmit descriptors, round-robin; the card appends the FCS.
- Broadcast/physical/multicast receive filtering with a fully permissive multicast table.
- Statistics through the same `Nic` registry entry (`rtl8139`, native) the e1000 and FreeBSD drivers use.
- Polled: no interrupt handler; the frame is drained from the kernel idle loop like the other NICs here.