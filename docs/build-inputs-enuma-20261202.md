# enuma 历史构建输入盘点（2026-12-02）

状态：`self-checked`；只盘点，不构建、不接设备。设备仓基线 `d07bb7708b6488c416172b71a7fcaef81a019860`，UniXNU 基座 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，buildkit `7edc43af514da5fe19dea46ed4c4d97ed6b00217`。

`inputs/enuma-legacy/inventory.json` 按文件列出逻辑路径、类型、消费者、来源、实测字节数及 SHA-256；`expected_sha256` 是历史记录中的原值，`sha256` 是本轮读取实测值。相对路径以设备仓为根，绝对路径为本机 WSL 路径；文件内容不因出现在清单中而获准入库。

盘点包含 `input-pins.json` 的所有 `source_files`、全部编译依赖和两个工具，以及 `live.py` 中点名的 r64/RamBlock、keystore wildcard、参考 boot/对象及 live-banner 直接文件。r64 源码已在设备仓 `candidates/shengufs-r64-source-20261129/Source` 受 Git 管理，不复制第二份。其来源为设备仓 `7241641` 及该快照附带的许可文件。

## 阻塞与边界

- buildkit 现支持 `check inputs --profile` 的声明校验，但真实设备工具尚未接入 buildkit 构建管线；不能将工具元数据当成可执行适配器。
- 清单不是完整 live 构建闭包：`candidates/bootprogress-live-banner-20261128/build.py` 还读取多个历史输出、XNU 工作树和 sheng Git 对象，并由其他脚本继续读取；这些间接输入、工具和运行环境尚未完整枚举。参考 boot 含 Apple 派生成分，仅在本地 `out/` 保留，不入库。
- 历史消费者仍直接读取原路径，清单只是记录，不会强制 pin 或改变输入解析。`compile-command.json` 的历史 cwd 和 include 路径仍是本机绝对路径。
- 未来应从固定源码、工具链与经过核定的生成配置重新生成 XNU 导出/生成头、ShengUfs/RamBlock 对象及归档，并逐项替换 live 候选的历史链接/打包输入；此轮未生成或修改这些产物。镜像复制或新行为验证均不属于本轮。

## profile 与检查（2026-12-02）

`profiles/enuma/profile.json` 以设备仓为 `root`，`board` 指向 `board.toml`；`inputs` 整体引用并 pin `inventory.json` 的 SHA-256/字节数，另列 r64 `NativeUfs.cpp`、ShengUfs/RamBlock 归档、参考 boot 与 commands。重复路径按路径去重、pin 冲突报错。`tools` 将 definition、payload、bootimg 指向现有脚本并注明前置条件和已知历史依赖，仅作描述，不会执行。`capabilities.images=["boot"]`；状态为 `blocked`，因为 `live.py` 仍读取未闭合的历史输出与 XNU 工作树。

在 WSL root、设备仓目录，以 `PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit` 执行（`self-checked`）：

- `python3 -B -m bk check inputs --profile=profiles/enuma/profile.json`：exit 0，输出 `inputs: 521 unique files, 0 failures, 433 historical dependencies` 和 `PASS inputs`；521 个文件的大小与 SHA-256 均匹配。
- 同一命令加 `--deny-history`：exit 1，同样为 521 个文件、0 个内容失败、433 条历史依赖；输出 `FAIL inputs: profile inputs incomplete or history denied`。按标准化声明路径中 `out/<非 current>` 分类，含 `/root/enuma-step10/UniXNU/out/enuma/...` 的 XNU 工作树；相同路径只计一次。

检查只覆盖声明，不构建、不访问构建缓存，也不证明全部间接输入已声明或与历史隔离。下一步应枚举 `live.py` 和下游脚本的剩余间接依赖及工具环境，固定源码、工具链与生成配置，重建并替换旧 XNU 头、归档、对象和打包基底；Apple 派生参考镜像继续只留本地 `out/`。
