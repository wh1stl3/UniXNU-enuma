# SYS 179 探针单次实机观察（2026-11-28）

`self-checked`，主控转述设备操作和照片读数；本记录作者未访问设备或照片。
该次未执行重启或分区刷写，正式阶段不提升。

## 上机信息

- 目标设备：`enuma`（主控报告按型号确认；另一台为 `nuwa`，未操作；序列号不入库）
- 操作：主控报告授权后单次 `fastboot -s <enuma> boot out/bb-kdebug-trace-20261128-r1/boot.img`
- 镜像：`out/bb-kdebug-trace-20261128-r1/boot.img`（169,951,232 B，SHA-256 `62d0aee13ca86815db0123367bf6f8999bc2cceb79860a8e7f78c863bd1cec4e`）
- 结果：`Sending 'boot.img' (165968 KB) OKAY [4.151s]` → `Booting OKAY [0.131s]`，exit 0（总计 `4.365s`）

## 实机读数（`time=211s` 拍照转录）

- `BB2: in=1 out=0 | BB6: in=0 out=0`
- `BB seq(last16): D1`
- `USTACK: n=4 pc=000000010087eac0`
- `USTACK[00]: 000000010087eac0 00000001006e63bc 00000001b06e6228`
- `USTACK[03]: 0000000000000000`
- `backboardd run_state=3`、`SpringBoard run_state=3`
- `DISPLAY Legacy service sticky: registered=1`、`VALIDATE enter=0`、`PREPARE enter=0`
- `AKS reg=0 pub=1 match=1 AppleKeyStore aksid=998bcde4175b1d7a`
- `mobileactivationd p=97 r=5 s=5 n=2;5 pc=10130cac0 lr=10130cac0 e=13 x=13 c=13`

## 判读

1. 该采样显示 block 2 进入计数为 1、结束计数为 0，block 6 两计数为 0；
   最后事件为 D1。计数按进程名而非实例/线程累计，采样后结果未知；这些数字
   不能单独证明线程身份、整个观察期均未返回或 block 6 永不执行。
2. 完整 64 位 `USTACK` 与同次 `pc=0x10087eac0` 已采集（未经 `slide`
   调整的原始值，符号化需对应映像与加载地址/slide）。
3. 主控提供的供体反汇编将 block 2 的 invoke 指向 CoreAccessories，但实际
   运行文件身份、等待点及 r2 修补是否命中仍待确认。r2 仅主机候选，见
   [记录](bb-kdebug-trace-r2-20261128.md)。
