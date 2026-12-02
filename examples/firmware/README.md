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
