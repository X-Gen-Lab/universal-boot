# 从已确认固件到下一个已确认固件

一次升级跨越两种信任边界。签名系统授权某个制品进入设备，设备上的应用在自检通过后确认本次安装可以投入使用。二者之间的下载、安装和试运行都可能断电。UFF 将这些中间状态保存在设备上，使重新上电的设备和更换过的主机都能从持久事实继续工作。

## 三个仓库如何协作

| 责任 | 输入 | 输出与所有权 |
| --- | --- | --- |
| [universal-boot-tools](https://github.com/X-Gen-Lab/universal-boot-tools) | 链接后的负载、产品身份、SemVer、安全计数器和签名授权 | 签名镜像、多组件发布包、供复核的清单。私钥由离线发布者持有。 |
| [universal-boot-host](https://github.com/X-Gen-Lab/universal-boot-host) | 已发布制品、设备能力和维护授权 | 按设备偏移续传，报告状态，安排多板的准备与激活。整机安全锁和可用供电由产品提供。 |
| [universal-boot](https://github.com/X-Gen-Lab/universal-boot) | 不可信输入字节、可信根公钥、板级布局和策略 | 认证、落盘、安装、启动或进入救援。APP SDK 把业务自检结果带回正在运行的事务。 |

设备仓保存两套工具的精确 Git 引用以便联测。三个仓的 SemVer 可以独立递增。设备镜像和传输协议另有各自的格式版本，防降级只依赖已认证的安全计数器。纳入验证的产品标识、硬件修订和执行地址由板级配置提供。

## 五个系统

| 系统 | 核心数据与决定 | 哪些输入由产品提供 |
| --- | --- | --- |
| Firmware Image | Package 容纳组件，Image 包含已签名的描述和负载摘要，Slot 表达可访问的存储区。擦除前验证描述，安装和启动前重读负载。 | 发布者公钥及吊销状态，设备身份，允许的执行地址。 |
| Boot Management | 从已确认、候选、回滚或救援路径中选择。试启动次数先持久化，再允许交接。 | 允许尝试的次数，应用自检，复位、看门狗和板级跳转。 |
| Update Transaction | 记录事务身份、候选摘要、阶段、安装子步骤和已提交偏移。下载进度跨连接保存，主机按设备应答重同步。 | 谁能进入维护模式、何时允许安装、当前策略。 |
| Storage & Installation | 以设备、分区、逻辑槽逐层收窄地址。写入粒度、擦除扇区、传输片长和镜像头部保留量分别校验。 | Flash 几何和保护区、链接位置、备用槽与 scratch。 |
| Security & Recovery | 快照日志保障断电恢复，签名和摘要确认内容，单调安全版本约束回退。可选 Stage 0 使用独立信任和存储域验证 Stage 1。 | 受保护的计数器和根、恢复入口、实板供电与物理安全。 |

```mermaid
flowchart LR
  Publisher[离线签名] --> Image[已签名镜像或发布包]
  Image --> Host[在线升级主机]
  Host -->|逻辑命令和数据| Service[设备更新服务]
  Service --> Engine[事务与安装]
  Engine --> Store[双页状态日志]
  Engine --> Slots[受限镜像槽]
  Store --> Boot[启动决策]
  Slots --> Verify[独立验签与摘要]
  Verify --> Boot
  Boot -->|经板级校验的目标| App[试运行应用]
  App -->|自检确认| Engine
  Boot -->|无可运行目标| Service
```

## 断电如何改变决策

1. 主机先交付已签名描述。设备验证其兼容性、授权、尺寸、目标地址和安全版本，再接纳事务。
2. 收到字节、写入介质、持久化检查点是三个时刻。最后一个时刻决定断电后可恢复的偏移。主机应重新查询状态，重发缺失部分。
3. 收尾时逐字节重新校验镜像。READY 只表示可以申请安装。安装授权后，设备持久化足以恢复的步骤和已完成范围。
4. 新镜像进入试运行。每次交接前记录尝试，并由板级看门狗处理应用卡死。缺少确认时，设备依策略选择旧的合法镜像或救援。
5. APP 完成业务自检才可确认。确认分为可恢复的两步，在提交意图后推进安全计数器。重启时按已提交意图继续，以免旧镜像因提前提升计数器而失去试运行回滚资格。

各策略的合法迁移、Direct 的停机边界和跨版本介质回放见[设备事务与断电恢复合同](../reference/transaction-recovery.md)。

## 安装策略取舍

| 策略 | 写入和恢复单位 | 试运行失败后的能力 | 部署前提 |
| --- | --- | --- | --- |
| Direct | 直接写主槽。中断后凭日志重传、完成映像。 | 进入独立救援。 | 产品接受旧镜像被覆盖，没有第二个完整槽。 |
| Staging Copy | 在暂存区验证完整镜像，再按目标擦除块复制并检查点保存。 | 完整暂存图可重装，旧版本通常已被覆盖。 | 容纳整个新图的暂存区。 |
| Scratch Swap | 每次只推进一个有持久日志的交换子步骤。 | 可逆向交换，恢复合法旧图。 | 双槽的扇区布局满足策略约束，scratch 足以保存交换单元。 |
| A/B Direct XIP | 在非活动槽写入及验签，持久切换选择。 | 重新认证并切回旧槽。 | 两槽都可执行，各图的已签名链接地址或经过验证的位置无关方案必须匹配。 |

目录中的厂商或架构名不足以批准一个产品。接入时要同时核对料号、扇区、链接地址、供电、保护位、硬件安全计数器及上电交接。站在 APP 位置完成签名校验仍需由 Boot 独立重验。带电调试器可改写整片 Flash 的系统，其信任等级依赖另外配置的硬件保护。

## 和 Nexus 的关系

采用 Nexus 的 C11 固件、静态 `const ops + context`、主机 C++17 GoogleTest／GoogleMock、CTest、显式 CMake 目标、可搬迁 SDK，以及主机、链接、仿真、实板分开验收的做法。把产品分区放在 UFF 板级配置中，保持 Nexus 的通用平台职责。CMake 拥有软件目标图；板卡 TOML 和器件事实负责几何与策略，配置生成器校验后生成静态数据。当前配置只有一套来源。

参考的 Nexus 快照为 `8b4f02e2148182da67cd1b037222ce8b9206484e`。[维护规范](https://github.com/X-Gen-Lab/nexus/blob/8b4f02e2148182da67cd1b037222ce8b9206484e/AGENTS.md) · [架构](https://github.com/X-Gen-Lab/nexus/blob/8b4f02e2148182da67cd1b037222ce8b9206484e/docs/explanation/platform-architecture.md) · [验证边界](https://github.com/X-Gen-Lab/nexus/blob/8b4f02e2148182da67cd1b037222ce8b9206484e/docs/reference/platforms/qualification.md)

固件清单的决策字段参考 IETF SUIT 信息模型，故障处理按保护、检测、恢复三个目标分析。实现使用本仓定义的二进制格式，MCUboot 的交换和试启动设计作为对照。现有 MCUboot 工具链的制品需单独适配，设备接入应核对格式标识。[RFC 9019](https://www.rfc-editor.org/rfc/rfc9019) · [RFC 9124](https://www.rfc-editor.org/rfc/rfc9124) · [NIST SP 800-193](https://csrc.nist.gov/pubs/sp/800/193/final) · [MCUboot 设计](https://docs.mcuboot.com/design.html)
