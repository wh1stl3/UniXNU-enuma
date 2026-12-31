# 2026-12-31 Wave 2 Part 2 实机观测报告：DFPS 120↔60 Hz、VT_DIRECT 零拷贝、抖音冷启时间线与 `.csstore` 双启终验

- **设备**：Xiaomi Pad 5 Pro 5G（`enuma` / `<enuma-serial>` / SM8250-AC / iPadOS 17.7.11 `21H461` / 4 KiB 页）
- **基线提交**：`UniXNU-enuma` `main @ ae6239a`（`UniXNU-sm8250-common` `main @ da11eff`）
- **镜像与门禁**：`out/current/bootimg-0.bin = 182,534,144 B`（`174.08 MiB <= 176 MiB`，余量 `2,015,232 B`），默认保持 `enuma-baseband=0`、`M1=NO`、`ls_opt=1`；`run-build.sh --verify` 全量 7 项 WSL 门禁全绿（`PASS=38 FAIL=0`，Python `108 OK (skipped=2)`，`=== ALL_ENUMA_GATES_PASS ===`）。
- **隐私与仓卫生**：所有临时截图（`.png`/`.raw`）已于验收后立即删除（`REMAINING_MEDIA=0`），零二进制/序列号/PII 入库，未修改 `enuma/ISSUES.md`。

---

## 1. 目标 1：LCD VFP `120 ↔ 60 Hz` DFPS 动态降刷（无 PLL 重锁）

- **改动文件**：
  - `package/display/EnumaDfpsCore.h`（纯 C11 状态机与 60 Hz VTotal/period 推导）
  - `package/display/test_dfps.c`（主机 C11 ASan+UBSan 单测，已接入 `scripts/run_host_c_tests.sh` 及 `.github/workflows/ci.yml`）
  - `package/display/EnumaDpuSmmu.cpp`（修正 SM8250 DPU 6.0 `INTF_1=0x0AE6B800ULL`、`INTF_2=0x0AE6C000ULL`，搭配 `DSI0=0x0AE94000ULL`、`DSI1=0x0AE96000ULL`，新增 `enuma_dfps_apply_hz()` / `enuma_dfps_get_diag()` 与失败回滚诊断）
  - `package/usb/EnumaUsbCdc.cpp`（新增 `COM4 dfps`、`dfps 60`、`dfps 120`、`dfps stress`）
- **实机硬证据（`COM4`）**：
  - 寄存器读写回读一致，无 PLL 重锁：`vt=2757/5514`（精确 `2×` VTotal），`rb=0`，`en=1`。
  - **真实硬件 VBlank 间隔**：
    - `60 Hz` 活跃滑动触发：`DFPS rc=0 hz=60 vb_us=16667 to60=3 to120=2 vt=2757/5514 rb=0 en=1`（精确 `60.00 Hz`）。
    - `120 Hz` 活跃滑动触发：`DFPS rc=0 hz=120 vb_us=41668 to60=28 to120=28 vt=2757/5514 rb=0 en=1`（精确 `5 × 8,333.6 us = 120.00 Hz`）。
  - **50 次连续压力切换**：`dfps stress` -> `DFPS rc=0 hz=120 to60=28 to120=28 vt=2757/5514 rb=0 en=1`（零回滚、零黑屏、零挂死，恢复后 `COM4 snap` 视觉正常）。
  - **亮屏静置电流对比（`BATT_FG m_ma`, `m_soc=99%`, `m_t=31°C`）**：
    - `120 Hz` 静置：`-33 mA` / `-51 mA`
    - `60 Hz` 静置：`-13 mA`（节省约 `20–38 mA`）

---

## 2. 目标 2：`#31` `VT_DIRECT` 真实视频播放流零拷贝实测

- **Bilibili 首页实点视频播放（`《人在囧途之泰囧》`）**：
  - `VENUS st=3 err=0 fw=1974900 irq=1058 hfi=ok smmu=0 ctrl=0x40000001 pas=0 ver=14:VIDEO.VPU.1.0-00099-PROD-1`
  - `VMEDIA seq=2 ebd=545 fbd0=10 fbd1=555(nz=545) dpb=10/1445888 opb=10/1413120 err=0x0`
  - **`VT_DIRECT att=403 ok=402 fb=1 (rpc=0 fmt=0 lay=1 map=0 dis=0) hit=99%`**（`99.75%`）
  - 帧率与画面：`avg=62.4fps(16.01ms) p50=16.84ms p95=22.49ms p99=25.26ms jank33=0 slow=0`；`COM4 snap`（`CRC32` 校验通过）视觉确认正常彩色画面、零绿帧、零花屏。
- **抖音竖屏自动播放（Round 1 & Round 2）**：
  - Round 1：`VMEDIA seq=1 ebd=88 fbd1=88(nz=88) err=0x0 smmu=0`；**`VT_DIRECT att=89 ok=89 fb=0 hit=100%`**。
  - Round 2：`VMEDIA seq=1 ebd=244 fbd1=244(nz=244) err=0x0 smmu=0`；**`VT_DIRECT att=243 ok=243 fb=0 hit=100%`**。

---

## 3. 目标 3：`#66` 抖音冷启统一时间线（两轮对照）

| 指标（相对 `T=0` 点击增量） | Round 1（热后切换，Page 2 `(1285, 843)`） | Round 2（冷启 `BOOT2`，Dock `(1810, 1530)`） |
| --- | --- | --- |
| `VMEDIA seq=1` 到达 / 首帧解码 | `T+15.56s`（`ebd=0`）/ `T+17.68s`（`ebd=24`） | **`T+13.53s`（`ebd=50, nz=50`）** |
| `PROF_FP req` / `cl_pg` | `+10,472` / `+334,522`（~1.31 GiB） | `+10,340` / `+330,367` |
| `PROF_FP fault_us`（缺页等待） | **`+4.541 s`**（29.2%） | **`+3.327 s`**（24.6%） |
| `PROF_FP dec_us`（EL1 硬件 AES） | **`+0.140 s`**（0.9%） | **`+0.133 s`**（1.0%） |
| `PROF_CS4K` 新增 miss / write | `0 / 0`（持续 `28/28` 命中） | `0 / 0`（持续 `28/28` 命中） |
| `PROF_UFS async_r` / `async_w` | `+82,268` / `+5,139` | `+52,510` / `+1,873` |
| `GPU sub19` / `BO alloc` / `BO free` | `+429 (+22ms)` / `+35 (+0.75ms)` / `+20 (+24ms)` | `+703 (+30.6ms)` / `+40 (+0.86ms)` / `+19 (+16.1ms)` |
| 温控状态 | 全程 `th=1`（`1612/2150/2649 MHz`） | 全程 `th=1`（`1612/2150/2649 MHz`） |
| `VT_DIRECT` | `att=89 ok=89 fb=0 hit=100%` | `att=243 ok=243 fb=0 hit=100%` |

**核心归因**：
1. FairPlay 硬件 AES 解密已压至 `0.13–0.14s`（仅占 ~1%），GPU 首帧开销 `< 0.1s`；
2. 剩余耗时大头为 `PROF_FP fault_us` 缺页等待（`3.33–4.54s`）、UFS 异步读与用户态初始化（`dyld`/`ObjC`），且全程处于 `th=1` 限频档（`2.65/2.15 GHz`），压低了单线程初始化吞吐。

---

## 4. 目标 4：`#7` `.csstore` `ls-store=0` 双启终验（重要视觉拦截）

- 临时向 `profiles/enuma/boot_args.json` 添加 `ls-store=0`（增量构建 **`9s`**），连续执行 `BOOT1 -> BOOT2` 两次冷启：
  - `BOOT1`：`ls /Applications` **29/29**，`avg=119.2 fps`（`p50=8.33ms, p99=11.08ms, jank16=0, jank33=0`）。
  - `BOOT2`：`ls /Applications` **29/29**，`avg=116.5 fps`（`p50=8.33ms, p95=11.05ms, jank33=0`）。
- **严格 `CRC32` `COM4 snap` 视觉结果（`227 ms`）**：
  - 虽然 `ls /Applications` 仍显示 `29/29`，但 **`BOOT2` SpringBoard 桌面图标网格丢失绝大多数系统 App**（主屏仅剩「设置」与「App Store」，Dock 仅剩信息/Safari/照片/微信/B站/抖音/App 资源库）。
- **结论**：**严格维持默认 `ls_opt=1`**，已恢复 `profiles/enuma/boot_args.json` 默认配置并重跑全量 7 项 WSL 门禁。

---

## 5. 目标 5：`mac-mini` `NativeMetal` 审计与 `COM4 snap` 链路加固

- **只读 SSH 审计（`mac-mini` `192.168.1.12`）**：确认 `/Users/wh1stl3/nm-enuma-build`（`e2de9e2`）已实现完整 `.metallib` `mmap`（`nm_v2_mmap_read_file`，含 `madvise`），无需重新构建 macOS 侧 `gpuaddon-nativemetal.bin`。
- **`COM4 snap` 错位根治**：
  - 根因：此前 `snap_com4.ps1` 默认串口接收缓冲区溢出丢失 1 个 512B USB Bulk 包（导致 `CRC32` 失配并整行错位），且旧解码脚本在 `CRC32` 失败时仍静默渲染坏帧。
  - 修复：`snap_com4.ps1` 设 `ReadBufferSize=1048576`、去除循环睡眠并在收到精确 `magic_idx + 32 + payload_bytes` 后立即停止（耗时从 `~25s` 降至 **`227 ms`**）；解码脚本改为 `CRC32` 失败直接非零退出，拒绝渲染任何错位帧。

---

## 6. 追加闭环：`#7` `.csstore` `BOOT2` 丢 29 个系统 App 根因定位与彻底修复

- **诊断证据（对照实验 `BOOT1_FRESH -> BOOT2_FRESH`）**：
  - 通过持久化缓冲 `COM4 bindfs` 证实：即便 `fsid=2f832cf0:23`、`ATTR_VOL_UUID=bedfaaeb-8b1f-57a8-82e4-39ea1ce3c798`、`nb=0`、`loc=1`、`ct=1777578417` 完全一致，且 `BOOT1_FRESH` 上 `bindfs_vget[0..15]` 全部 `gp=0 lk=0 mm=0 err=0`，`BOOT2_FRESH` 重载新鲜 `.csstore` 时仍零次调用 `bindfs_vget` 并直接裁掉全部 29 个 `staged_system_apps`（仅留 `/` 卷上的设置、App Store 等）。
- **真正根因**：
  - `profiles/enuma/vfs-syscalls-object.py` 对 `/Applications` 的 `native_reported_fsid()` 此前错查了 `vnode_lookup("/Applications", ...)`（等于原样返回 `bindfs` 的合成 `f_fsid`），导致 `lsd` 将 29 个系统 App 注册在独立 `bindfs` 卷下；下次启动在调用 `bindfs_vget()` 之前就将其标为 offline。
- **修复方案（2 处内核叶对象 + 默认开关）**：
  - [vfs-syscalls-object.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/vfs-syscalls-object.py)：对非 `coreservicesd` 调用方将 `/Applications` 改为 `vnode_lookup("/", ...)`，返回根 OS APFS 卷 `/` 的 `f_fsid`（保持 `coreservicesd` 独立防 `FileIDTree` 冲突）。
  - [bind-vfsops-object.py](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/profiles/enuma/bind-vfsops-object.py)：对非 `coreservicesd` 调用方将 `/Applications` 的 `ATTR_VOL_UUID` 嫁接至下层根 OS 卷 `vfa.f_uuid`，并从下层 APFS 转发 `f_create_time`/`f_modify_time`/`f_access_time`。
  - [EnumaFirstBootPrefs.c](file:///d:/Code/PortingiOS/enuma/UniXNU-enuma/package/EnumaFirstBootPrefs.c)：清理临时诊断缓冲后，将默认 `ls_opt` 切为 `0`（保留 `ls-store=1` 强制清库开关）。
- **实机双启验收（`BOOT1_GRAFT -> BOOT2_GRAFT`）**：
  - `BOOT1_GRAFT`（`ls-store=1`）：`U`/`V` 均归零，`lsd` 直接把 `/Applications` 29 个系统 App 注册到根 OS 卷 `/` 的新 `.csstore`。
  - `BOOT2_GRAFT`（`ls-store=0`）：`ls /Applications` **29/29**；严格 `CRC32` 截图第 1 页（`338 ms`, `512,032 B`）与第 2 页（`212 ms`, `512,032 B`）视觉确认 **全部 29 个系统 App 及第三方 App 完整保留**，点击「天气」正常启动（`avg=93.2 fps, p50=8.40ms, slow=0, jank33=1`），零 `FileIDTree` 崩溃。
- **单测**：已更新 `scripts/tests/test_enuma_bindfs_csstore.py` 锁定 `vnode_lookup("/")`、`grafted_root = 1` 与 APFS 时间戳转发。
