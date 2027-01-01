/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Minimal SpringBoard status bar cellular RAT hook for enuma SDX55M.
 * Reads kernel read-only sysctl hw.enuma_bb_rat (12=NR5G, 8=LTE, 0=none)
 * and promotes LTE/4G types to 5G when truly registered on 5G NR SA,
 * while preserving 4G/LTE/no-service untouched.
 *
 * ZERO PII, ZERO disk I/O: logs only one-time hook initialization status.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/sysctl.h>

typedef void *enuma_objc_id;
typedef void *enuma_objc_class;
typedef void *enuma_objc_sel;
typedef void *enuma_objc_method;
typedef void (*enuma_objc_imp)(void);

extern enuma_objc_class objc_getClass(const char *name);
extern enuma_objc_sel sel_registerName(const char *str);
extern enuma_objc_method class_getInstanceMethod(enuma_objc_class cls, enuma_objc_sel name);
extern enuma_objc_imp method_setImplementation(enuma_objc_method m, enuma_objc_imp imp);

static void (*g_orig_set_data_network_type)(enuma_objc_id, enuma_objc_sel, unsigned long) = NULL;
static unsigned long (*g_orig_get_data_network_type)(enuma_objc_id, enuma_objc_sel) = NULL;
static enuma_objc_id (*g_orig_string_for_cellular_type)(enuma_objc_id, enuma_objc_sel, long) = NULL;

static void enuma_sb_log(const char *msg)
{
    if (!msg) {
        return;
    }
    size_t len = strlen(msg);
    (void)sysctlbyname("hw.unixnu_console_log", NULL, NULL, (void *)msg, len);
}

static int32_t enuma_read_bb_rat(void)
{
    int32_t rat = 0;
    size_t sz = sizeof(rat);
    if (sysctlbyname("hw.enuma_bb_rat", &rat, &sz, NULL, 0) != 0 || sz != sizeof(rat)) {
        return 0;
    }
    return rat;
}

static void hook_set_data_network_type(enuma_objc_id self, enuma_objc_sel _cmd, unsigned long type)
{
    if (type >= 6UL && type <= 9UL && enuma_read_bb_rat() == 12) {
        type = 11UL; /* STTelephonyDataNetworkType5G */
    }
    if (g_orig_set_data_network_type != NULL) {
        g_orig_set_data_network_type(self, _cmd, type);
    }
}

static unsigned long hook_get_data_network_type(enuma_objc_id self, enuma_objc_sel _cmd)
{
    unsigned long type = 0;
    if (g_orig_get_data_network_type != NULL) {
        type = g_orig_get_data_network_type(self, _cmd);
    }
    if (type >= 6UL && type <= 9UL && enuma_read_bb_rat() == 12) {
        type = 11UL; /* STTelephonyDataNetworkType5G */
    }
    return type;
}

static enuma_objc_id hook_string_for_cellular_type(enuma_objc_id self, enuma_objc_sel _cmd, long type)
{
    if (type >= 5L && type <= 9L && enuma_read_bb_rat() == 12) {
        type = 10L; /* UIKitCore _UIStatusBarCellularItem 5G */
    }
    if (g_orig_string_for_cellular_type != NULL) {
        return g_orig_string_for_cellular_type(self, _cmd, type);
    }
    return NULL;
}

static int install_hook(const char *cls_name, const char *sel_name, enuma_objc_imp new_imp, enuma_objc_imp *orig_out)
{
    enuma_objc_class cls = objc_getClass(cls_name);
    if (cls == NULL) {
        return 0;
    }
    enuma_objc_sel sel = sel_registerName(sel_name);
    enuma_objc_method m = class_getInstanceMethod(cls, sel);
    if (m == NULL) {
        return 0;
    }
    *orig_out = method_setImplementation(m, new_imp);
    return 1;
}

__attribute__((constructor))
static void enuma_bb_sb_hook_init(void)
{
    int h1 = install_hook(
        "STMutableTelephonyStatusDomainSIMInfo",
        "setDataNetworkType:",
        (enuma_objc_imp)hook_set_data_network_type,
        (enuma_objc_imp *)&g_orig_set_data_network_type);
    int h2 = install_hook(
        "STTelephonyStatusDomainSIMInfo",
        "dataNetworkType",
        (enuma_objc_imp)hook_get_data_network_type,
        (enuma_objc_imp *)&g_orig_get_data_network_type);
    int h3 = install_hook(
        "_UIStatusBarCellularItem",
        "_stringForCellularType:",
        (enuma_objc_imp)hook_string_for_cellular_type,
        (enuma_objc_imp *)&g_orig_string_for_cellular_type);
    if (h1 || h2 || h3) {
        enuma_sb_log("[enuma-bb-sb-hook] installed 5G RAT status bar hook\n");
    }
}
