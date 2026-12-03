---
id: handbook.qualification
type: reference
audience: maintainer
source_language: zh_CN
---

# 开发和验收

设备仓的两个工具子模块固定了联测使用的提交。三个仓的公开版本各自遵循 SemVer 2.0.0。镜像格式、线协议和设备防降级计数器分别演进。[开发与发布规则](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/development/delivery.md)

## 各项检查证明什么

- Native CTest、GoogleTest 和 GoogleMock 验证软件合同、错误传播与模拟掉电后的恢复。独立设备进程验证断线续传、本地应用确认和跨设备顺序。
- 外部工程使用已安装的 CMake 包构建并运行，可以验证公共头文件、C/C++ 消费方式和目标依赖。在全新环境安装两个 wheel，可以验证独立 CLI 的版本和入口。
- 候选发布记录两代设备、Tools 和 Host 的八种组合，附带旧事务快照、多次模拟断电、参考板几何的擦写统计及发布包峰值内存。[复现候选版本验收](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/development/candidate-qualification.md)
- ARM ELF、BIN 和 map 关联到精确的料号、配置和工具链。QEMU 在所用 CPU 模型中检查验签和向量跳转。
- 实板 HIL 需要板卡修订、芯片和探头身份、同一映像、受控电源及现场记录。当前物理验收状态为 `not_executed`。

产品投产前应按板卡验证电气掉电、看门狗、真实通信、Flash 保护和业务自检。按实际执行的层级引用证据。[验证边界](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/reference/qualification.md) · [硬件验收步骤](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/guides/hardware-qualification.md)

三种参考装配列出 17 条 APP 工单和 4 条独立 Stage 0 工单。安排现场试验时，对照每个恢复场景所需的触发、观测接口与验收记录。[逐项工单对照](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/guides/hil-coverage.md)
