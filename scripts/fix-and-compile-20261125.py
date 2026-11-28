import json, os, subprocess, hashlib, pathlib

ROOT = pathlib.Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma")
TREE = ROOT / "out/ownerdata-20261125/source-xnu"
SRC  = TREE / "bsd/kern/kern_exec.c"
OUTD = ROOT / "out/ufs-sm8250-ipc2-20261125-r67/objects"
OUTO = OUTD / "kern_exec.o"
CMDJSON = ROOT / "out/ufs-sm8250-bp-20261123-r46-initial/commands.json"
FAKE = ROOT / "out/ufs-sm8250-ipc2-20261125-r67/fakehdr"
LOG = ROOT / "out/compile-kern_exec-20261125.log"

OUTD.mkdir(parents=True, exist_ok=True)
FAKE.mkdir(parents=True, exist_ok=True)

# 1) 空 kasan blacklist（放到我们自己的 build 目录避免碰 /root）
san = ROOT / "out/ufs-sm8250-ipc2-20261125-r67/san"
san.mkdir(parents=True, exist_ok=True)
(san / "kasan-blacklist-arm64").write_text("")

# 2) meta_features.h：先在树里找，找不到就造一个空文件
found = list(TREE.rglob("meta_features.h"))
if found:
    mtf_dir = found[0].parent
else:
    (FAKE / "meta_features.h").write_text("/* empty */\n")
    mtf_dir = FAKE

# 3) 取 argv
data = json.loads(CMDJSON.read_text())
cands = []


def walk(n):
    if isinstance(n, dict):
        for v in n.values():
            walk(v)
    elif isinstance(n, list):
        if n and all(isinstance(x, str) for x in n):
            cands.append(n)
        else:
            for v in n:
                walk(v)


walk(data)
argv = next((a for a in cands if any(str(x).endswith("kern_exec.c") for x in a)), None)
assert argv, "no argv"

argv = list(argv)
out = []
i = 0
while i < len(argv):
    a = argv[i]
    if str(a).endswith("kern_exec.c"):
        out.append(str(SRC))
    elif a == "-o":
        out.append("-o")
        out.append(str(OUTO))
        i += 1
    elif isinstance(a, str) and a.startswith("-fsanitize-blacklist="):
        out.append("-fsanitize-blacklist=" + str(san / "kasan-blacklist-arm64"))
    else:
        out.append(a)
    i += 1
argv = out

# 4) 前置 include 目录
argv = [argv[0], "-I" + str(mtf_dir), "-I" + str(FAKE)] + argv[1:]

# 5) 替换已删除的 owner-data-volume.h include
INC = ROOT / "out/ufs-sm8250-ipc2-20261124-r67/include/owner-data-volume.h"
fixed = []
j = 0
while j < len(argv):
    a = argv[j]
    if a == "-include" and j + 1 < len(argv):
        target = pathlib.Path(argv[j+1])
        if not target.is_file():
            fixed += ["-include", str(INC)]
        else:
            fixed += [a, argv[j+1]]
        j += 2
        continue
    if isinstance(a, str) and a.startswith("-include") and len(a) > len("-include"):
        t = a[len("-include"):]
        if not pathlib.Path(t).is_file():
            fixed += ["-include", str(INC)]
            j += 1
            continue
    fixed.append(a)
    j += 1
argv = fixed

print("MTF_DIR", mtf_dir)
r = subprocess.run(argv, cwd=str(ROOT), capture_output=True, text=True)
LOG.write_text("rc=%d\n%s\n%s\n" % (r.returncode, r.stdout, r.stderr))
print("rc=", r.returncode)
print("\n".join((r.stdout + "\n" + r.stderr).strip().splitlines()[-25:]))
print("NEW_SHA", hashlib.sha256(OUTO.read_bytes()).hexdigest() if OUTO.is_file() else "NO_OBJECT")
