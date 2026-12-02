# enuma 历史构建输入盘点（2026-12-02）

状态：`self-checked`；只盘点，不构建、不接设备。设备仓基线 `d07bb7708b6488c416172b71a7fcaef81a019860`，UniXNU 基座 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，buildkit `7edc43af514da5fe19dea46ed4c4d97ed6b00217`。

`inputs/enuma-legacy/inventory.json` 按文件列出逻辑路径、类型、消费者、来源、实测字节数及 SHA-256；`expected_sha256` 是历史记录中的原值，`sha256` 是本轮读取实测值。相对路径以设备仓为根，绝对路径为本机 WSL 路径；文件内容不因出现在清单中而获准入库。

盘点包含 `input-pins.json` 的所有 `source_files`、全部编译依赖和两个工具，以及 `live.py` 中点名的 r64/RamBlock、keystore wildcard、参考 boot/对象及 live-banner 直接文件。r64 源码已在设备仓 `candidates/shengufs-r64-source-20261129/Source` 受 Git 管理，不复制第二份。其来源为设备仓 `7241641` 及该快照附带的许可文件。

## 阻塞与边界

- 当前 buildkit `bk/cli.py:17-22` 的 `check` 未提供 `--profile`；`bk/checks.py:52-70` 固定复制 fixture 并执行 fixture 构建，不能核验设备 profile。不存在当前支持的真实设备工具注册格式；不能把自定义 JSON 说成已接入。未创建 `profiles/enuma/profile.json`。
- 清单不是完整 live 构建闭包：`candidates/bootprogress-live-banner-20261128/build.py` 还读取多个历史输出、XNU 工作树和 sheng Git 对象，并由其他脚本继续读取；这些间接输入、工具和运行环境尚未完整枚举。参考 boot 含 Apple 派生成分，仅在本地 `out/` 保留，不入库。
- 历史消费者仍直接读取原路径，清单只是记录，不会强制 pin 或改变输入解析。`compile-command.json` 的历史 cwd 和 include 路径仍是本机绝对路径。
- 未来应从固定源码、工具链与经过核定的生成配置重新生成 XNU 导出/生成头、ShengUfs/RamBlock 对象及归档，并逐项替换 live 候选的历史链接/打包输入；此轮未生成或修改这些产物。镜像复制或新行为验证均不属于本轮。

本清单只保存盘点结果，不提供构建入口，也不等价于 buildkit profile 校验。
