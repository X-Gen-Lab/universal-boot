# 参考板、边界与硬件验收

三种装配使用两块 ST 公开参考板。板级 TOML 给出产品标识、安装策略与分区，器件 TOML
给出 Flash、主 SRAM 及擦除几何，生成器从两份输入导出链接地址、C 表和主机参数。
配置中的 `hardware_revision = 1` 是本参考产品的软件兼容编号。实际 PCB 修订须由工装记录。

| 装配 | 器件与分区 | 维护路径 |
| --- | --- | --- |
| [NUCLEO-F103RB / MB1136](nucleo-f103rb/board.toml) | STM32F103RBT6，128 KiB Flash、20 KiB SRAM，1 KiB 页、半字编程。Direct，Boot 64 KiB、双状态页、Primary 62 KiB。 | HSI8 / USART2，PA2 TX、PA3 RX；按 UM1724 核对 ST-LINK VCP 焊桥。B1 对应 PC13，低电平有效。 |
| [STM32F407G-DISC1 / MB997](stm32f407g-disc1/board.toml) | STM32F407VGT6，1 MiB Flash、128 KiB 主 SRAM。4×16 KiB、1×64 KiB、7×128 KiB。两段 256 KiB 应用槽加一段 128 KiB Scratch，Swap 以 Primary 的地址构建 APP。 | HSI16 / USART2，PA2 TX、PA3 RX，可接共地的 3.3 V TTL 适配器。B1 对应 PA0，高电平有效。 |
| [MB997 双级](stm32f407g-disc1/two-stage.toml) | 同一器件，独立 Stage 0、两个 Stage 1 bank、一个 Stage 1 暂存区、两对状态页、Stage 1 安全计数区和 Direct APP。两个 bank 分别链接，Stage 1 与 APP 分别使用独立信任公钥。 | 日常 APP 使用 Stage 1 UART。Stage 1 维护使用工装写入独立暂存区，按住 B1 后复位，由 Stage 0 自行验证和安装。 |

物理串口为 115200 8N1、轮询模式。运行时检查 Cortex 型号、Flash 容量、HSI 与
AHB/APB 复位分频。F103 的早期独立启动依照 ES096 §2.2.2，只使用应用侧可读的
标识信息。准确订货号、封装、板型和修订由装配及制造记录绑定。F407 的 64 KiB CCM
保留在参考镜像可用内存之外。两板仅配备经典 CAN 控制器；此处实际接线和驱动范围为 USART2。

寄存器时序对应 ST 的编程手册。Flash 阻塞脉冲及轮询在 SRAM 中运行，保存并恢复
PRIMASK；看门狗维持单次操作停止响应时的复位路径。F103 只编程擦空的半字。F407
使用适合常规供电范围的 x8 并行度，复位模式下 ART 指令/数据缓存及预取保持关闭。
成功编程后检查读回，擦除后读取整个扇区。F407 轮询模式按 RM0090 的 EOPIE 语义检查
BSY、实际错误位与数据。两类端口均独立核对写入所属区域。

CPU 交接以特权 Thread 模式、HSI、无 DMA 和无产品执行器为前提。签名验证之后检查
初始 MSP、VTOR 对齐、Reset/NMI/HardFault 的 Thumb 地址与首条指令长度。安装前从暂存区
验证入口，跳转前从最终地址再次读取。交接清除 SysTick 和 NVIC 使能、待处理状态，
切换 VTOR、MSP 与中断掩码。产品需要保持安全的外设，在其板级入口中归还 DMA、时钟、
输出状态和总线所有权。APP 自检期间保持看门狗监督，产品依据自身运行条件确认试启动。

双级参考在通用 MCU 上提供软件防降级。Stage 0 专用计数扇区按顺序消耗字节，部分编程
的前沿字节按已消耗处理，擦除入口对该区域关闭。Stage 1 与 APP 的 Flash 实例仅能
修改产品状态页及对应应用空间。Stage 0 校验当前 bank 与调用点并保留独立 SRAM 脉冲
函数区。芯片上的特权应用和外部调试器拥有不同于本 API 的硬件访问能力。
硬件根、WRP/RDP 策略、调试锁和独立安全元件需随产品资格验证与投产配置交付。

## 证据与 HIL

`tests/integration/arm_qualification.py` 交叉链接 8 个实际板级 ELF，核查 Flash
脉冲代码的 SRAM 地址、未解析符号，并签名、合成和回验三份工厂映像。
QEMU MPS2 AN385 / AN386 分别执行 Cortex-M3 / M4 的 SHA-256、P-256 验签、损坏拒绝与
真实跳转，CPU 探针读取交接后 MSP、特权、异常、IRQ 与 VTOR；另执行参考板写入权限表。
MPS2 中使用软件映射存储。物理板卡、真实 Flash 掉电及下表项目为 `not_executed`。

| 实板工装项 | 输入与观察 | 放行条件 |
| --- | --- | --- |
| 身份与电源 | 记录订货号、PCB 丝印与修订、焊桥、探针、VDD、复位源、配置提交、密钥 ID、映像散列。先脱离调试器冷启动。 | HSI/UART 和板型匹配；所有目标地址均由同一配置导出。 |
| 正常升级 | UART 分别传错签名／错产品／合法包，记录旧槽散列、ACK、试启动和 APP 自检结果。 | 拒绝准入前无擦写。只有已启动 APP 可以确认自身。 |
| 中断与掉电 | 可编程电源与示波器对齐物理擦除、程序脉冲、状态提交、Swap 分步及确认时刻，反复切电/冷复位。 | 已提交进度可解释，能继续安装、重试或选择授权旧固件；保护区散列一致。 |
| 异常与救援 | 让试启 APP 停止喂狗、破坏应用镜像、测试按住及松开 B1 的写权限。双级板额外切断 Stage 1 安装/计数提升。 | 预算耗尽后进入声明的回滚/救援，现场能用授权密钥修复。 |
| 实时与制造 | 测量最差擦除与开机时间、看门狗真实窗口、最低 VDD、磨损、栈高水位；审查设备唯一身份与制造保护。 | 测量满足产品批准的电气、时限与寿命预算，量产签名设施和硬件权限已复核。 |

## 原始依据

- F103 几何、时钟、Flash 编程、勘误及 Nucleo 板卡资料。[DS5319](https://www.st.com/resource/en/datasheet/stm32f103rb.pdf) · [RM0008](https://www.st.com/resource/en/reference_manual/cd00171190-stm32f101xx-stm32f102xx-stm32f103xx-stm32f105xx-and-stm32f107xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) · [PM0075](https://www.st.com/resource/en/programming_manual/cd00283419-stm32f10xxx-flash-memory-microcontrollers-stmicroelectronics.pdf) · [ES096](https://www.st.com/resource/en/errata_sheet/cd00190234-stm32f101x8b-stm32f102x8b-and-stm32f103x8b-mediumdensity-device-limitations-stmicroelectronics.pdf) · [UM1724](https://www.st.com/resource/en/user_manual/dm00105823-stm32-nucleo64-boards-mb1136-stmicroelectronics.pdf)
- F407 容量、扇区、Flash 编程、勘误及 Discovery 板卡资料。[DS8626](https://www.st.com/resource/en/datasheet/stm32f407vg.pdf) · [RM0090](https://www.st.com/resource/en/reference_manual/dm00031020-stm32f405415-stm32f407417-stm32f427437-and-stm32f429439-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) · [ES0182](https://www.st.com/resource/en/errata_sheet/dm00037591-stm32f405407xx-and-stm32f415417xx-device-errata-stmicroelectronics.pdf) · [UM1472](https://www.st.com/resource/en/user_manual/dm00039084-discovery-kit-with-stm32f407vg-mcu-stmicroelectronics.pdf)
