# enuma 构建空间只读预览（2026-12-02）

状态：`self-checked`。仅枚举和读取主机文件元数据、部分源码及小型对象/归档并核对哈希；未删除、移动或接入设备。此报告不是删除授权或白名单。完整候选 `live.py` 的迁移和实际读取闭包仍未完成。

## 口径

以 `D:/Code/PortingiOS/enuma/UniXNU-enuma` 为设备仓。下文 `out/` 和 `.cache/` 均相对此仓；`external/` 指其上一级的 `external/enuma-core-ext/`。还单独查看工作区上一级的 `out/`、`.cache/` 和独立 `buildkit` 的 `out/`、`.bk-cache/`，不把它们并入设备仓数值。

Windows NTFS 上用 Node.js `fs.lstatSync` 的 `size` 和 `blocks * 512` 分别累计逻辑长度和系统报告的分配字节；不跟随符号链接，按 `(dev, ino)` 对报告链接数大于 1 的文件去重。`out/current` 指向同一目录内 `.suite-ypm33lq2`，`inputs/enuma-core-ext` 指向仓外实体，均不沿链接重复计算。分配字节包含目录及文件系统报告的分配，不等同于删除后必然增加的卷空闲字节；跨扫描范围的硬链接、文件系统去重或共享范围未证明。扫描期间目录可能变化。

**GNU `du -sb` 是逻辑大小，不是物理分配**；分配大小的相应命令是 `du -s -B1`。两者的目录元数据、稀疏文件和平台实现可能与 Windows 的 `lstat` 统计不同。本次扫描 481,077 个非目录项及 66,797 个目录，跳过 0 个重复硬链接，未报告遍历错误。所有 `.claimed` 项在取得名字后立即跳过，不对其调用 `lstat` 或打开；故下表和全部分类**均不包含 claim 文件本身的大小**。目录项的分配仍包含在各目录中。

Git for Windows 的 GNU `du` 对不含 claim 的设备仓 `out/` 复测：`du -sb` 为 **429,173,415,804 B**，`du -s -B1` 为 **430,317,900,800 B**，均 exit 0；分别与下表 Node 口径相差 −480 B 和 +44,150,784 B，差异原因未逐项定位。`.cache/` 含嵌套 claim，未对其运行整树 `du`，以免访问 claim；表中使用明确跳过 claim 的 Node 测量。

| 范围 | 逻辑字节 | 已分配字节 | 已分配 GiB |
|---|---:|---:|---:|
| 设备仓 `out/` | 429,173,416,284 | 430,273,750,016 | 400.723657 |
| 设备仓 `.cache/`，不含 claim | 1,331,021,418 | 1,348,547,072 | 1.255932 |
| 工作区 `external/enuma-core-ext/` | 376,282 | 454,656 | 0.000423 |
| 工作区 `out/` | 886,769,508 | 886,817,280 | 0.825913 |
| 工作区 `.cache/`，不含 claim | 1,219,880 | 1,524,224 | 0.001420 |
| `buildkit/out/` | 1,977 | 12,288 | 0.000011 |
| `buildkit/.bk-cache/` | 1,521 | 4,096 | 0.000004 |

之前的 348 GiB 不是本次快照，不据此推算增长来源。WSL 对 NTFS/9P 的全树扫描 1,200 秒超时，无完整结果；Windows 原生扫描用时约 17.3 秒。文末命令首次重测的 `out/` 分配量比本表少 16,384 B，再次重测与本表一致；文件数、逻辑字节及 claim 数均未变，差异原因未定位。此表是扫描时点的结果，不假设测量值始终不变。

## Top 20

按设备仓 `out/` 和 `.cache/` 的第一层项的已分配字节排序，项的子树不重复汇总。这里的目录体积不是可删除体积。

| 排名 | 目录 | 逻辑字节 | 已分配字节 |
|---:|---|---:|---:|
| 1 | `out/userdata-prepare-20261112-b` | 27,576,369,042 | 27,576,397,824 |
| 2 | `out/userdata-clean-20261112` | 6,078,355,654 | 6,078,377,984 |
| 3 | `out/data-seed-macos-20261119` | 4,296,360,320 | 4,296,372,224 |
| 4 | `out/ls-empty-analysis-20261201` | 3,987,464,528 | 3,987,488,768 |
| 5 | `out/ufs-sm8250-seedfix-20261124-r66` | 2,652,517,400 | 2,652,529,152 |
| 6 | `out/data-seed-systemgroup-r3-20261127` | 2,149,349,459 | 2,149,380,608 |
| 7 | `out/data-seed-systemgroup-r2-20261127` | 2,149,208,591 | 2,149,245,440 |
| 8 | `out/data-seed-systemgroup-20261127` | 2,148,964,396 | 2,148,995,584 |
| 9 | `out/_superseded` | 1,909,980,563 | 1,910,507,008 |
| 10 | `out/ufs-prepublish-rollback-20261114-r1` | 1,786,711,589 | 1,846,849,024 |
| 11 | `out/verify-prepublish-fullbuild-20261114` | 1,756,271,741 | 1,815,584,768 |
| 12 | `out/bootprogress-lsw-20261201-verify-a` | 1,768,460,314 | 1,768,821,760 |
| 13 | `out/bootprogress-live-wait-lsd-roster-20261130-g` | 1,768,016,351 | 1,768,367,104 |
| 14 | `out/bootprogress-live-wait-lsd-roster-20261130-i` | 1,768,015,732 | 1,768,367,104 |
| 15 | `out/bootprogress-live-wait-lsd-roster-verifier-a` | 1,768,015,732 | 1,768,367,104 |
| 16 | `out/bootprogress-live-wait-lsd-roster-20261130-e` | 1,768,004,324 | 1,768,363,008 |
| 17 | `out/bootprogress-live-wait-lsd-roster-20261130-h` | 1,767,972,888 | 1,768,322,048 |
| 18 | `out/bootprogress-live-wait-lsd-roster-20261130-j` | 1,767,972,269 | 1,768,322,048 |
| 19 | `out/bootprogress-live-wait-lsd-roster-verifier-b` | 1,767,972,269 | 1,768,322,048 |
| 20 | `out/bootprogress-live-wait-lsd-roster-20261130-f` | 1,767,960,861 | 1,768,317,952 |

## 七类分项

下表只覆盖设备仓 `out/`、`.cache/` 加 `external/enuma-core-ext/`，且将一个非 claim 路径只计入一类。优先顺序是 external、evidence、legacy-candidate、疑似 unique-source、rebuildable-now、other；同一目录可含多个类别。完整第一层目录及各类别字节快照见文末索引，索引以字节为单位而非四舍五入。

| 类别 | 逻辑字节 | 已分配字节 | 说明 |
|---|---:|---:|---|
| rebuildable-now | 227,905,368 | 228,126,720 | 文件哈希等于已验证 core 的五种指定产物，且未先计入 evidence/legacy；不是整个目录可重建。仍须扣除主机验证证据和当前交付。 |
| evidence | 79,324,738,491 | 79,432,399,872 | 从 observation、device、flash 文档中匹配到路径的第一层目录，以及 `_retained-*` 和 core 独立 verifier 目录；整目录保守保护。 |
| unique-source（待核） | 79,197,879 | 93,077,504 | 第一层候选目录下 `src/`、`source/` 内的 C/C++、头和 inc；这是需核唯一性的上界，不宣称每个文件或每个字节唯一。 |
| external | 108,291,126 | 108,438,016 | 设备仓 `.cache/firmware/` 及工作区 `external/enuma-core-ext/` 的实体，不跟随设备仓的外部输入链接。 |
| claim | 未测 | 未测 | 设备仓 `.cache/` 下 86 个、工作区 `.cache/` 下 4 个；仅列名，见下文。未知大小不计入其他六类。 |
| legacy-candidate | 5,248,678,523 | 5,251,373,056 | inventory 和 live/banner/packaging 的已确认第一层输入目录，扣除已优先划入 evidence 的重叠部分。 |
| other | 345,516,002,597 | 346,509,336,576 | 其余未证明可安全处理的内容；包含未被规则识别的源码、证据、历史输入及镜像，不是可删除类。 |

六个已测类别合计 431,622,751,744 已分配字节，等于设备仓 `out/` + `.cache/`（均不含 claim）+ 外部 core 输入实体。第一层项不是互斥目录白名单：例如一个目录里可同时有 `other`、源码候选和可复现对象，不能整目录删除。

### 关键目录和重叠

- `legacy-candidate` 的独占部分为 `out/bootprogress-live-wait-lsd-r13` 1,768,195,072 B、`out/crash-observe-20261127-r1` 1,255,354,880 B、`out/keystore-panel-20261127-r1` 1,111,650,816 B、`out/ufs-sm8250-fp-20261124-r65` 746,619,392 B、`out/seed-ls-a` 342,216,704 B、`.cache/ufs-observation-output-20261112` 22,187,008 B、`.cache/bootprogress-sheng-c8f92b.git` 5,149,184 B。`live.py:16-27,269-320,345-347` 和 `candidates/bootprogress-live-banner-20261128/build.py:21-60,503-505` 还引用已归入 evidence 的目录；不能把它们从依赖名单排除。
- external 分别为 `.cache/firmware/` 107,983,360 B 和 `../external/enuma-core-ext/` 454,656 B。外部源码、工具链和离线源还可能位于本次范围外；这不是完整外部输入清单。
- evidence 包括 `out/userdata-prepare-20261112-b`、`out/userdata-clean-20261112`、`out/enuma-gop-production-20261114-r5`、`out/ufs-sm8250-startroot-mode0-20261118-r1`、`out/ufs-sm8250-launchd-data-20261119-r1` 和 `out/enuma-core-verifier-20261202-r{1,2,3}`；全部 59 个有非零分配的第一层项在文末索引的 `evidence` 列。由路径引用扩大到整目录是保守保护，不表示文档逐个引用了该目录的所有文件。
- core 可复现但同时受到保护的例子：`out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a`、`out/ufs-sm8250-launchd-data-20261119-r1/self-check/libRamBlock.a`，及 core verifier 的头归档和对象。`out/enuma-core-headers-filter-20261202-r{1,2}` 是记录两次独立头生成的主机证据，即使产物哈希相同也保留。`out/current` 指向的 suite 是当前交付，不能按多余副本处理。
- inventory 的 25 个 `source-copy` 共 407,130 逻辑字节、466,944 已分配字节，分别位于 `out/keystore-panel-20261127-r1/`（20 个，413,696 已分配字节）和 `out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged/`（5 个，53,248 已分配字节）；均已计入前面的 legacy 或 evidence。25 项均与 inventory SHA-256 一致；其中 14 项在已跟踪的 candidates/package/patches/scripts 源码中找到逐字节副本，另外 11 项未找到同字节跟踪文件。这不证明它们全局唯一，也不否认已有补丁可重建其中一些变体。
- 对照 inventory 的 345 项生成头，`out/clean-xnu-20261202/tree/` 中 345 项均匹配（3,696,979 逻辑字节、4,423,680 已分配字节）；`out/headers-20261202/experiment/repaired/tree/` 中 340 项均匹配（3,607,859 逻辑字节、4,321,280 已分配字节）。这两个子集已计入 other，不将整个树视为可重建或可删除。

## 净释放估算

只对上表已按五个 core 哈希识别的 `rebuildable-now` 子集估算：228,126,720 已分配字节中，按所有 docs/README/porting 直接引用、verifier 名称、两份头生成记录和当前 suite 保守保留 217,214,976 字节；剩余 **0–10,911,744 字节（0–10.406 MiB）** 是尚待逐项确认的理论范围，不是现时删除许可。该减法不重复扣除已经优先分入 evidence 和 legacy 的对象。真正的下界为 0：有未追踪消费者、需要保留额外副本或底层空间共享时可能一个字节也不能释放。其他尚未识别的可重建文件不在该子集，因此 10.406 MiB **不是整个工作区未来空间回收量的上界**。

下列仅为余量中按目录汇总的对象/归档，数值不是目录大小，也不是删除清单：

| 目录 | 对象/归档已分配字节 |
|---|---:|
| `out/data-arkv-pc-20261201-off` | 1,003,520 |
| `out/data-arkv-rebuild-20261201-off` | 1,003,520 |
| `out/enuma-core-deps-source-quick-20261202` | 1,085,440 |
| `out/enuma-data-lock-20261201-off` | 528,384 |
| `out/enuma-data-quarantine-fixture-20261201-off` | 528,384 |
| `out/enuma-data-store-live-20261201-off` | 1,003,520 |
| `out/enuma-data-store-off-20261201` | 528,384 |
| `out/enuma-data-store-off-final-20261201` | 528,384 |
| `out/enuma-pc-20261201-off` | 1,003,520 |
| `out/shengufs-r64-rebuild-20261129` | 3,170,304 |
| `out/ufs-sm8250-ustack-20261124-r64-missing-header` | 528,384 |

## 删除前置

1. 确定保留的候选；迁移 `live.py`、banner、其间接脚本、编译命令、链接/预链接和打包的实际历史读取，刷新 profile/inventory，不能只删除声明。停止构建后再复核实际文件访问及完整闭包。
2. 对 DataArk、面板、UFS、RamBlock 等逐项比较固定上游、现有补丁和历史源码，将所需的唯一差异及许可信息纳入设备仓并提交；启动链、DMA 和并发差异按现有 deep review 门禁处理。
3. 对每个实机或主机验证证据保留必要原件、manifest、日志、哈希及引用；未转录的观察先写入相应 docs，关键本地归档和当前交付在等价性及保留策略确认前不删除。Apple 派生产物仍只留本地，不入 Git。
4. 完整候选从固定输入做空缓存和污染历史两轮隔离构建，对照既有实机镜像及逐项解释的非确定项，按项目要求复核；core 五节点相等不证明整个镜像可复现。
5. 停止所有构建，重测当前物理分配与链接，逐文件复查所有消费者、唯一源码、设备证据和签名/密钥，保留必要归档后另行形成精确名单。已消耗 claim 始终禁止访问、删除或重放；大于 50 文件的批量删除只由用户手动执行。

## 重新测量

在 Windows PowerShell 运行以下只读命令。它输出当前各根、类别和第一层项，跳过所有 claim 的属性查询和打开；文件变化时结果与本快照不同。匹配五个 core 摘要的候选按名称或已知对象大小筛选，因此不是所有可复现文件的穷尽搜索。

```powershell
$scan = @'
const fs = require('fs'), path = require('path'), crypto = require('crypto');
const base = String.raw`D:\Code\PortingiOS\enuma\UniXNU-enuma`;
const home = path.dirname(base), bk = path.join(path.dirname(home), 'buildkit');
const roots = [['out', path.join(base, 'out')], ['cache', path.join(base, '.cache')],
  ['external', path.join(home, 'external', 'enuma-core-ext')],
  ['workspace-out', path.join(home, 'out')], ['workspace-cache', path.join(home, '.cache')],
  ['buildkit-out', path.join(bk, 'out')], ['buildkit-cache', path.join(bk, '.bk-cache')]];
const legacy = {out: new Set(['bootprogress-lsw-exact-20261201-c',
  'keystore-panel-20261127-r1', 'ufs-sm8250-ustack-20261124-r64',
  'ufs-sm8250-launchd-data-20261119-r1', 'ufs-sm8250-startroot-mode0-20261118-r1',
  'bb-kdebug-trace-20261128-r1', 'bb-kdebug-trace-20261128-r3-presenter-skip',
  'bootprogress-display-events-20261126-r4', 'bootprogress-full-link-20261125-r6',
  'ufs-sm8250-fp-20261124-r65', 'crash-observe-20261127-r1',
  'crash-observe-20261127-r2', 'bootprogress-live-wait-lsd-r13', 'seed-ls-a']),
  cache: new Set(['bootprogress-sheng-c8f92b.git'])};
const inv = JSON.parse(fs.readFileSync(path.join(base, 'inputs/enuma-legacy/inventory.json'), 'utf8'));
for (const x of inv.inputs) {
  const a = x.path.replace(/\\/g, '/').split('/');
  if (a.length > 1 && (a[0] === 'out' || a[0] === '.cache'))
    legacy[a[0] === 'out' ? 'out' : 'cache'].add(a[1]);
}
const evidence = {out: new Set(['_retained-audit-docs', '_retained-images', '_retained-signing']),
  cache: new Set()};
const ref = /(?:^|[^\w])(?:\.\.\/)*(out|\.cache)\/([^/\s`'"<>():;，。、\[\]*]+)/gm;
for (const name of fs.readdirSync(path.join(base, 'docs'))) {
  if (!name.endsWith('.md') || (!/(observation|device|flash)/i.test(name) &&
      name !== 'enuma-data-store-20261201.md')) continue;
  const text = fs.readFileSync(path.join(base, 'docs', name), 'utf8');
  let m; ref.lastIndex = 0;
  while ((m = ref.exec(text))) evidence[m[1] === 'out' ? 'out' : 'cache'].add(m[2]);
}
const hashes = new Set([
  '7b2201d7577aa638aa94c7ad35b81d5fea2e501f5f863e6592dbc3c2d1a231ed',
  'cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89',
  '6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395',
  'f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de',
  '9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a']);
const names = new Set(['headers.tar', 'libShengUfs.a', 'libRamBlock.a', 'kern_exec.o',
  'video_console.o', 'headers-0.bin', 'shengufs-0.bin', 'ramblock-bindings-1.bin',
  'kernel-objects-0.bin', 'kernel-objects-1.bin']);
const sizes = new Set([526528, 305832, 607816, 471984]);
const exts = new Set(['.c', '.cc', '.cpp', '.cxx', '.h', '.hh', '.hpp', '.inc', '.S', '.s']);
const rows = new Map(), totals = {}, seen = new Set(), claims = [];
let files = 0, dirs = 0, duplicates = 0;
function add(o, k, n) { o[k] = (o[k] || 0) + n; }
for (const [key, root] of roots) {
  if (!fs.existsSync(root)) throw Error('missing root ' + root);
  const stack = [[root, '']];
  while (stack.length) {
    const [p, rel] = stack.pop(), st = fs.lstatSync(p);
    if (st.nlink > 1) {
      const id = st.dev + ':' + st.ino;
      if (seen.has(id)) { duplicates++; continue; }
      seen.add(id);
    }
    const parts = rel ? rel.split('/') : [], part = parts[0] || '.';
    const id = JSON.stringify([key, part]);
    if (!rows.has(id)) rows.set(id, {});
    const row = rows.get(id), logical = st.size, physical = st.blocks * 512;
    let matching = false;
    if (st.isFile() && (names.has(path.basename(p)) ||
        ((p.endsWith('.o') || p.endsWith('.a')) && sizes.has(st.size)))) {
      matching = hashes.has(crypto.createHash('sha256').update(fs.readFileSync(p)).digest('hex'));
    }
    const ev = key in evidence && (evidence[key].has(part) ||
      (key === 'out' && part.startsWith('enuma-core-verifier-20261202')));
    const lg = key in legacy && legacy[key].has(part);
    const cat = key === 'external' || (key === 'cache' && part === 'firmware') ? 'external' :
      ev ? 'evidence' : lg ? 'legacy-candidate' :
      st.isFile() && parts.length > 2 && ['src', 'source'].includes(parts[1].toLowerCase()) &&
        exts.has(path.extname(p)) ? 'unique-source-potential' :
      matching ? 'rebuildable-now' : 'other';
    add(row, 'logical', logical); add(row, 'physical', physical);
    add(row, cat + '-logical', logical); add(row, cat + '-physical', physical);
    add(totals, key + '-logical', logical); add(totals, key + '-physical', physical);
    add(totals, cat + '-logical', logical); add(totals, cat + '-physical', physical);
    if (st.isDirectory()) {
      dirs++;
      const entries = fs.readdirSync(p, {withFileTypes: true});
      entries.sort((a, b) => a.name.localeCompare(b.name, 'en'));
      for (const e of entries) {
        const next = (rel ? rel + '/' : '') + e.name;
        if (e.name.endsWith('.claimed')) { claims.push([key, next]); continue; }
        stack.push([path.join(p, e.name), next]);
      }
    } else files++;
  }
}
console.log('SUMMARY', JSON.stringify({totals, files, dirs, duplicates, claims: claims.length}));
for (const claim of claims) console.log('CLAIM', JSON.stringify(claim));
for (const [key, row] of [...rows].sort((a, b) => a[0].localeCompare(b[0])))
  console.log('ROW', key, JSON.stringify(row));
'@
$scan | node -
if ($LASTEXITCODE -ne 0) { throw "space scan failed: $LASTEXITCODE" }
```

## 完整第一层索引

索引保存 934 个第一层项及其已分配字节，包含直接文件和根自身的 `.`。每行解码后依次是 `[路径, 总分配, evidence, legacy-candidate, external, unique-source待核, rebuildable-now, other]`；六列相加等于总分配。根代号 `out`、`cache`、`external` 分别对应上文三个扫描根。该快照不包括 claim 本身，也不包含另外四个单列的工作区/buildkit 根；它只是索引，不是删除名单。

<details>
<summary>压缩目录索引</summary>

```text
<!-- SPACE_INDEX_BEGIN -->
H4sIAAAAAAACCrV9y5LzuJLeu9S6+A/ul+UsJuzVbOwILyZOTFAUVMXzS6SapKr/mpVfwM/qV3AkAJIARJGgSj4nopuVzfwEgLgk8vof//FWldWn+Zdfb+9YUMXQ+/x/R/jH+/gOVl1hvuqjaSrz6/r99s6QFsH78Of8dnnsTNMWfXvrKlMQRATGmL29U8qVJAGbI8yM
//rf/u3f/+f/+HUwp7YzRXXFuvt1OW79WnPs2vpY9N/9qR9/jRQYU0zx2ztBTIVds38/4q5uXWeaoTi3VXn+NfwZ3t5D3gW+26kvYFyGevguPq7D1N2CIKyxHBuQNGMGOrTtcO3aj870fdF/muajqNRJk8Ovj3p4e+eYaazYOwqe1hD+7spr0dHi2pnTuf74HH5de7wx
godbfT4WWHX20yqsw28Ef969qruCIPc6JkSpcOrA3ykDwdnYR3Oq2uZUfxRDZ8yv/jOr8ePkLOrmaP4UhO1o3G/TNeac+0vX8vvclscCRr2+fGSz1UdcHH6d24+sUYDX3ctZXbCvb65L/+7lo8t99y9zuWmCcl/vysvh3Fa/i2vXHkyf+8lhDbWH3nRfZvpyO9na5vwN
vEVn+tvFkG0M+0/3WT5NeTRdv93LqrwOt85zlbdjPRTmTz1kMH6a6jessKI87nr9VDdlxtT0DH5Z/rNvm10MmQ0aV3HGqxdzabvvS3kt2i/TnctrLiPMzoLQrmjMRznUX6bP5oQ5V3SmartjLg9MobKCnyku5fVaNx/TBMzlPg6F+etWf5Vnu/9kzd+qPZ9NNcSHR2vP
VtisN5Z8yH2um9+FXXOmy/3ty6Uein4wV4zcEbfe1fl9te91vfP1cuf7h53vVzvfP+583+x8/5T3/rXsTHGojjkHWtU2Q93czLhxF3anzJkUCd/RXE0DJ2qds41XV4K7UfJBxSgbjdIU7MnnIWtbWgVyq2NPS8YWHOu+go0oQxh6gBD14YFMWF0JCVhPZT+AlPDcOKwh
5Q0E6QrTDN13MZh+/4/XfXsuB3Ms0OHEjqqU5njQ7KTkQR4MrZRkWFVCHVhWQya0Ay3p4SQ0QkIzIg4HLVBZSVkhJEp+lG/vWlHEAjj790O8Iz1JohEhpsKsIlgdS1oRYQyvThXGfF/rzIESgnF5kJgxQpDCmh5MhTXmhlOlttFoB6L3tezKoW6bojfnkz0sMgeedsWt
N11R3obPtqv/C8Yf7/l2nSkHY4+GL9P10AT79fumvPaf7TDfjw7bp9zRfNWVmWTr8Z54f1EM1sCxLj+K82lbZDlePqzgZZvxYEGZ5nYpi9PtfC7q5nobxusdYW/vBAtKorZ4Ssr+YQbzBcvP85Kiuhwx7L2/+uFoum7j5x/zb/RwhZ388OfJz36e/vDn6c9+nv3w59nq
zXyFkf/wh3nGDw9/d9diaG/V58wKe7e7ze1m3TXXHgCQnwLQJ/ud+a0esPKcZv8ZurIaiq5tB7c5o2R3Dn7tVDd1/zkpOh60yb91Lavf5YdZvGVuS0QeZKcY5rmia0FnyiP8boboErAv3gs2mLvL32UHuzySWlEq/A4f/RWNk9WzFJeyqU+mH3J+IuYgGSxdeTF90TFe
tFX39k6k4JQrFMrAE22JDVio1lSSmMXTZpbPqi7O5Xd7A1HpqzZ/T0fl2zslUkRKREeImCka2duqD3iZxCjSrTrCzFtfyg9z+irKpjx/93UPRxuPWRwhYGn6K9wA7WUZbqBHcx7K7dEc+YJL8oNFEL+Z8aHqa/93cTJD9QnSytB2Gao7y1M3p9a+ynG4MDgO1oWdzZ0Q
RX2tMlRo0eubrTjD7d9rdt7eFVNE4fBtTwkYQDlcHG/Xt3fGEY+Q4e/5zYs51uXbu2REKBFpvkfS/G5jtR12uRflsbwOpgtmkaZURRc/R1hnt8qjors1TYC1/SmXoH4EArdLu0vP/cFMI81CMd9TlhHcPeZHjXAQ/bmeTRLk7Z3AR4iWmiVsQ7ixfRUQDZE009FScIRV
pFS63zc0cNSZIdy0KMYkYnaEdfYXTLcIirwG67OF2+8rkF4C8sNvdXc2YSYEFZFOyFFW+U/1HxOdUgTH+4sjBBheHet03+35WJTdUJ/KKuPch65Pp0LW2yB42R8iJMuQM/F47fG2qBWKdyCTVGdTNuOAOFuKvdumd91lhP0C4rUcqs/eDP3bO8ZcRgveEYJ3YST6ofww
b+9UaRztM44QvAxDMO648D6WOuqGpyQc9eXadgPMi8LqKzLU7pavMyfTOe0AYVyGb9u/g9etWsTk25SuXXu8VVaN0pmqvhrQrBQdKfqqq6/Dr/6zJFw8FGE6oYp9Bj7gcMoaeHUF1u10Wa+63y7KYTCX64AzpJd7LpLJ5WdkXkfHz2HNgZkc7SETvB/aa/E3TPGt8fm7
rIftd0CsPJe3JgcP3r2C7qsf8hrr2pljbJ3f3gHcD+VgVtqs72fpyrufoA5vL9f6nLGVAoOHzZlBumj/bkxn9W3Xzrj5nfUj4czb/JF90HYQj+3Hrl4fdq98fdg1UoddXT6Mqy2z8cGMfDwVDvlTcX53ay5W+weuchuhs1/uYMhpTH2tikNZ/c64a9n393zCatcnrIq+
PJmpMUSj+JboCAlLxg6oj/tH/Lirn8cd/Yz8NwpnrHRauJXbOegIvkw3Kbuqz7JucqS2zpyKtiubD3OtQVHDMGI6liAsJea41tfSir1ExuKZo8Qv93VX3/q3d8rAnhOJQY4Svg6eI7MrzfpIuZcnVVuWiq27Nc6pLbD1r/+KZQB75D4GspeB7mVguxg+TOPcZTKm961x
UnwoJm7+AMiu4LyxLZLdmmL47IypjyBJ7uhDaFKzRq7Jklbugfmq+/pwNkXX3gbTF9fywxx/wD+U9TmXvTdVcQpc5XwH6KbJtTfD7VqYPwPb/n7uXe9dsuvtQ8brl8utaE+nc91EShyko27bvxMuUGcGPd6421kWO0+K+hiyYYTVtI1QKRSFH5aE3f/ixP5luvr0HaAI
zmnYSfv3BjcYOMKGMMmi09ARAhC4LhYl3AQb4y5RM/f6NAFO6k0WQ3s5P1xM/k3QK9SN6Xvrq7ux51seUZTXU1/cbvXR8my3R8y+hU6bcTv12aygeLCjcah383SmN2VXfWYxDrc+2ILWp/LQld+TuWtzTlgjfuDTkeUoZplg3xrK7sMMxUc5mAwz0vAJZ9qkHiJ2uTCO
tY5aONECzsu1KD9MM4A+VBIaLUpLCN5t23P/9q6IVCjWtztK8CaYB8G1ujweikNXHz8eS43ju95m4/+58OKo90l8HCYN0MYYPXD9C9g3PigAWJee0ewTsBKEqRRRw2faAkSyI8LEUBSzSNzxlAVuu8HUs14TF8giMBrpmRwh5ocrWduAlfzjVnbHDEMZcAX+JOvz1778
px6c7PD2rrREUaccIWUYTAfqmejTTCOzcdQBQqDdCb8KlgKTqHOeEnN/ls2xPZ2KQ3trjmUHUrBSLJrhjrDMdjR9/dFkzD6wV3ZmqDtzmd0UYHOnTGERfQNLuOOmyH6/cggnLSI4EvQdIeadTNNVa83FnIs4xMJTHnCNCvDNQ9hyNYP58L5Uk8B17dpr25dn0G4SLOT0
QacAEyqVQoomDf9dns/996UvqrI51kdwlAq6jllkc7V/x/yXumqPJolrgZ1C6nivc4SYuT30RT2Yzt55N7+uUyi7fh/q5mg9k2edv0AiUANPcgjmQt8voRBrdggMtf8ZfQ9BnJY72K6QjNaUI6zw34brLbQGEoKVRNaoHzwu7NghipNwZhApNWeIqWlQiLQbsJRcYZpO
YphDpoNJfG57a/nN2IyuXTu0VXt2USYw/Xi8ITlCwnQ7nOuquJRDB/4PUzQUFjI9UKVOj4jO3Hpj7xtN2w91BQr6MajpLqoJbfPC5NEI89hg5Cjr3LABEhRNc0dYYuvM9Vx+JyeiTJwwZOyAAdz9YLUP3rIS7L3b36a/HS7jURGO8jYnOFwey8H7If3d1fO+MDp8xoJf
zD5fCsEucambaLfajkALMdzyDPptd9Kx6Yg450tOCVNrAJFxGmA0mfU3E4xGd1v7CLO07YJfitR82rEnHIKkxOnGPSJd2qMJm0ICRwg/qivj8ch31e2g0QpwhADm6jZ4sO3BUX5t62ZYc3lZZCDrHP3QmfLy8IUv03wVN3Oq394pklTFHg8jKXx/FMVYZ/cY54QfntDu
nofubn5oASUcydRfwQ5XOnwJhlvA42qcHdG2NDKe2Wl8NrVi/u1Nc2oWyGwybPti6G59KBmRxAmHxB44HiPRsMzsUgkW7X+OMAP4reN+xq2OluOyTkX99r3RvX0pmxvIqG1TnW/2+2aNkmMeR9rewLYYR3EawoSnV+Z341fsr0S3gPBCEL3rY+7c8BJEgkGaRyvicLGx
BP93JmAdYCb8xh48Wo72NvzLf3ZmKOvGHP2BcGyrHhyxNJx8/l/Rgo2ZrE9e//YupFZIwxk/P62wjY6Nk5u61RoQrRLnCk+5BwDZv24+LI+iVJP54f5n+xuYOc3RgNZFY8RRKDjZc30kjjy/Vq9o9o3+BnPk+3qh9PwXiAuIYixCaYMTBXI7RoRPFxlgBTUJBOwVnfFR
v9O3xZgqEZ/DjjLyHg7F76M53EYpl6iig69MNWII/heyTsR7bvB6MHcYFCsuNQkf74bzMQbMTSU0oVKK4GkHgg3H7k0DnnT97/oKgIoKzCQJnjYBO+K1gW9LzZhpD/nTdkxwmOnE5dRT9kKRt6UOzbRHeJGOlCj/1RCN8wXMxHUcx45glScTxxMD9lh5YpVdYHZKhEZL
mbhAbeIkrdS18XE01Mg4Rer7H+Qw+uBfPf0YEs4KhikBV+FF5mPdWwk7WGgWKvfHR35rqxv5hVsvCHHBU+/MibgLjjg4ia2GIHi8n+sZcNPHhcZILWKlykRchbRBHX3cYyKRYrF7OBD24diuCp3crBxlHxLocKgW8XnsKfuQ4P6DiBbaiu3BY97wR4oOmF0PTfB3ENaH
ZGYkAsOdJRxiR3nM7MyqHsEOL2ECEYKjeTnRsoFAkMNwdmEeyXIjLRuIOSBKadSiiZYNxN0qxhaPcCVIgudoO/CssP/2zjURsSuxp+yAcv6i5ug8Ru3aE4JoKpO154n5yNA8lAjUnpINIlx7FIabbPi4Pr/voUCHpxBKlHiW8hih4+5+Gu++i/FHdwDgxhXFl/m9l3Ic
byCWkA3h9luKMecEhY/rA3I2H2X1XbRXE+y29mhr3UDB4iNC0NimMNH2g9r1zGWiAPaU3XBv7xwJIaMF7Sn5WOCitaKTzgPprOGIIiZYdJmylB0w/uCkoMNEySnniDvAqANjkqm7I9MRd4AxD6Y5RAgEjxtTDHzHD2XgQO/Fc6GTk8ERdoBYJ3ipE1nPUXbAWPO+4IzI
1Bt7JO4Ag1GiikiN4vNqJu4A49b4xDFGicfTRNwBBnsm4ZKLJF5lJu4Ak65llONElT0Rd4ApB8YUTa6xE3ETDCzc3h1xvko8tG6sQjVtMwzf0Q6vHmpJVpE6NUuu0JW7ZTgRN6GS1jzXs7AxiEt+9+Uc8THOZAZJR5pwhWIpzxJykUgARQnlcdiCJTyG6sALuRvq8uwi
ftK2beg9VgFDU5O9nCqZmjwd5TGag7gbsMdeEpsw4WgRjWkc4GoJj3HA7X7k13YfVojGEI6QDQEWOM1xNJkcIRvC7sCaMBYriiwlG4S5/U0rJeJdZCJmQ/l9VymUuEJMxGwoAROQezPtPAMtJRtE2q4pjlRs/JuJ2VDKQ3GquAgfM05xC1V1bQ/ui8PneAoIoShO9xJP
3AGmfgp27o9Fh4kDtd3UXOA4BmomZoJ5n5AZUmAdL5eZuAfSdlYhhWh6sntiJljX/j2UH1EDwSCM0gZa4j7M0ZrjmopBa5ssBk98CvbgWwseA3ettcRdsL6RWIJMGTzmTusRLek0C7w+p05b4j4831suGYkVmxMxD89PG6FicWQmZsHQab5Ad7giqdjliZlg8ZgRjBMP
1Ym4D+/g2ydEknpoIubheRjNkR366I/sqdH2c1w+RbavhGuJaSJFTcQnQP0kkVTFvlgz8QnQyoMyEfu/zcQnQI0bUyruJXZPfAL05EHB2YCkoJb4BOjH2FLQqN+19KGafR3004MSEku9M/EJ0Pr/R0v/+cKWTu4F5QtbOoEeftpSG8JYdJC6bz4MCUeJ+XEiZsMN5QfE
agSoFFF9t+wdcSeq7bSU3NpZg8fcY2vGizZhcKRW6SbsiXsRDy8bSd9ZSkh6pnpiJhAOvwWTWN0dqY6YDXeq/7gkMJADMFZMWkI2UHwSIooJTXcyR9yLeBg7y7VQd50FYi6ibxoSAuT/+XHnjNOBCAFqjLsj2hNz0ez9FkxymOpY/veUXUA2NogoHpuMHCUXKF5QL+hi
/CkxxfruQHbETEDXMK4YBAwEj7lfctp6x6uXJIkVeSZmQvl7sySYpIo8R1zG6f8eXUawk6wYSSUgRh6KPyH3eKuQJE5JMRO3MUBi4gzH2TY8ZZv76FugkLxbqY64jeHFK3CyFekB64jbGKcXYMTbmSJYilQQd8RsqPH7KBV7Ic7Eh1Dmz+RuMc4Te7Hg/E5adMRcpMPL
kCqPRKhkLHzcWJL3SMe3JXYmrZ7NHpjssUbrHi65oTEUrs8QVYzxjDtQDz9AvXZtteyaoShJVtBI2gEEukmEFIlEIU/ZAQOuA5BaKdLee8oOGGdBU5pQEYu4E3EHGB+Do3ItEw9grKMf1UjD2g4e16esA4MQLe/xH7rfE/H2rglh82GCsXIWLHBMZA/mbScgXtwGyhyd
Kn82sFOUjL4jLOPY1IWzhQm6yBFNRDFHWQa42SCTKRrAT8mVKjZZEMS698TymyNkQziDLuiMEh3kRMyGcpORSJnuehMxG4p7KBXvdQExG8o5dhB154g3EbOh5GoKziwI5bwq7hUyEzEbSnsorrgm4eP6OnNmnyDuCmazjd8Iu+UIiwBjqEI8DzVOYm8dIRfB22uSI9xR
cjFg/oFcGItpjpKLYSceEYJJmMPB4/qg3iG9vYNjeDQgjrDB/id1oCQQk6ise8T0uN4WW7YpRmGE0Fi74Cg5/MS3gujYD3cm5qBQj0IpeDUGj3d9cdnz/jS30OebY4Yji5fQnIOiEDPGRKg896mdbFqb/zR/pkwNhLsUNxvG4JC9sOydkGtBDZapK/vPueyQ+z3php5w
Tjlzdo7oj7jTDxBIeA8Ct1mlkhi0iZgJ9f1zoAhhCWwZ4VJHYWAg7k0lDfxAga9AIsN74jKkzS1EwhGHndKuG6UZT+MEJuIeNFLcmmvdNFaz9jpYWrwY9CdALGpdeWg7EJg+bHwxHLZExuLlRMvG9J+FEESYQvH1cSJmo00zGVgForG4MRFz8Z5sGHjQrMbPWhZXZmUh
rg/+q40VLbvfRTm0l7qK7qJaYMXU7C7AMBV2C9ICM8oCN96HKM7U/Eqswwux2tMJ0JASaM4yEKAhxkTg6piiNe2tmT1vw0EL0nPFjUN8Fme34Q6vhXu2u1XbdZA//bNt475KTOZg+QmIaB0YyzZQDi9BsT3bhXOsLcy1bMaI3lEBQ0lgAJxHB2k6i8ZbMNh+OCkIRUsf
jkaKjg2wwwuxnp0By2hfoH55ZVe/nOblpXjPd7kvD2dznNFA7uAK6vJEaRKjfInrEM/yB/HOFuUn3enMtWtfhNUbcyzOfTxEmOMgmmmCwxjxIIAgB4y+Eoy9EoyDDk4wwuYbwQQnkUAQYy3yAW3TgtCGsGnh1WJCMs3SxHDHD7JZgJY+Jxc6COXZAjv8CCyeZj9sWQL2
s5bdfc3SfkzO6MLckEhgopdmhz2AvshPu3gHc3gNzLPbngOir+kWfU236M+75Q6G/tL+NtHehyXjelGQpJH1fgZqzz+RFxJ2/EN+4gREKtD9PgQCYqRjeQByeAFGJOa/AOl1bXp6wkRYP0IZc42k1wRpza+LMg5iWOSCHV4J9pqOhgHwr+pvinmwWkWI6787NBEeC2jt
wHu25w++LtIyyJATb3U8CAlbwTm8COfpnjVFd7y723LC7o9JexlVcuGYTEAOrwB5UYe+nPX45+2Zry0vAHqyc18PNj7MqBSR3niibUJcy763pyQlUqolFQRRguF7FcQiEvkh0o86FHQljGuOG6AWDvwEgzyHEYRK2a44VaRgjJM5sIcR7gI74L+A3WcJ6VpFI+JMCiuW
gYectgGECTw7JvsGgCHPRlwTgREN45WWwezYPtkQ/10wEZyzIB1COBYcY4EF2gYiD6pMbHBB6KGUcx6d6be55HjhIPlKcwJF4ylmV9/F8RScsRzEZhwWjmbLWTwshAUq5lUs8gSWvSddyqqd0oZpKK2lBZXW2TV4XB5tC9B/94O5fHTtbTLGSfCIZEprHtvBZuI6TEdi
JE0YZ0mJyZG4gUQTJKpQHGg3E++Rhq5s+tOca9hm24GY49iAZCkjt2luNvtzV/5dfOHis4bU3DWUYPT+ur8OdbOSZdFjXEqbrxYq2/fFoezNnPXHmisZQ9HWAh2REFT3zigUgJTzTpuiRVoAByW4ZMtQTAn+GGr2fHkJXJjBZcTimIWu9QEWZTRINvEA669bPe/LLukN
Z1wERhiMlJ1c4OMD2VnYAqL5M3qLVpF5EZooIFmUigC5zYbNhIScHPMGGQCO+eRO9XmKfCCIWEMRl4ozglSUfYwgDBlgmOCUIb04hA8xiUt6iykJnAUkRVwQG00pBReBD0QA2d6Gvj6aomm7S3mu/8vELRWQHSmKcxo/DxzYVt+1E9QWc1SYJ7lXJ9oCXJwQfGwaHGpO
EJmf7jaxdZRo2O4HMBMFEjmCyYpCOPf89ADF7j22bkBi+UCCkyD42m/tPredRJxLkK+2weDQATAaRGBP5wTowhAP1DQrOORJnL9uZVc2A+xmfkN8WVdXoZ/u+Drqs8Ngq0sWp7rrh6Ju+qG8U0aAMEGxjfgLHtfmzTqmFzeIOxwWRASsOJdPNNbLHi8HhoR9w9RoHlwq
YmytGHoKm/wQ20YSLHw0FJR6upMQuVaSEpWN2ji3Ys35nfRKGKY8PQEfIs2COEGc0Hs4aLsgYy3WTETyQ0QoIjCra8HkYn3zoyzJ4dpnLIjrWERLTWk/xvTZiPE2pjMNRQEbD+HIy+Dsh30p2k/a9tFex1RMY5JJe5QKIsBryP/rwTYGzEFS5AiAILisxRmRPSkThNq0
Kip2U/SUTAgG7RCa8Th9iSdlgnDn3Yac2Bg8PhiVpXs9JjIIgF/aZZiSiK0AufNA4yTQxlEe89kyZI71zpNOh250C6x0OoWoZmhZL0I5Dv17HqCQfSinsh9sGtSTgXqrU6AxSIqLyoTTsSvOLcjTRd18mX6oP8L08jbvKhMkSYvgKCMGfP/qeoOsb1B9rwtmwFplF2C9
TzdtfVAlib19R9rEBsa0KGkPd+UQV7Q2dQO1xoaiuhz75ezx8Jav8Nse/mmqYSllshKchjI2kcoGpUKsgWABzrfbaQI/jslBDkPuMu8wEf2RNMVD+BLdCQjn4DWVpDGbiCOIq857LAj+ZAJPVY1A/YFE5OA+UibOvoAix99JJSS7V1KtJFMqDgCaiQFElMbX8q4mx4KS
efGQ+WTRDHGqWFzPZCYusG94yDLEiWbxAMzEBbw5JTPiFBK8pZyOOHFeB6sL8cKIxJwpPit7p9AHiTnCTMzxTiEj2cVo407tGVe1zameCtPQKaWNQC4zR5RH0dMyYDpX4gaL1Ht9pG1j2IqfsWeoIyyw/nUzc9GN6ddtKuGkB46WAWGTjUiNZTwFJ9omBNzaoYZQlLDM
UWJeWLyraZ/da9f2XFfftrz7ZhnAmcu16S6dGqZvaWE193fMDcnsw+oLBCFB4Iidn+62Rctpx2OOc4E85AJUNFF2T08bGa+27ncQfuY2eUI11CaJgn9G2sQ6ixRO1A1Sw/r5sLLdb3FDzzWb0/AS4XX20YhtoTAoKKfnhDozipaB08M6zIOjaJnJVnRLVoWUNrgnbQN4
hMggdXIeoFsjiCwMjV0jm6OTAjILSPGsIg8BhWZsV5chNamYV+CExSjDcunzL1QciZx3JqFkqRmdqeqrcXK5DZGPdNmOssJGLRuP0zJ7ykM2m/k8Dk4aKQEPVOvrYgHFlUOJVYDu75GvI7SYy+NA0qckFYCjTK8z6raZE6gwB+d1BMsOs8i24AgzF/Nc9R8oI+uYqNJx
WJwjTExcFMfv87GwxUpC8RNJodMKVyNt4hZoPt4DZi4VJPEkcbVEaxCzgsNszugES0suEg1GdU4kDyM2/H2aSSaD+8Ncohs2vMhOwBkPIlOZBvW2FXrGgnQoAGnba+DPN7pZuo6IpI7IRHvI7xZRiIIU1pF6baZtoHhJBl4PlTQjhKVlQJBnIdzt33ouSyWsqJmMhaWt
88PnRPHx6girbE//Zkd/PPhQ0eMnI+/59w67W0hPNt4xP9PsmTO7wW6nhVLmdwWdicQ0DlT2lIkZrsoXJ6L0velC/YUq3NGqlYy7PdGyUByGZKApnZ/uDntrhnX3LXvZi516KSMUqgbFcrOnZUAcfg7xOQxXO6I6jiL3lAjh3PtGT1VAw+f7fp9738L4nZAvfd9FSbRd
Hbbx42ajyFakwlV230UrUETHvKNkYfSX8nx+INCtMo4m+A3eMDSaILwVTes8H6arcBCpDsn3YLjGyyHFPCpn5Qk7gP661WawCYdyB3EVb20gHjH6LQdmDdiVUTKTLC0biIRAC5BrQGEyvqdbEybfywfp2rOZOrJ6mYTX4ea5WNYnig0Fyz9VcZb7iZYN53A4RkkNKk9L
cZb8beJGCWuIQ3GtLUfLBHMoJCkPNNHyUEhYE9IW2sKM0WSwPC0Xce6kwgzF4eUTLRPMoXCbc2t+WpzHj1Fo2CQphE5qnHlaJphDkTrWyU+0CQVqC9qK6KNjUJTIhts69fG25Qh3ACDex3clom39uzC9rq8bTLGEwiDvUsEgo3ushTp6JPIO8XcErsO0HRP/8NkZUwzw
j7Q7kOFH6iRB70ibgC6XW8F+2wLUUeHilRIpEU9Y0W+1GO8d52dwEwcTEWdcChHXinGklN3VFWjbc4oBYZBx3h421v9c4Z885yyE4PECdoRtiOTClz2KA0jFy72RaTJ5GeaSXwC4a0OZ0wioilOCC1jdl/0l+pZpEvrwgFhgjTSI63XyHrKTJ/ijyre7+dJWgzNgNIsc
YQUhmkH5Az4xv6QFYTHh+PpiE/AQkmSFdpS9mGFPBY9TYtu/1wBpuN7XnDmXme+m18aGvQiyUHN5J1TbldXZWG9XHC1XX40eReXpFyHAHutQbNaLEEUlanBHWEYpm4+Qd4qcjpSZ5G4LjPmTufJ///f/2TOHQ4xwbjwsPr2KQH+MwH6MwAMELuPKf/bvCMGWkLZFysyf
Kd2eN1czIYOk8Ywzl32XEagMjNZgqrI51sc5r5h157jf3qfiOttb3nM/ACYdwmK9rqesoY9STXcL6j/5QVm12a6BuQRpqWbWooL7rnl0yQNIJybVx/t+g51LsDl98GxPQIShTZTUnqBJYGCdDnDILZWIMQ9LkDMuSBja5kMwGGZh6coljKW+YcSkxnQ2srrJZ/vHJCiQ
1Wq7wt3y3//tfzlALiKnxQAQ09D5bwnwWn6YcMAIZYEqegbThAca/cdIjzqtFArSnkxeLtBpq8TfRn58nvqfAJFcoaWfwJKEipOFnxjK+hzCxTkYIPR5TBKVHqlLQA8GQSEUFMRyRi3fQi4pR2wTOByDRyMtUSB0Rz9CJGMZwxD+SN1UnbkEZ7O93rH4YHWEEReuQeX5
3Poog1NZpfsw+H2xxGPLUjIhbGHaOH2h/XuVfUl62iOap6BQjnRFxHvslrUf6AAGeapiA5ElrGE2bRPk9fMtIhh8e7mI45A8LUTzZT4hFcVkkDyaxL9g9UB/hHKuT6b6rs4msCODLUHTOVoRS2+8dPttCGnK7vxdDOVv036B/qy9Ncey+86VZAHCDs/pa3mEsECIq6Tg
0kjLQwGtgUZSpigjLQ+FhjkNIeAMsbiG4UjLhLMfn/OkhvdEy0JxcxPbcnxU4qQEzUgLoeoWtpkaZnY9JMsDfB8n5QRX3B1iYD9H9xCz2/b0pRB4HiS2Yxocyg+Zwb0kUSuwUKuQMF7bfriTcTZUKwnEsjC3emFLEJb2F6wRwTR2V/OkCKXvb0sLz4GsSKobzGST+WKO
dQkSWnitckWcQDZxup35aXGvfIRx8Bg4EKbGg9oWgsI0rzHeskAYA2sxQikYBJ1G/gwRWGgOeLI9oTHgOQi/ugbTXQLVi3NywEiweZue8ARlyVa0Dua+GmGChxGxwSAJ2EkQu0cMfT4dCqewxu8EIaZRWNr6IYKNh4GhYoIHtccnHIkZwVzHS2kRyX96gXUg804ik03f
uInRm6ptjrY5EknQ785PKxM6cD2dZg+DaPr7cYH+kDBk/yHK4e3uxyOUKGoHUJpycKVEuktRHtvrEKZ/9yczVIFBc9Jqxr38gCnjoe46xavKa1ndbfpaKo7JLGgxJV2Jcw06eZYIECHeUHYfYIWsu7r5iJuoKRLBRBgdaZWiPLA+ASBoGG6Hc91/gjXtfCjvdnXFhGIa
TY5WAvmSKPBfCBM63lz7iyIcFYfJBgJucaKomxrq2EIuPa4JnuGsz5Y/8OCLxBLmMhrciaVGMk49P9EWAUiIoAGBYCoS/9yRtoBw/I0CBM5/1Q0kfT4bm+xWMeffFCnGPC0D7O0dIpYoT5xORtoCwulwqs/nEITYPnGiYzPhRHsIEo4Mpw6FytjveaI9RKEhCqimFJJM
yulWAtcwu6dwhRDVWCx9ptP0nVnRCcjXxwRUNLWHavh8t4mMALd5UHjRCQVXBdiG48IbEy0DQgME1A2J8x5MtBwIe2OBRGqw9cxPaEdPdBV2ZaFTORjHJ4bjz7EuP8LFI2GKKCH0XKBsSmZMBdxb6fKoWKR4KUNVbAplWVS8EEfaAkx9rUg4S6A5mFB7VkxZ3l26TooJ
kUJrsgHDHczD66lnGQNMyt99fQx6Qe12gpmygzA/5WAdDn1VNgEYlEa2GsVh9C6we2ZUNkRQ5WzSHJIvPPhwK79gzYhMMrC4zE85zQ09VrH28SpCCsLCmy9FNp8G/BeKZXJ9SRFN09+mOjAQos/d5qyS0hITbQ3M3a/Db4NcZxW0MHjK6WwQBDD2lQsllAYzcPCYheU9
RWI4irVgKFTdjENHsaaUUrn2ZU+Hqr1Nqig7dvZohHBM0BjPTzktTNBgokh3GEiWhFeOtH1oqjiYk41IvZrGmYVhajOrVkKpFYIrKpHGizvJ2o/Yz41cDsL5KWcAPudFDUNpT0KsEINb7fz0BBJzmxxPHDQn2gpSfa3CyewcABRU+SbTx3BbJ9C5XpZ+RrQpzG5uHKbe
McNfIggnEG4Vp9MZafugCSku5tJ239bFC8YASk4mbpkjbS90CLcAvALnvFeDQbVrhksRCKXescLRVrD6qjybEIu7dpEgpGTspqUtYdXDXFYAhCe7Y2GdJGmaaQsYtk9VtBKYlQehwEZ81k+0FZhIVqZO2k6LRE60NZzTnxDJzl4ptQB1+fy09tF80JjfNX1ZGkE50noO
VMAwuMwpqJnGmi2O0bUP22IPGakUkTyWcz1tAaATIlyP3Mq4WNgqwfPTWm8Aof++HNrzHAXnjrvAwkchWaBKnFtDkHBMObZbNBNJwauJtghwjcQXruAWWFTt5WKd+riEY22+4E7KZy6VVFotblj3oE8Cjd50gYQnwMmWwzUmVm/OxCWcyzUSE6OYWC4wYiIuPDXRcsCe
gqAhBHUQmJKoRMpEW4ZoD30IYiMHtBSBAcqH28Aga2wzxy0hDWU3OF/+9mjQHAfg1hfGDCNGSfi4Nq9nuL/raxAOAGs0CAgjRLs/NCSpQmgZqu3Mh2kv4WJ1O6KStlTY/LTWpOFTBggC+fgoNTugxPFRoSUwgumbMryxcFEcelCZ1l9gajyV9dnWa9Y6qLA8fYPYI24D
t26q8+0YYCotA7XLiEkUEYsb3BJm258uv12NxAkWKybnEEqBhPMKxSSqarcObPc+hAJPUMiSiFz+RU0hA+7icP65mjnmDJCkncFEB5kcgw+jsfUNWEC69cOsqrJrgRWXuu9BFeYyLVhNr/D2eo9r++09VhVR0PM8bCi7SRSB5HTB0/IEtLKKAeNeU5lEW6yhMvt0ZZhU
h4QpzWgqBj0AOlggRIPMZSEQV0Qkp/sDoOpVQE7ba0OMUQokMWNaJdbUR0DGtogJOs/PoEUaYZIY1h8B2cIy3N6lUPCU88FO9R9zdPpnTgSbsx9MVxOJmUJarY6NQzn8EMXLz64xkYGRCaLswQEDD251aBvm8BqYWEcPhdZm0TvCw4Tk9C7W1v8Ab8wn4doFKUCntR/l
kiCAmYFz+CmOrf3qRwnh+SCM5gATkqBNlEOIkuKtT2gH0JgPazuAID3E2JzudmwLJkwnvgWrQGDVV1jjewdCTAVLXAwWkdKJhHhg5wuHiIeFdrbhDj+ES9oV7R3hvhaHea0BHV4FFG9OKkiUFHYQU81JPtxhL9xUd3RyYln2r0AkzNrDQd1h54cWNs3tXkhmQ5iCm85U
l0kRRTDe3UYwMBAhZuXn5HQhhEKJB9U2ICwIxPksGXhJA24+nIjQtNX7FCPVcfIfggw4ksVJjhzhnsvWOp35BILixhIc/ILH+71h5A9tmjbVjGJxGXBLuGMbvZFHTiuJSC4F1S4ra/D8+Mfvc+7aRqx7KTmJrJ3P+DFZElUcIo1jn4+JmPC7u/eUnTYA0ZB6KM4vNREf
gkQuKKB5tDxw3KMUiIcJs/zyg/jFFqqfdWAZTfOkrHrTJAjjhITKkqHv6tqQrkCQyPk4scyIwCqzgkGTJD8o8YrJaQfbhfHt8qibZujSMhqQySX8ukxybFVQUS6PCWWonYvkcijGopXI8y7Xvh3L+aI4qnQmrqIs1YF1Lue+dKuSSc6+iZjgTgUsnisT9RDl8BKUnSU0
Upz7Ek+M8UBwm+vMUBJ4Za3DHDIrPa2j/LBnP6xVsw13eC3cz7r7VZzbj37Do/mOZy7lwAKT3FIpB4Lww4XxFRRwIHA1Wyy6gGiQnnQBgTyPMCbLZjJ03b9PbhtmoI/4mzG7q5gD9OLsrkI8+Gmf9voJ1iCbdkd+lvk7B3Zf1u8sRPIsok1DUNWJD/iDDBV3jJ2pTH0N
j+zV6KOIfyET9pPZqjdhpyzjUKhgOak2qLV2AJLXAkZZxaOYtgiTySCZThYm+SlmnFz7K6v4TxbK+KGFSkN84g8tqdwD3OBXNG+cMEggvvx9BWV87fveQ5KXNIy8umGdubbdsJGMchsGxN1nOvjjqhKbmM/vtstwz261a9Xusyqtb2AdXoj1nAR06kz/eXd9Sy5xCY+L
7+zY0l3FZbckdPaYjJJR4nuh7nE6Wds2iwcV33SSI8zRFsGC/K0pWM6SCdyTwZkxSgBp9S0YnO9nnMA5GTMdGTDuEZfvdxLC1MN2OUIC09Eo+dpGusyRafE7MWvQYThOBO4pCUJm4qHNBEZfy5dVV9U687IK3zjJYe34Ibe0RLFpfCYG/GS9DSwuKxAQ//GP/wdvVbwX
PPQAAA==
<!-- SPACE_INDEX_END -->
```
</details>

在设备仓运行以下只读命令，按每个类别列出所有有非零分配的第一层项及该类别字节数；一个混合目录会出现在多个类别中。

```sh
python3 -B - <<'PY'
import base64, gzip, hashlib, json
from pathlib import Path
text = Path("docs/build-space-preview-20261202.md").read_text(encoding="utf-8")
begin = "<!-- SPACE_INDEX_" + "BEGIN -->"
end = "<!-- SPACE_INDEX_" + "END -->"
packed = base64.b64decode("".join(text.split(begin, 1)[1].split(end, 1)[0].split()), validate=True)
assert hashlib.sha256(packed).hexdigest() == "1679cbbebe3de6dfdefce549a041c10c4b7a7311bd77078d402c7a6600a31d2b"
raw = gzip.decompress(packed)
assert hashlib.sha256(raw).hexdigest() == "2b5a8d20884a439b8bc6e02b5e626434deae38f5a2f6a8fcad65b70c45770ce8"
rows = json.loads(raw)
assert len(rows) == 934
for i, name in enumerate(("evidence", "legacy-candidate", "external",
                           "unique-source-potential", "rebuildable-now", "other"), 2):
    print("\n" + name)
    for row in rows:
        if row[i]:
            print(f"{row[i]:>14}  {row[0]}")
PY
```

## Claim 名单（只列名）

下列 `cache/` 为设备仓 `.cache/`，`workspace-cache/` 为工作区 `.cache/`；列表未读取任何 claim 内容或属性。

```text
cache/arkv-round1-20261201.claimed
cache/bb-kdebug-trace-r2-device-20261128-525a9da6cb914cf8af25c000a1d4841a.claimed
cache/bb-kdebug-trace-r3-presenter-skip-boot-b-20261128-a362a9b8c6454da582115588c61cb167.claimed
cache/bootprogress-display-chain-r2-flash-20261126.claimed
cache/bootprogress-display-events-r4-flash-20261126.claimed
cache/bootprogress-hid-event-r2-flash-20261126.claimed
cache/bootprogress-legacy-open-r4-flash-20261126.claimed
cache/bootprogress-live-wait-lsd-r12-rowtag-boot-b-20261129-da1d72c04b7a4b8a8685e060bc389e0d.claimed
cache/bootprogress-live-wait-owner-r10-boot-b-20261129-3d78f04bb17142b9a19a1969436f5e41.claimed
cache/bootprogress-live-wait-owner-r11-boot-b-20261129-78f978b6648242319ae3c03346163eab.claimed
cache/bootprogress-live-wait-owner-r9-boot-b-20261129-c32418e352b341bcae198d5363252f36.claimed
cache/bootprogress-live-wait-r8-boot-b-20261129-df901ae9ebb74224be9795c61fc2645d.claimed
cache/bootprogress-proc-events-r5-flash-20261126.claimed
cache/bootprogress-r5-flash-20261126.claimed
cache/bootprogress-r6-boot-b-flash-20261126.claimed
cache/bootprogress-run-state-r9-flash-20261126.claimed
cache/bootprogress-upstream-2x-r1-flash-20261126.claimed
cache/bootprogress-wrap-r3-flash-20261126.claimed
cache/cp21r-device-attempt.claimed
cache/cp22r-device-attempt.claimed
cache/cp22r-isolated-b3a3bf690069426bb960ac77c006a5d7/atomic-race/cp22r-device-attempt.claimed
cache/cp22r-isolated-b3a3bf690069426bb960ac77c006a5d7/boot-fail/cp22r-device-attempt.claimed
cache/cp22r-isolated-b3a3bf690069426bb960ac77c006a5d7/existing/cp22r-device-attempt.claimed
cache/cp22r-isolated-b3a3bf690069426bb960ac77c006a5d7/normal/cp22r-device-attempt.claimed
cache/cp23r-device-attempt.claimed
cache/cp24r-device-attempt.claimed
cache/cp25r-device-attempt.claimed
cache/cp26r-device-attempt.claimed
cache/cp27r-device-attempt.claimed
cache/data-ark-direct-20261201.claimed
cache/data-ark-readonly-20261201.claimed
cache/data-ark-rn-rd-20261201.claimed
cache/data-store-cold-readback-20261201.claimed
cache/data-store-first-install-20261201.claimed
cache/data-store-lock-20261201.claimed
cache/enuma-arm64cache-r14-20261122.claimed
cache/enuma-console-r13-20261122.claimed
cache/enuma-cpucal-r16-20261122.claimed
cache/enuma-exit-r17-20261122.claimed
cache/enuma-keystore-r11-20261121.claimed
cache/enuma-r19-flashboot-20261122.claimed
cache/enuma-r21-flashboot-20261122.claimed
cache/enuma-r22-flashboot-20261122.claimed
cache/enuma-r23-flashboot-20261122.claimed
cache/enuma-r24-nodisplay-20261122.claimed
cache/enuma-r26-fbcount-20261123.claimed
cache/enuma-r28-fbchain-20261123.claimed
cache/enuma-r29-bbscan-20261123.claimed
cache/enuma-r30-control-20261123.claimed
cache/enuma-r32-attempt-20261123.claimed
cache/enuma-r34-ipc-20261123.claimed
cache/enuma-r35-scale-20261123.claimed
cache/enuma-r39-aksid-20261123.claimed
cache/enuma-r40-storegeom-20261123.claimed
cache/enuma-r44-matchcnt2fx-20261123.claimed
cache/enuma-r45-ps-20261123.claimed
cache/enuma-srmap-r15-20261122.claimed
cache/enuma-timebase-r8-20261121-r2.claimed
cache/enuma-timebase-r8-20261121.claimed
cache/enuma-timebase-r9-20261121.claimed
cache/enuma-twrp-touch-20261122.claimed
cache/keystore-panel-r1-flash-20261127.claimed
cache/live-roster-r14-20261130.claimed
cache/once-panel-r1-flash-20261128.claimed
cache/seed-ls-dirs-20261201.claimed
cache/seed-migration-only-boot-b-20261130-attempt2.claimed
cache/seed-migration-only-boot-b-20261130-attempt3.claimed
cache/seedfix-display-chain-r1-flash-20261127.claimed
cache/seedfix-systemgroup-r1-flash-20261127.claimed
cache/smmu-route-contexts-r2-device-attempt.claimed
cache/twrp-gpt-slot-b-20261130.claimed
cache/ufs-launchd-cache-mode0-20261119.claimed
cache/ufs-launchd-cache-r2-20261119.claimed
cache/ufs-launchd-cache-r3-20261119.claimed
cache/ufs-launchd-data-r4-20261119.claimed
cache/ufs-media-id-probe-boot-b-20261130-9bae3ec374bd4e04a5ff4eb331b31fea.claimed
cache/ufs-media-panel-boot-b-20261130-d7f3a17db43f4c2cba515cbfa4ef4e4b.claimed
cache/ufs-sm8250-policy-r2-probe-device-attempt.claimed
cache/ufs-sm8250-startroot-mode0-probe-device-attempt.claimed
cache/ufs-store-evidence-boot-b-20261130-attempt1.claimed
cache/ufs-store-maint-panel-boot-b-20261130-attempt1.claimed
cache/ufs-userdata-root-write-20261118-retry1.claimed
cache/ufs-userdata-root-write-20261118.claimed
cache/ufs-userdata-sparse-flash-20261118.claimed
cache/ufs-warm-capacity-r2-enumacp2-device-attempt.claimed
cache/ustack-once-r1-flash-20261128.claimed
workspace-cache/crash-observe-probe2-r1-flash-20261127.claimed
workspace-cache/crash-observe-r1-flash-20261127.claimed
workspace-cache/crash-observe-r3-flash-20261127.claimed
workspace-cache/keystore-restore-r1-flash-20261127.claimed
```
