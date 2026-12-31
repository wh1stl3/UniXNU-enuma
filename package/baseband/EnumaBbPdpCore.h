/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Portable pure C11 helpers for enuma pdp_ip0 raw-IP cellular interface & self-test. */
#ifndef ENUMA_BB_PDP_CORE_H
#define ENUMA_BB_PDP_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_PDP_DEFAULT_MTU 1420u
#define ENUMA_PDP_MIN_MTU     1280u
#define ENUMA_PDP_MAX_MTU     1492u
#define ENUMA_PDP_TXQ_MAX     64u

static inline uint32_t enuma_pdp_clamp_mtu(uint32_t wds_mtu)
{
    if (wds_mtu == 0u) return ENUMA_PDP_DEFAULT_MTU;
    if (wds_mtu < ENUMA_PDP_MIN_MTU) return ENUMA_PDP_MIN_MTU;
    if (wds_mtu > ENUMA_PDP_MAX_MTU) return ENUMA_PDP_MAX_MTU;
    return wds_mtu;
}

static inline uint32_t enuma_pdp_ip_version(const uint8_t *pkt, size_t len)
{
    if (!pkt || len < 20u) return 0u;
    uint32_t ver = (uint32_t)(pkt[0] >> 4);
    if (ver == 4u) {
        uint32_t ihl = (uint32_t)(pkt[0] & 0x0Fu);
        if (ihl < 5u) return 0u;
        uint32_t hdr_len = ihl * 4u;
        if (hdr_len > len) return 0u;
        uint32_t tot_len = ((uint32_t)pkt[2] << 8) | (uint32_t)pkt[3];
        if (tot_len < hdr_len || tot_len > len) return 0u;
        return 4u;
    }
    if (ver == 6u) {
        if (len < 40u) return 0u;
        uint32_t payload_len = ((uint32_t)pkt[4] << 8) | (uint32_t)pkt[5];
        if ((size_t)40u + payload_len > len) return 0u;
        return 6u;
    }
    return 0u;
}

static inline uint32_t enuma_pdp_family_bit(uint32_t ip_ver)
{
    if (ip_ver == 4u) return 1u;
    if (ip_ver == 6u) return 2u;
    return 0u;
}

static inline int enuma_dns_skip_name(const uint8_t *dns, size_t len, size_t off, size_t *out_end)
{
    if (!dns || !out_end || off >= len) return -1;
    size_t cur = off;
    size_t end_off = 0u;
    int jumped = 0;
    uint32_t steps = 0u;
    while (steps < 64u) {
        if (cur >= len) return -1;
        uint8_t lab = dns[cur];
        if (lab == 0u) {
            if (!jumped) end_off = cur + 1u;
            *out_end = end_off;
            return 0;
        }
        if ((lab & 0xC0u) == 0xC0u) {
            if (cur + 1u >= len) return -1;
            size_t ptr = ((size_t)(lab & 0x3Fu) << 8) | (size_t)dns[cur + 1u];
            if (ptr >= len) return -1;
            if (!jumped) {
                end_off = cur + 2u;
                jumped = 1;
            }
            cur = ptr;
            steps++;
            continue;
        }
        if ((lab & 0xC0u) != 0u) return -1;
        if (cur + 1u + (size_t)lab > len) return -1;
        cur += 1u + (size_t)lab;
        steps++;
    }
    return -1;
}

static inline int enuma_pdp_parse_dns_a_first(const uint8_t *dns, size_t len,
                                              uint16_t expect_txid,
                                              uint32_t *out_ipv4_be,
                                              uint16_t *out_ancount)
{
    if (!dns || len < 12u || !out_ipv4_be || !out_ancount) return -1;
    uint16_t txid = (uint16_t)(((uint16_t)dns[0] << 8) | (uint16_t)dns[1]);
    uint16_t flags = (uint16_t)(((uint16_t)dns[2] << 8) | (uint16_t)dns[3]);
    uint16_t qdcount = (uint16_t)(((uint16_t)dns[4] << 8) | (uint16_t)dns[5]);
    uint16_t ancount = (uint16_t)(((uint16_t)dns[6] << 8) | (uint16_t)dns[7]);
    if (txid != expect_txid) return -2;
    if ((flags & 0x8000u) == 0u) return -3; /* QR != 1 */
    if ((flags & 0x000Fu) != 0u) return -4; /* RCODE != 0 */
    if (ancount == 0u) return -5;

    size_t off = 12u;
    for (uint16_t q = 0u; q < qdcount; ++q) {
        size_t next = 0u;
        if (enuma_dns_skip_name(dns, len, off, &next) != 0) return -6;
        if (next + 4u > len) return -6;
        off = next + 4u;
    }

    for (uint16_t a = 0u; a < ancount; ++a) {
        size_t next = 0u;
        if (enuma_dns_skip_name(dns, len, off, &next) != 0) return -7;
        if (next + 10u > len) return -7;
        uint16_t rtype = (uint16_t)(((uint16_t)dns[next] << 8) | (uint16_t)dns[next + 1u]);
        uint16_t rclass = (uint16_t)(((uint16_t)dns[next + 2u] << 8) | (uint16_t)dns[next + 3u]);
        uint16_t rdlen = (uint16_t)(((uint16_t)dns[next + 8u] << 8) | (uint16_t)dns[next + 9u]);
        size_t rdata = next + 10u;
        if (rdata + (size_t)rdlen > len) return -8;
        if (rtype == 1u && rclass == 1u && rdlen == 4u) {
            uint32_t ip_be = 0u;
            memcpy(&ip_be, dns + rdata, 4u);
            *out_ipv4_be = ip_be;
            *out_ancount = ancount;
            return 0;
        }
        off = rdata + (size_t)rdlen;
    }
    return -9;
}

static inline size_t enuma_pdp_build_http_get_req(char *out, size_t cap,
                                                  const char *host, const char *path)
{
    if (!out || cap == 0u || !host || !path) return 0u;
    const char *p1 = "GET ";
    const char *p2 = " HTTP/1.1\r\nHost: ";
    const char *p3 = "\r\nUser-Agent: enuma-pdp/1\r\nConnection: close\r\n\r\n";
    size_t l1 = strlen(p1);
    size_t lp = strlen(path);
    size_t l2 = strlen(p2);
    size_t lh = strlen(host);
    size_t l3 = strlen(p3);
    size_t total = l1 + lp + l2 + lh + l3;
    if (total + 1u > cap) return 0u;
    size_t o = 0u;
    memcpy(out + o, p1, l1); o += l1;
    memcpy(out + o, path, lp); o += lp;
    memcpy(out + o, p2, l2); o += l2;
    memcpy(out + o, host, lh); o += lh;
    memcpy(out + o, p3, l3); o += l3;
    out[o] = '\0';
    return o;
}

static inline uint32_t enuma_pdp_check_http_200(const uint8_t *buf, size_t len)
{
    if (!buf || len < 12u) return 0u;
    if (memcmp(buf, "HTTP/1.", 7u) != 0) return 0u;
    if (buf[7] != '0' && buf[7] != '1') return 0u;
    if (buf[8] != ' ') return 0u;
    if (buf[9] < '0' || buf[9] > '9' ||
        buf[10] < '0' || buf[10] > '9' ||
        buf[11] < '0' || buf[11] > '9') {
        return 0u;
    }
    return (uint32_t)(buf[9] - '0') * 100u +
           (uint32_t)(buf[10] - '0') * 10u +
           (uint32_t)(buf[11] - '0');
}

static inline int enuma_pdp_build_tls_client_hello(uint8_t *out, size_t cap,
                                                   size_t *out_len, const char *sni)
{
    if (!out || !out_len || !sni) return -1;
    size_t sni_len = strlen(sni);
    if (sni_len == 0u || sni_len > 253u) return -1;

    /* Extensions:
     * 1) SNI (0x0000): 4 + (2 + 1 + 2 + sni_len)
     * 2) supported_groups (0x000A): x25519 (0x001D), secp256r1 (0x0017) -> 4 + 6 = 10
     * 3) ec_point_formats (0x000B): uncompressed (0) -> 4 + 2 = 6
     * 4) signature_algorithms (0x000D): 4 algs -> 4 + 10 = 14
     */
    size_t sni_ext_body = 2u + 1u + 2u + sni_len;
    size_t ext_len = (4u + sni_ext_body) + 10u + 6u + 14u;
    /* ClientHello body:
     * version(2) + random(32) + session_id_len(1) + cipher_suites_len(2) + 4*2(8)
     * + comp_methods_len(1) + comp_null(1) + ext_total_len(2) + ext_len
     */
    size_t ch_body_len = 2u + 32u + 1u + 2u + 8u + 1u + 1u + 2u + ext_len;
    size_t hs_len = 4u + ch_body_len;
    size_t total_len = 5u + hs_len;
    if (total_len > cap) return -2;

    size_t o = 0u;
    /* TLS Record Header: Handshake (0x16), TLS 1.0 legacy record version (0x03 0x01) */
    out[o++] = 0x16u;
    out[o++] = 0x03u;
    out[o++] = 0x01u;
    out[o++] = (uint8_t)((hs_len >> 8) & 0xFFu);
    out[o++] = (uint8_t)(hs_len & 0xFFu);

    /* Handshake Header: ClientHello (0x01) */
    out[o++] = 0x01u;
    out[o++] = (uint8_t)((ch_body_len >> 16) & 0xFFu);
    out[o++] = (uint8_t)((ch_body_len >> 8) & 0xFFu);
    out[o++] = (uint8_t)(ch_body_len & 0xFFu);

    /* ClientHello Version: TLS 1.2 (0x03 0x03) */
    out[o++] = 0x03u;
    out[o++] = 0x03u;

    /* 32-byte deterministic non-zero Random (probe only, not used for session keys) */
    for (uint32_t i = 0u; i < 32u; ++i) {
        out[o++] = (uint8_t)(0x45u ^ (i * 0x1Du + 0x07u));
    }

    /* Session ID length = 0 */
    out[o++] = 0x00u;

    /* Cipher Suites (4 suites = 8 bytes) */
    out[o++] = 0x00u;
    out[o++] = 0x08u;
    out[o++] = 0xC0u; out[o++] = 0x2Fu; /* TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256 */
    out[o++] = 0xC0u; out[o++] = 0x2Bu; /* TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 */
    out[o++] = 0x00u; out[o++] = 0x9Cu; /* TLS_RSA_WITH_AES_128_GCM_SHA256 */
    out[o++] = 0x00u; out[o++] = 0x2Fu; /* TLS_RSA_WITH_AES_128_CBC_SHA */

    /* Compression Methods: 1 byte, null (0x00) */
    out[o++] = 0x01u;
    out[o++] = 0x00u;

    /* Extensions total length */
    out[o++] = (uint8_t)((ext_len >> 8) & 0xFFu);
    out[o++] = (uint8_t)(ext_len & 0xFFu);

    /* Extension 1: SNI (0x0000) */
    out[o++] = 0x00u; out[o++] = 0x00u;
    out[o++] = (uint8_t)((sni_ext_body >> 8) & 0xFFu);
    out[o++] = (uint8_t)(sni_ext_body & 0xFFu);
    size_t sni_list_len = 1u + 2u + sni_len;
    out[o++] = (uint8_t)((sni_list_len >> 8) & 0xFFu);
    out[o++] = (uint8_t)(sni_list_len & 0xFFu);
    out[o++] = 0x00u; /* host_name */
    out[o++] = (uint8_t)((sni_len >> 8) & 0xFFu);
    out[o++] = (uint8_t)(sni_len & 0xFFu);
    memcpy(out + o, sni, sni_len);
    o += sni_len;

    /* Extension 2: supported_groups (0x000A) */
    out[o++] = 0x00u; out[o++] = 0x0Au;
    out[o++] = 0x00u; out[o++] = 0x06u;
    out[o++] = 0x00u; out[o++] = 0x04u;
    out[o++] = 0x00u; out[o++] = 0x1Du; /* x25519 */
    out[o++] = 0x00u; out[o++] = 0x17u; /* secp256r1 */

    /* Extension 3: ec_point_formats (0x000B) */
    out[o++] = 0x00u; out[o++] = 0x0Bu;
    out[o++] = 0x00u; out[o++] = 0x02u;
    out[o++] = 0x01u;
    out[o++] = 0x00u; /* uncompressed */

    /* Extension 4: signature_algorithms (0x000D) */
    out[o++] = 0x00u; out[o++] = 0x0Du;
    out[o++] = 0x00u; out[o++] = 0x0Au;
    out[o++] = 0x00u; out[o++] = 0x08u;
    out[o++] = 0x04u; out[o++] = 0x03u; /* ecdsa_secp256r1_sha256 */
    out[o++] = 0x08u; out[o++] = 0x04u; /* rsa_pss_rsae_sha256 */
    out[o++] = 0x04u; out[o++] = 0x01u; /* rsa_pkcs1_sha256 */
    out[o++] = 0x02u; out[o++] = 0x01u; /* rsa_pkcs1_sha1 */

    *out_len = o;
    return 0;
}

static inline int enuma_pdp_check_tls_server_hello(const uint8_t *buf, size_t len)
{
    if (!buf || len < 6u) return 0;
    if (buf[0] != 0x16u) return 0; /* Handshake */
    if (buf[1] != 0x03u) return 0; /* SSL/TLS major 3 */
    if (buf[2] < 0x01u || buf[2] > 0x03u) return 0;
    size_t rec_len = ((size_t)buf[3] << 8) | (size_t)buf[4];
    if (rec_len < 1u || rec_len > 18432u) return 0;
    if (buf[5] != 0x02u) return 0; /* ServerHello */
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_BB_PDP_CORE_H */
