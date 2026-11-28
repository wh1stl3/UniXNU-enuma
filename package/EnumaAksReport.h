/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026, UniXNU contributors. All rights reserved. */
#ifndef ENUMA_AKS_REPORT_H
#define ENUMA_AKS_REPORT_H

#include <stdint.h>

/* One-shot AppleKeyStore probe report for the diagnostic page fixed row.
 * enuma_keystore_probe() is the only writer: it fills every field, then
 * stores observed with release ordering. The panel refresh is the only
 * reader and loads observed with acquire before reading the other fields.
 * observed == 0 means the probe did not run (sheng-aks gate or the boot
 * never reached the hook); a run that failed at an earlier step still has
 * observed == 1 and shows the step values. */
struct enuma_aks_report {
	uint32_t observed;
	int32_t reg;
	int32_t published;
	int32_t matched;
	char klass[32];
	char id[17];
};

#ifdef __cplusplus
extern "C" {
#endif
extern struct enuma_aks_report enuma_aks_report;
#ifdef __cplusplus
}
#endif

#endif
