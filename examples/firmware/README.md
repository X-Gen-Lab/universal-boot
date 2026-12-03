# 构建板级固件和工厂包

从仓库根目录执行。需要 Python 3.11+、OpenSSL 3、CMake 3.22+、Ninja、Arm GNU
Toolchain（含 Newlib nano）和已检出的 BearSSL 子模块。完整的软件资格验证还需要
QEMU 的 `mps2-an385` 和 `mps2-an386`。下列签名身份仅用于本地测试。

```sh
git submodule update --init ext/bearssl
mkdir -p build/board-keys
python3 tools/image/uff_image.py keygen --private build/board-keys/app.pem --public build/board-keys/app.sec1
cmake -S examples/firmware -B build/f103 -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DUFF_BOARD="$PWD/boards/nucleo-f103rb/board.toml" \
  -DUFF_PUBLIC_KEY="$PWD/build/board-keys/app.sec1" -DUFF_KEY_ID=7
cmake --build build/f103
python3 tools/image/uff_image.py pack --private build/board-keys/app.pem \
  --input build/f103/app.bin --output build/f103/app.ufi \
  --vendor 0x554646 --product 0xf103 --component 1 --key-id 7 \
  --version 1.0.0 --counter 1 --link-address 0x08010a00 --envelope-size 512
```

生成的 `generated/host.json` 是此构建供签名端使用的标识、分区和链接地址视图。
重新选择板型、策略或 APP 槽时，取用该构建自己的视图。Boot、APP 的 ELF/BIN/map
位于同一构建目录。对于 MB997 双级配置，另传 `UFF_ROOT_PUBLIC_KEY` 和
`UFF_ROOT_KEY_ID`；使用独立的 Stage 1 签名身份，为 `stage1a.bin`、`stage1b.bin`
分别按各自链接地址执行 `pack --kind stage1`。

生产制造从独立批准的 Boot SHA-256 开始。下面的本地示例从本次测试构建取散列；
工厂的批准清单及密钥由产品的发布系统控制。

```sh
boot_sha=$(sha256sum build/f103/boot.bin | cut -d' ' -f1)
python3 tools/config/factory.py build --board boards/nucleo-f103rb/board.toml \
  --public-key build/board-keys/app.sec1 --key-id 7 --boot-sha256 "$boot_sha" \
  --boot build/f103/boot.bin --primary build/f103/app.ufi --out build/f103/factory
python3 tools/config/factory.py verify --board boards/nucleo-f103rb/board.toml \
  --public-key build/board-keys/app.sec1 --key-id 7 --boot-sha256 "$boot_sha" \
  --out build/f103/factory
```

`factory.bin` 和 `factory.json` 描述全新空片的整片布局。工装对照计划中的基址、
容量和散列检查读回，双状态页保持擦除态。第一次将 B1 保持到复位后并松开，再复位；
工厂入口认证预装 Primary、建立试启事务，运行中的 APP 完成自检后确认。现场 APP 升级
可在 B1 授权的维护模式中使用主机 CLI 的 `--tty` 入口；持久化失败使用独立复位恢复。

双级 MB997 可在 Stage 1 受损时通过独立工装维护。以实际部署的版型、密钥和 Boot
版本产生与当班目标相符的 Stage 1 映像。指定将被替换的 bank 的链接地址，遵守设备
安全计数下限与 65536 上限。以 `stage1b.ufi` 为例：

```sh
python3 tools/config/factory.py stage1 --board boards/stm32f407g-disc1/two-stage.toml \
  --public-key build/board-keys/app.sec1 --key-id 7 \
  --root-public-key build/board-keys/root.sec1 --root-key-id 9 \
  --stage1 build/disc/stage1b.ufi --out build/disc/stage1-maintenance
python3 tools/config/factory.py verify-stage1 --board boards/stm32f407g-disc1/two-stage.toml \
  --public-key build/board-keys/app.sec1 --key-id 7 \
  --root-public-key build/board-keys/root.sec1 --root-key-id 9 \
  --out build/disc/stage1-maintenance
```

现场工装按 `stage1.json` 仅擦写并读回指定暂存区。按住 B1 上电后，Stage 0 在运行
任一 Stage 1 前重验暂存图的签名、bank 和计数，安装或续修，保留另一份可验证的 bank。
新 Stage 1 在检查布局及端口后经 root 调用入口确认。APP 下载权限与暂存/签名链独立。
两份根日志或 Stage 0 自身损坏时需要可信 ROM/工厂恢复。此流程不自动修改 WRP、RDP 或 OTP。

在一个全新的目录保留 8 个 ELF、map、签名映像、工厂回验散列和 QEMU 日志：

```sh
python3 tests/integration/config_test.py
python3 tests/integration/arm_qualification.py --out build/arm-qualification
```

完整脚本自行生成两类临时密钥，结束时删除私钥，`qualification.json` 记录本次构建的实际
资源与二进制身份。板卡型号、源文档与物理测量项目见[板级验收](../../boards/README.md)。


## 维护请求和试运行自检

普通启动直接验证并交接已确认 APP。业务 APP 在安全停机后调用 `uff_app_request_update()` 并复位，或在交出控制权前以 `uff_app_cancel_update_request()` 取消请求。启动时已经按住 B1 的操作员可直接进入本次物理维护。已验证的 IDLE 请求只消费一次，按键授权在下次复位时重新采样。

| 现场条件 | 设备行为 |
| --- | --- |
| APP 请求已提交，存在可认证的已确认旧图，启动时 B1 松开 | 先认证旧图并持久清除请求，再打开 5 秒 B1 等待窗口。计时来自 HSI 驱动的 500 个 10 ms SysTick，采样使用与上电相同的按键去抖。窗口内 UART 保持关闭。 |
| 窗口内按下 B1 | 本次启动进入 UART 维护，接纳新事务前仍验证其签名、产品和安全版本。操作员可在进入新事务前松开 B1 并复位回到已确认应用。 |
| 无人接管，或等待期间复位 | 窗口结束后关闭 SysTick，交回正常启动选择并重新认证旧图。等待期间的复位可以直接走正常启动。计时器停止前进时，独立看门狗接管复位。 |
| 暂时无法读取旧图，或消费记录的持久化结果不明 | 未接管的设备经看门狗复位并重开日志。保存了有效旧请求时重新尝试，已完成消费时走常规选择。 |
| 已确认图永久不可认证，或没有已确认槽 | 保持救援，复位时按住 B1 可以接管。经过授权的新事务使用独立验签入口。 |
| 新事务已经接纳，包括 Direct 的首次数据写入以前 | 按持久事务继续。超时和取消维护请求均不能中止事务或重新赋予旧图启动资格。 |

参考 APP 在试运行时执行 `bool uff_product_self_test(void)`。默认实现启动轮询 SysTick，在有界循环内观察至少一个真实计时周期，随后关闭并清理计时器。检查失败时 APP 退出，独立看门狗复位并保留已消耗的试次和原安全下限。成功后，由 `uff_app_confirm_running()` 核对运行身份并完成确认。产品可以在配置参考工程时传入 `-DUFF_APP_SELF_TEST_SOURCE=/path/to/product_health.c`，实现同一函数，在批准的期限内检查配置、关键任务、通信和安全输出。执行器仍由产品运行互锁控制。
