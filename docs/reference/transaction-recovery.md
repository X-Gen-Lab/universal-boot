# 设备事务与断电恢复合同

Boot 根据双页日志 `UFS1` 中最后一条完整提交的事务快照 `UTX1` 恢复。快照绑定产品、布局、安装策略和存储几何。主机重连后先查询事务号、镜像身份、阶段和持久偏移。运行 APP 的决定还需要设备重新验证镜像、链接地址和当前安全下限。

## 四种策略的持久迁移

表中的操作要求事务身份、来源授权、容量和当前阶段都满足对应公共 API。新事务使用大于此前事务的正整数 ID。

| 起点和事件 | Direct | Staging Copy | Scratch Swap | A/B XIP |
| --- | --- | --- | --- | --- |
| 空白 `IDLE`，工厂在受控入口登记已验证的主槽镜像 | `TRIAL` | `TRIAL` | `TRIAL` | `TRIAL` |
| `IDLE` 或 `RECOVERY`，新 `BEGIN` 通过封套预验并提交 | `DOWNLOADING`，撤销旧图确认 | `DOWNLOADING` | `DOWNLOADING` | `DOWNLOADING` |
| `IDLE` 或 `RECOVERY`，APP 提交完整暂存图，Boot 独立验证 | 不支持 | `READY` | `READY` | `READY` |
| `DOWNLOADING`，全量提交并验证镜像 | `READY` | `READY` | `READY` | `READY` |
| `DOWNLOADING` 或 `READY`，取消 | `RECOVERY` | 有已确认图到 `IDLE`，否则到 `RECOVERY` | 同 Copy | 同 Copy |
| `READY`，获准激活并复验 | `TRIAL` | `INSTALLING` | `INSTALLING` | `TRIAL` |
| `INSTALLING`，执行一步 | 不适用 | 提交下一扇区进度，完成并验证后到 `TRIAL` | 提交交换子步骤或下一扇区进度，完成并验证后到 `TRIAL` | 不适用 |
| `TRIAL`，本地自检通过并确认已选择的试次 | `CONFIRMING` | `CONFIRMING` | `CONFIRMING` | `CONFIRMING` |
| `TRIAL`，耗尽试次或候选验证失败 | `RECOVERY` | `RECOVERY` | 有合法旧图到 `REVERTING`，否则到 `RECOVERY` | 有合法旧图到 `IDLE / ROLLED_BACK`，否则到 `RECOVERY` |
| `REVERTING`，执行一步 | 不适用 | 不适用 | 持久提交逆向子步骤，完整验证旧图后到 `IDLE / ROLLED_BACK`，旧图最终验证失败到 `RECOVERY` | 不适用 |
| `CONFIRMING`，完成确认 | `IDLE / CONFIRMED` | 同 Direct | 同 Direct | 同 Direct |

下载和试运行均可多次停留在原阶段。下载以已提交扇区边界或完整镜像结尾为检查点。复位后 `received_offset` 从 `durable_offset` 重建。Copy、Swap、XIP 的 APP 暂存路径可在同一下载事务内验证完整镜像并提交 `READY`。试运行时先重新验签，再持久扣减剩余尝试预算，随后才返回交接目标。重复请求要按其公共 API 的事务身份和终态合同处理。

Copy 以镜像总长度结束安装，最后一段可以小于扇区。Swap 每个扇区依次执行主槽到 Scratch、备用槽到主槽、Scratch 到备用槽，第三步完成后推进偏移。逆向交换使用相同的三个提交点。Swap 以完整主槽容量结束，因此短镜像的 `install_offset` 可大于 `total_size`。试运行、确认中以及回到 `IDLE` 后都可能保留该偏移。首次工厂登记直接进入试运行，此时安装偏移可以是零。

安装中途发现源镜像永久失效时，设备按已执行步骤和可验证的镜像作决定。Copy 或早期 Swap 可以回到持有合法旧图的 `IDLE / FAILED`。Swap 首次覆盖主槽已经开始时，需要按日志从 Scratch 恢复相应扇区。早期 Swap 失败后，终态可以保留上一次已提交的交换子步骤，此时按终态停止安装。正向交换结束后若新图失效且备用槽仍有可认证旧图，则进入 `REVERTING`。缺少合法目标时进入 `RECOVERY`。暂时性介质读错会向调用者报告，以便重开或重试。

`CONFIRMING` 表示确认意图已落盘。若配置了受保护计数器，Boot 重开后复验候选、读取真实计数值、补完所需推进并读回，最后才提交 `IDLE / CONFIRMED`。不可逆计数可能在上次操作应答前已经推进。若候选永久失效，设备进入救援。授权救援的后继镜像仍须满足现行安全下限。

## Direct 的现场停机边界

1. 拒绝封套、产品身份、版本、事务冲突或容量时，旧 APP 保持原有确认资格。
2. 新 `BEGIN` 将候选身份和撤销旧图确认放入同一次日志提交。提交成功就是本次维护停机的起点。主槽的首次擦除发生在后续写入。即便此时物理上仍有完整旧图，Boot 也按已提交的启动资格决策。
3. 此后取消会持久进入 `RECOVERY / ABORTED`。授权主机可以用更大的事务号重新交付合格镜像。设备完成试运行并收到本地 APP 的自检确认后才报告升级成功。
4. 若状态写、擦除或同步返回的结果不确定，调用者重新打开引擎并查询最近完整提交。应答丢失时，事务可能还停留在原来的已确认状态，也可能已在 `DOWNLOADING`。主机据此选择是否再次接纳或从检查点恢复。

## 用历史设备介质验收候选

`recovery.history` 在每个 Native 测试预设中运行。它先检查两个归档的 SHA-256，再在独立临时文件上启动本次构建的设备，检查恢复偏移、目标身份、最终结果和安全下限。回放使用固定开发公钥和公开签名样本。原始 RC.2 回读收据以原字节保存在 `tests/fixtures/recovery/rc2-readback.json`。重放分别校验历史读取设备和当前候选的 SemVer，并逐项比对其余七份历史观测。

| 写入方 | 固定来源 | 回放内容 |
| --- | --- | --- |
| RC.1，`80816ea` | RC.2 发布回读附件内的 `compatibility.86b205665211b916.replay.zip`，原样保存在 `tests/fixtures/recovery/rc1.zip` | 事务 42 的下载、READY、安装起点、两个交换子步骤、TRIAL 和 CONFIRMING |
| RC.2，`5bf53b8` | 已发布完整源码包，SHA-256 为 `8922c07ac6854442db6eeef82eb5662d92292bf63845782f428fa2216472fb9c`。由其 Native 设备与链接同一历史库的单步测试程序写出 `rc2.zip` | 事务 43 的上述七个阶段，另有 Direct 接纳未传数及取消、Copy 一扇区及试运行、Swap 逆向第一子步骤、XIP 试运行及已回滚，共十四份 |

七个阶段的介质均由候选设备完成本地确认。另七个边界分别验证 Direct 进入授权救援后重新安装、Copy 保留镜像长度作为完成偏移、Swap 恢复整槽旧图和 XIP 选回原执行槽。工装上实际 Flash 的断电行为需要对应板卡的物理记录。[发布回读附件](https://github.com/X-Gen-Lab/universal-boot/releases/tag/v1.0.0-rc.2) · [实板验收](../guides/hardware-qualification.md)

在设备仓根目录运行以下命令可单独回放。

```sh
cmake --preset native-release
cmake --build --preset native-release
ctest --preset native-release -R '^recovery\.history$' -V
```

复核 RC.2 写入来源时，可将公开下载的完整源码包传给下列命令。生成器校验源码包摘要，重新编译历史核心并通过真实公共入口创建介质。输出使用新文件名。编译器差异可能改变写入程序或探针的二进制摘要，生成器逐个核对新旧 NOR 内容及历史状态，然后发布新的采集归档。

```sh
PYTHONPATH=tools/image:tools/update python3 tests/integration/recovery_history.py capture-rc2 \
    /path/to/universal-boot-source-v1.0.0-rc.2.tar.gz /tmp/rc2-recaptured.zip
```

[历史回放程序及归档摘要](../../tests/integration/recovery_history.py) · [首轮 RC.1 → RC.2 资格记录](../development/candidate-qualification.md)
