# Universal Boot

Universal Boot 是一套 C11 MCU 固件生命周期框架。设备先验证签名和目标身份，再执行可恢复的下载、安装和试启动。应用完成自检并确认后，本次事务才成功。固件核心静态装配，可在裸机、外部应用的 OTA 路径或独立救援入口运行。

[中英文手册](docs/site/README.md) · [详细架构](docs/explanation/architecture.md) · [完整交付规划与开发流程](docs/development/delivery.md) · [Native 首次升级](docs/guides/first-update.md) · [产品裁剪](docs/reference/profiles.md) · [验证边界](docs/reference/qualification.md)

| 仓库 | 可直接使用的交付 |
| --- | --- |
| [universal-boot](https://github.com/X-Gen-Lab/universal-boot) | 设备库 `UniversalBoot::core`、APP SDK、Native 设备、板级配置与工厂镜像工具 |
| [universal-boot-tools](https://github.com/X-Gen-Lab/universal-boot-tools) | `uff-image` 签署和验证单镜像，`uff-release` 构建和验证多组件发布包 |
| [universal-boot-host](https://github.com/X-Gen-Lab/universal-boot-host) | `uff-update` 操作单设备，`uff-fleet` 按依赖和现场互锁编排多板升级 |

## 构建与验证

在具备 C11/C++17 编译器、CMake 3.22+、Ninja、Python 3.11+ 和 OpenSSL 3 的 POSIX 环境运行。依赖固定在 Git 子模块中；首次检出后，CMake 不再下载源码。

```sh
git clone --recurse-submodules https://github.com/X-Gen-Lab/universal-boot.git
cd universal-boot
python3 -m venv .venv
. .venv/bin/activate
python -m pip install './tools/image[crypto]' './tools/update[ble]'
cmake --preset native-debug
cmake --build --preset native-debug
ctest --preset native-debug --output-on-failure
```

生产库可单独构建。只需 C11、CMake/Ninja 和锁定的 `ext/bearssl`。外部项目通过 `find_package(UniversalBoot CONFIG REQUIRED)` 发现 `UniversalBoot::core`。

```sh
cmake --preset sdk
cmake --build --preset sdk
cmake --install build/sdk --prefix "$PWD/build/install"
```

## 设备合同和策略

- 已签 UFI1 封套包含组件身份、硬件修订、固件 SemVer、最低 Boot SemVer、执行位置、安全计数器和 SHA-256。设备使用可信公钥验证 ECDSA P-256；启动时重新验证已安装内容。[镜像规范](src/image/README.md)
- Direct、Staging Copy、Scratch Swap、A/B XIP 共用事务与状态查询。试启动次数先持久化，Swap 与 XIP 可回滚；确认期间单调安全计数器的推进可在复位后继续。[安装与恢复](src/update/README.md)
- 传输对逻辑镜像服务发起请求，写入另需维护授权。主机区分已接收与已持久化的偏移。APP 通过本地 SDK 确认自身运行身份。[协议接口](include/uff/protocol.h) · [APP SDK](include/uff/app.h)
- 产品可用保护域独立的 Stage 0 验证、试运行和更新 Stage 1；整机协调由在线主机完成。[Stage 0 合同](docs/reference/stage0.md) · [多组件发布与编排](docs/reference/release.md)

## 参考硬件与版本

仓库含 ST NUCLEO-F103RB 和 STM32F407G-DISC1 的静态配置、GNU Arm 构建、UART 救援和工厂镜像生成。板级代码由器件事实、产品分区及签名公钥装配。集成验证分别记录 Native 模型、ARM 链接、QEMU Cortex-M 跳转和物理实板。当前物理 HIL 为 `not_executed`。[参考板与 Flash 配置](boards/README.md) · [固件及工厂制品实操](examples/firmware/README.md) · [硬件验收](docs/guides/hardware-qualification.md)

仓库版本取自 [VERSION](VERSION)，遵循 SemVer 2.0.0。当前版本为 `1.0.0-rc.2`。RC1 到 RC2 的兼容验证、恢复场景及测量方法见[候选版本验收](docs/development/candidate-qualification.md)。原创代码使用 [MIT](LICENSE)，第三方许可证随各自锁定的来源提供。
