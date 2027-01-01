// Host test for the QCA6174 driver's host-side pieces (src/drivers/qca6174.cpp):
// PCI probe against a fake config space, chip-id readout from a fake HIF
// register file, firmware section parsing, copy-engine descriptor layout,
// HTC framing and WMI command encoding.
#include "../../src/drivers/qca6174.hpp"

extern "C" int printf(const char* format, ...);
static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

using namespace Drivers::QCA6174;

// serial console stub (the driver logs through Drivers::Serial in the kernel).
namespace serial {
void write(char) {}
void write_string(const char*) {}
} // namespace serial

static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// Build a minimal firmware image: magic, version, then TLV items
// { u32 id, u32 len, data }.
static uint32_t make_firmware(uint8_t* out, uint32_t out_size) {
    if (out_size < 200) return 0;
    put32(out + 0, 0x4D595438u);   // "MYT8"
    put32(out + 4, 6);             // version
    uint32_t pos = 8;
    // IE item (id 0x49)
    put32(out + pos, 0x49); put32(out + pos + 4, 4); pos += 8;
    out[pos++] = 0x1A; out[pos++] = 0x00; out[pos++] = 0x00; out[pos++] = 0x10;
    // data item (id 0x44)
    put32(out + pos, 0x44); put32(out + pos + 4, 3); pos += 8;
    out[pos++] = 0xAA; out[pos++] = 0xBB; out[pos++] = 0xCC;
    // code item (id 0x43)
    put32(out + pos, 0x43); put32(out + pos + 4, 4); pos += 8;
    out[pos++] = 0x01; out[pos++] = 0x02; out[pos++] = 0x03; out[pos++] = 0x04;
    return pos;
}

int main() {
    // --- PCI probe: a QCA6174 config space at bus 0, slot 4, func 0 ---
    uint8_t config[256] = {0};
    put16(config + 0x00, 0x168C);   // vendor
    put16(config + 0x02, 0x003E);   // device
    config[0x08] = 32;              // revision 32 -> hw3.0
    config[0x3C] = 0x0B;            // IRQ line
    put32(config + 0x10, 0xFE200000u); // BAR0 (low 32 bits)

    // Fake HIF register file: chip id and hw revision.
    static uint8_t mmio[4096];
    put32(mmio + 0x820, 0x003E);    // RTC_SOC_CHIP_ID
    put32(mmio + 0x824, 0x0200);    // RTC_SOC_HW_REVISION

    CHECK(init_from_registers(config, mmio, sizeof(mmio), 0xFE200000u));
    CHECK(is_present());
    CHECK(device_info().revision == 32);
    CHECK(device_info().chip_id == 0x003E);
    CHECK(device_info().hw_revision == 0x0200);
    CHECK(device_info().bar0 == 0xFE200000u);
    CHECK(device_info().irq_line == 0x0B);

    // Wrong vendor/device must be rejected.
    put16(config + 0x02, 0x1234);
    CHECK(!init_from_registers(config, mmio, sizeof(mmio), 0));
    put16(config + 0x02, 0x003E);
    CHECK(init_from_registers(config, mmio, sizeof(mmio), 0xFE200000u));

    // --- firmware parsing ---
    uint8_t image[256];
    const uint32_t image_len = make_firmware(image, sizeof(image));
    CHECK(image_len > 0);
    FirmwareSections sections;
    bool is_board = false;
    CHECK(parse_firmware(FirmwareImage{image, image_len}, sections, &is_board));
    CHECK(!is_board);
    CHECK(sections.ies != nullptr && sections.ies_size == 4);
    CHECK(sections.data != nullptr && sections.data_size == 3);
    CHECK(sections.data[0] == 0xAA && sections.data[2] == 0xCC);
    CHECK(sections.code != nullptr && sections.code_size == 4);
    CHECK(sections.code[0] == 0x01 && sections.code[3] == 0x04);

    // Not a firmware image -> rejected.
    uint8_t junk[32] = {0};
    CHECK(!parse_firmware(FirmwareImage{junk, sizeof(junk)}, sections));
    // Truncated item -> rejected (len beyond the buffer).
    uint8_t truncated[32] = {0};
    put32(truncated + 0, 0x4D595438u); put32(truncated + 4, 6);
    put32(truncated + 8, 0x43); put32(truncated + 12, 500);
    CHECK(!parse_firmware(FirmwareImage{truncated, sizeof(truncated)}, sections));

    // board-2.bin style (item id 0) is tagged as board.
    uint8_t board[64] = {0};
    put32(board + 0, 0x4D595438u); put32(board + 4, 1);
    put32(board + 8, 0); put32(board + 12, 6);
    const char* bname = "board!";
    for (int i = 0; i < 6; ++i) board[16 + i] = (uint8_t)bname[i];
    FirmwareSections board_sections;
    bool board_flag = false;
    CHECK(parse_firmware(FirmwareImage{board, 22}, board_sections, &board_flag));
    CHECK(board_flag);
    CHECK(board_sections.board != nullptr && board_sections.board_size == 6);

    // --- copy-engine descriptor / ring ---
    uint8_t buffer[64];
    CopyEngineDesc desc;
    CHECK(!build_ce_desc(desc, nullptr, 0, 16));
    CHECK(!build_ce_desc(desc, buffer, 0, 0));
    CHECK(build_ce_desc(desc, buffer, 0x1000, 16));
    CHECK(desc.dst_addr == 0x1000 && desc.length == 16);
    CHECK(desc.type == 0 && desc.check_result == 1);

    CopyEngineRing ring = make_ce_ring(1, 2, 0x4000, 16);
    CHECK(ring.id == 1 && ring.pipe_type == 2 && ring.base_addr == 0x4000);
    CHECK(ring.entries == 16);

    // --- HTC framing ---
    HtcFrameHeader hdr;
    encode_htc_header(hdr, 1, 120);
    CHECK(hdr.endpoint_flags == 1 && hdr.length == 120);
    uint8_t wire[4];
    wire[0] = 1; wire[1] = 0; wire[2] = 120; wire[3] = 0;
    HtcFrameHeader decoded;
    CHECK(decode_htc_header(wire, decoded));
    CHECK(decoded.endpoint_flags == 1 && decoded.length == 120);

    // --- WMI command encoding ---
    uint8_t out[32];
    const uint8_t payload[4] = {9, 8, 7, 6};
    CHECK(encode_wmi_command(out, sizeof(out), 0x0001, 0x0002, payload, 4) == 12);
    CHECK(out[0] == 1 && out[1] == 0 && out[2] == 0 && out[3] == 0);
    CHECK(out[4] == 2 && out[5] == 0 && out[6] == 0 && out[7] == 0);
    CHECK(out[8] == 9 && out[11] == 6);
    CHECK(encode_wmi_command(out, 4, 0x0001, 0, payload, 4) == 0);   // too small
    CHECK(encode_wmi_command(nullptr, 32, 1, 0, payload, 4) == 0);

    // No firmware, no WMI ready -> TX is dropped, poll returns nothing.
    CHECK(!send_packet(payload, 4));
    CHECK(stats().tx_dropped == 1);
    uint8_t rx[64];
    CHECK(poll_receive(rx, sizeof(rx)) == 0);

    if (failures == 0) {
        printf("test_qca6174: %d checks passed\n", checks);
        return 0;
    }
    printf("test_qca6174: %d of %d checks FAILED\n", failures, checks);
    return 1;
}
