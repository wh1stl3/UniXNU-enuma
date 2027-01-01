#include <stdint.h>

struct enuma_bp_display_sample;

volatile uint32_t native_touch_hid_reports;

__attribute__((noreturn)) void native_legacy_display_probe(void)
{
    __builtin_trap();
}

__attribute__((noreturn)) void native_legacy_display_late_probe(void)
{
    __builtin_trap();
}

__attribute__((noreturn)) void enuma_hid_standin_start(void)
{
    __builtin_trap();
}

__attribute__((noreturn)) void enuma_bp_display_sample(struct enuma_bp_display_sample *sample)
{
    (void)sample;
    __builtin_trap();
}

__attribute__((noreturn)) unsigned enuma_hid_digitizer_sample(void)
{
    __builtin_trap();
}

__attribute__((noreturn)) int enuma_torch_set(int level)
{
    (void)level;
    __builtin_trap();
}

__attribute__((noreturn)) void enuma_boot_timing_mark_now(unsigned id)
{
    (void)id;
    __builtin_trap();
}

__attribute__((noreturn)) int enuma_bb_get_boot_manifest_hash_hex(char *out, unsigned long cap)
{
    (void)out;
    (void)cap;
    __builtin_trap();
}
