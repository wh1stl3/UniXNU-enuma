# EGO1：MAINT 面板回传原始 GPT 包

**2026-11-30 用户决定停止 EGO1 光学回传路线，不再推进实现或拍摄；改为研究 TWRP 刷槽后只读采集。历史实现和以下记录保留，不代表继续部署。** 设备现状及候选命令见 `docs/twrp-gpt-device-20261130.md` 与 `docs/twrp-gpt-capture-20261130.md`。

仅用于离线取证。EGO1 传输既有内存 `ENUGPTR1`，不发布权限、不写 UFS、不提供设备认证。包、图像和录影含 GPT GUID，只保存在本地 `out/`，不提交。

## 帧和画幅

固定 704 B/帧，多字节整数小端，索引从 0 起。

| 偏移 | 字节 | 含义 |
| ---: | ---: | --- |
| 0 | 4 | `EGO1` |
| 4 / 6 | 2 / 2 | 帧索引、`ceil(包长/664)` |
| 8 | 16 | 同次封包的 `run_tag` |
| 24 / 28 / 30 | 4 / 2 / 2 | 包长、`min(664, 包长−索引×664)`、保留零 |
| 32 | 4 | 字节 `[0,32)` CRC-32 |
| 36 | 664 | 有效原始字节，剩余补零 |
| 700 | 4 | 字节 `[0,700)` CRC-32，覆盖头、头 CRC、有效载荷和零尾 |

CRC 使用 IEEE reflected CRC-32（`zlib.crc32`，多项式 `0xedb88320`，内部初值和末端异或值均为 `0xffffffff`）。17,080 B 为 26 帧，41,472 B 为 63 帧。不压缩、不做纠删恢复。检测到 CRC 错误丢整帧，仅在另一循环或另一视频帧取同序号的独立有效副本；重复副本计数但不替代，CRC 合法且同 tag 同序号却内容不同则拒绝整包。

固件 hand-off 的本板 framebuffer 为 1600×2560、pitch 6400、32 bpp（`porting.toml:130`）；现有 `boot-panel.h` 选 2×，48 行各高 28 px，使用 `panel_cells()` 以 32 位 BGRX 写像素。EGO1 用顶部原 48 行之外的 `x=[32,1568), y=[1344,2552)`：首 56 px 用原字形画 `MAINT packet-run=… bytes=…` 和 `MAINT packet-sha256=…`；其下为 96×72 格、每格 16×16 白或黑的规则网格。运行时先确认原 BP 映射，画幅不足不画，不回退为更小格。

网格坐标从左上 `(0,0)` 起。外两格纯白静区；再内一格纯黑定位边框（`x=2/93`, `y=2/69`）；内侧一格是定向环，规则优先级为 `y=3: x%3!=0`、`y=68: x%5<2`、`x=3: y%4<2`、`x=92: y%7<3`，真为白。中心 88×64 格以行优先、字节内高位先行，把位异或 `(x+y)&1` 后以 1 为白。大格允许采每格中央而不吃到相邻格；定位边框用于拟合直线与透视纠正，黑白侧条逐行估计阈值以承受亮度渐变，定向环拒绝错误方向及错误四边形。

## 成功判据和运行

先从该次屏幕的两条人可读收据或既有 `ENUGPTR1_MEMORY` 日志独立录入 tag、长度、整包 SHA-256；不得从已重组数据、EGO1 网格或历史记录反取预期值。录像应在 MAINT 前启动，画面一次涵盖两行收据和四条完整静区，固定对焦／曝光、保持尽量正对、建议至少 30 fps，并保留原文件。最窄一侧目标至少 6 相机像素/格（正视网格至少 576×432 相机像素），静区无裁切，避免反光过曝或失焦；这是取景门槛，不是设备成功保证。

主机依赖：Python 3.10+、OpenCV（自测 `opencv-python-headless 4.11.0.86`，Apache-2.0）、NumPy（自测 1.26.4，BSD-3-Clause）、视频模式需本机 FFmpeg。无需 QR、OCR 或图像模型。复用本仓 `736124f3` 的 `gpt_bundle.verify()`（BSD-2-Clause-Patent），以及 UniXNU `693f5d9c` 的 `packed_ramdisk.py` 和 VerifiedRoot `974f043d` 固定源码（沿用原组件许可和 host adapter）。用可信本地 VerifiedRoot 源构建验证库，`--root-block` 必须是精确 4,096 B：

```sh
VR=../../UniXNU/kits/VerifiedRoot
cc -std=c11 -fPIC -shared -I "$VR/include" -I "$VR/tests" \
  scripts/store_placement_v1/vr_host.c "$VR/src/verified_root.c" -lcrypto -o out/verified-root-host.so
python3 -B scripts/decode-enuma-gpt-optical.py --video out/recording.mp4 \
  --run-tag "$RUN_TAG" --length "$PACKAGE_BYTES" --sha256 "$PACKAGE_SHA256" \
  --media-id "$MEDIA_ID_SHA256" --root-block out/shngroot.bin \
  --os-policy out/os-policy.bin --systemos-policy out/systemos-policy.bin \
  --packed-seed out/seed.dbr --anchor out/anchor.bin \
  --verified-root-host out/verified-root-host.so --output out/capture.bin --report out/capture.json
```

也可改用 `--images DIRECTORY`（PNG/JPEG/PGM）。固定收据、独立介质 ID、root block、签名 policy、anchor 和 packed seed 都是包外输入。主机报告记录帧覆盖、丢弃原因和最终判定。仅当覆盖完整且匹配期望长度、SHA-256、内外 tag 和来源、既有 verifier 完成主备 GPT CRC、互指/双表一致性、摘要复算和其他六项证据验证，才生成包。默认接受维护来源，历史 fixture 仅在显式 `--historical-fixture` 下接受；任何成功都只是离线一致性。

## 主机可行性

`self-checked`：历史样包 17,080 B（`2645edd6ca4e60e0a5fe7ebe3bc5c4404c320b1f3ccd3185920a2d0901326a53`）和合成上限包 41,472 B（两个 4,096 B 头、两个 16,384 B 表，126 个非空合成额外条目，RSA 测试收据每次生成）。验收要求逐字节等同于输入，不放宽 CRC 或 SHA-256。

| 仿真 | 17,080 B | 41,472 B |
| --- | --- | --- |
| 名义 5 或 6 px/格，逐帧扰动四角（另测 90°旋转），亮度增益 `0.82−0.24x−0.18y`、偏置 `15+45x`、噪声 σ=2、Gaussian σ=0.85 px、JPEG Q45；两轮各去掉不同的约 1/4、随机乱序、重复和外 tag 混入 | 两档均 26/26，14 重复、1 跨轮丢弃 | 两档均 63/63，33 重复、1 跨轮丢弃 |
| 6 px/格同样退化后再 H.264 `libx264` CRF 28，25 fps、每网格两个视频帧，FFmpeg 实抽 PGM | 26/26，26 重复 | 63/63，63 重复 |
| 名义 3 px/格、Gaussian σ=1.5 px、JPEG Q20，复合透视/亮度退化 | 0/26，全部定位拒绝；该取景条件下路线不可行 | 未跑 |

实测一次头 CRC 错误、两次整帧 CRC 错误（翻位和混合半帧）、同序冲突、缺最后一帧、错误独立 SHA-256、介质 ID 和来源均拒绝；CLI 错 tag 写失败报告，不生成包。历史样包 GPT 摘要 `54eeb8023b9b90692c278d887ea7b45a41a3d31144202a1d224d2a8e99c7926e`，合成上限包为 `35683218fa68041f30ec9e17bc61d36f28369082522d1f6e80235ca3342a8258`。6 项光学测试含 C/Python 全帧逐位等同、真实字形/raster 的打印区边界/差分/清除（ASan/UBSan）；28 项现有 store 测试与 3 项介质 ID 测试均通过。未模拟真实滚动快门、反光、面板拖影或 CPU 帧预算。

## 内核隔离与审验

构建仅在 `--fixed-panel --memory-gpt-bundle --optical` 时接线，额外 boot-arg `enuma-gpt-optical=1` 才启用。只有现有 MAINT terminal pause 已有 `MAINT_COMPLETE`、封包 release 发布非零长度且调用环境允许等待时进入。生产配置、禁用宏的 r64 指令/重定位、GPT 读边、storeBound/mode 门禁不改。维护线程在原 12 s 截止时间内每 80 ms **请求**一个槽，结束清零；控制台线程复用现有 refresh 和逐行 BP lease，读取发布后的只读包，既有行不改，只增下方像素区。切帧可撕裂，CRC 不接收撕裂帧；显示调用可能合并，80 ms 是请求间隔，不是硬件可见时间保证。名义两圈 10.08 s（最大包）；实际画屏耗时、请求合并、刷新/亮度、录像和两圈覆盖仍待实机。不存在新增块设备命令、写入或持久化。

复跑（两个未存在的输出目录；WSL root、Python 3.11、原构建工具链）：

```sh
python3.11 -B candidates/ufs-store-evidence-20261130/build.py out/optical-pass1 \
  --fixed-panel --memory-gpt-bundle --optical
python3.11 -B candidates/ufs-store-evidence-20261130/build.py out/optical-pass2 \
  --fixed-panel --memory-gpt-bundle --optical --pass2 out/optical-pass1
cmp out/optical-pass1/boot.img out/optical-pass2/boot.img
python3 -B scripts/tests/test_enuma_gpt_optical.py -v
```

`self-checked`：`out/ufs-store-evidence-optical-{a,b}/` 两次 `result.json` 一致，`cmp` 通过；`boot.img` 169,951,232 B。native/prelink 零未定义符号且通过维护调用边、无增量存储传输边和符号归属检查；FAT 仅 `Payloads/kernel.macho` 和新增 opt-in 参数的 `unixnu.toml` 变化。

| 文件 | SHA-256 |
| --- | --- |
| `boot.img` | `e3f5e749e3da92e375d356b2033dc69b6faf2063c01cf10e3095b37c349eff37` |
| `payload.img` | `38ceda6f78e827c4a0576831608bd389be0d67279bb26c3d833e63e1eb4c8c54` |
| `prelink.macho` | `672d432fd54165c20d63ceff8bde15b715b3ca4cd7eae34c6bc81c1b19598e1c` |
| `native.macho` | `1f04a98a3f0ee6b4b955ba4df3716932a62360aa29f998fd9df88f85d2b59010` |
| `video_console.o` | `6f0430a021e2530f5376132ed29d9796cf42ea378dc1a79e3d681067acd36c60` |
| `NativeUfs.o` | `9b201453d5a16556de682fd5868cc03cb81da727e74501bc227603146f5dcc3d` |

本轮未接设备、未刷写、未重启。`deep_reviewer` 需核对接线、已有逐行门禁和暂停边界、独立收据、正常启动与 store 门禁；`verifier` 需独立复跑主机测试、记录检查、两轮构建与 `cmp`。
