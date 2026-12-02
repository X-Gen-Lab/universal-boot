# 整机发布包和多设备升级

`uff-release` 位于 **universal-boot-tools**，负责离线签名与验包。
`uff-fleet` 位于 **universal-boot-host**，负责在线部署。
每个 MCU 各自验证 UFI1、管理自己的事务和试运行。Linux 主控管理组件依赖、
整机安全锁和部署进度。不同设备可以分别处于已确认和待安装状态。

## UFR1 容器

数字均为小端。三个固定区之后是按 manifest 原顺序拼接的编码成员。

| 字节 | 内容 |
| --- | --- |
| 0–3 | ASCII `UFR1` |
| 4–7 | 发行公钥 ID，uint32 |
| 8–11 | JSON 字节数，uint32，范围 1 到 65,536 |
| 12 起 | 排序键、ASCII 转义、紧凑分隔符的规范 JSON |
| JSON 后 64 字节 | P-256 ECDSA，SHA-256，定长大端 `r || s` |
| 其后 | 每个组件的 `wire_size` 字节，禁止尾随字节 |

签名输入依次为 ASCII `Universal Boot release v1`、一个零字节、完整的
12 字节前缀和 JSON。事务身份取上述签名输入的 SHA-256。发行公钥由站点策略按
ID 获取。JSON 重复键、未知字段、格式错误、歧义依赖和越界长度均返回错误。
每个包最多 64 个组件，单个还原镜像上限 32 MiB，还原镜像总上限 128 MiB。

Manifest 包含 `fleet`、严格 SemVer 2.0.0 `version`、单调递增且大于零的
64 位 `sequence` 和 `components`。每一项绑定逻辑名、vendor/product/component
ID、密钥 ID、固件版本、安全计数器、UFI1 manifest 摘要、依赖、还原长度和
SHA-256、编码属性、线上长度和 SHA-256。在线工具依次验证发行签名、编码成员
摘要、解码后的完整镜像，并以该设备自己的信任库重新验证 UFI1 签名。设备引导前
再次独立验签。与整机配对的设备和锁由站点本地配置选择。

`requires` 的键是同一发布包内的组件名，值支持 `==`、`>=`、`>`、
`<=`、`<`，逗号连接多个必须同时满足的约束。比较按 SemVer 优先级，
构建元数据保留在显示版本中。依赖图必须无环。该格式要求每个设备角色使用
唯一三元组。部署多个相同角色的物理实例需要站点划分独立设备组和事务日志。

## 打包和预检

示例发布规格保存在 `release.json`。镜像路径相对于规格文件。一个文件已经是
签名 UFI1，内含与设备匹配的产品身份、最低引导程序版本和安全计数器。

```json
{
  "fleet": "robot-lab",
  "version": "2.3.0",
  "sequence": 8,
  "components": [
    {"name": "power", "image": "power.ufi", "requires": {}},
    {"name": "chassis", "image": "chassis.ufi",
     "requires": {"power": ">=1.4.0,<2.0.0"}, "encoding": {"compression": "zlib"}}
  ]
}
```

站点文件 `site.json` 独立提供发行和设备信任库。下面两个设备分别使用串口和
已配置的 SocketCAN 通道。安全互锁脚本是该站点拥有的可执行程序。示例路径、
设备身份和 CAN 标识符由现场集成方替换。

```json
{
  "fleet": "robot-lab",
  "release_keys": {"17": {"public": "release.sec1", "revoked": false}},
  "targets": {
    "power": {
      "vendor_id": 1, "product_id": 1, "component_id": 11,
      "keys": {"1": {"public": "power.sec1", "revoked": false}},
      "connection": {"tty": "/dev/ttyACM0"}
    },
    "chassis": {
      "vendor_id": 1, "product_id": 1, "component_id": 12,
      "keys": {"3": {"public": "chassis.sec1", "revoked": false}},
      "connection": {"can": ["can0", 769, 897, 8]}
    }
  },
  "interlock": ["/opt/robot/safe-upgrade"]
}
```

```sh
uff-release build --spec release.json --deployment site.json \
    --key-id 17 --private release.pem --output robot.ufr
uff-release verify robot.ufr --deployment site.json
uff-fleet robot.ufr --deployment site.json --state ./robot-rollout.json
```

包级压缩支持 zlib。差分模式 `xor-v1` 将已签镜像与已批准基线逐字节
XOR，基线结尾按零扩展，配合压缩减少相似镜像的传输量。AES-256-GCM 为可选的
包成员保密层，需要 Python 包 `cryptography`。编码按差分、压缩、加密的顺序执行。
例如在发布规格的组件中设置以下字段。

```json
{"encoding": {"delta": "xor-v1", "base_id": "power-prev",
              "compression": "zlib", "encryption": "aes-256-gcm", "key_id": "field"}}
```

站点传输还可使用 <code>{"tcp": ["主机", 端口]}</code> 或 GATT 的
<code>{"ble": {"address": "设备地址", "pair": true}}</code>，
以及受信本地子进程的 <code>{"command": ["可执行文件", "参数"]}</code>。
串口连接可选填整数 <code>baud</code>，每种连接可选填以秒为单位的 <code>timeout</code>。

站点文件可增加 `"codecs": {"bases": {"power-prev": "approved/power.ufi"},
"keys": {"field": "secrets/field.key"}}`。密钥为本地 32 字节随机值。解码器
校验基线 SHA-256、AEAD 标签、还原长度和 SHA-256。在线主机把恢复后的完整
UFI1 交给 MCU。这种部署需要另外保护主机到设备的数据链路以满足现场保密要求。

## 协调、恢复和安全互锁

1. 先离线认证整个发行和设备镜像。主控对本地日志加排他锁，调用现场程序
   `hold FLEET DIGEST`，成功后才准入所有设备。站点程序必须读回并确认安全状态。
2. 准入时核对设备身份、硬件修订、最低引导程序版本、设备安全计数器、镜像长度
   和能力。整机事务要求所有待升级设备可以在准备期间保留活动镜像。
3. 向每块板准备镜像，检查持久事务 ID、manifest 摘要和 READY。所有参与者都
   完成准备后才开始激活。按依赖顺序逐块激活，依赖组件须先确认。
4. 主控只观察 APP 自检结果。没有已执行试次时才可请求启动，丢失重启应答后依据
   设备持久阶段和次数恢复。出现连接中断、未知事务、回滚、计数器拒绝或安全锁
   失败时，主控保留现场锁。等待期 `uff-fleet` 返回 3，设备进展后用同一条命令恢复。
5. 主控重新读取整组设备的已确认 manifest 摘要、负载摘要、版本和安全计数器。
   全部与发行一致后调用 `release FLEET DIGEST` 并保存完成回执。
   对同一完成回执的重复查询不会更动设备和互锁。

现场锁要在主机崩溃、断电、设备进程重启时持续有效。相同参数的 hold/release
需要幂等。对于受控续救，锁实现必须支持在原有 hold 保持期间接纳后继 digest。
日志使用同目录临时文件、fsync、原子替换和目录 fsync，面向支持这些语义与
flock 的本地 POSIX 文件系统。每套物理设备使用单独、受保护且可恢复的日志。
普通文件的序列检查依赖日志完整性，抵抗离线存储回放需要站点单调存储或远端审计。

超过已接纳序列的另一份签名包可以在 `--replace-held` 下接替失败事务。新包
须覆盖原来所有参与者，所有设备都须在本地运维修复后处于 IDLE 或 RECOVERY，
重新准入通过并保持安全状态。部分节点已提升计数器时，修复通常需要签名的兼容
前向版本。多板分阶段确认不能提供分布式原子提交。

双 Native 设备集成测试使用分别持久化的 NOR 文件，验证等待本地自检、
跨进程恢复、依赖排序、最终解锁及旧序列拒绝。实际供电控制、安全链路、
物理急停和安全认证属于部署现场的验收范围。
