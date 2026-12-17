// Host test for the unmodified FreeBSD Intel shared code (src/drivers/freebsd/
// e1000_*.c). The code is built here exactly as the kernel builds it (same
// include shims) and run against a fake register file: no hardware, no QEMU.
//
// It checks what can be checked without a card: PCI id -> MAC type mapping
// and the selection of the per-chip function tables.

#include "host_sym.h"
#include "e1000_api.h"

// The shims make `printf` the kernel one (swallowed below); the test reports
// through the host libc under another name.
extern "C" int host_printf(const char* format, ...) __asm__(HOST_SYM("printf"));
extern "C" void abort(void);

static int checks = 0;
static int failures = 0;

#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	host_printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

// ---- the part of the FreeBSD kernel the shared code calls ----------------

static unsigned char g_regs[0x20000];
static unsigned long g_delay_total = 0;

namespace freebsd {
uint32_t bus_space_read_4(bus_space_tag_t, bus_space_handle_t, bus_size_t o) { return *(volatile uint32_t*)(g_regs + o); }
void bus_space_write_4(bus_space_tag_t, bus_space_handle_t, bus_size_t o, uint32_t v) { *(volatile uint32_t*)(g_regs + o) = v; }
uint16_t bus_space_read_2(bus_space_tag_t, bus_space_handle_t, bus_size_t o) { return *(volatile uint16_t*)(g_regs + o); }
void bus_space_write_2(bus_space_tag_t, bus_space_handle_t, bus_size_t o, uint16_t v) { *(volatile uint16_t*)(g_regs + o) = v; }
uint8_t bus_space_read_1(bus_space_tag_t, bus_space_handle_t, bus_size_t o) { return g_regs[o]; }
void bus_space_write_1(bus_space_tag_t, bus_space_handle_t, bus_size_t o, uint8_t v) { g_regs[o] = v; }
uint32_t pci_read_config(device_t, int, int) { return 0; }
void pci_write_config(device_t, int, uint32_t, int) {}
int pci_find_cap(device_t, int, uint32_t*) { return 2; }
void mtx_init(struct mtx*, const char*, const char*, int) {}
void mtx_destroy(struct mtx*) {}
void mtx_lock(struct mtx*) {}
void mtx_unlock(struct mtx*) {}
int mtx_trylock(struct mtx*) { return 1; }
void DELAY(int us) { g_delay_total += (unsigned long)us; }
void panic(const char*, ...) { host_printf("panic\n"); abort(); }
int printf(const char*, ...) { return 0; }
} // namespace freebsd

// ---- tests ---------------------------------------------------------------

static struct e1000_hw make_hw(u16 device_id) {
	struct e1000_hw hw;
	unsigned char* p = (unsigned char*)&hw;
	for (unsigned i = 0; i < sizeof(hw); ++i) p[i] = 0;
	static struct e1000_osdep osdep;
	osdep.mem_bus_space_handle = (bus_space_handle_t)(unsigned long)g_regs;
	hw.back = &osdep;
	hw.vendor_id = 0x8086;
	hw.device_id = device_id;
	return hw;
}

static void mac_type(u16 id, e1000_mac_type expected) {
	struct e1000_hw hw = make_hw(id);
	CHECK(e1000_set_mac_type(&hw) == E1000_SUCCESS);
	CHECK(hw.mac.type == expected);
}

int main() {
	mac_type(0x100E, e1000_82540);   // QEMU "e1000" (82540EM)
	mac_type(0x10D3, e1000_82574);   // QEMU "e1000e" (82574L)
	mac_type(0x1533, e1000_i210);
	mac_type(0x10BD, e1000_ich9lan); // 82566DM-2
	mac_type(0x1502, e1000_pch2lan); // 82579LM

	// An id the family does not know must be refused, not guessed.
	{
		struct e1000_hw hw = make_hw(0x1234);
		CHECK(e1000_set_mac_type(&hw) == -E1000_ERR_MAC_INIT);
	}

	// Selecting the function tables for an 82574 fills in the chip ops.
	{
		for (unsigned i = 0; i < sizeof(g_regs); ++i) g_regs[i] = 0;
		struct e1000_hw hw = make_hw(0x10D3);
		CHECK(e1000_set_mac_type(&hw) == E1000_SUCCESS);
		e1000_init_function_pointers_82571(&hw);
		CHECK(hw.mac.ops.init_params != 0);
		CHECK(hw.mac.ops.init_params(&hw) == E1000_SUCCESS);
		CHECK(hw.mac.ops.reset_hw != 0);
		CHECK(hw.mac.ops.init_hw != 0);
		CHECK(hw.mac.ops.setup_link != 0);
		// The NVM and PHY have their own init hooks; the PHY one talks to the
		// card over MDIC, which the fake register file cannot answer.
		CHECK(hw.nvm.ops.init_params != 0);
		CHECK(hw.nvm.ops.init_params(&hw) == E1000_SUCCESS);
		CHECK(hw.nvm.ops.read != 0);
		CHECK(hw.phy.ops.init_params != 0);
		CHECK(hw.mac.mta_reg_count == 128);
		CHECK(hw.mac.rar_entry_count == E1000_RAR_ENTRIES);
	}

	host_printf("e1000 core: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
