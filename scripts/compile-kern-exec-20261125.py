import json, os, subprocess, hashlib, pathlib

ROOT = pathlib.Path("/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma")
SRC  = ROOT / "out/ownerdata-20261125/source-xnu/bsd/kern/kern_exec.c"
OUTD = ROOT / "out/ufs-sm8250-ipc2-20261125-r67/objects"
OUTO = OUTD / "kern_exec.o"
CMDJSON = ROOT / "out/ufs-sm8250-bp-20261123-r46-initial/commands.json"
LOG  = ROOT / "out/compile-kern_exec-20261125.log"

OUTD.mkdir(parents=True, exist_ok=True)

data = json.loads(CMDJSON.read_text())
# 找到 kern_exec 的编译条目（不同脚本结构可能不同，逐层找 list[str]）
def find(argv_lists):
    for a in argv_lists:
        if isinstance(a, list) and any(str(x).endswith("kern_exec.c") for x in a):
            return a
    return None

cands = []
def walk(node):
    if isinstance(node, dict):
        for v in node.values(): walk(v)
    elif isinstance(node, list):
        if node and all(isinstance(x, str) for x in node):
            cands.append(node)
        else:
            for v in node: walk(v)
walk(data)
argv = find(cands)
if argv is None:
    print("NO_ARGV_FOUND"); raise SystemExit(2)

argv = list(argv)
# The forced include is generated in this XNU target's BSD build directory.
meta_features_dir = "/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT"
argv[1:1] = ["-I" + meta_features_dir]
# 替换源文件
for i, a in enumerate(argv):
    if str(a).endswith("kern_exec.c"):
        argv[i] = str(SRC)
# 替换 -o
for i, a in enumerate(argv):
    if a == "-o" and i + 1 < len(argv):
        argv[i+1] = str(OUTO)
    elif isinstance(a, str) and a.startswith("-o") and len(a) > 2:
        argv[i] = "-o" + str(OUTO)

print("ARGV_HEAD", argv[:6])
print("ARGV_TAIL", argv[-6:])
r = subprocess.run(argv, cwd=str(ROOT), capture_output=True, text=True)
LOG.write_text("returncode=%d\n\nSTDOUT\n%s\n\nSTDERR\n%s\n" % (r.returncode, r.stdout, r.stderr))
print("returncode=", r.returncode)
tail = (r.stdout + "\n" + r.stderr).strip().splitlines()[-30:]
print("\n".join(tail))
if OUTO.is_file():
    print("NEW_SHA", hashlib.sha256(OUTO.read_bytes()).hexdigest())
else:
    print("NO_OBJECT")
