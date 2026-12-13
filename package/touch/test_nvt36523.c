// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for enuma Novatek NT36523 protocol, FW parser, and point decoder.
#include "Nvt36523.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void encode_slot(uint8_t *buf, unsigned slot, uint8_t id, uint8_t status, uint16_t x, uint16_t y) {
    uint8_t *p = buf + slot * 6;
    p[0] = (uint8_t)((id << 3) | (status & 0x07u));
    p[1] = (uint8_t)((x >> 4) & 0xFFu);
    p[2] = (uint8_t)((y >> 4) & 0xFFu);
    p[3] = (uint8_t)(((x & 0x0Fu) << 4) | (y & 0x0Fu));
    p[4] = 10;
    p[5] = 50;
}

static void test_decode_points(void) {
    uint8_t pt[NVT36523_POINT_DATA_LEN];
    struct nvt36523_contact out[NVT36523_MAX_FINGERS];

    memset(pt, 0, sizeof(pt));
    assert(nvt36523_decode_points(pt, 1600, 2560, out) == 0);

    // Corners + center + lifting + palm + clamped overflow
    encode_slot(pt, 0, 1, 1, 0, 0);
    encode_slot(pt, 1, 2, 2, 1599, 2559);
    encode_slot(pt, 2, 3, 1, 800, 1280);
    encode_slot(pt, 3, 4, 3, 500, 500);     // status 3 = finger up (filtered)
    encode_slot(pt, 4, 5, 6, 500, 500);     // status 6 = palm (filtered)
    encode_slot(pt, 5, 6, 2, 4095, 4095);   // clamped to max

    unsigned n = nvt36523_decode_points(pt, 1600, 2560, out);
    assert(n == 4);
    assert(out[0].id == 1 && out[0].x == 0 && out[0].y == 0);
    assert(out[1].id == 2 && out[1].x == NVT36523_HID_X_MAX - 1 && out[1].y == NVT36523_HID_Y_MAX - 1);
    assert(out[2].id == 3 && out[2].x > 15200 && out[2].x < 15280 && out[2].y > 10140 && out[2].y < 10180);
    assert(out[3].id == 6 && out[3].x == NVT36523_HID_X_MAX - 1 && out[3].y == NVT36523_HID_Y_MAX - 1);
    printf("PASS: test_decode_points\n");
}

static void test_fw_parse_invalid(void) {
    struct nvt36523_fw fw;
    uint8_t tiny[16] = {0};
    assert(nvt36523_fw_parse(&fw, NULL, 0) == NVT36523_ERR_FW);
    assert(nvt36523_fw_parse(&fw, tiny, sizeof(tiny)) == NVT36523_ERR_FW);
    printf("PASS: test_fw_parse_invalid\n");
}

static void test_fw_parse_real(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    assert(sz > 0x40);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);

    struct nvt36523_fw fw;
    assert(nvt36523_fw_parse(&fw, buf, (size_t)sz) == 0);
    assert(fw.count >= 2);
    assert(fw.cascade_2nd_header == 1);
    assert(fw.part[0].bin_addr == 0x200u && fw.part[0].sram_addr == 0x0u && fw.part[0].size == 0x1a827u);
    assert(fw.part[1].bin_addr == 0x22000u && fw.part[1].sram_addr == 0x20000u && fw.part[1].size == 0xc197u);
    assert(fw.part[0].crc != 0 && fw.part[1].crc != 0);
    printf("PASS: test_fw_parse_real (parts=%u ilm_crc=0x%08x dlm_crc=0x%08x)\n",
           fw.count, fw.part[0].crc, fw.part[1].crc);
    free(buf);
}

struct mock_bus_ctx {
    uint32_t page;
};

static int mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    struct mock_bus_ctx *m = (struct mock_bus_ctx *)ctx;
    if (tx[0] == 0xFFu && len == 3) {
        m->page = ((uint32_t)tx[1] << 15) | ((uint32_t)tx[2] << 7);
        return 0;
    }
    if (rx && !(tx[0] & 0x80u)) {
        memset(rx, 0, len);
        uint32_t addr = m->page | (tx[0] & 0x7Fu);
        if (addr == NVT36523_CHIP_VER_TRIM_ADDR && len >= 8) {
            rx[2] = 0x00; rx[3] = 0x00; rx[4] = 0x00;
            rx[5] = 0x23; rx[6] = 0x65; rx[7] = 0x03;
        } else if (addr == NVT36523_EVENT_BUF_ADDR + 0x78u && len >= 40) {
            rx[2] = 0x42; rx[3] = (uint8_t)(0xFFu - 0x42u);
            rx[4] = 32; rx[5] = 52;
            rx[6] = (uint8_t)(1600 >> 8); rx[7] = (uint8_t)(1600 & 0xFF);
            rx[8] = (uint8_t)(2560 >> 8); rx[9] = (uint8_t)(2560 & 0xFF);
            rx[36] = 0x4F; rx[37] = 0x59;
        }
    }
    return 0;
}

static void test_mock_protocol(void) {
    struct mock_bus_ctx m = {0};
    struct nvt36523_bus bus = { &m, mock_xfer, NULL };
    uint8_t scratch[NVT36523_TRANSFER_LEN + 8];
    uint8_t rxbuf[NVT36523_READ_MAX + 2];
    struct nvt36523_chip chip;
    memset(&chip, 0, sizeof(chip));
    chip.bus = &bus;
    chip.scratch = scratch;
    chip.rxbuf = rxbuf;

    assert(nvt36523_identify(&chip) == 0);
    assert(chip.id[3] == 0x23 && chip.id[4] == 0x65);

    struct nvt36523_fw_info info;
    assert(nvt36523_get_fw_info(&chip, &info) == 0);
    assert(info.fw_ver == 0x42 && info.abs_x_max == 1600 && info.abs_y_max == 2560 && info.pid == 0x594F);
    printf("PASS: test_mock_protocol\n");
}

int main(int argc, char **argv) {
    test_decode_points();
    test_fw_parse_invalid();
    if (argc > 1) test_fw_parse_real(argv[1]);
    test_mock_protocol();
    printf("ALL TESTS PASSED\n");
    return 0;
}
