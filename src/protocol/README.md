# UFF1 升级协议

`protocol.h` 是设备端入口。每个连接由一个串行 owner 驱动。owner 持有解析器和
`uff_service_t`，把识别出的 `uff_frame_t` 交给 `uff_service_dispatch()`，再将响应
完整发出。一个设备事务可以跨越多个连接。授权回调由产品提供，返回依据可以是
已认证的端点身份和物理维护条件。回调为空时仅开放查询。签名校验由事务引擎执行。

## 帧与重放

所有整数采用 little-endian。长度单位为字节。每帧为 12 字节头、0–2048 字节
正文和 4 字节 IEEE CRC-32，初值和最终异或均为 `0xffffffff`。CRC 覆盖头和正文。
头依次为 `"UFF1"`、`u8 command`、`u8 reserved=0`、`u16 body_length`、
`u32 request_id`。响应沿用 request ID，命令置 `0x80` 位，正文先给出 `i32`
设备状态。零表示成功，负数见 [`types.h`](../../include/uff/types.h)。

链路使用停等传输。重试保留原 ID 与逐字节相同的正文。设备缓存最近一次应答，
遇到重复 ID、不同内容时返回 `CONFLICT`。跨连接幂等性由持久的 64 位事务 ID、
签名 manifest 摘要、偏移和已写内容决定。每次新事务选择大于上次 ID 的非零值。

| ID | 命令 | 请求正文 | 成功响应的数据部分 |
|---|---|---|---|
| 1 | DEVICE_INFO | 空 | vendor、product、component、hardware 各 u32，后跟 boot SemVer ASCII |
| 2 | CAPABILITIES | 空 | strategy u8，flags u8，max_chunk u16，max_attempts u32，max_image u64 |
| 3 | SLOT_INFO | role u8 | role u8，writable u8，program_unit u32，size u64 |
| 4 | STATUS | 空 | 下述事务状态 |
| 5 | BEGIN | transaction u64，完整签名 envelope | 空 |
| 6 | WRITE | transaction u64，offset u64，1 至 max_chunk 个镜像字节 | received u64，committed u64 |
| 7 | END | transaction u64 | 空，重新认证整镜像后提交 READY |
| 8 | ACTIVATE | transaction u64 | 空，引擎已接受安装 |
| 9 | ABORT | transaction u64 | 空，只有可取消阶段可用 |
| 10 | REBOOT | transaction u64 | 空，允许启动此事务的候选镜像 |
| 11 | RESULT | 空 | result u8，transaction u64 |
| 12 | IMAGE_INFO | 空 | security_counter u32，manifest digest 32 bytes，payload digest 32 bytes，确认版 SemVer ASCII |
| 13 | DEVICE_UID | 空 | 板级配置的 1–32 个不透明身份字节。缺少身份时返回 UNSUPPORTED。 |

此只读查询不改变 CAPABILITIES 的布局。平台在每次服务初始化后装配唯一身份。身份值只用于比对，认证与可信链路由实际工位提供。Native 的 --fixture-uid 仅供软件工装使用。

CAPABILITIES 的 bit 0 表示下载期间保留活动镜像，bit 1 表示试运行可回滚，bit 2
表示支持续传。策略依次为 Direct、Copy、Swap、XIP（0 至 3）。槽序号见
[`storage.h`](../../include/uff/storage.h)。STATUS 依次包含 phase、last_result、
confirmed_slot、download_slot（各 u8，confirmed_slot 的 `0xff` 表示无确认槽），
attempts、security_floor（各 u32），transaction、total、received、committed、
install_offset（各 u64），最后为候选和已确认的 manifest SHA-256（各 32 字节）。
生命周期枚举见 [`update.h`](../../include/uff/update.h)。

WRITE 从镜像偏移零开始传输，包括 envelope。设备仅在相同内容的完整重传时
接受重复数据。ACK 的 `received` 可包含 RAM 中的尾部，`committed` 以已同步的
擦除块或完整镜像为界。重启后重新查询并自设备报告的位置续传。ACTIVATE 和 REBOOT
的 ACK 分别表示接受安装和接受启动请求。只有 APP 在本地确认且 RESULT 为
`CONFIRMED` 才能报告升级成功。

REBOOT 绑定当前事务。仅当正在安装或试运行尝试数为零时，平台才在发完响应后
实际复位。丢失 ACK 时的同 ID 重传再次检查维护授权。持久化的试运行次数阻止
旧帧跨复位重复消耗试次。已经启动候选或事务结束后，同事务重放返回成功而不执行
复位。独立看门狗、外部电源复位和本地服务的系统复位由平台控制。

## 传输绑定

| 传输 | 绑定及恢复方式 | 验证环境 |
|---|---|---|
| UART、USB CDC、stdio、TCP | 逐字节传递完整 UFF1；空闲超时或断开时调用 `uff_stream_reset()`，清掉半帧。TCP 的身份校验由部署边界提供 | Native stdio、UART PTY、TCP localhost；USB CDC 复用 tty |
| Classical CAN、CAN FD | 每方向独占一个 ID；接收方逐片重组后再校验完整帧 CRC。主机使用 Linux SocketCAN，Native 可绑定 CAN 接口 | Linux CAN 帧 ABI 经 datagram 软件回环，C/Python 两端互通 |
| BLE GATT | 一条写特征和一条响应特征。先订阅，再执行有应答写。基于协商 MTU 分片，连接断开清除未完成的帧和 replay cache | 设备 GATT 绑定和 Python 模拟外围设备分别执行；无线实测待执行 |

CAN 每帧的前四个字节为 tag u8、flags u8、offset u16。flags 的低 6 位为实际数据
长度，bit 6 为零，bit 7 表示末片。offset 是 UFF1 帧内的字节偏移。新帧从零开始，
后续分片必须 tag 相同且完全连续。收完后比较 UFF1 CRC。Classical CAN MTU 为 8，
CAN FD 参考配置 MTU 为 64；将末片按合法 DLC 长度补零。应用配置两个不同的总线 ID。

GATT service UUID 为 `6d71bf20-8b1f-4803-aa0b-dd15e51cd171`。写入特征为
`6d71bf21-8b1f-4803-aa0b-dd15e51cd171`，用 Write Request。响应特征为
`6d71bf22-8b1f-4803-aa0b-dd15e51cd171`，用 notify 或 indicate。每段最多
`min(512, ATT_MTU-3)` 字节。主机订阅后设备调用 `uff_gatt_open()`，写回调把数据
交给串行 owner 执行 `uff_gatt_write()`。CCCD 撤销或断开时调用 `uff_gatt_close()`。
每个 peer 独占服务上下文。对需要鉴权的设备，外围端验证 GATT 链路安全和本地维护门再交付写入。
