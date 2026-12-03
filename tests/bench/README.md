# 设备状态日志的存储成本

用同一个原生 NOR 驱动和同一对已签名镜像运行两代核心。两份源码需包含固定的 BearSSL 依赖。脚本各自调用仓内的板级生成器并比较几何与策略，然后使用各自的真实静态装配、设备验签、事务和启动入口。

```sh
python3 tests/bench/state_cost.py \
  --baseline-source /path/to/universal-boot-v1.0.0-rc.1 \
  --candidate-source . --check-rc2 --output build/state-cost.json
```

每组在已确认的旧镜像上冷启动。新镜像占主槽的四分之三，主机每次发送至多 512 字节。下载越过首个扇区检查点 73 字节后清空引擎 RAM。接着从持久化偏移续传、激活、试运行并确认。模型检查测试负载的向量和签名。计数从旧镜像确认后开始，排除工厂配置。物理 Flash 时延、供电中断、电气寿命和产品自检由实板工装测量。

- `phases` 分别列出每阶段对两个状态区和其他分区的 read、program、erase 调用数及字节数。sync 是整设备屏障，归在它之前的最后一次写入或擦除所在区域。
- `sector_erases_by_byte_offset` 记录每个有过擦除的物理扇区，键为相对芯片 Flash 起点的十进制字节偏移。
- `rc2_comparison_gates` 比较相同工作负载下的日志读取调用数、验证字节数、写入、屏障和逐扇区擦除分布。
- `state_arm` 给出 GNU Arm 编译器在两个目标上对 `state.c` 产生的对象段大小和逐函数静态栈帧。安装 `arm-none-eabi-gcc` 后自动启用，也可用 `--arm-cc` 指定。中断、回调和调用链的合计栈峰值需要另外测量。
