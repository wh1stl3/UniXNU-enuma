#!/usr/bin/env python3
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

MOCKS = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "EnumaDataArkPanel.h"

#define ARK_PLIST_LIMIT 8192
#define FWRITE 1
#define O_NOFOLLOW 2
#define O_CREAT 4
#define O_EXCL 8
#define UIO_WRITE 1
#define UIO_SYSSPACE 0
#define Z_WAITOK 0
#define MNT_WAIT 0
#define PROC_NULL NULL
#define NULLVP NULL
#define vfs_context_ucred(ctx) (NULL)
#define kalloc_data(size, flags) calloc(1, (size))
#define kfree_data(ptr, size) free(ptr)

struct vnode { int id; };
typedef struct vnode *vnode_t;
typedef void *mount_t;
typedef void *vfs_context_t;
static struct vnode root_node, library_node, internal_node, temp_node;
static unsigned char target_bytes[ARK_PLIST_LIMIT], temp_bytes[ARK_PLIST_LIMIT];
static size_t target_length, temp_length;
static int scenario, open_calls, write_calls, sync_calls, rename_calls, read_calls;
static int rename_changed_target;

static int ark_mkdir(vnode_t parent, const char *name, mount_t mp,
    vfs_context_t ctx, vnode_t *out)
{
    (void)parent; (void)mp; (void)ctx;
    *out = !strcmp(name, "Library") ? &library_node : &internal_node;
    return 0;
}

static void ark_temp_name(char name[64])
{
    snprintf(name, 64, "data_ark.plist.tmp.host");
}

static int ark_open(vnode_t parent, const char *name, mount_t mp,
    vfs_context_t ctx, int mode, vnode_t *out)
{
    (void)mp; (void)ctx;
    assert(parent == &internal_node);
    assert(!strcmp(name, "data_ark.plist.tmp.host"));
    assert((mode & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL));
    ++open_calls;
    if (scenario == 4) return EEXIST;
    temp_length = 0;
    *out = &temp_node;
    return 0;
}

static int vn_rdwr(int rw, vnode_t vp, char *bytes, int length, int offset,
    int segment, int flags, void *cred, int *resid, void *proc)
{
    (void)segment; (void)flags; (void)cred; (void)proc;
    assert(rw == UIO_WRITE && vp == &temp_node && offset == 0);
    assert(length > 0 && (size_t)length <= sizeof(temp_bytes));
    ++write_calls;
    memcpy(temp_bytes, bytes, (size_t)length);
    temp_length = (size_t)length;
    *resid = 0;
    return 0;
}

static int VNOP_FSYNC(vnode_t vp, int wait, vfs_context_t ctx)
{
    (void)wait; (void)ctx;
    assert(vp == &temp_node);
    ++sync_calls;
    return scenario == 9 ? EIO : 0;
}

static int vn_close(vnode_t vp, int mode, vfs_context_t ctx)
{
    (void)mode; (void)ctx;
    assert(vp == &temp_node);
    return 0;
}

static void vnode_put(vnode_t vp)
{
    assert(vp == &temp_node || vp == &internal_node || vp == &library_node);
}

static int ark_rename(vnode_t parent, const char *name, vnode_t temp,
    mount_t mp, vfs_context_t ctx, int *attempted)
{
    (void)mp; (void)ctx;
    assert(parent == &internal_node && temp == &temp_node);
    assert(!strcmp(name, "data_ark.plist.tmp.host"));
    assert(sync_calls == 1);
    ++rename_calls;
    *attempted = scenario != 5;
    if (scenario == 1 || scenario == 5 || scenario == 7 || scenario == 8)
        return EIO;
    memcpy(target_bytes, temp_bytes, temp_length);
    target_length = temp_length;
    rename_changed_target = 1;
    if (scenario == 3) {
        memcpy(target_bytes, "concurrent", 10);
        target_length = 10;
    }
    return scenario == 2 ? EIO : 0;
}

static int ark_read_file(vnode_t parent, mount_t mp, vfs_context_t ctx,
    char *bytes, size_t *length)
{
    (void)mp; (void)ctx;
    assert(parent == &internal_node);
    ++read_calls;
    if (scenario == 8 && read_calls == 2) return EIO;
    memcpy(bytes, target_bytes, target_length);
    *length = target_length;
    return 0;
}
"""

MAIN = r"""
int main(int argc, char **argv)
{
    assert(argc == 2);
    scenario = atoi(argv[1]);
    if (scenario == 1 || scenario == 5) {
        target_length = sizeof(ark_xml) - 1;
        memcpy(target_bytes, ark_xml, target_length);
    } else {
        memcpy(target_bytes, "original", 8);
        target_length = 8;
    }
    struct enuma_data_ark_report result = {0};
    ark_write(&root_node, NULL, NULL, &result);
    assert(open_calls == 1);
    if (scenario == 4) {
        assert(write_calls == 0 && rename_calls == 0 && read_calls == 1);
        assert(target_length == 8 && !memcmp(target_bytes, "original", 8));
        assert(!strcmp(result.rename, "na") && !strcmp(result.readback, "na"));
        assert(!strcmp(result.write, "fail"));
    } else if (scenario == 9) {
        assert(write_calls == 1 && sync_calls == 1 && rename_calls == 0);
        assert(target_length == 8 && !memcmp(target_bytes, "original", 8));
        assert(!strcmp(result.rename, "na") && !strcmp(result.readback, "na"));
        assert(!strcmp(result.write, "fail"));
    } else {
        assert(write_calls == 1 && sync_calls == 1 && rename_calls == 1 && read_calls == 2);
        if (scenario == 1 || scenario == 2) {
            assert(!strcmp(result.rename, "err") && !strcmp(result.readback, "new"));
            assert(!strcmp(result.write, "partial"));
            assert(rename_changed_target == (scenario == 2));
        } else if (scenario == 3) {
            assert(!strcmp(result.rename, "0") && !strcmp(result.readback, "unknown"));
            assert(!strcmp(result.write, "fail"));
        } else if (scenario == 5) {
            assert(!strcmp(result.rename, "na") && !strcmp(result.readback, "new"));
            assert(!strcmp(result.write, "fail"));
        } else if (scenario == 6) {
            assert(!strcmp(result.rename, "0") && !strcmp(result.readback, "new"));
            assert(!strcmp(result.write, "ok"));
        } else if (scenario == 7) {
            assert(!strcmp(result.rename, "err") && !strcmp(result.readback, "old"));
            assert(!strcmp(result.write, "fail"));
        } else if (scenario == 8) {
            assert(!strcmp(result.rename, "err") && !strcmp(result.readback, "unknown"));
            assert(!strcmp(result.write, "fail"));
        } else {
            assert(0);
        }
    }
    return 0;
}
"""


class WriterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = (ROOT / "package/EnumaDataArk.c").read_text()
        xml_start = source.index("static const char ark_xml[] =")
        xml_end = source.index("\n\nstatic int\nark_dir", xml_start)
        writer_start = source.index("static void\nark_write(")
        writer_end = source.index("\nstatic int\nark_metadata", writer_start)
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.tmp.name) / "writer-test"
        program = Path(cls.tmp.name) / "writer-test.c"
        program.write_text(MOCKS + source[xml_start:xml_end] + "\n" +
                           source[writer_start:writer_end] + MAIN)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "package"), str(program), "-o", str(cls.binary)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def check_case(self, case):
        subprocess.run([str(self.binary), str(case)], check=True,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def test_rename_error_existing_target_already_new(self):
        self.check_case(1)

    def test_post_replace_error_and_matching_readback(self):
        self.check_case(2)

    def test_success_then_concurrent_replacement(self):
        self.check_case(3)

    def test_temp_collision_no_retry_or_target_change(self):
        self.check_case(4)

    def test_pre_rename_failure_existing_target_already_new(self):
        self.check_case(5)

    def test_rename_and_matching_readback_succeed(self):
        self.check_case(6)

    def test_rename_error_and_old_readback(self):
        self.check_case(7)

    def test_rename_error_and_unreadable_readback(self):
        self.check_case(8)

    def test_fsync_failure_does_not_attempt_rename(self):
        self.check_case(9)


if __name__ == "__main__":
    unittest.main()
