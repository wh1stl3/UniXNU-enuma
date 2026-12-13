# AGENTS.md — UniXNU-enuma

长期规则见 `../../docs/context-brief.md`；当前阶段、下一步与阻塞一律以 `../AGENTS.md` 为准（本文件不复制进度流水账）；路由见 `../../docs/routing.md`，决策见 `../../docs/decisions.md`。

## 目标
小米平板 5 Pro 5G（enuma / **SM8250-AC**，骁龙 870）通过 UniXNU 运行 iPadOS 17.7.11（donor: iPad7,1 / 21H461，xnu-10063，4K）。官方设备索引归档为 `SM8250`，本仓与 `board.toml` 一律写 `SM8250-AC`。

## 构建与基线
- **共享构建系统（优先）**：通过 `../../buildkit/`（`bk build`）构建，固定复用 `../.bk-cache`，单一交付路径 `out/current`，严禁引用历史 `out/<轮次>/`（规则见 `../../docs/context-brief.md`「Buildkit 构建规则」与 `../../buildkit/README.md`）。
- **活动基座**：`../../UniXNU`（固定 `693f5d9cae8a408dd18b39f3f9fdc4228c934241`，只读）；SoC 共享仓 `../UniXNU-sm8250-common`（`FFT-infra/UniXNU-sm8250-common@166235ec`，**AC 专属频率档/电源票/热区须本板提供**）。
- **官方 format 2 布局**：`board.toml`、`porting.toml`、`feeds.toml`、`configs/`、`dts/`、`patches/xnu/series`、`package/`（构建树内为 `kits/enuma`）、`scripts/package.sh`、`proprietary-files.txt`、`local.toml.example`。
- 历史脚本（`scripts/audit_*.py` 等）属 format 1 遗留，复用前先核对；`drivers/`、`kits/` 来自基座组件仓，不落本仓。

## 本仓硬边界与记录纪律
- 不照抄 sheng/nuwa 板值（MMIO/IRQ/面板/电源/chip_id 均须 enuma 证据）；组件一律用规范 ID。
- `porting.toml` 是唯一权威记录：改代码同步对应区域的 findings/evidence，提交前在 `../../UniXNU` 目录运行 `python3 scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/<分支>`。
- 其余通用硬约束（设备写入授权、ECID/Apple 产物隔离等）见 `../../docs/context-brief.md`。
