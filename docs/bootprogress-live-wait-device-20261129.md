# live banner 等待链 r8/r9 审验与设备记录（2026-11-29）

`self-checked`：最终审验、单帧及录像关键帧 `vision` 判读由主控提供；
一次 `boot_b` 刷写及随后另行授权的一次重启均 exit 0。单帧显示 banner
与 logo 同屏，关键帧支持动态刷新；等待链不完整，正式阶段不提升。

## 最终审验（主控提供）

审验对象为提交 `6561954bd0043233930d6868409a58c4cfc4e66f` 和镜像
`out/bootprogress-live-wait-20261129-r8/boot.img`，169,951,232 B，
SHA-256 `6f803d3be1270df291a8452148cc1baf7b4f35e9a77de66557d78a7d1237e1fe`。

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ`：
  **PASS WITH CONDITIONS**，无必须修改代码项；链头身份、exec/PID
  复用、用户缺页、共享 gate、映射三态及 22 行布局闭合。放行仅限该哈希的
  一次诊断；若出现 `stop outside bound provider/family gate`、
  `non-waitable or recursive stop` 等 panic，立即终止且不重试。
  `WAIT_CHANGED`、`busy`、`stale`、横幅未出现或半屏更新不能单独确认或
  排除依赖。
- 独立 `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv`：**PASS**；
  新输出目录构建得到上述大小和同一哈希，`reproduce.json` 的 `same_path`
  和 `identical` 均为 true；fixture、ABI 358 槽及记录检查 43 区域通过。
  这些结果为主控转述，不是本记录作者复跑。

## 当轮授权与写前门禁

当轮用户授权仅对唯一确认的 enuma 执行一次 `fastboot -s <enuma> flash boot_b`
指定镜像；写前复核设备身份、槽、解锁状态、分区容量及镜像大小和哈希，
新建独立 claim。禁止重试、刷其他分区或操作 nuwa；**该轮不执行 reboot**。
审验结论在写前以提交 `3779af9e431de3e298a5402c7c6d34c8f22cbb42` 登记。

`2026-11-29 08:16:09–08:16:11 +08:00` 主机只读枚举中 adb 无设备，
fastboot 列出目标和另一台；另一 serial 上一轮已只读确认为 `nuwa`，本次
未向其发送定向命令。目标定向 `product=enuma`、`current-slot=b`、
`unlocked=yes`、`partition-size:boot_b=0xC000000` 均 exit 0，临写前
再次确认 `product=enuma`。序列号不入库。

写前复核镜像为 169,951,232 B，SHA-256 与上节逐字符一致。新 claim
`.cache/bootprogress-live-wait-r8-boot-b-20261129-df901ae9ebb74224be9795c61fc2645d.claimed`
于 `2026-11-29 08:17:25.9666841 +08:00` 以 `CreateNew` 排他创建；
已消耗，禁止访问、删除或重放。既有 claim 未访问。

## 单次刷写与写后状态

一次 `fastboot -s <enuma> flash boot_b
out/bootprogress-live-wait-20261129-r8/boot.img`，从
`2026-11-29 08:17:25.9697066` 到 `08:17:30.6300446 +08:00`：

```text
Sending 'boot_b' (165968 KB)                       OKAY [  4.177s]
Writing 'boot_b'                                   OKAY [  0.376s]
Finished. Total time: 4.635s
```

exit 0。`08:17:45 +08:00` 写后仅对目标执行只读 `getvar product`，返回
`product: enuma`、exit 0；目标当时仍在 fastboot。该轮无其他分区写入、
重试、临时 boot、reboot 或设备回读；未对 nuwa 发命令。

该轮只刷不重启；写入返回成功不证明设备侧内容回读或运行时行为。之后由
用户另行授权一次重启。

## 后续单次重启

- 用户另行授权验证 r8：仅对确认的 enuma 一次 reboot，不刷写、不改分区、
  不重试；出现 panic、崩溃或重启循环即停止并记录。
- `2026-11-29 10:26:53 +08:00` 主机只读枚举：adb 无设备，fastboot
  列出目标和此前识别的 nuwa；本轮未向 nuwa 发定向命令。目标定向
  `product=enuma`、`current-slot=b` 均 exit 0。序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-29 10:27:23.5276228` 到 `10:27:23.6277732 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；本轮无刷写、切槽、临时 boot、重试或重启后设备命令。未回读
  设备内容，主机返回码不证明 r8 已启动或运行正常。
- 已提示主控/用户从启动开始录像至 logo 稳定，关注 banner 是否出现和刷新
  及 `STK`/wait/peer 行；当时录像和屏幕状态尚待主控提供。本记录作者未
  观察录像或设备屏幕，后续主控提供的单帧、口述和录像关键帧判读见下。

## 早期诊断页：vision 单帧判读

主控提供本轮照片 `media/bp_error.jpg` 的 `vision` 判读；这是一张静帧，
**不是连续录像**，本记录作者未独立复读图像。本次主机对该路径当前文件
核对大小 2,658,361 B、SHA-256
`ff7213940c31bc0c01e8f54ed0364ac98e99fc20ab565a4121cbe2dd1a32838f`；
原图不入 Git。

- 标题 `UniXNU enuma | boot diagnostics`；`boot checkpoint=2`。
- `BB2 0/0`、`BB6 0/0`；`backboardd/SpringBoard pending`。
- `DISPLAY registered=1`；`VALIDATE/PREPARE=0`；`USTACK not observed`。
- `SR: ret=12`；`HID props=1`；`TOUCH reports=0`。
- 同一画面有蓝/绿条、绿色矩形和截断文字碎片。主控提出疑似上一界面残留、
  诊断页可能未清整屏；该帧不能区分旧 framebuffer 未清与局部重绘，不能
  将任一机制作为已证原因，也不能验证 banner 是否出现或刷新。

这些是该帧的状态，不代表整个启动过程或后续服务状态；不证明等待链依赖、
触摸功能或运行中的镜像身份。后续 banner 单帧见下。

## banner 首帧：vision 单帧判读

主控提供用户对 `media/banner.jpg` 的 `vision` 单帧判读；非连续录像，
本记录作者未独立复读图像。本次主机对该路径当前文件核对大小 3,193,550 B、
SHA-256 `77cd3d6761967bc55f95d35a7fb25f8c2b642e913d66ef6069d246bc1b837ceb`；
原图不入 Git。

- banner 与 Apple logo 同屏；标题为
  `UniXNU enuma | live diagnostics | wait chain gen=18 age=1066ms`。
- `BB seq: D1 D2 DD DE`；`DISPLAY VALIDATE enter=1 accept=1 reject=0`；
  `PREPARE enter=1 false=0`。
- `CRASH exit=14 crash=9 ovf=0 gen=272 table-drop=0`；
  `mobileactivationd p=83 r=5 s=5 e=8 x=8 c=8`；
  `enuma-exit pid=129/130/131 st=5 sig=5`。
- `STK0 SpringBoard p5 id=15 sampled`；`wait0 state=1 hint=10 tid=f4`；
  `peer0 p0 id=0 not in a stable kernel wait trap=544`；
  `STK0 PC=1d8810970 LR=1ea5fc0e0`，另有帧；其他帧地址未由主控提供。
  `STK1/2 no upstream edge`。

该帧支持 banner 与 logo 曾同屏，单帧本身不能证明动态刷新；后续用户口述
见下节。两跳上游不可用，等待链只提供候选边，不确立进程间等待依赖。
`BB seq` 单独不能绑定同一实例或调用，也不能证明 fixup 命中。锁屏、panic
状态及运行中的镜像身份均未验证。

## 动态刷新与等待链：用户口述

主控转述用户口述：观察期间 banner 的 `gen` 和 `age` 仍在变化，**动态
刷新已确认（用户口述）**；本记录作者未观察连续录像，刷新频率和所有行
是否均更新未量测。

用户口述 `STK1`/`STK2` 仍无有效数据；`peer0` 显示不在稳定内核等待、
`trap=544`。因此本探针显示的两跳链未能从 SpringBoard 头节点继续，不
能据此排除实际依赖或定位确切等待对象。

静态核对：r8 固定提交 `6561954bd0043233930d6868409a58c4cfc4e66f` 的
`candidates/bootprogress-live-banner-20261128/wait-probe.inc:32–45` 先检查
线程状态与等待 hint，不符合即返回 `PEER_NO_WAIT`，不会执行后续的
`mach_msg2` 比较；r8 输出中的 `sheng-trace.inc:21–25` 将保存的 x16 显示
为 `trap`。该值 `544` 与该探针使用的 `mach_msg2` 编号 `-47` 不同，但在
这条未通过等待门禁的路径上，不能单凭它认定当前系统调用或等待原因。

锁屏、panic 状态及运行中的镜像身份仍未验证；后续录像关键帧见下。

## 录像八张关键帧：vision 判读（主控提供）

主控提供 `vision` 对本轮录像八张关键帧的判读；提取目录为本地
`C:/Users/Administrator/AppData/Local/Temp/opencode/enuma-r8-banner-video-20261129/`。
本记录作者未独立视觉复读。主控未提供被判读八张的具体文件名和时间戳；
该目录内还有多张帧图，不能猜定所选帧或其逐帧哈希。录像及帧图不入 Git。

- banner 的 `gen` 从 `86` 变化到 `148`，`CRASH`/EXIT 行随 `msgbuf` 尾部
  变化；`mobileactivationd p=9b→9c`、`e=14→15`，新增
  `enuma-exit pid=156 st=5 sig=5`。关键帧之间的变化支持 banner 动态
  刷新，与先前用户口述一致。
- 八张关键帧中 `STK0 SpringBoard p5 id=15`、`wait0 state=1 hint=10`、
  `peer0 not in stable kernel wait trap=544` 未变；`STK1/2` 均为
  `no upstream edge`。该探针在采样帧中没有获得后续两跳，不能据此排除
  实际依赖；`trap` 的静态语义与门禁边界见上节。
- 八张关键帧中 `DISPLAY VALIDATE enter=1 accept=1`、
  `PREPARE enter=1 false=0` 未变，未见锁屏、桌面或 panic。关键帧取景未
  见 logo；主控提示取景可能仅覆盖下半屏，不能据此认定 logo 已消失。

判读仅覆盖八张关键帧，不能排除帧间短暂变化、锁屏或 panic，也不能从
某一帧不变推断整段无变化；不证明服务稳定、完整等待依赖或系统交互。
等待主控后续指令，正式阶段不提升。

## r9 审验信息与写前状态

用户本轮授权对唯一 enuma 的指定 r9 镜像执行一次 `boot_b` 刷写和随后
一次重启，不刷其他分区、不重试、不操作 nuwa。主控提供 r9
`deep_reviewer` **PASS WITH CONDITIONS** 和 `verifier` **PASS** 判定，
首次登记时未提供两者会话、具体 deep 条件，以及这些结论对应的提交和
镜像哈希；此后主控补齐如下细节。

主机核对 `out/bootprogress-live-wait-owner-r9/boot.img` 为
169,951,232 B，SHA-256
`d06ab93d9859eb47abed6a33b3c745c768d150bf48980e2223e00937ddc605ef`，
与用户给定值一致（`self-checked`）。该候选代码提交为
`4b075bea5f7e351b178428a4d1c49818d178149a`。

### r9 最终审验（主控提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交和
  镜像给出 **PASS WITH CONDITIONS**，无必须修改项。范围包括 ull→sched
  锁序与等待对象复用、owner 引用寿命、exec/slide/stack handoff、双
  worker 缺页隔离、`same` 语义，以及 22 行布局和 r8 显示生命周期逐项
  哈希一致。
- 条件：放行仅限该哈希的一次诊断，r8 授权不延伸；判读须保留根、代次、
  年龄与 `src=ull-cache`。`owner=resolved` 只证明采样窗口两端为同一
  XNU 缓存 owner，不证明此刻仍持锁；`changed`、`unresolvable`、
  `sample-timeout` 不得当作持锁或无锁证据。遇 panic 或退役断言立即停止，
  不自动重试。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：两个全新
  输出目录交叉构建的 boot 逐字节相同，均为上述大小和哈希；pass2
  `identical: true`；owner/身份/缺页隔离/gate/字体/并发 fixture、
  ABI 358 槽及记录检查 44 区域通过。上述结果均为主控提供，不是本记录
  作者复跑。

该次审验登记时未查询设备、未建 r9 claim、未刷写或重启；审验结论在写前
以提交 `2f622201007c4c6438eb8e051bf9e181ae51c272` 登记。

### r9 单次刷写与重启

- `2026-11-29 11:07:51 +08:00` 只读枚举：adb 无设备，fastboot 仅列
  目标；定向 `product=enuma`、`current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0。临写前再次确认
  `product=enuma` 并核对上述镜像大小和 SHA-256。序列号不入库。
- 新 claim
  `.cache/bootprogress-live-wait-owner-r9-boot-b-20261129-c32418e352b341bcae198d5363252f36.claimed`
  于 `2026-11-29 11:08:41.0098965 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。既有 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/bootprogress-live-wait-owner-r9/boot.img`，从
  `2026-11-29 11:08:41.0122873` 到 `11:08:45.5497464 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.025s]
  Writing 'boot_b'                                   OKAY [  0.400s]
  Finished. Total time: 4.510s
  ```

  exit 0。写后 `11:09:12–11:09:13 +08:00` 只读枚举仍仅列目标，
  定向 `product=enuma`、exit 0。
- 提示用户录像后，一次 `fastboot -s <enuma> reboot`，从
  `2026-11-29 11:09:23.8439311` 到 `11:09:23.9488763 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；无重试、其他分区刷写、切槽、临时 boot、nuwa 定向命令、
  设备回读或重启后设备命令。
- 已提示用户录像并保留根、代次、年龄、`src=ull-cache` 和 owner 字段；
  当时录像及屏幕读数尚待主控提供。命令成功不证明设备侧镜像内容或运行时
  owner 状态；遇 panic 或退役断言停止、不自动重试，正式阶段不提升。

### r9 owner 页：vision 八帧判读（主控提供）

主控提供 `vision` 对本轮录像八张关键帧的判读；提取目录为本地
`C:/Users/Administrator/AppData/Local/Temp/opencode/enuma-r9-owner-video-20261129/`。
本记录作者未独立视觉复读。主控给出 `63s`、`75s` 两个样本标签，但未
提供八张图的具体文件名、其余时间戳或时间基准；目录中有大量帧，不能猜定
所选图或其逐帧哈希。录像及帧图不入 Git。

- SpringBoard 根：`wait=ULOCK state=WAIT/1 tid=f4 hint=10 sys=544
  op=02 obj=204398878`。主控标为 `63s` 的样本为
  `owner=resolved src=ull-cache p5/10 tid=1b6 WAIT same=32`；标为
  `75s` 的样本为同一显示字段、`same=38`。owner 状态显示 `WAIT`；
  `OWNER0 PC=1db294b58 LR=1db298224`，另有帧，其他帧地址未提供。
- backboardd 根：`backboardd p34 id=f7`；
  `wait=MACH-RECV state=WAIT/1 tid=13b hint=2 sys=-47 ev=0`；
  `rel=none reason=not-send-recv`，未显示 owner。
- `STK1/2 no upstream edge`；另有 `cache_slide=0fb14000` 读数，其所属
  根和采样时间未由主控给出。

八帧来自不同时刻，不能将上述 SB、BB、owner 栈和 slide 拼成同一次采样；
主控未提供各样本的 `gen`、`age`。`owner=resolved src=ull-cache` 按审查
条件仅表示该次采样窗口两端同一 XNU 缓存 owner，不证明其此刻或整个区间
仍持锁；`same` 是相同组合的连续发布次数，不是等待时长。owner 的等待
类型未显示，BB 未显示 owner 也不证明不存在实际依赖。PC/LR 和帧地址需
离线符号化，当前不作符号或根因归因；正式阶段不提升。

## r10 最终审验与写前状态

刷写当轮用户授权仅对唯一 enuma 的指定镜像执行一次 `boot_b` 刷写，**不重启**，
不刷其他分区、不重试、不操作 nuwa。审验对象为提交
`ec53587c38467ed366e18c0123b6a48ed7e8d3de` 和镜像
`out/bootprogress-live-wait-owner-r10-tagged/boot.img`，169,951,232 B，
SHA-256 `e4eeaca9f8904a55ccf3e92a64a3bbbb04b6fb21c2186ef4a01607c6a8ff7ca1`。

### 最终审验（主控提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交和
  镜像给出 **PASS WITH CONDITIONS**，无必须修复项。主控报告 24 帧边界、
  锁外回溯、换代清空、跨页一致性和 `mach_msg2` 参数 ABI 通过；显示
  生命周期与 r9 逐项哈希一致。
- 24 帧从同一冻结样本展开，**不是原子地址空间冻结**。拼接 F1–F24 时，
  页眉 `snap` 与 owner 行 `s=` 必须对应同根、同代、同 hop 和帧号；
  撕裂或失配不补。`S/R` 不是两阶段完成，`local/rcv` 不是对端，
  `msgid` 不是服务身份。放行仅限该哈希；遇 panic 或退役断言停止、
  不重试。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：双目录、
  主目录和 tagged-cross 四份 boot 均为上述大小及哈希；pass2
  `identical: true`；24 帧/冻结失效/身份/隔离 fixture、ABI 358 槽及
  记录检查 45 区域通过。上述结果均为主控提供，不是本记录作者复跑。

审验登记时仅在主机自检镜像大小及哈希，未查询设备、未建 r10 claim、
未刷写或重启；审验结论在写前以提交
`4a59108bfd65f71944f4a4f295784318e5707464` 登记。

### r10 单次刷写，不重启

- `2026-11-29 17:12:39 +08:00` 只读枚举：adb 无设备，fastboot 仅列
  目标；定向 `product=enuma`、`current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0。临写前再次确认
  `product=enuma` 并核对上述镜像大小和 SHA-256。序列号不入库。
- 新 claim
  `.cache/bootprogress-live-wait-owner-r10-boot-b-20261129-3d78f04bb17142b9a19a1969436f5e41.claimed`
  于 `2026-11-29 17:13:34.3888237 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。既有 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/bootprogress-live-wait-owner-r10-tagged/boot.img`，从
  `2026-11-29 17:13:34.3913414` 到 `17:13:38.9569073 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.081s]
  Writing 'boot_b'                                   OKAY [  0.372s]
  Finished. Total time: 4.538s
  ```

  exit 0。`17:13:53 +08:00` 写后仅对目标执行只读 `getvar product`，
  返回 `product: enuma`、exit 0；目标当时仍在 fastboot。无重试、
  其他分区刷写、切槽、临时 boot、reboot、nuwa 定向命令或设备回读。
- 刷写当轮只刷不重启；写入返回成功不证明设备侧镜像内容、24 帧配对或
  运行时行为。随后由用户另行授权一次重启。

### r10 后续单次重启

- 用户另行授权验证 r10：仅对确认的 enuma 一次 reboot，不刷写、不改分区、
  不重试；出现 panic、崩溃或重启循环即停止并记录。
- `2026-11-29 17:21:27 +08:00` 主机只读枚举：adb 无设备，fastboot
  仅列目标；定向 `product=enuma`、`current-slot=b` 均 exit 0。
  序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-29 17:22:02.2426558` 到 `17:22:02.3647302 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；本轮无刷写、切槽、临时 boot、重试、nuwa 定向命令或重启后
  设备命令。未回读设备内容，主机返回码不证明 r10 已启动或运行正常。
- 已提示主控/用户录像，重点观察 owner 页 F9–F24、`S/R`、
  `dst/local/rcv/msgid` 及同页 `snap`/`s=` 一致性；当时录像和屏幕状态
  尚待主控提供。本记录作者未观察录像或设备屏幕，后续主控提供的离线
  结果见下。

### r10 SB owner 深栈：主控提供的离线符号化

主控根据所给地址与 slide `1eb9c000` 提供离线符号化结果；本记录作者未
独立核对录像、运行时 cache UUID 或各页 `snap`/`s=` 配对，也未独立
复算符号。记录中不将不同页面或时刻的数据自行拼成同一冻结样本。

- 主控给出的 owner 样本：`owner=resolved p5/f tid=42a WAIT same=27
  slide=1eb9c000`；对应报告的等待字段为 `hint=2 sys=-47 S=0 R=1
  rcv=00005f03`。这是所给样本的读数；`rcv` 不是对端身份，
  `owner=resolved` 也不证明其此刻仍持锁。
- 主控给出的同步 XPC 代理路径为 `__LSCopyServerStore` →
  `getServerStoreNonBlockingWithCompletionHandler:`，另含
  `NSXPCDistantObjectSimpleMessageSend1`、`LSContextInitCommon` 和
  dispatch workloop 帧；所报上层业务调用者为 FrontBoard 的
  `-[FBApplicationDataStoreRepositoryManager clearExpiredUninstalledApplicationsFromStoreIfNecessary]`。
- 按主控提供的 r10 录像 EXIT 转述，`mobileactivationd` 持续 SIGTRAP，
  `corecaptured st=0`；一次性 `PROC census n=118` 中未见 `lsd` 行。
  本记录作者未独立核录像，未见该行不能证明 `lsd` 不存在或是对端。

以上符号和字段仍受录像、cache UUID 与页间快照配对未独立核验的限制。
不能仅凭函数名认定对端是 `lsd`；服务名待
`__LSDServiceGetXPCConnection` 的离线证据确认，不把 `rcv` 或 `msgid`
当作服务身份。正式阶段不提升。

## r11 审验登记与上机判据

用户授权对唯一确认的 enuma 使用
`out/bootprogress-live-wait-owner-r11/boot.img` 单次刷写 `boot_b`，
成功后单次 reboot；不刷其他分区、不重试、不操作 nuwa。审验对象为
提交 `3285d89d4347ca86f835800ba94656a14127caf7`、镜像
169,951,232 B、SHA-256
`411119bf8dd10aa3471a2b052cc8b796875f508c57cb24c4c77fd1fa7f6a33f0`。

### 用户提供的审验结论

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述
  r11 提交和镜像的**分流结论**：本提交无需 deep 审查。依据是改动仅
  涉及第二根由 `backboardd` 换为 `lsd` 与深页占位文本，未改锁、
  映射、终止、ABI、启动交接或显示生命周期。**这不是 deep PASS，
  也不是镜像放行**；以下普通 reviewer 审查与 verifier 结果另计。
- 普通 `reviewer` 会话 `ses_ddd977418ffeFD7hNa0O5zgabB`：
  **PASS WITH CONDITIONS**。根码 `L`、独立 `BB seq` 不变；深页占位
  仅在有效冻结且 owner 不适用时使用普通栈第 0 切片并仅替换该 hop
  第 4 行；framebuffer/copy/终止未改。该结论不是 `deep_reviewer`
  审查。
- 运行时未闭合项：enuma 的 `proc_best_name()` 是否实际返回 `lsd`
  缺正证。上机后先看 `LS` 根摘要是否匹配 `lsd`；未命中不能判定
  `lsd` 未启动，也不能证明它是 SpringBoard 的 XPC 对端。再观察
  lsd 的 wait/owner、深页占位及 `BB seq`；占位不是 owner 深栈，
  跨页内容需遵守 `snap`/`s=` 配对条件。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv`：**PASS**；
  四目录 boot 镜像均为上述大小与哈希，pass2 identical，r11 新用例、
  ABI 358 槽及记录检查 46 区域通过。以上审验均为用户提供，登记者
  未复跑构建或审查。

初次登记时本机对指定镜像大小和 SHA-256 自检匹配；未枚举设备、未创建
r11 claim、未刷写或重启。用户随后提供上述 deep 分流结论；
执行前仍须只读确认目标、槽、解锁及容量，再校验镜像并新建独立
claim。设备运行时及录像尚未观察。

### r11 写前只读枚举停止

审验与分流先以 `8a92c4254ac7b9edbbc3888971f8eabd94762d5e`
提交。`2026-11-29 18:37:31.9689898–18:37:32.1515227 +08:00`
主机枚举中，adb 无设备，fastboot 列出两个序列号；另一个设备的当前
型号未确认，因此未证明目标 enuma 唯一，按门禁停止。序列号不入库。

该次枚举未对任一设备查询 `product`，未创建 r11 claim，未刷写、
重启、切槽或向 nuwa 发定向命令；上面的镜像哈希是枚举前的主机自检。
后续用户授权逐台只读识别，结果见下。

### r11 逐台识别、单次刷写及重启

- `2026-11-29 18:41:38.4592686–18:41:38.6382700 +08:00`
  只读枚举：adb 无设备，fastboot 列出两台。按用户本轮授权逐台执行
  `getvar product`：指定目标返回 `enuma`，另一台返回 `nuwa`，均
  exit 0，故当时恰好一台 enuma。序列号不入库；除该次只读型号查询外，
  未向 nuwa 发定向命令。
- 目标的 `current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0；刷写前再次核对镜像
  为 169,951,232 B、SHA-256
  `411119bf8dd10aa3471a2b052cc8b796875f508c57cb24c4c77fd1fa7f6a33f0`。
- 新 claim
  `.cache/bootprogress-live-wait-owner-r11-boot-b-20261129-78f978b6648242319ae3c03346163eab.claimed`
  于 `2026-11-29 18:42:36.6004197 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/bootprogress-live-wait-owner-r11/boot.img`，从
  `2026-11-29 18:42:36.6058337` 到 `18:42:41.1470086 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.041s]
  Writing 'boot_b'                                   OKAY [  0.383s]
  Finished. Total time: 4.512s
  ```

  exit 0。随后一次 `fastboot -s <enuma> reboot`，从
  `2026-11-29 18:42:55.5514029` 到 `18:42:55.6603566 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；无重试、其他分区刷写、切槽、临时 boot、设备回读或重启后
  设备命令。返回码不证明镜像在设备侧的内容或 r11 已正常运行。
- 已提示用户录像，先确认 `LS` 根是否匹配 `lsd`，再看 lsd 的
  wait/owner、深页占位和 `BB seq`。当时录像、设备屏幕及运行时结果
  尚未观察；未命中 `LS` 不证明 lsd 未启动。遇 panic、崩溃或重启
  循环停止并记录；后续 `vision` 判读见下，正式阶段不提升。

### r11 LS 页：用户提供的 vision 判读

用户提供 `vision` 对 r11 录像的判读；提取目录为本地
`C:/Users/Administrator/AppData/Local/Temp/opencode/enuma-r11-lsd-video-20261129/`。
本记录作者未独立视觉复核；用户未提供具体帧文件名或时间戳，录像及
帧图不入 Git。

- LS 根命中：摘要 `LS lsd`，`STK0 lsd p75 id=122 sampled
  cache_slide=0ca94000`，根码 `L`；独立 `BB seq: D1 D2 DD DE`
  不变。这是画面报告，不是对 `proc_best_name()` 调用的直接跟踪。
- lsd 首线程：`MACH-RECV state=WAIT/1 tid=206 hint=2 sys=-47 ev=0`，
  `rel=none reason=not-send-recv k=no-stack`；owner 不适用。深页显示
  `OWNER0/1/2 s=L11 deep-stack=not-applicable`，是占位而非 owner 栈。
- `DISPLAY VALIDATE/PREPARE=1` 不变；`CRASH` 的 `mobileactivationd`
  继续，`EXIT` 出现 `xpcproxy`。仅记录所报页面内容，不据此推定
  `xpcproxy` 的退出原因或频率。

按用户提供的判读，lsd 首线程是接收循环，不是处理 `getServerStore`
的 worker；不能据此判断 lsd 卡住或 store 不可用。地址未符号化，
所给信息不包含逐页 `snap` 或时间戳，不能自行拼接跨页快照；不证明
SpringBoard 的 XPC 对端、服务稳定或图形交互。本记录轮未接设备或
重启；正式阶段不提升。

## r12 rowtag 最终审验与写前状态

刷写当轮用户授权对唯一确认的 enuma 单次刷写 `boot_b`，**不重启**，
不刷其他分区、不重试；逐台识别只读查询型号，不对 nuwa 写入或改变其状态。
审验对象为提交
`2fe6d964fdc43a3ee9b6d024d69da2cc10999f62` 和修正版镜像
`out/bootprogress-live-wait-lsd-r12-rowtag/boot.img`，169,951,232 B，
SHA-256 `ab68c5bb44792fa8bf8c4639953a6ce61bb7e8e9589bc25b1b4ca79d72304e7a`。
初版镜像已被取代，不在本次授权范围。

### 最终审验（用户提供）

- `deep_reviewer` 会话 `ses_dddca4b8fffeCn2TCH4w8gNqoZ` 对上述提交
  和镜像给出 **PASS WITH CONDITIONS**：原必修项已闭合，无新增必须
  修复项；rowtag 修正的生产差异仅为格式化/输出选择。
- 许可仅限该哈希。拼接深栈时，页眉、地址行 `LS0 s=L<gen>` 和
  命中 TID/时间行的 `L<gen>` 必须一致，帧号须清晰；撕裂或缺标即弃。
  命中只说明 PC/FP 返回地址落在目标区间，不证明处理过 SpringBoard
  的特定请求；`no-hit` 不证明请求未送达。
- `verifier` 会话 `ses_ddd50b792ffe9IW9o89nAOTokv` **PASS**：
  四目录 boot 镜像均为上述大小和哈希，pass2 identical，fixture、
  ABI 358 槽和记录检查 47 区域通过。上述结果为用户提供，登记者未
  复跑构建或审查。

登记时主机自检指定镜像大小和 SHA-256 匹配，未枚举设备、未创建
r12 claim、未刷写或重启；最终审验在写前以提交
`fc083b8199cb48c3b02b68ad18467adb4be6c98a` 登记。

### r12 逐台识别与单次刷写，不重启

- `2026-11-29 20:04:23.3725147–20:04:23.5133678 +08:00`
  fastboot 只读枚举列出两台；逐台 `getvar product` 分别返回目标
  `enuma`、另一台 `nuwa`，均 exit 0，当时恰好一台 enuma。该轮为
  fastboot-only，未枚举 adb；除授权的只读型号查询外未向 nuwa 发
  定向命令。序列号不入库。
- 目标的 `current-slot=b`、`unlocked=yes`、
  `partition-size:boot_b=0xC000000` 均 exit 0；刷写前核对指定镜像
  为 169,951,232 B、SHA-256
  `ab68c5bb44792fa8bf8c4639953a6ce61bb7e8e9589bc25b1b4ca79d72304e7a`。
- 新 claim
  `.cache/bootprogress-live-wait-lsd-r12-rowtag-boot-b-20261129-da1d72c04b7a4b8a8685e060bc389e0d.claimed`
  于 `2026-11-29 20:05:23.3216405 +08:00` 以 `CreateNew` 排他创建；
  已消耗，禁止访问、删除或重放。旧 claim 未访问。
- 一次 `fastboot -s <enuma> flash boot_b
  out/bootprogress-live-wait-lsd-r12-rowtag/boot.img`，从
  `2026-11-29 20:05:23.3263361` 到 `20:05:27.9074413 +08:00`：

  ```text
  Sending 'boot_b' (165968 KB)                       OKAY [  4.068s]
  Writing 'boot_b'                                   OKAY [  0.396s]
  Finished. Total time: 4.553s
  ```

  exit 0。`20:05:41 +08:00` 写后仅对目标执行只读 `getvar product`，
  返回 `product: enuma`、exit 0；目标当时仍在 fastboot。
- 无重试、其他分区刷写、切槽、临时 boot、reboot、continue 或设备
  回读。刷写当轮未授权重启；写入返回成功不证明设备侧镜像内容或
  r12 运行时行为。用户随后另行授权一次重启。

### r12 rowtag 后续单次重启

- 用户另行授权验证 r12 rowtag：仅对唯一确认的 enuma 一次 reboot，
  不刷写、不改分区、不重试；出现 panic、崩溃或重启循环即停止并记录。
- `2026-11-29 21:44:45.0449931–21:44:45.1560671 +08:00`
  fastboot 只读枚举仅列目标；定向 `product=enuma`、
  `current-slot=b` 均 exit 0。该轮为 fastboot-only，未枚举 adb，
  未向 nuwa 发命令；序列号不入库。
- 一次 `fastboot -s <enuma> reboot`，从
  `2026-11-29 21:45:25.9569634` 到 `21:45:26.0675477 +08:00`：

  ```text
  Rebooting                                          OKAY [  0.000s]
  Finished. Total time: 0.000s
  ```

  exit 0；本轮无刷写、切槽、临时 boot、重试、设备回读或重启后设备
  命令。未访问 claim；主机返回码不证明 r12 已启动或运行正常。
- 已提示用户录像：查看 LS chain 是否命中方法体/completion adapter，
  并记录 TID、等待点、页眉及地址行 `s=L<gen>`。按上述审验条件，
  页眉、地址行和命中 TID/时间行必须同代且帧号清晰，撕裂或缺标即弃；
  命中不证明处理了 SpringBoard 特定请求。当时录像、设备屏幕及
  panic/崩溃/重启循环情况尚待用户提供；后续关键帧判读见下。

### r12 rowtag LS chain：用户提供的 vision 关键帧判读

用户提供 `vision` 对 r12 录像的关键帧抽查，提取目录为本地
`C:/Users/Administrator/AppData/Local/Temp/opencode/enuma-r12-handler-video-20261129/`。
本记录作者未独立视觉复核；用户未提供具体帧文件名或时间戳，录像及
帧图不入 Git。抽查不是逐帧全量。

- 所报 LS/chain 关键帧均为 `no-hit checked=2 fail=0 trunc=1`；
  `STK0 lsd p77 id=12f no selected thread`。未见 `LS0 s=L<gen>`
  地址行，也无命中 TID/时间。
- `checked=2` 是每轮实际检查数；`trunc=1` 表示浅栈在 8 帧处截断。
  这是有覆盖缺口的 no-hit，不能据此认定请求未送达或全部线程均未
  处理请求；不从未显示的地址行推断命中。
- 所报关键帧中 `BB seq: D1 D2 DD DE` 不变，
  `DISPLAY VALIDATE/PREPARE=1`；`SB gen 21→181`，
  `CRASH` 的 `mobileactivationd` 继续。

以上仅覆盖所抽查关键帧，不能排除帧间命中或变化；没有命中地址、
TID/时间也无法检验命中栈的跨页同代配对。本记录轮未接设备或重启；
不证明服务完成、图形交互或持久化，正式阶段不提升。
