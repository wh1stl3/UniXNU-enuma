# enuma Data store 候选（2026-12-01）

状态：`self-checked`，仅主机；未接设备、未部署，待 deep_reviewer 与独立 verifier。
候选派生自冻结的 `candidates/shengufs-r64-source-20261129`，不改冻结源或默认 recipe。
构建脚本只在源副本的 `NativeUfs.cpp:2970-2974` 初始化处按默认关闭的
`XNU_ENUMA_DATA_STORE` 选择 `storeBound`；启用时为 true，关闭时为 false。
该初始化之前仍须 `findRootLayout`、有效 root manifest 和已签名 root window 验证成功。
没有新增 seed 哈希、门禁、硬编码窗口或 overlay 改动；这个布尔值不表示 owner placement 已认证。

`RootLayout.h:59-143` 检查主 GPT header/entries CRC、几何、分区范围和重叠、
唯一 `userdata`；不检查所有分区 GUID 唯一性，不读取备表，也不独立测量 LU 容量。
`NativeUfs.cpp:1762-1773` 沿用 `last + 1 - reserve - blocks` 和已有 root guard。
历史 `userdata=[2686976,61880315)`、默认 reserve=262144、窗口=524186 块时，
窗口是 `[61093985,61618171)`；这是计算示例，不是新常量或运行时设备证据。
`PersistOverlay.h:82-106` 不变：不匹配且没有 reset 为 `Kept`，不重建、不写介质；
`sheng-data-reset=1/2` 才请求重建，且可在挂载前写 bitmap/header。

## 绕过普通 store 写入口的路径

- `NativeUfs.cpp:1895-1917` 的 log/export 直接调用 `hostWrite4k`；
  `:1848-1851` 在 `Sm8250Warm` 返回 log mode 0；其他平台/构建不能据此认定关闭。
- overlay reset 写入发生在挂载之前，但通过 `StoreOps`、`native_ufs_store_write`
  和现有 store 窗口，不绕过该窗口；它可以绕过“先匹配旧 overlay seed 才写”的假设。
- probe：本冻结源码的只读 probe/host 读取路径不写存储；未证明所有条件编译变体
  和其他候选没有写路径。
- `package/EnumaRamBlockStore.cpp:5-13` 是可替代 provider，当前实现拒绝持久 store
  和所有写入；外部 provider 的其他实现不受本候选入口约束。

现有 `native_ufs_store_write` 调 `hostWrite4k(..., true)` 使用 FUA，
`RootCommands.h:316-320` 存在 `SYNCHRONIZE CACHE(10)` `0x35`；
设备是否正确执行 FUA/flush 和断电持久性未验证。该候选沿用 r64 boot-args，
其中没有 `sheng-data-persist=2`，不是可直接测试持久写入的部署包。

## 主机结果

| 构建 | boot.img SHA-256 |
| --- | --- |
| 关闭 | `888ca978a4aa7f5a9d8213247b8388d6299c670fcefa585d7a784e10f55f88db` |
| 开启 pass1 / pass2 | `36d41c0f2ccb4a8e793093eb4082ed314a692dcaa2dfa6c3a06cb1b77d609017` |

两者均为 169951232 B；开启版两份 `cmp` exit 0。关闭版 `NativeUfs.o`
`c7acc3659d54138c6eb2a2fec3f421b165fc2909a612ade0bbebee4ae7f4ee32` 和
`libShengUfs.a` `cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89`
与冻结 r64 完全相同；重链接的整包与原 r64 不同，不能称整包逐字节一致。

`scripts/tests/test_enuma_data_store.py -v`：两项测试通过。第 1 项把候选实际
initializer 嵌入现有 `RootLayout.cpp` 合成 fixture，开关分别编译运行 ASan/UBSan：
包括 header/entries CRC、范围、重叠、重复 userdata 拒绝及成功样本；这不是完整
`startRoot`、发布线程或设备测试。第 2 项检查源码公式并以历史输入计算窗口、
root guard 与 GPT 自报尾部范围；不是对当前设备几何的证明。

## 独立复跑

在已准备的 WSL 主机，设备仓目录下，使用三个全新的 `out/` 子目录：

```sh
python3.11 scripts/tests/test_enuma_data_store.py -v
python3.11 candidates/enuma-data-store-20261201/build.py out/verify-data-off
python3.11 candidates/enuma-data-store-20261201/build.py out/verify-data-on1 --enable
python3.11 candidates/enuma-data-store-20261201/build.py out/verify-data-on2 --enable --pass2 out/verify-data-on1
cmp out/verify-data-on1/boot.img out/verify-data-on2/boot.img
python3.11 /mnt/d/Code/PortingiOS/UniXNU/scripts/porting-record.py check --device . --base origin/feat/step10-ramblock-probe
```
