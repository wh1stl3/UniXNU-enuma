#!/usr/bin/env python3
"""Rebuild bsd/kern/hvg_sysctl.c with per-process vmm-present hiding."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/hvg_sysctl.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text):
    anchor = """static int
sysctl_vmm_present(__unused struct sysctl_oid *oidp,
    __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
\tint vmm_present = 0;

#if defined(__arm64__)
\textern int IODTGetDefault(const char *key, void *infoAddr, unsigned int infoSize );
\t(void) IODTGetDefault("vmm-present", &vmm_present, sizeof(vmm_present));
#elif defined(__x86_64__)
\textern boolean_t cpuid_vmm_present(void);
\tvmm_present = cpuid_vmm_present();
#endif

\tvmm_present = !!vmm_present;
\treturn SYSCTL_OUT(req, &vmm_present, sizeof(vmm_present));
}"""
    if text.count(anchor) != 1:
        raise ValueError("hvg_sysctl.c sysctl_vmm_present anchor differs")
    replacement = """#include <pexpert/pexpert.h>
volatile uint32_t native_vmm_hide_hits = 0u;
static char native_vmm_hide_list[1024] =
    "adid,fairplayd,fairplayd.H2,fairplaydeviceidentityd,akd,absd,mobileactivationd,"
    "bluetoothd,BlueTool,bluetoothuserd,Preferences,AppStore,appstored,itunesstored,"
    "storekitd,amsaccountsd,appleaccountd,audiomxd,coreaudiod,hapticd,mediaplaybackd,"
    "mediaserverd,AudioConverterService,cameracaptured,wifip2pd,sharingd,rapportd,"
    "audioaccessoryd,SharingViewService,SharingUIService,BluetoothUIService,"
    "AirDrop,AirDropUI,mDNSResponder,MobileGestaltHelper,"
    "CommCenter,CommCenterMobile,CommCenterMobileHelper,abm-helper,locationd,"
    "MobileSMS,imagent,WirelessRadioManagerd,CellularPlanDaemon";
static int native_vmm_hide_inited = 0;

static boolean_t
native_vmm_present_hidden_in_list(const char *name, const char *csv)
{
\tif (name == NULL || name[0] == '\\0' || csv == NULL || csv[0] == '\\0') {
\t\treturn FALSE;
\t}
\tconst char *p = csv;
\twhile (*p != '\\0') {
\t\twhile (*p == ' ' || *p == '\\t' || *p == ',') {
\t\t\t++p;
\t\t}
\t\tif (*p == '\\0') {
\t\t\tbreak;
\t\t}
\t\tconst char *start = p;
\t\twhile (*p != '\\0' && *p != ',') {
\t\t\t++p;
\t\t}
\t\tconst char *end = p;
\t\twhile (end > start && (end[-1] == ' ' || end[-1] == '\\t')) {
\t\t\t--end;
\t\t}
\t\tsize_t len = (size_t)(end - start);
\t\tif (len > 0 && strncmp(name, start, len) == 0 && name[len] == '\\0') {
\t\t\treturn TRUE;
\t\t}
\t\tif (*p == ',') {
\t\t\t++p;
\t\t}
\t}
\treturn FALSE;
}

static int
sysctl_vmm_present(__unused struct sysctl_oid *oidp,
    __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
\tint vmm_present = 0;

#if defined(__arm64__)
\textern int IODTGetDefault(const char *key, void *infoAddr, unsigned int infoSize );
\t(void) IODTGetDefault("vmm-present", &vmm_present, sizeof(vmm_present));
#elif defined(__x86_64__)
\textern boolean_t cpuid_vmm_present(void);
\tvmm_present = cpuid_vmm_present();
#endif

\tvmm_present = !!vmm_present;
\tif (vmm_present && req != NULL && req->p != NULL) {
\t\tif (!__atomic_load_n(&native_vmm_hide_inited, __ATOMIC_ACQUIRE)) {
\t\t\tchar arg_buf[1024] = {0};
\t\t\tif (PE_parse_boot_argn("vmm-hide", arg_buf, sizeof(arg_buf) - 1) && arg_buf[0] != '\\0') {
\t\t\t\tstrlcpy(native_vmm_hide_list, arg_buf, sizeof(native_vmm_hide_list));
\t\t\t}
\t\t\t__atomic_store_n(&native_vmm_hide_inited, 1, __ATOMIC_RELEASE);
\t\t}
\t\tconst char *pname = proc_best_name(req->p);
\t\tif (native_vmm_present_hidden_in_list(pname, native_vmm_hide_list)) {
\t\t\tvmm_present = 0;
\t\t\t__atomic_add_fetch(&native_vmm_hide_hits, 1u, __ATOMIC_RELAXED);
\t\t}
\t}
\treturn SYSCTL_OUT(req, &vmm_present, sizeof(vmm_present));
}"""
    return text.replace(anchor, replacement, 1)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "hvg_sysctl.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "hvg_sysctl.o")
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
