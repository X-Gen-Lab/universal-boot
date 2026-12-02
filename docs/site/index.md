---
id: handbook.index
type: explanation
audience: integrator
source_language: zh_CN
---

# Universal Boot 使用手册

一次升级在新固件通过应用自检、设备持久记录确认结果后完成。发布者授权镜像，在线主机传输镜像，设备在自己的存储上验证字节并管理启动决定。

## 选择工作入口

**交付 MCU 固件**　设备仓提供 C11 核心、APP SDK、板级装配、Native 设备和故障注入测试。[设备仓库](https://github.com/X-Gen-Lab/universal-boot)

**制作签名制品**　离线工具生成单组件 UFI1 镜像，或将多个镜像和依赖关系签入一个 UFR1 发布包。[制品工具仓库](https://github.com/X-Gen-Lab/universal-boot-tools)

**升级一块板或一套设备**　在线主机通过逻辑升级服务查询能力、续传并激活候选。单板操作后可查询确认结果。整机编排等待每块板自检确认，再释放部署者提供的安全锁。[在线主机仓库](https://github.com/X-Gen-Lab/universal-boot-host)

```{toctree}
:maxdepth: 1

first-update
contracts
qualification
```
