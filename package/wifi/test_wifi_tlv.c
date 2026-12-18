#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "WifiScanResult.h"

static void append_tlv(uint8_t *buf, size_t *pos, uint8_t id, uint8_t len, uint8_t fill)
{
    buf[(*pos)++] = id;
    buf[(*pos)++] = len;
    memset(buf + *pos, fill, len);
    *pos += len;
}

int main(void)
{
    // 1. Exact TLV fit under cap (e.g. 512B Wi-Fi 6 beacon > old 384B limit, < 1024B cap)
    uint8_t ie[1200];
    size_t pos = 0;
    append_tlv(ie, &pos, 0, 26, 'A');      // SSID TLV (28B)
    append_tlv(ie, &pos, 48, 20, 0x11);    // RSN (22B)
    append_tlv(ie, &pos, 221, 200, 0x22);  // Vendor 1 (202B)
    append_tlv(ie, &pos, 221, 200, 0x33);  // Vendor 2 (202B) -> total 454B (>384B!)
    append_tlv(ie, &pos, 255, 50, 0x44);   // HE Capabilities ext TLV (52B) -> total 506B
    assert(pos == 506);

    assert(sheng_wifi_tlv_fit_len(ie, pos, 1024) == 506);

    // 2. Hard cap cuts mid-TLV -> must drop trailing partial TLV cleanly
    assert(sheng_wifi_tlv_fit_len(ie, pos, 384) == 252); // 28+22+202 = 252 (drops Vendor 2)
    assert(sheng_wifi_tlv_fit_len(ie, pos, 453) == 252);
    assert(sheng_wifi_tlv_fit_len(ie, pos, 454) == 454);
    assert(sheng_wifi_tlv_fit_len(ie, pos, 505) == 454);

    // 3. Oversized >1024B beacon -> truncates strictly at last complete TLV <= 1024
    append_tlv(ie, &pos, 221, 250, 0x55);  // +252 = 758
    append_tlv(ie, &pos, 221, 250, 0x66);  // +252 = 1010
    append_tlv(ie, &pos, 221, 100, 0x77);  // +102 = 1112 (>1024)
    assert(pos == 1112);
    assert(sheng_wifi_tlv_fit_len(ie, pos, 1024) == 1010);

    // 4. Malformed trailing 1-byte header or length exceeding input len
    ie[pos++] = 221;
    assert(sheng_wifi_tlv_fit_len(ie, pos, 1200) == 1112);

    // 5. sheng_wifi_scan_result_stamp copies full 506B Wi-Fi 6 IE without corrupting TLVs
    struct sheng_wifi_scan_result sr;
    memset(&sr, 0xAA, sizeof(sr));
    sheng_wifi_scan_result_stamp(&sr, ie, 506, 120u, 5000000000ULL, SHENG_WIFI_SCAN_RESULT_BYTES);
    assert(sr.elements_length == 506);
    assert(memcmp(sr.elements, ie, 506) == 0);

    // Short request room (384B room = SHENG_WIFI_SCAN_ELEMENTS + 384) drops trailing partial TLV cleanly
    sheng_wifi_scan_result_stamp(&sr, ie, 506, 120u, 5000000000ULL, SHENG_WIFI_SCAN_ELEMENTS + 384u);
    assert(sr.elements_length == 252);
    assert(memcmp(sr.elements, ie, 252) == 0);

    // Oversized 1112B IE with 1024B room -> stamped with 1010B (last complete TLV <= 1024)
    sheng_wifi_scan_result_stamp(&sr, ie, 1112, 120u, 5000000000ULL, SHENG_WIFI_SCAN_ELEMENTS + 1024u);
    assert(sr.elements_length == 1010);
    assert(memcmp(sr.elements, ie, 1010) == 0);

    printf("PASS: test_wifi_tlv (all 5 TLV boundary & Wi-Fi 6 >384B cases)\n");
    return 0;
}
