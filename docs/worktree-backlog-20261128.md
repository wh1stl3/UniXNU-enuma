# 本地积压文件分类（2026-11-28）

`self-checked`：核对文件内容、来源记录和 SHA-256；未删除或执行这些文件，
也未构建或操作设备。一个脚本末行 CRLF 规范为 LF，其余原始字节未改。
原有未提交观察记录不属于本次归档。

## 版权通知未闭合：保留本地、精确忽略

已有 [来源审计](bootprogress-source-provenance-20261126.md#2026-11-26-page-variants)
指出，这六个文件分别包含 `UniXNU/UniXNU-sheng` 的页面文本或绘制表达，
固定参考为 `c8f92b208068eeaa4cd2b0f592671f04ee70076e`。上游文件标记
MIT，但固定材料及其祖先未提供覆盖这些内容的权利人版权通知；仓库根部
BSD-2-Clause-Patent 许可不能代替该 MIT 通知。第七个文件是该采样代码的
后继，见 [keystore 记录](keystore-panel-20261127.md)。本次不改变既有
版权判断，不把本地文件加入 Git，也不假定加 ignore 即补齐许可。

| 文件 | SHA-256 |
| --- | --- |
| `candidates/bootprogress-upstream-20261126/page.h` | `9ad37450517c848fecea40edffb7a8b5c5001b77f9caeef3c44928b38d695b4a` |
| `candidates/bootprogress-upstream-20261126/sample.inc` | `bc1790daf6ae4382b44bc58ba28bd1b6a868128e03480d5a13d35b9a0e198580` |
| `candidates/bootprogress-upstream-2x-20261126/page.h` | `b78e9230318770074db6e1715baf670425373e3c7939e37296204409227ee997` |
| `candidates/bootprogress-upstream-2x-20261126/sample.inc` | `38e634fe10a19db3dc4899465b64924d19655493114d2d1d30d3d37ddc96be9d` |
| `candidates/bootprogress-wrap-20261126/page.h` | `85f6b04375215a4c9b60c32262f3d2eded7f8e279f49f16b5503ab9da7dea640` |
| `candidates/bootprogress-wrap-20261126/sample.inc` | `8dcc8b8b134d1315efe0dc5b5697d75d0b22659ec39efd8cae568d78b35d8491` |
| `candidates/keystore-panel-20261127/sample.inc` | `9ed0ddeb6be2a1897e78707c03baea5be99becc758692b2a908dfb4b14e0eebe` |

这些本地输入可能仍被历史配方引用；忽略并不让历史配方在全新检出中自足。

## 生成物：保留本地、精确忽略

| 文件 | 分类和原因 | SHA-256 |
| --- | --- | --- |
| `commands.json` | 根目录误生成的 `mdir`/`mcopy` 命令记录，后者 exit 1 | `d029b1066248483160785dd6c6ca8db5ad984915afbca0c546bb9db0e5363bbb` |
| `read-before-unixnu.toml.log` | 该失败命令的输出日志 | `a3b7c05113986e1149955d034cde5928b309ec966cf3344e7e5b09e6e434e5a6` |

后续生成物应写入已忽略的 `out/`；这两条规则不隐藏其他根目录日志。

## 本地历史脚本：归档，不作为执行授权

这四个文件是工作树中的 enuma 主机脚本；内容检查未发现复制的第三方源码
主体。来源记录为本地未跟踪版本，现存内容未证明具体作者或提交版本，
不把其他仓库许可证冒认为其版权声明。历史上下文见
`docs/SESSION-HANDOFF-20261125.md` 和 `docs/enuma-r69-diagnostics-20261125.md`。
脚本未经本轮功能验证，均未执行。

| 文件 | 作用及边界 | SHA-256 |
| --- | --- | --- |
| `scripts/clean-out-20261125.sh` | 历史清理清单；`--apply` 可批量删除，不得因归档而执行 | `35b635813b2a134f0dc84b8ddeffa2057dc7648f97d7c5e85e5585fd96358da2` |
| `scripts/compile-kern-exec-20261125.py` | 历史单对象编译重放；依赖本机旧路径。仅末行 CRLF → LF，原始 SHA-256 `e6cb4e6cb7e98b351fcc2540cbbee91937402366394b6073e762893128891b13` | `fdcb76c94b2a5d84c50eb216a8c3091aa0493ac2e249a1b984408ce96a6a757e` |
| `scripts/fix-and-compile-20261125.py` | 历史试验编译；可生成空头文件，不能当作当前验证配方 | `bd8da21c075c7414ee534d7726a79c87d094eb201ba0629b4f558edaa0348307` |
| `scripts/inject-hooks-and-rebuild.py` | 历史覆盖工具；`--apply` 会修改 `UniXNU/` 下的树，违反当前只读约束，不得执行 | `d93345fad55ca130511cd07376ffe36d9df91d7d5c2c781b496a59d38dd951a1` |

归档不证明脚本安全、构建成功或历史产物可复现；不改变设备操作和删除授权。
