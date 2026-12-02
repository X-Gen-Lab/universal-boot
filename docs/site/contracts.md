---
id: handbook.contracts
type: explanation
audience: developer
source_language: zh_CN
---

# 从签名制品到已确认的运行镜像

图中的箭头表示制品流向或由调用触发的状态迁移。图中保留主要阶段，确认结果与设备阶段分别记录。单设备与多设备路径共用同一客户端和设备事务。多设备路径还要求整机安全锁与有向无环的组件依赖图。

```{figure} assets/contract.svg
:alt: UFI1 / UFR1 → Client.prepare() → READY → TRIAL → IDLE (CONFIRMED)

主机请求准备、激活和复位。应用通过自己的运行身份和自检结果，在设备上确认本次安装。最终设备阶段为 IDLE，结果为 CONFIRMED。
```

## 设备如何跨断电恢复

设备先验证镜像签名、兼容性和安全计数器，再允许擦写相应逻辑槽。通信应答分别报告已接收与已持久化的偏移。主机重连后查询设备，按事务身份和已提交进度继续。[镜像格式](https://github.com/X-Gen-Lab/universal-boot/blob/main/src/image/README.md) · [设备事务](https://github.com/X-Gen-Lab/universal-boot/blob/main/src/update/README.md)

双页日志记录安装阶段和试运行次数。每次试启动先持久化尝试，再交接执行。Scratch Swap 与 A/B XIP 在试运行期间保留可重新验证的旧镜像。Direct 和 Staging Copy 依赖产品救援路径处理无法启动的新镜像。[策略与产品裁剪](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/reference/profiles.md)

## 谁能确认升级

APP SDK 绑定所运行镜像的槽、事务和签名身份。自检通过后，设备提交确认意图，再推进安全计数器。整机主机只在各参与者报告正确的已确认镜像后释放现场安全锁。[APP SDK](https://github.com/X-Gen-Lab/universal-boot/blob/main/include/uff/app.h) · [整机发布与恢复](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/reference/release.md)

可选 Stage 0 使用独立信任策略验证 Stage 1，并在确认前保留原先已确认的 Stage 1 镜像区。具体产品负责落实根代码写保护、可信调用门和单调存储。当前 STM32F407 双级参考装配演示软件保护。[Stage 0 合同](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/reference/stage0.md)
