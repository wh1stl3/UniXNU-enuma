// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C kernel-safe implementation of enuma COM4 automated testing core.
#include "EnumaAutotestCore.h"

_Static_assert(sizeof(struct enuma_snap_hdr) == 32u,
               "enuma_snap_hdr must be exactly 32 bytes");

static uint32_t clamp_duration_ms(uint32_t ms)
{
    if (ms < ENUMA_AUTOTEST_MIN_DURATION_MS) {
        return ENUMA_AUTOTEST_MIN_DURATION_MS;
    }
    if (ms > ENUMA_AUTOTEST_MAX_DURATION_MS) {
        return ENUMA_AUTOTEST_MAX_DURATION_MS;
    }
    return ms;
}

static int point_in_bounds(int x, int y)
{
    return (x >= 0 && x < ENUMA_AUTOTEST_DISPLAY_W &&
            y >= 0 && y < ENUMA_AUTOTEST_DISPLAY_H);
}

int enuma_autotest_validate_tap(int x, int y, uint32_t ms,
                                struct enuma_autotest_tap *out)
{
    if (!point_in_bounds(x, y)) {
        return 0;
    }
    if (out != NULL) {
        out->x = (uint16_t)x;
        out->y = (uint16_t)y;
        out->duration_ms = clamp_duration_ms(ms);
    }
    return 1;
}

int enuma_autotest_validate_swipe(int x1, int y1, int x2, int y2, uint32_t ms,
                                  struct enuma_autotest_swipe *out)
{
    if (!point_in_bounds(x1, y1) || !point_in_bounds(x2, y2)) {
        return 0;
    }
    if (out != NULL) {
        out->x1 = (uint16_t)x1;
        out->y1 = (uint16_t)y1;
        out->x2 = (uint16_t)x2;
        out->y2 = (uint16_t)y2;
        out->duration_ms = clamp_duration_ms(ms);
    }
    return 1;
}

static uint16_t interp_coord(uint16_t a, uint16_t b, uint32_t step,
                             uint32_t total_steps, uint16_t max_val)
{
    int64_t diff = (int64_t)b - (int64_t)a;
    int64_t num = diff * (int64_t)step;
    int64_t half = (int64_t)(total_steps / 2u);
    int64_t rounded = (num >= 0) ? ((num + half) / (int64_t)total_steps)
                                 : ((num - half) / (int64_t)total_steps);
    int64_t val = (int64_t)a + rounded;

    if (val < 0) {
        return 0u;
    }
    if (val > (int64_t)max_val) {
        return max_val;
    }
    return (uint16_t)val;
}

int enuma_autotest_swipe_step(const struct enuma_autotest_swipe *swipe,
                              uint32_t step, uint32_t total_steps,
                              uint16_t *out_x, uint16_t *out_y)
{
    if (swipe == NULL || out_x == NULL || out_y == NULL || total_steps == 0u) {
        return 0;
    }

    if (step > total_steps) {
        step = total_steps;
    }

    *out_x = interp_coord(swipe->x1, swipe->x2, step, total_steps,
                          (uint16_t)(ENUMA_AUTOTEST_DISPLAY_W - 1));
    *out_y = interp_coord(swipe->y1, swipe->y2, step, total_steps,
                          (uint16_t)(ENUMA_AUTOTEST_DISPLAY_H - 1));
    return 1;
}

static char ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static int streq_nocase(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (ascii_tolower(*a) != ascii_tolower(*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

int enuma_autotest_parse_key(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return ENUMA_KEY_NONE;
    }
    if (streq_nocase(name, "power") || streq_nocase(name, "pwr")) {
        return ENUMA_KEY_POWER;
    }
    if (streq_nocase(name, "volup") || streq_nocase(name, "vol+") ||
        streq_nocase(name, "volume_up") || streq_nocase(name, "volumeup")) {
        return ENUMA_KEY_VOLUP;
    }
    if (streq_nocase(name, "voldown") || streq_nocase(name, "vol-") ||
        streq_nocase(name, "volume_down") || streq_nocase(name, "volumedown")) {
        return ENUMA_KEY_VOLDOWN;
    }
    if (streq_nocase(name, "home") || streq_nocase(name, "menu")) {
        return ENUMA_KEY_HOME;
    }
    return ENUMA_KEY_NONE;
}

static int has_allowed_prefix(const char *path, const char *prefix)
{
    size_t i = 0u;
    while (prefix[i] != '\0') {
        if (path[i] != prefix[i]) {
            return 0;
        }
        i++;
    }
    return (path[i] == '\0' || path[i] == '/');
}

static const char *const k_allowed_prefixes[] = {
    "/private/var/log",
    "/private/var/mobile/Library/Logs",
    "/Library/Logs",
    "/private/var/db/diagnostics",
    "/private/var/installd",
    "/private/var/tmp",
    "/private/var/mobile/Library/Caches/com.apple.appstored",
    "/private/var/hakios_sapd/nac_signer.conf"
};

static const char *const k_ls_extra_prefixes[] = {
    "/private/var/staged_system_apps",
    "/private/var/containers/Bundle/Application",
    "/private/var/db",
    "/Applications",
    "/private/var/installd",
    "/private/var/mobile/Containers/Data/Application"
};

static int path_syntax_valid(const char *path)
{
    if (path == NULL || path[0] != '/') {
        return 0;
    }

    size_t len = 0u;
    size_t comp_start = 1u;
    char prev = '\0';

    while (path[len] != '\0') {
        if (len >= ENUMA_AUTOTEST_MAX_PATH_LEN) {
            return 0;
        }

        unsigned char uc = (unsigned char)path[len];
        char c = path[len];

        /* Reject ASCII control characters, DEL, and backslashes */
        if (uc < 0x20u || uc == 0x7Fu || c == '\\') {
            return 0;
        }

        /* Reject consecutive slashes ("//") */
        if (c == '/' && prev == '/') {
            return 0;
        }

        if (c == '/' && len > 0u) {
            size_t comp_len = len - comp_start;
            if ((comp_len == 1u && path[comp_start] == '.') ||
                (comp_len == 2u && path[comp_start] == '.' && path[comp_start + 1u] == '.')) {
                return 0;
            }
            comp_start = len + 1u;
        }

        prev = c;
        len++;
    }

    /* Check final component if path does not end with '/' */
    if (len > comp_start) {
        size_t comp_len = len - comp_start;
        if ((comp_len == 1u && path[comp_start] == '.') ||
            (comp_len == 2u && path[comp_start] == '.' && path[comp_start + 1u] == '.')) {
            return 0;
        }
    }

    return 1;
}

static int is_appstore_container_log_path(const char *path)
{
    static const char k_prefix[] = "/private/var/mobile/Containers/Data/Application/";
    static const char k_suffix[] = "/tmp/redwood_appstore.log";
    const size_t prefix_len = sizeof(k_prefix) - 1u;
    const size_t suffix_len = sizeof(k_suffix) - 1u;
    size_t len = 0u;

    while (path[len] != '\0') {
        len++;
    }
    if (len <= prefix_len + suffix_len) {
        return 0;
    }
    for (size_t i = 0u; i < prefix_len; i++) {
        if (path[i] != k_prefix[i]) {
            return 0;
        }
    }
    for (size_t i = prefix_len; i < len - suffix_len; i++) {
        if (path[i] == '/') {
            return 0;
        }
    }
    for (size_t i = 0u; i < suffix_len; i++) {
        if (path[(len - suffix_len) + i] != k_suffix[i]) {
            return 0;
        }
    }
    return 1;
}

int enuma_autotest_path_allowed(const char *path)
{
    if (!path_syntax_valid(path)) {
        return 0;
    }

    for (size_t i = 0u; i < (sizeof(k_allowed_prefixes) / sizeof(k_allowed_prefixes[0])); i++) {
        if (has_allowed_prefix(path, k_allowed_prefixes[i])) {
            return 1;
        }
    }

    if (is_appstore_container_log_path(path)) {
        return 1;
    }

    return 0;
}

int enuma_autotest_ls_path_allowed(const char *path)
{
    if (!path_syntax_valid(path)) {
        return 0;
    }

    for (size_t i = 0u; i < (sizeof(k_allowed_prefixes) / sizeof(k_allowed_prefixes[0])); i++) {
        if (has_allowed_prefix(path, k_allowed_prefixes[i])) {
            return 1;
        }
    }

    for (size_t i = 0u; i < (sizeof(k_ls_extra_prefixes) / sizeof(k_ls_extra_prefixes[0])); i++) {
        if (has_allowed_prefix(path, k_ls_extra_prefixes[i])) {
            return 1;
        }
    }

    return 0;
}

/* Reflected IEEE 802.3 CRC32 (poly 0xEDB88320) 4-bit nibble lookup table (64 bytes) */
static const uint32_t k_crc32_nibble_tbl[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
};

uint32_t enuma_autotest_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0u) {
        return crc;
    }

    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        c ^= (uint32_t)data[i];
        c = (c >> 4) ^ k_crc32_nibble_tbl[c & 0x0Fu];
        c = (c >> 4) ^ k_crc32_nibble_tbl[c & 0x0Fu];
    }
    return c ^ 0xFFFFFFFFu;
}

uint32_t enuma_autotest_crc32(const uint8_t *data, size_t len)
{
    return enuma_autotest_crc32_update(0u, data, len);
}

void enuma_autotest_snap_hdr_init(struct enuma_snap_hdr *hdr,
                                  uint32_t width, uint32_t height,
                                  uint32_t stride_bytes, uint32_t pixfmt,
                                  uint32_t payload_bytes, uint32_t crc32)
{
    static const uint8_t k_magic[8] = { 'E', 'N', 'U', 'S', 'N', 'A', 'P', '1' };
    if (hdr == NULL) {
        return;
    }
    for (size_t i = 0u; i < 8u; i++) {
        hdr->magic[i] = k_magic[i];
    }
    hdr->width = width;
    hdr->height = height;
    hdr->stride_bytes = stride_bytes;
    hdr->pixfmt = pixfmt;
    hdr->payload_bytes = payload_bytes;
    hdr->crc32 = crc32;
}

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

void enuma_autotest_snap_hdr_encode(const struct enuma_snap_hdr *hdr,
                                    uint8_t out[32])
{
    if (hdr == NULL || out == NULL) {
        return;
    }
    for (size_t i = 0u; i < 8u; i++) {
        out[i] = hdr->magic[i];
    }
    put_le32(&out[8],  hdr->width);
    put_le32(&out[12], hdr->height);
    put_le32(&out[16], hdr->stride_bytes);
    put_le32(&out[20], hdr->pixfmt);
    put_le32(&out[24], hdr->payload_bytes);
    put_le32(&out[28], hdr->crc32);
}

size_t enuma_autotest_downsample_bgra_to_rgb565_row(const uint8_t *bgra_row,
                                                   uint32_t src_width,
                                                   uint32_t src_stride_bytes,
                                                   uint16_t *dst_rgb565,
                                                   size_t dst_cap_pixels)
{
    if (bgra_row == NULL || dst_rgb565 == NULL || src_width < 4u) {
        return 0u;
    }
    if (src_width > (UINT32_MAX / 4u) || src_stride_bytes < (src_width * 4u)) {
        return 0u;
    }

    uint32_t out_w = src_width / 4u;
    if (dst_cap_pixels < (size_t)out_w) {
        return 0u;
    }

    for (uint32_t x = 0u; x < out_w; x++) {
        size_t off = (size_t)x * 16u; /* 4 pixels * 4 bytes/pixel */
        uint8_t b = bgra_row[off + 0u];
        uint8_t g = bgra_row[off + 1u];
        uint8_t r = bgra_row[off + 2u];
        uint16_t px = (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                                 ((uint16_t)(g & 0xFCu) << 3) |
                                 ((uint16_t)(b >> 3)));
        dst_rgb565[x] = px;
    }

    return (size_t)out_w;
}
