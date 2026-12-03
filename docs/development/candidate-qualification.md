# RC1 设备升级到 RC2 的验收

候选版本以三个仓的 Git 提交和制品 SHA-256 标识。RC1 的对照输入是公开发布过的完整源码包、Tools wheel 和 Host wheel。验收程序先核对三个已知摘要，再编译新旧 Native 设备、安装各代 wheel，使用临时开发密钥签名。CI 把本次使用的版本、输入摘要和原始结果保存在设备仓 Release 的 `qualification` 附件中。

本次候选组合为设备 `1.0.0-rc.2`、Tools `1.0.0-rc.2`、Host `1.0.0-rc.3`。Host RC3 补充处理 BLE 在应答途中断开。`uff-update upgrade` 以退出码 3 表示待确认，接到新 APP 自检确认后返回 0。重试使用原镜像和事务号。

## 复现

在 Linux 的干净递归检出中安装 Python 3.12、pip、OpenSSL 3、CMake、Ninja、C/C++ 编译器和 curl。完整软件回归沿用仓库的三个 Native preset。在新目录中保存每次跨版本和资源验收的记录。可额外安装 `arm-none-eabi-gcc` 取得编译器静态栈帧与目标文件尺寸。

```sh
python3 tests/integration/candidate_qualification.py --output-dir build/rc-comparison
```

如需离线提供历史输入，用 `--baseline-assets DIR` 指定包含三个原始 RC1 附件的目录。使用发布的候选 wheel 时同时传入 `--candidate-tools FILE` 和 `--candidate-host FILE`。从完整设备源码压缩包复核时，`--candidate-source DIR` 指向解压目录，`--candidate-commits FILE` 读取发布验收记录 `revisions.json` 中的 `candidate` 对象。CI 从干净检出的实际提交读取这些值。原生二进制的摘要还会受到编译器和系统的影响。

| 记录 | 查看内容 |
| --- | --- |
| `revisions.json` 和 `compatibility.json` | 两代 Device、Tools、Host 的八种组合。追踪签名制品、设备实际试运行与确认，检查错误产品和错误签名，以及旧事务介质在候选设备上的恢复结果。 |
| 同目录的 `.zip` | 重放用的 RC1 签名制品、公钥和 Native 介质快照。每次执行使用新生成的开发密钥。 |
| `native-release-junit/power-histories.xml` | 同一事务多次被打断的确定性 GoogleTest 记录。结合测试报告查看各策略的确认、回滚或救援结果。 |
| `state-cost.json` | 相同驱动、镜像和参考板几何下的两代软件操作数。按阶段查看读取字节数、持久化操作和各物理擦除单元累计次数。 |
| `hil-*.json` | 三份板卡工单记录实际配置、Flash 范围、现场步骤和待采集证据。现场执行结果另行保存。 |
| `release-memory.json` | 使用等大的已签名组件、独立 Linux 进程测量打包峰值 RSS。核对工作负载、组件数以及基线与候选进程的实测值。 |

复用本次发布的七份介质快照时，把 `compatibility.json` 中 `baseline_fixture.filename` 指定的 ZIP 解压到新目录。在仅安装了待验 Tools 与 Host wheel 的虚拟环境中执行下列命令。快照覆盖下载、已准备、交换前、交换中两个子步骤、试运行和确认意图已落盘的阶段。运行程序先核对每份快照摘要，再由候选程序接管并读取最终确认结果。

```sh
venv/bin/python -I tests/integration/compatibility_worker.py replay /path/to/uff_native /path/to/extracted-fixture
```

单独重跑多次复位回归可使用以下命令。

```sh
cmake --preset native-release
cmake --build --preset native-release
build/native-release/tests/uff_behavior --gtest_filter='*RepeatedPowerLoss*' \
  --gtest_output=xml:build/native-release/power-histories.xml
```

公开发布后，`readback` 附件保存经 HTTP 下载的实际源码包、SDK 与两个 wheel 的摘要、外部 SDK 消费结果和重跑记录。它的校验文件为 `SHA256SUMS-readback`。在 Linux x86_64 上可直接复核。

```sh
python3 tests/integration/release_readback.py --tag v1.0.0-rc.2 --output-dir build/published-readback
```

## 设备模型实测

新镜像占主槽的四分之三。工作负载从已确认旧镜像启动，传输一整扇区再多 73 字节后复位，随后完成续传、安装、试运行和确认。表内读取与擦除只统计两块状态日志区域。

| 板级几何与策略 | 新镜像大小 | RC1 → RC2 读取调用 | 两代的完整读取字节数 | 两代的擦除总次数 / 最繁忙页 |
| --- | ---: | ---: | ---: | ---: |
| NUCLEO-F103RB · Direct | 47,616 B | 1,881 → 1,245 | 100,608 | 53 / 27 |
| STM32F407G-DISC1 · Swap | 196,608 B | 39,293 → 16,253 | 2,013,240 | 15 / 8 |

RC2 将整页擦后检查从 64 字节一批调至 256 字节。日志记录仍逐个检查，返回给调用者的快照另作 CRC 核对。以 GNU Arm 14.2.1、`-Os` 编译，状态模块目标文件的代码增加 136 字节，静态数据和 BSS 都为零。报告还列出各函数栈帧，实际板卡的栈高水位由工装测量。

## 解释结果

设备状态日志保存可启动性与已提交进度。比较读写成本时，同时复查断电后旧记录仍可读、介质错误能上报、确认意图可恢复。寿命预算用最繁忙擦除单元的次数、产品预计升级次数及其余持久写入，再对照目标器件数据手册。模拟操作数适用于这份工作负载，启动耗时、掉电电气时序和擦写寿命需要实物记录。

普通 UFR1 包的打包内存和含压缩、差分、加密组件的工作负载分别评估。已部署主机与工具的公开接口通过 wheel 实际安装验证。设备安全计数器的推进仍由已认证 APP 的确认事务决定。

本次物理验收状态为 `not_executed`。首发实测优先执行 NUCLEO-F103RB 的 UART Direct 救援，再执行 STM32F407G-DISC1 的 Swap 回滚及独立 Stage 0 恢复。现场人员按板卡修订、供电、生产密钥授权和量产复核记录签收。[实板验收](../guides/hardware-qualification.md)

Studio 0.1.1 联测基线接入独立发布的 Tools RC3 和 Host RC4。旧的 RC1 制品仍由两代 Host 部署到两代 Native。候选 Host 的精确 SDK 依赖由 wheel 元数据决定；报告以 `installed_tools` 区分签名方与部署方实际安装的工具，并在 `incompatible_installs` 中记录不可安装的组合。验收驱动需要 Python 包 `packaging`。运行环境默认按 `tests/integration/runtime-requirements.txt` 的固定摘要预取第三方 wheel，再以 `--no-index` 离线安装。已有依赖目录可通过 `--wheelhouse` 提供。
