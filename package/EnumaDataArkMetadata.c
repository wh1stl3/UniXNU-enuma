// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "EnumaDataArkMetadata.h"

struct ark_plist {
    const uint8_t *bytes;
    size_t end;
    size_t offsets;
    uint64_t count;
    unsigned offset_size;
    unsigned ref_size;
};

static int
ark_uint(const uint8_t *bytes, size_t length, size_t pos, unsigned size,
    uint64_t *value)
{
    if (!size || size > 8 || pos > length || size > length - pos) return -1;
    uint64_t result = 0;
    for (unsigned i = 0; i < size; ++i) result = (result << 8) | bytes[pos + i];
    *value = result;
    return 0;
}

static int
ark_offset(const struct ark_plist *p, uint64_t index, size_t *offset)
{
    uint64_t value;
    if (index >= p->count ||
        ark_uint(p->bytes, p->end, p->offsets + (size_t)index * p->offset_size,
            p->offset_size, &value) || value < 8 || value >= p->offsets) return -1;
    *offset = (size_t)value;
    return 0;
}

static int
ark_count(const struct ark_plist *p, size_t *position, unsigned small,
    uint64_t *count)
{
    if (small != 15) {
        *count = small;
        return 0;
    }
    if (*position >= p->offsets) return -1;
    unsigned marker = p->bytes[(*position)++];
    if ((marker >> 4) != 1 || (marker & 15) > 3) return -1;
    unsigned size = 1u << (marker & 15);
    if (ark_uint(p->bytes, p->offsets, *position, size, count)) return -1;
    *position += size;
    return 0;
}

static int
ark_string(const struct ark_plist *p, uint64_t index, const char *text,
    int *equal)
{
    size_t pos;
    uint64_t count;
    if (ark_offset(p, index, &pos)) return -1;
    unsigned marker = p->bytes[pos++];
    unsigned type = marker >> 4;
    if ((type != 5 && type != 6) || ark_count(p, &pos, marker & 15, &count))
        return -1;
    unsigned width = type == 5 ? 1 : 2;
    if (pos > p->offsets || count > (p->offsets - pos) / width) return -1;
    size_t text_len = 0;
    while (text[text_len]) ++text_len;
    *equal = count == text_len;
    for (uint64_t i = 0; *equal && i < count; ++i) {
        uint16_t character = p->bytes[pos + (size_t)i * width];
        if (width == 2)
            character = (uint16_t)((character << 8) | p->bytes[pos + (size_t)i * width + 1]);
        if (character != (uint8_t)text[i]) *equal = 0;
    }
    return 0;
}

int
enuma_data_ark_metadata_match(const uint8_t *bytes, size_t length)
{
    static const char signature[] = "bplist00";
    static const char key[] = "MCMMetadataIdentifier";
    static const char target[] = "com.apple.mobileactivationd";
    struct ark_plist p = { .bytes = bytes };
    uint64_t top, offsets, entries;
    size_t pos, trailer;
    int found = 0, matched = 0;

    if (length < 40) return -1;
    for (unsigned i = 0; i < 8; ++i)
        if (bytes[i] != (uint8_t)signature[i]) return -1;
    trailer = length - 32;
    p.offset_size = bytes[trailer + 6];
    p.ref_size = bytes[trailer + 7];
    if (!p.offset_size || p.offset_size > 8 || !p.ref_size || p.ref_size > 8 ||
        ark_uint(bytes, length, trailer + 8, 8, &p.count) ||
        ark_uint(bytes, length, trailer + 16, 8, &top) ||
        ark_uint(bytes, length, trailer + 24, 8, &offsets) ||
        offsets < 8 || offsets > trailer ||
        p.count == 0 || p.count > (trailer - (size_t)offsets) / p.offset_size)
        return -1;
    p.offsets = (size_t)offsets;
    p.end = trailer;
    if (ark_offset(&p, top, &pos)) return -1;
    unsigned marker = bytes[pos++];
    if ((marker >> 4) != 13 || ark_count(&p, &pos, marker & 15, &entries) ||
        pos > p.offsets || entries > (p.offsets - pos) / p.ref_size / 2)
        return -1;
    for (uint64_t i = 0; i < entries; ++i) {
        uint64_t key_ref, value_ref;
        size_t value_offset;
        int key_match, value_match;
        if (ark_uint(bytes, p.offsets, pos + (size_t)i * p.ref_size, p.ref_size, &key_ref) ||
            ark_uint(bytes, p.offsets, pos + (size_t)(entries + i) * p.ref_size,
                p.ref_size, &value_ref) ||
            ark_offset(&p, value_ref, &value_offset) ||
            ark_string(&p, key_ref, key, &key_match)) return -1;
        if (!key_match) continue;
        if (found++ || ark_string(&p, value_ref, target, &value_match)) return -1;
        matched = value_match;
    }
    return found == 1 ? matched : -1;
}
