# enuma-media-id：生产配置下的终止式只读候选

**候选提交时仅主机构建，`self-checked`；当时未部署。** 按主控转述的 deep PASS WITH CONDITIONS 选生产 `startRoot()` 入口，不把 warm 接管引进 `NATIVE_UFS_OBSERVATION_ONLY`。构建派生冻结 r64，未改其快照、默认 recipe、store 模式或 `storeBound`。

## 入口和终止

- 编译开关只由候选 `build.py` 打开。boot 参数须为单个字面量 `enuma-media-id=1` 与单个 `native-ufs-root=1`，store mode 缺省或显式 `=0`。原生 probe（含 12/13、显式 0）、其它 UFS 观察入口、诊断 panic、日志和 reset 参数在 `ufsRequest()` 拒绝，早于 `NativeUfs::start` 的分流和接管；直接 `startRoot()` 亦拒绝冲突、非既有 warm provider 或重复 claim。缺省及 `enuma-media-id=0` 不增加命令。
- 合格请求用现有 `gStartRootClaim` 和原 `hostBringUp()`，不二次接管，不调用 store 几何撤销或发布流程。warm 成功后在 `findRootLayout()` 前调用 `enumaMediaIdentityTerminal()`；warm 失败零 descriptor 并直接终止。两种终态均返回 `false`，既不进原 root-error panic 路径，也不发 GPT、root service、store、介质日志写、flush 或 reset 命令。不承诺上层系统停止打印 root-wait。
- 两次 READ DESCRIPTOR 走既有 slot 0、`PRDT=0`。`RootMediaIdentity.h` 原样复用：首回复校验后拷出 Device 字节，再发 String；返回内容不引用 UCD。既有 `hostSubmit()` 的 cache 覆盖和 fatal/timeout quarantine 不改；不在失败后清 slot、重提或复用 backing。只向 `IOLog`/msgbuf 输出 `ENUMA_MEDIA_ID TERMINAL complete`（VID、serial 内容字节数不含两字节头、spec 与 64 个十六进制字符的摘要），或 `TERMINAL denied`（原因或 IOReturn、poison、protocol、OCS）。`native_ufs_root_failure` 也标终态；没有原始 serial 日志或导出文件，不向 store 或其它 host 代次交付身份。摘要编码沿用 helper；**仍与现有 ENUSTOR1 合成 fixture 的媒体字段编码不同**。

来源：本仓 `ee3ae53` 的 `RootMediaIdentity.h` 与 fixture、`7241641` 的冻结 r64/编译钉点/回放模块（代码 SPDX BSD-2-Clause-Patent，快照来源详见原记录），`UfsEnumaReadEntry.h:9–28` 的有界 token 扫描改编为多参数互斥。最终 link/prelink 复用 r64 `commands.json` 与实际 filelist，只替换 ShengUfs 归档和输出位置；包装复用 `UniXNU@693f5d9c` mkbootimg 配置和 r64 已核对的 shim/FD/DTB。没有新控制器、锁/DMA、签名或复位实现。

## 自检、镜像和复跑

- 三个 ASan/UBSan fixture 配置通过：宏关闭、生产诊断、原 observation-only helper。新增入口用例覆盖默认关、互斥及 probe 12/13、warm 失败零 descriptor、首条拒绝 1 次、成功 2 次、首/次超时后零重提与 backing 保留。fixture 对提交逐条核对 32 B UPIU、数据方向/PRDT 和提交总数。
- ARM64 派生源码宏关闭时，`llvm-objdump -dr` 的反汇编与重定位记录同 r64；用 `#line` 保留原有 panic 行号，未要求 DWARF 对象字节一致。目标生产探针与 observation-only 强制组合在目标编译时命中预期 `#error`。归档唯一 `NativeUfs.o`，导出与 r64 一致，六 store 定义归属不变。native/prelink 无未定义，实际有一条 `startRoot` 到终止函数边、两条终止函数到 descriptor reader 边，终止分支回到函数返回而非正常 layout。合成命令轨迹和目标反汇编不是硬件轨迹。
- pass1 `out/ufs-media-id-probe-20261130-a/`、pass2 `out/ufs-media-id-probe-20261130-b/` 跨目录对象、归档、native、prelink、payload、boot 哈希一致，`cmp` exit 0。`boot.img` **169,951,232 B**，SHA-256 `4e30004fec2402e40a214617d2fb397999a15a30614982316f5c76b35d34e29e`。只替换 FAT 的 `Payloads/kernel.macho` 与 `unixnu.toml`（追加一个参数）；ADT、trust cache、seed、shim/FD/DTB 不变。两目录各保留 `NativeUfs.diff`、`commands.json`、`logs/` 和 `result.json`。

独立复跑（在设备仓，用 WSL root 与原 r64 本地依赖；输出须为新目录）：

```sh
p=/home/wh1stl3/.local/bin/python3.11
b=candidates/ufs-media-identity-20261129/build.py
a=out/ufs-media-id-verifier-a
c=out/ufs-media-id-verifier-b
"$p" -B scripts/tests/test_enuma_ufs_media_identity.py -v
"$p" -B "$b" "$a"
"$p" -B "$b" "$c" --pass2 "$a"
cmp "$a/boot.img" "$c/boot.img"
cd ../../UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

候选提交时待 deep 最终复审：派生 diff/宏和真实链接入口、slot 0 独占与 UCD/cache 覆盖、timeout/fatal backing 留存、终态无续行及诊断可见性。后续用户提供的审验、判据与设备操作记录见[设备记录](ufs-media-id-probe-device-20261130.md)。真实控制器响应、同介质 serial 稳定性和屏上可见性均未验证。
