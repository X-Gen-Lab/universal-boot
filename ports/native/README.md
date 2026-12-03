# 文件设备与本地 APP

`uff_native` 运行与 MCU 装配相同的 C11 升级核心、签名验证、安装策略与 SDK。
它在主机文件中模拟 NOR 介质。36 个 4 KiB 扇区依次分配给受保护区（1）、状态页
（1+1）、两个镜像槽（16+16）与 scratch（1）。编程粒度为 8 字节。文件型模型
以逻辑可执行地址标识槽，应用运行由明确选择的本地自检行为模拟。

```sh
uff_native --flash device.flash --public-key release.sec1 \
  --maintenance --strategy xip --self-test manual
```

默认连接为二进制 stdin/stdout。`--maintenance` 开启该本地模型的更新权限。
首次创建在同目录私有文件中初始化并同步全片，再通过硬链接原子发布。
端口对打开的介质持排他锁。已存在文件的大小异常会被拒绝，保留原始数据。
进程重新打开相同文件可恢复状态。`--self-test pass` 模拟本地 APP 自检通过，
`manual` 保留未确认试运行，`rollback` 模拟本地 APP 申请回滚。应用确认没有远程命令。

在已有 Linux SocketCAN 接口 `can0` 上使用相同设备与主机。收发方向的 ID 要对调。

```sh
uff_native --flash device.flash --public-key release.sec1 --maintenance \
  --can can0 --rx-id 0x601 --tx-id 0x581 --mtu 8
uff-update --can can0 --tx-id 0x601 --rx-id 0x581 --mtu 8 status
```

`--app-ota image.ufi` 演示有已确认 APP 的设备在应用侧暂存文件。应用先预检
manifest，再写非活动槽并 sync，随后调用 `uff_app_set_pending()`。Boot 独立读取
并认证完整镜像后进入 READY。后续仍通过 ACTIVATE、试运行和本地确认完成。
`--app-ota` 启动参数只用于本地应用模型，Direct 配置缺少独立暂存槽。

该模型支持主机跨进程的事务和回滚测试。硬件电源切断、物理 Flash 行为、总线
仲裁及真实 APP 执行需要相应板卡和工装记录。

Native 在 Darwin 同时启用 POSIX 2008 与 Darwin 扩展，以公开 BSD 的非阻塞排他锁接口。BearSSL 仍按 gitlink 固定为 `8ef7680081c61b486622f2d983c0d3d21e83caad`。公开 Git 镜像提供相同提交，可用 `git submodule update --init ext/bearssl` 获取并用 `git submodule status` 核对。
