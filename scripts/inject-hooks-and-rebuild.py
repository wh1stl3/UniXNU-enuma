#!/usr/bin/env python3
# 输入源 r64/source 是改动文件子集，不是完整树。
# 本脚本只做覆盖 + 核验，不做编译。
# 覆盖后重跑官方 build kernel，预期 make 只重编受影响单元（约十几个），
# 不会全量重编；实际范围仍由构建系统和依赖状态决定。

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
from datetime import datetime

SOURCE = Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out/ufs-sm8250-ustack-20261124-r64/source")
MANIFEST = Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/docs/build-full-pipeline-20261125-hooks-r64.txt")
TARGET = Path("/mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/xnu-work")
UFS_FEED = Path("/mnt/d/Code/PortingiOS/UniXNU/out/feeds/ShengUfs-38c19c2b")
UFS_LINK = TARGET.parent.parent / "drivers/NativeUfs"
COMPONENTS = {
    Path("NativeUfs.cpp"): UFS_FEED / "NativeUfs.cpp",
    Path("display/NativeLegacyDisplay.cpp"): None,
    Path("NativeHidInput.cpp"): None,
    Path("NativeKeyStoreEvents.cpp"): None,
    Path("hid-original-bindings.S"): None,
}
KEY_FILES = ("bsd/kern/kern_exec.c", "osfmk/ipc/mach_msg.c",
             "osfmk/vm/vm_fault.c", "bsd/sys/proc_internal.h")
BUILD_COMMAND = ("cd /mnt/d/Code/PortingiOS/UniXNU && unset http_proxy https_proxy && "
                 "./unixnu build kernel -D /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma "
                 "--out /mnt/d/Code/PortingiOS/UniXNU/out -j 16")


def load_hooks():
    hooks = []
    for number, line in enumerate(MANIFEST.read_text(encoding="utf-8").splitlines(), 1):
        parts = line.split(":", 2)
        if len(parts) != 3 or not parts[1].isdigit() or not parts[2]:
            raise ValueError(f"清单第 {number} 行格式错误")
        rel = Path(parts[0].replace("\\", "/"))
        if rel.is_absolute() or ".." in rel.parts:
            raise ValueError(f"清单第 {number} 行路径不合法")
        hooks.append((rel, parts[1], parts[2]))
    if len(hooks) != 157:
        raise ValueError(f"清单应有 157 条，实际 {len(hooks)} 条")
    return hooks


def verify(root, hooks):
    cache = {}
    missing = []
    for rel, line, marker in hooks:
        if rel not in cache:
            path = root / rel
            cache[rel] = path.read_bytes() if path.is_file() else b""
        if marker.encode("utf-8") not in cache[rel]:
            missing.append(f"{rel}:{line}:{marker}")
    return missing


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--dry-run", action="store_true", help="只读预演（默认）")
    group.add_argument("--apply", action="store_true", help="备份并覆盖源码树")
    args = parser.parse_args()

    # 先检查运行中构建；检查不提供排他锁，调用者须保证无新构建启动。
    if args.apply:
        processes = subprocess.run(["ps", "aux"], check=True, capture_output=True, text=True)
        if any("unixnu build kernel" in line for line in processes.stdout.splitlines()):
            print("构建进行中，请等 r68 完成")
            return 1

    hooks = load_hooks()
    if not SOURCE.is_dir() or not TARGET.is_dir():
        raise ValueError("源目录或目标树不存在")
    files = sorted(path.relative_to(SOURCE) for path in SOURCE.rglob("*") if path.is_file())
    missing = verify(SOURCE, hooks)
    print(f"源钩子核验: {len(hooks) - len(missing)}/{len(hooks)}")
    for item in missing:
        print(f"  缺失 {item}")
    if missing:
        return 1

    ufs_known = UFS_LINK.is_symlink() and UFS_LINK.resolve() == UFS_FEED
    counts = {"xnu": [0, 0, 0], "component": [0, 0, 0]}
    changes, identical, unknown = [], [], []
    for rel in files:
        component = rel in COMPONENTS
        destination = COMPONENTS[rel] if component else TARGET / rel
        if component and (destination is None or
                          (rel == Path("NativeUfs.cpp") and not ufs_known)):
            counts["component"][2] += 1
            unknown.append(rel)
            continue
        group_counts = counts["component" if component else "xnu"]
        exists = destination.exists()
        group_counts[1 if exists else 0] += 1
        if exists and sha256(SOURCE / rel) == sha256(destination):
            identical.append(destination)
            if not component:
                group_counts[2] += 1
        else:
            changes.append((rel, destination))

    xnu = counts["xnu"]
    component = counts["component"]
    print(f"XNU 树: 新增 {xnu[0]} / 覆盖 {xnu[1]}（其中 SHA 相同 {xnu[2]} 个可跳过）")
    print(f"组件: 新增 {component[0]} / 覆盖 {component[1]} / SKIP-UNKNOWN {component[2]}")
    for rel in unknown:
        print(f"  SKIP-UNKNOWN {rel}")
    print("SHA 相同（无需覆盖，跳过）:")
    for destination in identical:
        print(f"  {destination}")
    print("预计重编单元:")
    for rel, destination in changes:
        if destination.suffix in (".c", ".cpp"):
            print(f"  {destination.with_suffix('.o')}")
    if not args.apply:
        for rel, destination in changes:
            print(f"  计划 {rel} -> {destination}")
        return 0

    # 在任何覆盖之前完成所有目标目录的备份。
    timestamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    roots = {UFS_FEED if rel in COMPONENTS else TARGET for rel, _ in changes}
    backups = [(root, root.with_name(root.name + ".bak-" + timestamp))
               for root in sorted(roots)]
    for _, backup in backups:
        if backup.exists():
            raise FileExistsError(f"备份目标已存在: {backup}")
    for root, backup in backups:
        subprocess.run(["cp", "-a", "--", str(root), str(backup)], check=True)
        print(f"备份完成: {backup}")
    for rel, destination in changes:
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(SOURCE / rel, destination)
        os.utime(destination, None)
        print(f"写入 {rel} -> {destination}")
    missing = verify(TARGET, hooks)
    print(f"目标钩子核验: {len(hooks) - len(missing)}/{len(hooks)}")
    if missing:
        for item in missing:
            print(f"  缺失 {item}")
        return 1
    print(f"下一步（不会自动执行）:\n{BUILD_COMMAND}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"错误: {error}")
        raise SystemExit(1)
