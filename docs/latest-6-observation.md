# enuma `latest-6` 上机前准备与待填观察记录（2026-12-11）

状态：`仅静态审查`（`bootimg-0.bin` 由 `reviewer` 静态审查接受，未经 `deep_reviewer`；`verifier` 已独立复跑主机验证全通过；尚未接设备、未建 claim、未上机）。

## 待上机产物

1. **启动镜像**：`out/latest-6/out/current/bootimg-0.bin`
   - 大小：169,951,232 B
   - SHA-256：`fad376c5595250dea36fd6a3a60e45e526caa5171bfe5789b2c5feaa55a48207`
2. **根卷稀疏镜像**：`out/userdata-root/userdata.sparse.img`
   - 大小：8,811,031,268 B
   - SHA-256：`ee3bb0eb6f4a8ff2a7807d2549585c9590bde3e04d069505612911a65f7095ae`
   - 展开原始镜像 `root-components.img`：9,382,658,048 B，SHA-256 `fd43ee7035ce185ce4215ac93fdc006fd784a54b3b7442e21457c226cbe03093`

## 不可逆动作前审查与独立验证留痕

- **最终静态审查**（按 `docs/context-brief.md` 不可逆动作前审查留痕要求）：由 `reviewer`（`ses_d9db6bd98ffe2fvM45Wx06X3yn`）对 `out/latest-6/out/current/` 完成，结论为**接受**：
  - 975 条 `N_OSO` 均归为静态相对路径；
  - `_PrelinkKCID` 确定；
  - `abi-audit` 358/207/340 全过；
  - 与历史 `1d804bd9…` 静态功能等价；
  - **审查范围说明**：**仅静态审查，未经 `deep_reviewer`**，实机行为等价待本次上机验证。
- **独立构建与测试复跑**：由 `verifier`（`ses_d9d359707ffeutRgxYNa777yay`）独立复跑 4 项验证全通过：
  - buildkit 38 项单测；
  - enuma 52 项单测；
  - `bk check inputs --profile=profiles/enuma/profile.json --deny-history`；
  - `porting-record.py check`。

## 上机目的、操作顺序、判据与边界

- **目的**：在设备已刷回原厂 Android（见 `docs/android-restore-20261201.md`）后的当前状态下，重新写入 `userdata` 持久根卷，并以 `latest-6` 产物验证简化 buildkit 构建链的实机行为等价性。
- **预定操作顺序**（须用户当轮授权后执行；本记录不包含设备操作或 claim 创建）：
  1. 核对唯一 `enuma` 设备连接；
  2. 先只读读取 `current-slot`、`has-slot:userdata`、`partition-size:userdata`；
  3. `fastboot -s <serial> flash userdata out/userdata-root/userdata.sparse.img`；
  4. `fastboot -s <serial> boot out/latest-6/out/current/bootimg-0.bin`。
- **判据**：`fastboot flash userdata` 全段 `OKAY`、exit 0；`fastboot boot` exit 0 且内核启动链路（UFS 接管、`startRoot`、根挂载及后续阶段）与历史等价基线行为一致。
- **边界**：
  - `bootimg-0.bin` 启动参数含 `sheng-data-persist=2`，启动后将写入 `userdata` 尾部 store overlay；
  - `userdata.sparse.img` 为离线按 `693f5d9cae8a408dd18b39f3f9fdc4228c934241` pin 与工具链 `lzfse` 重建，未写入设备前不代表设备当前分区内容；
  - 静态审查与主机单测不证明运行时行为等价或阶段提升。

## 实机结果（待上机后填入）

- 设备序列号与型号核对：待填
- `current-slot` / `has-slot:userdata` / `partition-size:userdata`：待填
- `fastboot flash userdata` 执行与结果：待填
- `fastboot boot` 执行与结果：待填
- 屏上/日志观察与判读：待填
