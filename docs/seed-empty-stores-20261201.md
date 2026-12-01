# 空 LaunchServices 与 FrontBoard 文件试探

状态：主机候选 `self-checked`；未经独立复验、未上机、未部署。

本次是**推测性实验**，不是已证启动条件。唯一依据是 Sonnet 建议尝试
LaunchServices 的“库存在但为空，直接以错误调用 completion”分支；
文件头格式未知，因此用空文件作最小试探。这不证明文件格式正确、
该分支存在或实验会成功。

相对 `/private/var`，基线仅新增两个普通空文件，各 0 B、`501:501`、
`0644`：

- `db/lsd/com.apple.LaunchServices-05028-v2.csstore`
- `mobile/Library/FrontBoard/applicationState.db`

基线 packed 为 2,302,096 B，SHA-256
`3e3778d52cc05355dc72a4f8ea1be8f979e74975eb7dc292d3654bf686caeab5`；
logical 为 2,146,996,224 B，SHA-256
`396522b82a961c06ae5abc1cf7b9563475c2f3955bf323ce8188b06b0769dd67`。

在 macOS VM 上展开基线，原镜像只读挂载取清单；在 APFS 克隆副本上创建
文件，再打包、展开并只读回读。前后清单 396 → 398 项，恰好新增上述
两个文件，无移除；既有条目仅两个父目录的 `ctime`、`mtime`、`nlink`
和 `size` 发生文件系统元数据变化，其属主、权限和其他条目未改。
`fsck_apfs -n` 对回读容器及 Data 卷退出 0，并报告均正常。VM 的
FSEvents 和 Spotlight 服务在操作后恢复。HTTP 仅传回 DBR 和清单，
主机使用固定 UniXNU `693f5d9cae8a408dd18b39f3f9fdc4228c934241`
的 `packed_ramdisk.inspect()` 重新计算 logical 摘要。

- 新 packed：2,400,400 B，SHA-256
  `bef99f9dfbfc81914557774edbdb79859607cc8c7d077ad4e9e8e032e333e9dc`。
- 新 logical：2,146,996,224 B，SHA-256
  `b0ca01e0a1d7183d2f3463565135568e135e9635d7e5d75f11fac0ecfefa1d0c`。
- r13 启动输入中仅替换 `Payloads/scratch-data.img`；kernel、ADT、
  trustcache 和 `unixnu.toml` 均与 r13 相同。pass1/pass2 `cmp` exit 0；
  `boot.img` 为 169,951,232 B，SHA-256
  `2e5d60ee29e54188f45b97281cda26c4c7449730270af42c1f676c9beb68982e`。
  输出在 `out/seed-empty-stores-20261201-a/` 和
  `out/seed-empty-stores-20261201-b/`。

如果以后另行授权上机，观察 SpringBoard 是否越过 `ULOCK op=02`；
若等待照旧，将本次空文件试探视为未获接受，不再追加同类试探。
等待照旧本身不能证明文件被读取或拒绝，也不能确定其他等待原因；
越过该状态亦不能单凭一次观察证明因果或交互已达成。

主机复验（使用新的、不存在的输出目录）：

```sh
cd /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma
p=/home/wh1stl3/.local/bin/python3.11
"$p" -B candidates/seed-empty-stores-20261201/build.py out/seed-empty-stores-verify-a
"$p" -B candidates/seed-empty-stores-20261201/build.py out/seed-empty-stores-verify-b --pass2 out/seed-empty-stores-verify-a
cmp out/seed-empty-stores-verify-a/boot.img out/seed-empty-stores-verify-b/boot.img
sha256sum out/seed-empty-stores-verify-a/boot.img out/seed-empty-stores-verify-b/boot.img
cd /mnt/d/Code/PortingiOS/UniXNU
"$p" -B scripts/porting-record.py check --device ../enuma/UniXNU-enuma --base origin/feat/step10-ramblock-probe
```

未访问设备、未修改 Apple 二进制。scratch Data 为临时镜像，不证明持久化。
