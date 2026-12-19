#!/usr/bin/env python3
"""Rebuild the candidate's existing platform-console dispatch."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "pexpert/arm/pe_init.c"
PATCH = BASE / "patches/xnu/native-dt-panic-region.patch"
RECIPE = DEVICE / "candidates/bootprogress-20261125/build-full.py"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


PANIC_FASTBOOT_HELPERS = """
/*
 * Unattended early-panic safety defense (default ON; disable with enuma-panic-fastboot=0).
 * Pre-maps Qualcomm IMEM restart-reason + MPM_PS_HOLD at early VM init and consumes
 * the lock-free 8 KiB PM8150 PON SPMI pre-mapping published by EnumaUsbCdc so that
 * even a panic with interrupts disabled and no heap/IOKit can cleanly wait ~3s,
 * write PON_SOFT_RB_SPARE + IMEM bootloader magic with zero allocation, and reset into fastboot.
 */
#define ENUMA_IMEM_PHYS               0x146BF000ULL
#define ENUMA_IMEM_SIZE               0x00001000u
#define ENUMA_IMEM_RESTART_REASON_OFF 0x65Cu
#define ENUMA_IMEM_BOOTLOADER_MAGIC   0x77665500u
#define ENUMA_MPM_PSHOLD_PHYS         0x0C264000ULL
#define ENUMA_SCM_HALT_PMIC_ARB       0xC2000901ULL
#define ENUMA_PSCI_SYSTEM_RESET       0x84000009ULL
#define ENUMA_SPMI_OP_EXT_WRITEL      0u
#define ENUMA_SPMI_OP_EXT_READL       1u
#define ENUMA_PON_REASON_MASK         0xFEu
#define ENUMA_SPMI_PANIC_POLLS        20000u

struct enuma_panic_spmi_premap {
	volatile uint32_t *obs_page;   /* single 4 KiB page containing OBSRVR[apid] */
	volatile uint32_t *chnl_page;  /* single 4 KiB page containing CHNLS[apid] */
	uint32_t obs_off;              /* byte offset of OBSRVR[apid] within obs_page (0..0xF80) */
	uint16_t apid;                 /* matched SPMI APID for PM8150 PON (PPID 0x008) */
	uint8_t  reg_off;              /* PON_SOFT_RB_SPARE (0x8F) */
	uint8_t  magic_val;            /* PON_REASON_BOOTLOADER (0x04 = 2 << 1) */
	volatile uint32_t ready;       /* published with __ATOMIC_RELEASE last */
};

extern struct enuma_panic_spmi_premap enuma_panic_spmi_premap;
struct enuma_panic_spmi_premap enuma_panic_spmi_premap = { 0 };

static volatile uint32_t *enuma_panic_imem_reason = NULL;
static volatile uint32_t *enuma_panic_pshold_reg = NULL;
static uint32_t enuma_panic_fastboot_enabled = 1u;

static void
enuma_panic_fastboot_init(void)
{
	uint32_t mode = 1u;
	vm_offset_t imem_va = 0;
	vm_offset_t pshold_va = 0;

	if (PE_parse_boot_argn("enuma-panic-fastboot", &mode, sizeof(mode)) && mode == 0u) {
		enuma_panic_fastboot_enabled = 0u;
		return;
	}
	enuma_panic_fastboot_enabled = 1u;
	imem_va = ml_io_map(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE);
	if (imem_va != 0) {
		enuma_panic_imem_reason = (volatile uint32_t *)(imem_va + ENUMA_IMEM_RESTART_REASON_OFF);
	}
	pshold_va = ml_io_map(ENUMA_MPM_PSHOLD_PHYS, 0x1000u);
	if (pshold_va != 0) {
		enuma_panic_pshold_reg = (volatile uint32_t *)pshold_va;
	}
}

static void
enuma_panic_busy_wait_secs(uint64_t secs)
{
	uint64_t freq = 0, start = 0, now = 0, target = 0;

	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
	if (freq == 0) {
		freq = 19200000ULL;
	}
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(start));
	target = start + freq * secs;
	do {
		__asm__ volatile("yield; isb; mrs %0, cntpct_el0" : "=r"(now));
	} while ((int64_t)(now - target) < 0);
}

static void
enuma_panic_spmi_write_pon_magic(void)
{
	volatile uint32_t *obs;
	volatile uint32_t *chnl;
	uint32_t obs_off;
	uint8_t reg_off;
	uint8_t magic;
	uint8_t cur = 0u;
	uint8_t next;
	uint32_t i;

	if (__atomic_load_n(&enuma_panic_spmi_premap.ready, __ATOMIC_ACQUIRE) != 1u) {
		return;
	}
	obs = enuma_panic_spmi_premap.obs_page;
	chnl = enuma_panic_spmi_premap.chnl_page;
	obs_off = enuma_panic_spmi_premap.obs_off;
	reg_off = enuma_panic_spmi_premap.reg_off;
	magic = enuma_panic_spmi_premap.magic_val;
	if (chnl == NULL) {
		return;
	}

	/* Read-modify-write PON_SOFT_RB_SPARE preserving bit 0 when observer is mapped. */
	if (obs != NULL && obs_off <= 0xF80u && (obs_off & 0x3u) == 0u) {
		volatile uint32_t *ob = obs + (obs_off / 4u);
		ob[0] = (ENUMA_SPMI_OP_EXT_READL << 27) | ((uint32_t)reg_off << 4);
		__asm__ volatile("dsb sy" ::: "memory");
		for (i = 0u; i < ENUMA_SPMI_PANIC_POLLS; ++i) {
			uint32_t st = ob[2];
			if (st & 1u) {
				if ((st & 0x0Eu) == 0u) {
					cur = (uint8_t)(ob[6] & 0xFFu);
				}
				break;
			}
			__asm__ volatile("yield");
		}
	}

	next = (uint8_t)((cur & (uint8_t)~ENUMA_PON_REASON_MASK) | (magic & ENUMA_PON_REASON_MASK));
	chnl[4] = (uint32_t)next;
	__asm__ volatile("dsb sy" ::: "memory");
	chnl[0] = (ENUMA_SPMI_OP_EXT_WRITEL << 27) | ((uint32_t)reg_off << 4);
	__asm__ volatile("dsb sy" ::: "memory");
	for (i = 0u; i < ENUMA_SPMI_PANIC_POLLS; ++i) {
		if (chnl[2] & 1u) {
			break;
		}
		__asm__ volatile("yield");
	}
}

extern void enuma_panic_fastboot_reboot(void);
void
enuma_panic_fastboot_reboot(void)
{
	static volatile uint32_t in_progress = 0u;

	if (!enuma_panic_fastboot_enabled) {
		return;
	}
	if (__atomic_exchange_n(&in_progress, 1u, __ATOMIC_ACQ_REL) != 0u) {
		for (;;) {
			__asm__ volatile("wfe");
		}
	}

	/* 1. Hold panic context on screen/serial for ~3s using pure ARM64 arch timer. */
	enuma_panic_busy_wait_secs(3ULL);

	/* 2. Zero-allocation PMIC PON_SOFT_RB_SPARE write via pre-mapped SPMI page. */
	enuma_panic_spmi_write_pon_magic();

	/* 3. Write fastboot magic into pre-mapped IMEM + 0x65C (single-page fallback only if ultra-early). */
	if (enuma_panic_imem_reason == NULL) {
		vm_offset_t imem_va = ml_io_map(ENUMA_IMEM_PHYS, ENUMA_IMEM_SIZE);
		if (imem_va != 0) {
			enuma_panic_imem_reason = (volatile uint32_t *)(imem_va + ENUMA_IMEM_RESTART_REASON_OFF);
		}
	}
	if (enuma_panic_imem_reason != NULL) {
		*enuma_panic_imem_reason = ENUMA_IMEM_BOOTLOADER_MAGIC;
		__asm__ volatile("dsb sy; isb" ::: "memory");
	}

	/* 4. Halt PMIC arbiter + deassert MPM_PS_HOLD + PSCI 0.2 SYSTEM_RESET via smc #0. */
	{
		register uint64_t x0 __asm__("x0") = ENUMA_SCM_HALT_PMIC_ARB;
		register uint64_t x1 __asm__("x1") = 1ULL;
		register uint64_t x2 __asm__("x2") = 0ULL;
		__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2)
		                 :: "x3", "x4", "x5", "x6", "x7", "x8", "x9",
		                    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	}
	if (enuma_panic_pshold_reg == NULL) {
		vm_offset_t pshold_va = ml_io_map(ENUMA_MPM_PSHOLD_PHYS, 0x1000u);
		if (pshold_va != 0) {
			enuma_panic_pshold_reg = (volatile uint32_t *)pshold_va;
		}
	}
	if (enuma_panic_pshold_reg != NULL) {
		*enuma_panic_pshold_reg = 0u;
		__asm__ volatile("dsb sy; isb" ::: "memory");
		enuma_panic_busy_wait_secs(1ULL);
	}
	{
		register uint64_t x0 __asm__("x0") = ENUMA_PSCI_SYSTEM_RESET;
		__asm__ volatile("smc #0" : "+r"(x0)
		                 :: "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
		                    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	}
	for (;;) {
		__asm__ volatile("wfe");
	}
}

"""


def stage_panic_fastboot(text):
    decl_anchor = "void\nPE_init_platform(boolean_t vm_initialized, void *args)\n{"
    init_anchor = "\t} else {\n\t\tpe_arm_init_interrupts(args);\n\t\tpe_arm_init_debug(args);\n\t}"
    if text.count(decl_anchor) != 1:
        raise ValueError("PE_init_platform anchor differs in pe_init.c")
    if text.count(init_anchor) != 1:
        raise ValueError("vm_initialized branch anchor differs in pe_init.c")
    text = text.replace(decl_anchor, PANIC_FASTBOOT_HELPERS + decl_anchor, 1)
    return text.replace(
        init_anchor,
        "\t} else {\n\t\tpe_arm_init_interrupts(args);\n\t\tpe_arm_init_debug(args);\n\t\tenuma_panic_fastboot_init();\n\t}",
        1,
    )


def command(headers, source, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kernel = load("enuma_kernel_objects", DEVICE / "scripts/rebuild-kernel-objects-20261202.py")
    common = load("enuma_compiler_flags", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py")
    xnu = headers / "source"
    objroot = headers / "build/ios-obj"
    fakeroot = headers / "fakeroot"
    definitions = [value for value in common.KERNEL_DEFINES if value != "IOASSERT=1"]
    for before, added in (("SOCKETS", None), ("CRYPTO_SHA2", "CRYPTO"),
                          ("IOKITSTATS", "IOKITCPP"), ("CONFIG_ZLEAKS", "MACH_ASSERT")):
        index = definitions.index(before)
        definitions.insert(index + (added is None), added or "NETWORKING")
    argv = [str(core.CLANG), "--no-default-config", "-xc", str(source), "-o", str(output),
            *kernel.COMMON_FLAGS, f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
            "-fsanitize=signed-integer-overflow", *common.define_flags(common.DEFINES[:1]),
            "-arch", "arm64", *common.define_flags(common.DEFINES[1:]), "-U",
            "ARM_LARGE_MEMORY", "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
            *common.define_flags(definitions[:1]), "-mkernel", "-O2", "-mios-version-min=17.0",
            *common.define_flags(definitions[1:-3]), *kernel.PRE_WARNINGS,
            *common.define_flags(definitions[-3:]), "-include", "meta_features.h",
            *common.define_flags(("PEXPERT_KERNEL_PRIVATE",)), *kernel.WARNINGS,
            "-D", "XNU_DT_PANIC_REGION=1", "-Wno-shorten-64-to-32", "-Wno-sign-conversion",
            "-I", ".", "-I", str(xnu / "pexpert")]
    for part in ("pexpert", "osfmk", "bsd", "libkern", "iokit", "libsa", "security", "san"):
        argv.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", fakeroot / "usr/local/include/kernel",
                 fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        argv.extend(("-I", str(path)))
    argv.extend(("-Wno-missing-designated-field-initializers", "-Wno-unused-but-set-global",
                 "--target=arm64-apple-ios17.0.0", "-DXNU_NATIVE_LEGACY_DISPLAY=1",
                 "-I", str(RECIPE.parent), "-iquote", str(xnu / "pexpert/arm"),
                 "-MD", "-MF", str(output.with_suffix(".d"))))
    argv.extend(core.stable_flags(output.parent))
    return objroot / "DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT", argv


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    recipe = load("enuma_console_recipe", RECIPE)
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "pexpert/arm/pe_init.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1",
                    "-i", str(PATCH)], cwd=source_tree, check=True)
    source.write_text(stage_panic_fastboot(recipe.pe_source(source.read_text())))
    cwd, argv = command(header_dir, source, output / "pe_init.o")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
