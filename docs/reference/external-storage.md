# 外部 SPI NOR 端口

`uff_spi_nor_open` 对 W25Q64JV-IQ/SQ 读取 JEDEC 标识 `ef 40 17`。端口向分区层公开 8 MiB、4 KiB 扇区、字节编程和不可执行的外部存储；每次 page program 都限制在单个 256 字节页内。使用这个端口作为 Staging 存储时，执行地址仍由最终执行槽决定。

板级提供同步 SPI 事务、毫秒单调时钟和可选的等待回调。每次 SPI 事务在调用者设置的总线超时内结束。状态轮询跨越 32 位计时器回绕时仍有界。上电时器件需处于普通 SPI、可读状态，产品负责供电、CS、保护配置和总线排他。复位后若状态寄存器报告挂起，端口返回状态错误，由板级决策是否恢复原操作。完成擦写时核实器件已消费写使能锁存。修改数据前检查 NOR 的位转换约束，修改后读回；硬件拒绝编程时把失败返回给事务层。

Native 回归覆盖识别错误、忙超时、保护拒写、跨页拆分和整扇区擦除。物理波形和真实掉电待工装验证。[Winbond W25Q64JV 产品资料](https://www.winbond.com/hq/product/code-storage-flash-memory/serial-nor-flash/?__locale=en&partNo=W25Q64JV) · [端口接口](../../include/uff/spi_nor.h)
