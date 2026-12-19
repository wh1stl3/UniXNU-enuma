#!/usr/bin/env python3
"""Rebuild bsd/kern/kern_trustcache.o with runtime AppSync dynamic trust cache support.

Reference: UniXNU-sheng/patches/xnu-12377/sheng-appsync-user-trust.patch (APSL-2.0).
Adapted for XNU 10063 (b7545ced) on enuma:
  - Makes trust_cache_rt_storage mutable so engineering modules can be loaded at runtime.
  - Default ON (disable via boot-arg appsync=0).
  - Deduplicates under trust_cache_rt_lock with a 65536-module per-boot cap.
  - Exposes enuma_appsync_count for COM4 status diagnostics.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/kern_trustcache.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("kern_trustcache source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


APPSYNC_IMPL = """
/*
 * Runtime AppSync user-code trust cache (adapted from UniXNU-sheng, APSL-2.0).
 * Default enabled on enuma; pass boot-arg appsync=0 to disable.
 */
uint32_t enuma_appsync_count = 0;

int
appsync_enabled(void)
{
\tuint32_t val = 1;
\tPE_parse_boot_argn("appsync", &val, sizeof(val));
\treturn val != 0;
}

static int
appsync_is_user_path(const char *path)
{
\tif (path == NULL) {
\t\treturn 0;
\t}
\tconst char *part = NULL;
\tif (strncmp(path, "/private/var/", 13) == 0) {
\t\tpart = path + 13;
\t} else if (strncmp(path, "/var/", 5) == 0) {
\t\tpart = path + 5;
\t} else {
\t\treturn 0;
\t}
\tsize_t plen = strlen(part);
\tif (strnstr(part, "/../", plen) != NULL || strnstr(part, "/./", plen) != NULL) {
\t\treturn 0;
\t}
\tconst char *end = NULL;
\twhile ((end = strchr(part, '/')) != NULL) {
\t\tif ((end - part) > 4 && memcmp(end - 4, ".app", 4) == 0 && end[1] != '\\0') {
\t\t\treturn 1;
\t\t}
\t\tpart = end + 1;
\t}
\treturn 0;
}

int
appsync_is_user_code(struct vnode *vp)
{
\tif (vp == NULLVP) {
\t\treturn 0;
\t}
\tint len = MAXPATHLEN;
\tchar *path = kalloc_data(MAXPATHLEN, Z_WAITOK);
\tif (path == NULL) {
\t\treturn 0;
\t}
\tint match = 0;
\tif (vn_getpath(vp, path, &len) == 0) {
\t\tmatch = appsync_is_user_path(path);
\t}
\tkfree_data(path, MAXPATHLEN);
\treturn match;
}

void
appsync_trust_user_code(struct vnode *vp, const uint8_t cdhash[kTCEntryHashSize], uint8_t hash_type)
{
\tif (!appsync_enabled() || vp == NULLVP || cdhash == NULL || hash_type < 1 || hash_type > 4) {
\t\treturn;
\t}
\tif (trust_cache_rt == NULL || amfi == NULL || amfi->TrustCache.version < 2) {
\t\treturn;
\t}
\tint len = MAXPATHLEN;
\tchar *path = kalloc_data(MAXPATHLEN, Z_WAITOK);
\tif (path == NULL) {
\t\treturn;
\t}
\tif (vn_getpath(vp, path, &len) != 0 || !appsync_is_user_path(path)) {
\t\tkfree_data(path, MAXPATHLEN);
\t\treturn;
\t}
\tTrustCacheQueryToken_t token;
\tmemset(&token, 0, sizeof(token));
\tif (xnu_query_trust_cache(kTCQueryTypeAll, cdhash, &token) == KERN_SUCCESS) {
\t\tkfree_data(path, MAXPATHLEN);
\t\treturn;
\t}
\tconst size_t size = sizeof(TrustCacheModule2_t) + sizeof(TrustCacheEntry2_t);
\tTrustCache_t *cache = kalloc_type(TrustCache_t, Z_WAITOK_ZERO);
\tuint8_t *bytes = kalloc_data(size, Z_WAITOK_ZERO);
\tif (cache == NULL || bytes == NULL) {
\t\tif (bytes != NULL) {
\t\t\tkfree_data(bytes, size);
\t\t}
\t\tif (cache != NULL) {
\t\t\tkfree_type(TrustCache_t, cache);
\t\t}
\t\tkfree_data(path, MAXPATHLEN);
\t\treturn;
\t}
\tTrustCacheModule2_t *module = (TrustCacheModule2_t *)bytes;
\tmodule->version = 2;
\tmemcpy(module->uuid, cdhash, sizeof(module->uuid));
\tmodule->uuid[0] ^= 0xa5;
\tmodule->uuid[15] ^= hash_type;
\tmodule->numEntries = 1;
\tmemcpy(module->entries[0].CDHash, cdhash, kTCEntryHashSize);
\tmodule->entries[0].hashType = hash_type;

\tbool inserted = false;
\tuint32_t new_count = 0;
\tlck_rw_lock_exclusive(&trust_cache_rt_lock);
\tTCReturn_t status = amfi->TrustCache.query(trust_cache_rt, kTCQueryTypeAll, cdhash, &token);
\tif (status.error == kTCReturnNotFound && enuma_appsync_count < 65536u) {
\t\tstatus = amfi->TrustCache.loadModule(trust_cache_rt, kTCTypeEngineering,
\t\t    cache, (uintptr_t)bytes, size);
\t\tif (status.error == kTCReturnSuccess) {
\t\t\tnew_count = __atomic_add_fetch(&enuma_appsync_count, 1u, __ATOMIC_RELAXED);
\t\t\tinserted = true;
\t\t}
\t}
\tlck_rw_unlock_exclusive(&trust_cache_rt_lock);

\tif (!inserted) {
\t\tkfree_data(bytes, size);
\t\tkfree_type(TrustCache_t, cache);
\t} else {
\t\tprintf("[ENUMA appsync] trusted #%u %s\\n", new_count, path);
\t}
\tkfree_data(path, MAXPATHLEN);
}
"""


def stage(text):
    text = replace_once(
        text,
        "#include <sys/codesign.h>\n",
        "#include <sys/codesign.h>\n#include <sys/vnode.h>\n",
    )
    text = replace_once(
        text,
        "SECURITY_READ_ONLY_LATE(TrustCacheRuntime_t) trust_cache_rt_storage;\n",
        "TrustCacheRuntime_t trust_cache_rt_storage;\n",
    )
    text = replace_once(
        text,
        "kern_return_t\nstatic_trust_cache_capabilities(",
        APPSYNC_IMPL + "\nkern_return_t\nstatic_trust_cache_capabilities(",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "kern_trustcache.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "kern_trustcache.o")
    argv.extend(("-Wno-sign-conversion", "-iquote", str(header_dir / "source/bsd/kern")))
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
