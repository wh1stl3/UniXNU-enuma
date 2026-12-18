// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "EnumaLastHangCore.h"
#include "../EnumaRamoopsCore.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    /* 1. Record fits comfortably inside 64 KiB slot and does not overlap console ramoops. */
    assert(sizeof(struct enuma_lasthang_record) <= ENUMA_LASTHANG_SIZE);
    assert(ENUMA_LASTHANG_PHYS >= ENUMA_RAMOOPS_BASE + ENUMA_RAMOOPS_CONSOLE);
    assert(ENUMA_LASTHANG_PHYS + ENUMA_LASTHANG_SIZE <= ENUMA_RAMOOPS_BASE + ENUMA_RAMOOPS_RESERVE);

    /* 2. Seal & verify roundtrip + tamper detection. */
    static struct enuma_lasthang_record rec;
    memset(&rec, 0, sizeof(rec));
    rec.uptime_ns = 123456789000ULL;
    rec.cpu_id = 3ULL;
    rec.pc = 0xfffffff00c123456ULL;
    rec.lr = 0xfffffff00c654321ULL;
    rec.hw_valid = 1u;
    rec.hw_rbbm = 0x48b60885u;
    rec.hw_ib1_init = 564u;
    rec.hw_ib1_rem = 262u;

    /* 3. Lockless klog tail extraction across circular wrap with NUL skipping. */
    char ring[32];
    memset(ring, 0, sizeof(ring));
    memcpy(ring + 24, "ABCDEFGH", 8);
    memcpy(ring + 0, "123456", 6);
    rec.klog_len = enuma_lasthang_copy_klog_tail(ring, 32u, 6u, rec.klog, ENUMA_LASTHANG_KLOG_CAP);
    assert(rec.klog_len == 14u);
    assert(memcmp(rec.klog, "ABCDEFGH123456", 14) == 0);

    enuma_lasthang_seal(&rec, ENUMA_LH_REASON_OOB_FASTBOOT);
    assert(enuma_lasthang_verify(&rec));

    /* Corrupt one payload byte -> verify MUST reject. */
    rec.hw_rbbm ^= 1u;
    assert(!enuma_lasthang_verify(&rec));
    rec.hw_rbbm ^= 1u;
    assert(enuma_lasthang_verify(&rec));

    /* Clear magic after early-boot capture -> verify MUST reject. */
    rec.magic = 0u;
    assert(!enuma_lasthang_verify(&rec));

    printf("PASS test_lasthang (record=%zu bytes, slot=%u bytes, phys=0x%llx)\n",
           sizeof(rec), ENUMA_LASTHANG_SIZE, (unsigned long long)ENUMA_LASTHANG_PHYS);
    return 0;
}
