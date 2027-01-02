#!/usr/bin/env python3
"""Rebuild candidate vm_apple_protect.o with the reference decrypt-err fix."""

import argparse
import importlib.util
import os
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "osfmk/vm/vm_apple_protect.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("VM apple_protect source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text, diag_level=1):
    # Always export lockless PROF_FP counters + configurable read-ahead cluster (enuma-ap-cluster=131072 default).
    text = replace_once(
        text,
        "int apple_protect_pager_data_request_debug = 0;\n",
        "int apple_protect_pager_data_request_debug = 0;\n"
        "extern boolean_t PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);\n"
        "extern uint64_t mach_absolute_time(void);\n"
        "extern void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *result);\n"
        "volatile uint64_t enuma_fp_req_count = 0ULL;\n"
        "volatile uint64_t enuma_fp_req_pages = 0ULL;\n"
        "volatile uint64_t enuma_fp_cluster_pages = 0ULL;\n"
        "volatile uint64_t enuma_fp_fault_us = 0ULL;\n"
        "volatile uint64_t enuma_fp_cs_us = 0ULL;\n"
        "static uint32_t\n"
        "enuma_ap_seq_enabled(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint val = __atomic_load_n(&cached, __ATOMIC_RELAXED);\n"
        "\tif (__improbable(val < 0)) {\n"
        "\t\tuint32_t arg = 1u;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-ap-seq\", &arg, sizeof(arg));\n"
        "\t\tval = (arg != 0u) ? 1 : 0;\n"
        "\t\t__atomic_store_n(&cached, val, __ATOMIC_RELAXED);\n"
        "\t}\n"
        "\treturn (uint32_t)val;\n"
        "}\n"
        "static uint32_t\n"
        "enuma_ap_cluster_bytes(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint val = __atomic_load_n(&cached, __ATOMIC_RELAXED);\n"
        "\tif (__improbable(val < 0)) {\n"
        "\t\tuint32_t arg = 131072u;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-ap-cluster\", &arg, sizeof(arg));\n"
        "\t\tif (arg > 262144u) {\n"
        "\t\t\targ = 262144u;\n"
        "\t\t}\n"
        "\t\targ &= ~(uint32_t)(PAGE_SIZE - 1u);\n"
        "\t\tval = (int)arg;\n"
        "\t\t__atomic_store_n(&cached, val, __ATOMIC_RELAXED);\n"
        "\t}\n"
        "\treturn (uint32_t)val;\n"
        "}\n"
        "static uint32_t\n"
        "enuma_ap_prefill_bytes(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint val = __atomic_load_n(&cached, __ATOMIC_RELAXED);\n"
        "\tif (__improbable(val < 0)) {\n"
        "\t\tuint32_t arg = 32768u;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-ap-prefill\", &arg, sizeof(arg));\n"
        "\t\tif (arg > 131072u) {\n"
        "\t\t\targ = 131072u;\n"
        "\t\t}\n"
        "\t\targ &= ~(uint32_t)(PAGE_SIZE - 1u);\n"
        "\t\tval = (int)arg;\n"
        "\t\t__atomic_store_n(&cached, val, __ATOMIC_RELAXED);\n"
        "\t}\n"
        "\treturn (uint32_t)val;\n"
        "}\n"
        "static uint32_t\n"
        "enuma_ap_adaptive_enabled(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint val = __atomic_load_n(&cached, __ATOMIC_RELAXED);\n"
        "\tif (__improbable(val < 0)) {\n"
        "\t\tuint32_t arg = 1u;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-ap-adaptive\", &arg, sizeof(arg));\n"
        "\t\tval = (arg != 0u) ? 1 : 0;\n"
        "\t\t__atomic_store_n(&cached, val, __ATOMIC_RELAXED);\n"
        "\t}\n"
        "\treturn (uint32_t)val;\n"
        "}\n"
        "static uint64_t enuma_ap_req_no = 0ULL;\n"
        "static uint64_t enuma_ap_setup_no = 0ULL;\n"
        "static vm_object_offset_t enuma_ap_last_end = 0;\n"
        "static uint32_t enuma_ap_seq_streak = 0u;\n")
    text = replace_once(
        text,
        "\tfault_info.lo_offset += pager->backing_offset;\n"
        "\tfault_info.hi_offset += pager->backing_offset;\n",
        "\tfault_info.lo_offset += pager->backing_offset;\n"
        "\tfault_info.hi_offset += pager->backing_offset;\n"
        "\t__atomic_add_fetch(&enuma_fp_req_count, 1ULL, __ATOMIC_RELAXED);\n"
        "\t__atomic_add_fetch(&enuma_fp_req_pages, (uint64_t)(length / PAGE_SIZE), __ATOMIC_RELAXED);\n"
        "\tuint32_t _enuma_eff_pf = enuma_ap_prefill_bytes();\n"
        "\t{\n"
        "\t\tuint32_t cl_bytes = enuma_ap_cluster_bytes();\n"
        "\t\tif (enuma_ap_adaptive_enabled() != 0u && offset >= pager->crypto_start && offset < pager->crypto_end) {\n"
        "\t\t\tconst vm_object_offset_t req_abs = pager->backing_offset + offset;\n"
        "\t\t\tconst vm_object_offset_t prev_end = __atomic_load_n(&enuma_ap_last_end, __ATOMIC_RELAXED);\n"
        "\t\t\tuint32_t streak = 0u;\n"
        "\t\t\tif (prev_end != 0 && req_abs >= prev_end && (req_abs - prev_end) <= (vm_object_offset_t)(2u * PAGE_SIZE)) {\n"
        "\t\t\t\tstreak = __atomic_add_fetch(&enuma_ap_seq_streak, 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t} else {\n"
        "\t\t\t\t__atomic_store_n(&enuma_ap_seq_streak, 0u, __ATOMIC_RELAXED);\n"
        "\t\t\t}\n"
        "\t\t\tuint32_t adp_cl = 32768u;\n"
        "\t\t\tuint32_t adp_pf = 8192u;\n"
        "\t\t\tif (streak >= 3u) { adp_cl = 131072u; adp_pf = 32768u; }\n"
        "\t\t\telse if (streak >= 1u) { adp_cl = 65536u; adp_pf = 16384u; }\n"
        "\t\t\tif (adp_cl < cl_bytes) cl_bytes = adp_cl;\n"
        "\t\t\tif (adp_pf < _enuma_eff_pf) _enuma_eff_pf = adp_pf;\n"
        "\t\t\t__atomic_store_n(&enuma_ap_last_end, req_abs + (vm_object_offset_t)cl_bytes, __ATOMIC_RELAXED);\n"
        "\t\t}\n"
        "\t\tif (cl_bytes > PAGE_SIZE && offset >= pager->crypto_start && offset < pager->crypto_end) {\n"
        "\t\t\tconst vm_object_offset_t req_start = pager->backing_offset + offset;\n"
        "\t\t\tconst vm_object_offset_t crypt_hi = pager->backing_offset + pager->crypto_end;\n"
        "\t\t\tconst vm_object_offset_t want_hi = req_start + (vm_object_offset_t)cl_bytes;\n"
        "\t\t\tconst vm_object_offset_t cap_hi = (want_hi < crypt_hi) ? want_hi : crypt_hi;\n"
        "\t\t\tif (cap_hi > fault_info.hi_offset) {\n"
        "\t\t\t\tfault_info.hi_offset = cap_hi;\n"
        "\t\t\t}\n"
        "\t\t\tconst vm_object_size_t eff_cl = cap_hi - req_start;\n"
        "\t\t\tif (eff_cl > PAGE_SIZE) {\n"
        "\t\t\t\t__atomic_add_fetch(&enuma_fp_cluster_pages, (uint64_t)(eff_cl / PAGE_SIZE), __ATOMIC_RELAXED);\n"
        "\t\t\t}\n"
        "\t\t\tif (fault_info.cluster_size < (vm_size_t)cl_bytes) {\n"
        "\t\t\t\tfault_info.cluster_size = (vm_size_t)cl_bytes;\n"
        "\t\t\t}\n"
        "\t\t\tif (enuma_ap_seq_enabled() != 0u) {\n"
        "\t\t\t\tfault_info.behavior = VM_BEHAVIOR_SEQUENTIAL;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n")
    text = replace_once(
        text,
        "\tupl_size = length;\n"
        "\tupl_flags =\n",
        "\tupl_size = length;\n"
        "\t{\n"
        "\t\tconst uint32_t pf_bytes = _enuma_eff_pf;\n"
        "\t\tif (pf_bytes > upl_size && offset >= pager->crypto_start && offset < pager->crypto_end) {\n"
        "\t\t\tconst vm_object_offset_t remain = pager->crypto_end - offset;\n"
        "\t\t\tconst vm_object_size_t want = (remain < (vm_object_offset_t)pf_bytes) ? remain : (vm_object_offset_t)pf_bytes;\n"
        "\t\t\tconst upl_size_t aligned_want = (upl_size_t)(want & ~(vm_object_size_t)(PAGE_SIZE - 1u));\n"
        "\t\t\tif (aligned_want > upl_size) {\n"
        "\t\t\t\tupl_size = aligned_want;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tupl_flags =\n")
    text = replace_once(
        text,
        "\tupl_pl = UPL_GET_INTERNAL_PAGE_LIST(upl);\n"
        "\tpl_count = length / PAGE_SIZE;\n"
        "\tfor (cur_offset = 0;\n"
        "\t    retval == KERN_SUCCESS && cur_offset < length;\n"
        "\t    cur_offset += PAGE_SIZE) {\n",
        "\tupl_pl = UPL_GET_INTERNAL_PAGE_LIST(upl);\n"
        "\tpl_count = upl->u_size / PAGE_SIZE;\n"
        "\tfor (cur_offset = 0;\n"
        "\t    retval == KERN_SUCCESS && cur_offset < upl->u_size;\n"
        "\t    cur_offset += PAGE_SIZE) {\n")
    text = replace_once(
        text,
        "\t\tkr = vm_fault_page(src_top_object,\n"
        "\t\t    pager->backing_offset + offset + cur_offset,\n"
        "\t\t    VM_PROT_READ,\n"
        "\t\t    FALSE,\n"
        "\t\t    FALSE,                /* src_page not looked up */\n"
        "\t\t    &prot,\n"
        "\t\t    &src_page,\n"
        "\t\t    &top_page,\n"
        "\t\t    NULL,\n"
        "\t\t    &error_code,\n"
        "\t\t    FALSE,\n"
        "\t\t    &fault_info);\n",
        "\t\t{\n"
        "\t\t\tuint64_t _ft0 = 0ULL, _ft1 = 0ULL;\n"
        "\t\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &_ft0);\n"
        "\t\t\tkr = vm_fault_page(src_top_object,\n"
        "\t\t\t    pager->backing_offset + offset + cur_offset,\n"
        "\t\t\t    VM_PROT_READ,\n"
        "\t\t\t    FALSE,\n"
        "\t\t\t    FALSE,                /* src_page not looked up */\n"
        "\t\t\t    &prot,\n"
        "\t\t\t    &src_page,\n"
        "\t\t\t    &top_page,\n"
        "\t\t\t    NULL,\n"
        "\t\t\t    &error_code,\n"
        "\t\t\t    FALSE,\n"
        "\t\t\t    &fault_info);\n"
        "\t\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &_ft1);\n"
        "\t\t\tif (_ft1 > _ft0) {\n"
        "\t\t\t\t__atomic_add_fetch(&enuma_fp_fault_us, (_ft1 - _ft0) / 1000ULL, __ATOMIC_RELAXED);\n"
        "\t\t\t}\n"
        "\t\t}\n")
    text = replace_once(
        text,
        "\t\tif (src_page_object->code_signed) {\n"
        "\t\t\tvm_page_validate_cs_mapped(\n"
        "\t\t\t\tsrc_page, PAGE_SIZE, 0,\n"
        "\t\t\t\t(const void *) src_vaddr);\n"
        "\t\t}\n",
        "\t\tif (src_page_object->code_signed) {\n"
        "\t\t\tuint64_t _ct0 = 0ULL, _ct1 = 0ULL;\n"
        "\t\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &_ct0);\n"
        "\t\t\tvm_page_validate_cs_mapped(\n"
        "\t\t\t\tsrc_page, PAGE_SIZE, 0,\n"
        "\t\t\t\t(const void *) src_vaddr);\n"
        "\t\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &_ct1);\n"
        "\t\t\tif (_ct1 > _ct0) {\n"
        "\t\t\t\t__atomic_add_fetch(&enuma_fp_cs_us, (_ct1 - _ct0) / 1000ULL, __ATOMIC_RELAXED);\n"
        "\t\t\t}\n"
        "\t\t}\n")
    if diag_level == 0:
        return replace_once(text,
            "\t\tif (ret) {\n"
            "\t\t\t/*\n"
            "\t\t\t * Decryption failed.  Abort the fault.\n"
            "\t\t\t */\n"
            "\t\t\tretval = KERN_ABORTED;\n"
            "\t\t}\n",
            "\t\tif (ret) {\n"
            "\t\t\t/*\n"
            "\t\t\t * Decryption failed.  Honor KERN_MEMORY_ERROR as a fatal fault\n"
            "\t\t\t * (SIGBUS) instead of entering an infinite KERN_ABORTED retry loop.\n"
            "\t\t\t */\n"
            "\t\t\tretval = (ret == KERN_MEMORY_ERROR) ? KERN_MEMORY_ERROR : KERN_ABORTED;\n"
            "\t\t}\n")
    text = replace_once(text,
        "\tint                     ret;\n",
        "\tint                     ret;\n"
        "\tuint64_t                enuma_dbg_n;\n")
    text = replace_once(text,
        "\tpager = apple_protect_pager_lookup(mem_obj);\n"
        "\tassert(pager->is_ready);\n"
        "\tassert(os_ref_get_count_raw(&pager->ap_pgr_hdr_ref) > 1); /* pager is alive and mapped */\n",
        "\tpager = apple_protect_pager_lookup(mem_obj);\n"
        "\tassert(pager->is_ready);\n"
        "\tassert(os_ref_get_count_raw(&pager->ap_pgr_hdr_ref) > 1); /* pager is alive and mapped */\n"
        "\tenuma_dbg_n = __atomic_fetch_add(&enuma_ap_req_no, 1ULL, __ATOMIC_RELAXED);\n"
        "\tif (enuma_dbg_n < 40ULL) {\n"
        "\t\tprintf(\"enuma-ap: req#%llu mem=0x%llx off=0x%llx len=0x%x bo=0x%llx cbo=0x%llx cs=0x%llx ce=0x%llx cb=0x%llx ops=0x%llx\\n\",\n"
        "\t\t    (unsigned long long)enuma_dbg_n,\n"
        "\t\t    (unsigned long long)(uintptr_t)mem_obj,\n"
        "\t\t    (unsigned long long)offset, (unsigned int)length,\n"
        "\t\t    (unsigned long long)pager->backing_offset,\n"
        "\t\t    (unsigned long long)pager->crypto_backing_offset,\n"
        "\t\t    (unsigned long long)pager->crypto_start,\n"
        "\t\t    (unsigned long long)pager->crypto_end,\n"
        "\t\t    (unsigned long long)(uintptr_t)pager->crypt_info->page_decrypt,\n"
        "\t\t    (unsigned long long)(uintptr_t)pager->crypt_info->crypt_ops);\n"
        "\t}\n")
    text = replace_once(text,
        "\t\t    offset_in_page += 4096) {\n"
        "\t\t\tif (offset + cur_offset + offset_in_page <\n",
        "\t\t    offset_in_page += 4096) {\n"
        "\t\t\tif (enuma_dbg_n < 24ULL) {\n"
        "\t\t\t\tconst vm_offset_t enuma_page_off =\n"
        "\t\t\t\t    offset + cur_offset + offset_in_page;\n"
        "\t\t\t\tprintf(\"enuma-ap: pg#%llu off=0x%llx cs=0x%llx ce=0x%llx in=%d\\n\",\n"
        "\t\t\t\t    (unsigned long long)enuma_dbg_n,\n"
        "\t\t\t\t    (unsigned long long)enuma_page_off,\n"
        "\t\t\t\t    (unsigned long long)pager->crypto_start,\n"
        "\t\t\t\t    (unsigned long long)pager->crypto_end,\n"
        "\t\t\t\t    (enuma_page_off >= pager->crypto_start &&\n"
        "\t\t\t\t    enuma_page_off < pager->crypto_end) ? 1 : 0);\n"
        "\t\t\t}\n"
        "\t\t\tif (offset + cur_offset + offset_in_page <\n")
    text = replace_once(text,
        "\t\t\t\tpager->crypt_info->crypt_ops);\n"
        "\n"
        "\t\t\tif (apple_protect_pager_data_request_debug) {\n",
        "\t\t\t\tpager->crypt_info->crypt_ops);\n"
        "\t\t\tif (enuma_dbg_n < 24ULL) {\n"
        "\t\t\t\tprintf(\"enuma-ap: dec#%llu ret=%d\\n\",\n"
        "\t\t\t\t    (unsigned long long)enuma_dbg_n, ret);\n"
        "\t\t\t}\n"
        "\n"
        "\t\t\tif (apple_protect_pager_data_request_debug) {\n")
    text = replace_once(text,
        "\t\tif (ret) {\n"
        "\t\t\t/*\n"
        "\t\t\t * Decryption failed.  Abort the fault.\n"
        "\t\t\t */\n"
        "\t\t\tretval = KERN_ABORTED;\n"
        "\t\t}\n",
        "\t\tif (ret) {\n"
        "\t\t\t/*\n"
        "\t\t\t * Decryption failed.  Honor KERN_MEMORY_ERROR as a fatal fault\n"
        "\t\t\t * (SIGBUS) instead of entering an infinite KERN_ABORTED retry loop.\n"
        "\t\t\t */\n"
        "\t\t\tretval = (ret == KERN_MEMORY_ERROR) ? KERN_MEMORY_ERROR : KERN_ABORTED;\n"
        "\t\t}\n")
    text = replace_once(text,
        "\tapple_protect_pager_t   pager;\n"
        "\tstruct pager_crypt_info *old_crypt_info, *new_crypt_info;\n",
        "\tapple_protect_pager_t   pager;\n"
        "\tstruct pager_crypt_info *old_crypt_info, *new_crypt_info;\n"
        "\tuint64_t                enuma_sn;\n"
        "\n"
        "\tenuma_sn = __atomic_fetch_add(&enuma_ap_setup_no, 1ULL, __ATOMIC_RELAXED);\n"
        "\tif (enuma_sn < 96ULL) {\n"
        "\t\tprintf(\"enuma-ap: setup#%llu bo=0x%llx boff=0x%llx cbo=0x%llx cs=0x%llx ce=0x%llx cache=%d cb=0x%llx ops=0x%llx\\n\",\n"
        "\t\t    (unsigned long long)enuma_sn,\n"
        "\t\t    (unsigned long long)(uintptr_t)backing_object,\n"
        "\t\t    (unsigned long long)backing_offset,\n"
        "\t\t    (unsigned long long)crypto_backing_offset,\n"
        "\t\t    (unsigned long long)crypto_start,\n"
        "\t\t    (unsigned long long)crypto_end, (int)cache_pager,\n"
        "\t\t    (unsigned long long)(uintptr_t)crypt_info->page_decrypt,\n"
        "\t\t    (unsigned long long)(uintptr_t)crypt_info->crypt_ops);\n"
        "\t}\n")
    return text


def build(headers, output, diag_level=1):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "vm_apple_protect.c"
    source.write_text(stage(SOURCE.read_text(), diag_level=diag_level))
    cwd, argv = ipc.command(header_dir, source, output / "vm_apple_protect.o")
    argv.extend(("-iquote", str(header_dir / "source/osfmk/vm")))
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
    parser.add_argument("--diag-level", type=int, choices=(0, 1), default=1)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve(), diag_level=args.diag_level)


if __name__ == "__main__":
    main()
