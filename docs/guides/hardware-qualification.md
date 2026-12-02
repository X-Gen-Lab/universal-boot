# 参考板物理掉电验收

本仓库的实板状态为 `not_executed`。每次运行记录一个 UID、一套 PCB 修订与供电接线、一份工厂制品、一个签名候选和一个故障点。结论只覆盖该组合。查看某份装配可以使用的用例时，命令只读取本地文件。

```sh
python3 tools/hil/qualify.py plan --board boards/nucleo-f103rb/board.toml
python3 tools/hil/qualify.py plan --board boards/stm32f407g-disc1/board.toml
python3 tools/hil/qualify.py plan --board boards/stm32f407g-disc1/two-stage.toml
```

## 接线和样机身份

| 样机 | 装配和维护输入 | 检查项目 |
| --- | --- | --- |
| NUCLEO-F103RB，STM32F103RBT6 | Direct。MB1136 B1 接 PC13，按下为低，核对 SB17 | MCU VDD、供电恢复、USART2 PA2/TX 与 PA3/RX、1 KiB 擦除页 |
| STM32F407G-DISC1，STM32F407VGT6 | 标准装配用 Swap。MB997 B1 接 PA0，按下为高，核对 SB20 | MCU VDD、供电恢复、USART2 PA2/TX 与 PA3/RX、主槽和候选槽的实际扇区 |
| 同一 F407 板的双级装配 | `two-stage.toml` 配置独立的 Stage 0 与 Stage 1 授权，APP 使用 Direct | 独立 Stage 1 公钥 ID、两 bank 的地址、root 控制区和软件安全计数区 |

记录样板丝印修订、96 位 STM32 UID、调试探头序号、供电通道、示波器序号和 UART 接口。在复位时采样维护输入。参考 Boot 以 115200、8N1 提供二进制 UFF 查询；APP 完成自检后可再次以维护输入进入 Boot 读取最终状态。对照实际 PCB 接线确认 ST-LINK、USB、串口和 GPIO 的旁路供电路径，示波器量 MCU 的 VDD 测点。额定工作电压、掉电阈值、最低保持时间和采样间隔由本站依据器件和产品测试条件给出。[F103/F407 系统端口](../../ports/vendor/stm32/stm32_system.c)

## 准备工厂制品和候选

先按量产工具生成并验证当前装配的 `factory.bin`／`factory.json`。由样机所有者授权在专用样机上烧录并完成初次 APP 确认。HIL 入口复用量产工具复核工厂制品和已批准的 Boot SHA-256，然后针对实际装配验证候选的签名、版本下限、硬件范围、链接地址和向量。UID、Boot 只读区域摘要及已确认工厂 APP 的 manifest 摘要必须与站点首次回读匹配。动作为单次故障注入，工厂烧录在独立入口完成。[工厂工具](../../tools/config/factory.py)

实际站点保管一份本地 JSON。以下字段展示结构。填写真实标识、授权编号和经批准的测量阈值后使用；示例电压或时间只演示单位。向远端站的凭据可经 `UFF_HIL_TOKEN` 交给 HTTPS 适配器，结果记录只保存授权编号。

```json
{
  "schema": 1,
  "kind": "physical",
  "station_id": "rack-and-channel",
  "board": "nucleo-f103rb",
  "device": "stm32f103rbt6",
  "dut_uid": "replace-with-24-lowercase-hex-digits",
  "pcb_revision": "actual PCB marking",
  "authorization": "actual job or operator approval",
  "instruments": {
    "debug_probe": "probe serial",
    "supply": "supply serial / channel",
    "scope": "scope serial / channel",
    "uart": "serial adapter / port"
  },
  "vdd_testpoint": "actual MCU VDD test point",
  "trigger_source": "actual logic probe or instrumented GPIO and trace identity",
  "on_min_mv": 3000,
  "off_max_mv": 100,
  "off_min_us": 10000,
  "max_sample_gap_us": 100,
  "timeout_s": 90,
  "adapter": ["python3", "tools/hil/station_http.py", "--url", "https://lab.invalid/uff/hil", "--timeout", "75"]
}
```

从仓库根目录运行。输入 `APP_KEY` 是 65 字节未压缩 P-256 SEC1 公钥。双级装配还需 `--root-public-key` 与 `--root-key-id`。输出目录必须为新目录，以保留上一次的失败记录。

```sh
python3 tools/hil/qualify.py run --station "$STATION_JSON" \
  --board boards/nucleo-f103rb/board.toml --factory "$FACTORY_DIR" \
  --image "$SIGNED_CANDIDATE" --public-key "$APP_KEY" --key-id 7 \
  --boot-sha256 "$APPROVED_BOOT_SHA256" --authorization "$STATION_AUTHORIZATION" \
  --case download-checkpoint --expect confirmed --transaction 9 --out "$NEW_RUN_DIR"
```

## 故障点与恢复观察

| 用例 | 现场触发点 | 可复核结果 |
| --- | --- | --- |
| `download-start` | 已提交有效 BEGIN，第一擦除块尚未达到检查点 | 重启后主机从设备公布的 durable offset 重发 |
| `download-checkpoint` | 已提交一个完整目标槽擦除块，候选尚未接收完 | 重启时 received 等于 committed，进度保留在合法物理块边界 |
| `state-marker` | 在一个已经持久化的事务内，将探头／测试构建触发设在 UFS1 独立标记编程窗口 | 保存 marker 触发的原始记录，重启可读出完整状态并按预期继续 |
| `swap-copy` | 标准 F407 的 INSTALLING。分别在 scratch 写入、主槽替换、次槽替换窗口重复运行 | 每次只能从已提交步骤重复，最终确认新镜像或按预期还原旧镜像 |
| `trial` | 已持久化试运行尝试，候选 APP 自检确认前 | 可用正常签名样件验证确认，用不确认的签名测试样件验证 Swap 回滚或 Direct 救援 |

`download-checkpoint` 要求候选确实跨越物理擦除边界。F407 标准装配的第一候选扇区为 128 KiB，双级装配的单扇区 APP 可选 `download-start`。每个故障点在脉冲前、恢复供电首次服务时、最后一次复位后分别采集 GET_STATUS。首次恢复观察前保持维护输入并禁止主机继续传输。为验证试运行，随后释放维护输入，让 APP 自检，再进入 Boot 查询最终结果。`rolled-back` 要求已确认镜像身份等于工厂旧镜像；`recovery` 要求设备报告 RECOVERY 且没有可启动的已确认槽。

双级根路径另以签名的 Stage 1 测试映像作 bank 切换试验，在控制记录提交、Stage 1 试运行以及软件计数器推进时断电。保留两份控制区快照、计数区读回、各 bank 认证摘要、实际向量地址和试运行次数。通用 UART GET_STATUS 描述 APP 事务；它仅用于上述 APP 用例。根路径的原始 SWD/trace 观察单独归档。[Stage 0 参考装配](../../examples/firmware/stage0_main.c)

## 站点协议和原始记录

本地适配器从 stdin 收一份 UTF-8 JSON 并向 stdout 返回一份 JSON；stderr 保留设备故障信息。也可以使用附带的 HTTPS 适配器向指定服务器 POST 同样的 JSON。它校验证书，凭据只发送到所选端点。每个动作有独立超时。执行者应把断电和定时恢复交给站内仪器的单次有界脉冲，主机失联时仍能恢复供电。HIL 运行器每次发起一次捕获，超时后保留失败记录。[运行器](../../tools/hil/qualify.py) · [HTTPS 适配器](../../tools/hil/station_http.py)

| 请求 action | 站点责任 | stdout 回复 |
| --- | --- | --- |
| `identify` | 只读。通过探头读取 UID 和指定 Boot 范围，并从当前设备查询已确认 APP。用本站库存核对 PCB、仪器与通道；检查本站授权 | `identity`、`nonce`、`boot_sha256`、`confirmed_manifest` |
| `capture` | 再次确认 UID 与授权，核对候选原始字节 SHA-256；依据工作单布置触发器，传输签名候选并执行一次脉冲。采集重启、续传／回滚、终态 | `identity`、`nonce`、`case`、`waveform`、`trigger_trace`、`uart` |

两次请求都有 `schema=1`、本次随机 `nonce`、预期 `identity`、`authorization` 和 `run`；第二次另外带 base64 编码的完整 `candidate`。站必须从自身设备取得实际身份。探头回读和实物记录共同核验连线。站点已有驱动可通过 `adapter` 的 argv 直接接入，参数按数组传递。远端站应以 nonce 防止同一任务触发第二个物理脉冲。

`waveform` 是原始 ASCII CSV 的 base64，列为 `t_us,vdd_mv,trigger`，第三列为逻辑分析触发沿。`trigger_trace` 存储同一时基下实际探头的原始触发记录。给出原始 GPIO/SWD 触发设置或映像内探针位置，保证脉冲与目标写入的关系可以复核。按测试按钮约略断电的记录适用于整机中断实验。单个编程单位的验收需要对应的地址触发证据。`uart` 含 `before`、`restart`、`final` 三项；每项的 `request` 和 `response` 是完整二进制 UFF 帧的 base64，保留序号和 CRC。

一次运行产生原始适配器响应、示波器 CSV、触发记录、六个 UART 帧及 `result.json`。摘要记录样机与制品身份、原始文件 SHA-256、连续掉电保持时间、VDD 范围和设备状态。条件全部满足的物理实测记作 `measured/criteria_met`。若中途失败，保留已收集的数据和错误；仅对这一块板的实际用例引用结果。运行 `python3 tests/integration/hil_test.py` 只会得到模型合同结果，物理状态始终为 `not_executed`。
