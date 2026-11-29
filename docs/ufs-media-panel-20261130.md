# media-id 探针：早期全屏诊断页固定 MEDIA 行

**候选提交时为主机候选，`self-checked`、未部署。** 基线为 r13（设备仓 `f50391d`，由 r12-rowtag 派生，基线 `boot.img` SHA-256 `b1296b5cd59019dbec3a1cb2fff2278660d51c825b3b2742be12d3fff3fe84ce`）。只重编 `video_console.o` 和 `libShengUfs.a(NativeUfs.o)`；r13 的 framebuffer map、`renderer.inc`、`refresh.inc`、draw gate 与显示归档/生命周期保持原样。`live-banner.inc` 同时包含早期 `panel_sample()` 和既有 post-handoff 观察器；本轮只改前者，不新增或接线 post-GUI 横幅。

## 接线和状态契约

- 复用本仓 `67a5b57` 的生产 `startRoot()` 探针接入及 `ee3ae53` 的 `RootMediaIdentity.h`，SPDX BSD-2-Clause-Patent；不改描述符、slot、copy、timeout/quarantine 或冲突门禁。成功/失败依旧终止在 GPT、root service 和 store 之前，无后续 UFS I/O、写、flush 或 reset。默认 recipe 不变；仅候选 FAT `unixnu.toml` 加 `enuma-media-id=1`，保留 `boot-progress=2`、`native-ufs-root=1`，无其它 probe，store mode 缺省 0。
- `media-state.h` 定义 C/C++ 同一 ABI，唯一 BSS 状态 `enuma_media_id_state`。正常路径由早期 probe 单次写入；matcher 的冲突报告可能重复，也走一次 CAS 预留（`pending → writing`）。只有赢家写字段，随后 release-store 终态；渲染端每次采样 acquire-load，`pending/writing` 不读 payload、不等待。无第二次发布、跨 host 缓存或复位入口。
- 只有 `complete` 有 VID、serial 内容长度（不含描述符两字节头）、spec 和 64 个十六进制字符；发布函数只接收 32 B 摘要，状态及画面不含原始串号。其它行是 `MEDIA denied/poison/timeout`；超时 IOReturn 优先于毒化标志，未请求显示 `MEDIA na`，已请求未终结为 `MEDIA pending`。
- `media-panel.inc` 在原早期 `panel_sample()` 只填空白 `main[42]`（零基），继续复用 r13 的 `panel_line`、差分采样和栅格器。最大行在 119 列内；对短目标缓冲区常规截断。没有额外刷新、映射、旁路 copy 或 post-handoff 调用点。

## 构建与自检

pass1 `out/ufs-media-panel-20261130-first/`、pass2 `out/ufs-media-panel-20261130-second/`：对象、归档、native、prelink、payload、boot 跨目录哈希一致，`cmp` exit 0。两份 `boot.img` 均为 **169,951,232 B**，SHA-256 **`729e8bd7371fead1350333627ca260ba3d06ee198a6bc83aa1207a14c8a9867d`**。仅 FAT 的 `Payloads/kernel.macho` 与 `unixnu.toml` 不同；ADT、trust cache、seed、shim/FD/DTB 与 r13 相同。复建基于 `UniXNU@693f5d9c` 的本机固定依赖及 r13 记录的 link/prelink/mkbootimg 参数；生成 diff、命令、成员与反汇编在各输出目录。

- 三种探针 fixture 配置通过；两遍重编运行 r13 的 `test-live`、`test-live-copy`、`test-live-trace`、`test-wait-chain` 及新 MEDIA fixture（ASan/UBSan）。新 fixture 核对所有状态、单次发布、截断、写入中不泄露串号哨兵、邻行不变；pass2 扩展到实际栅格函数，验证 1600×2560 下最后一位摘要入画、行首尾哨兵未被覆盖。
- 两遍 ARM64 探针宏关闭的反汇编与重定位同 r64；候选归档只有 `NativeUfs.o`。native/prelink 无未定义，链接图中状态与六个旧 store 符号同属该成员；实际调用边为 `startRoot → terminal → READ DESCRIPTOR`（一次入口、两个查询点）及 `enuma_bp_refresh → enuma_media_panel_sample`；`enuma_live_refresh` 无 MEDIA 采样边。prelink 的 Legacy ABI inspector（31 项／358 槽）exit 0。

独立复跑，在设备仓用 WSL root；两个输出路径必须全新：

```sh
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/ufs-media-panel-20261130/build.py
a=out/ufs-media-panel-verifier-a
z=out/ufs-media-panel-verifier-b
"$p" -B scripts/tests/test_enuma_ufs_media_identity.py -v
"$p" -B "$b" "$a"
"$p" -B "$b" "$z" --pass2 "$a"
cmp "$a/boot.img" "$z/boot.img"
export PATH=/home/wh1stl3/.local/bin:/opt/unixnu-linux/llvm/bin:/usr/bin:/bin
"$p" -B candidates/bootprogress-20261125/build-enuma-gop-legacy.py \
  --candidate "$z/prelink.macho" --plan "$z/prelink.json" \
  --source out/bootprogress-display-source-20261125 \
  --tree ../../UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree \
  --inspect "$z/final-abi.json" --check-vtable out/bootprogress-full-link-20261125-r6/display/result.json
cd ../../UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

候选提交时待 deep 复审最终启动链、显示钩子、release/acquire 与终态无续行，待 verifier 独立复建；当时未接设备、刷写或重启。后续用户提供的审验、判据及设备操作见[设备记录](ufs-media-id-probe-device-20261130.md#固定-media-行候选最终审验与写前状态)。真实 framebuffer 可见性、descriptor 响应和阶段进度均未验证。
