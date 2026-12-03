# APP 侧固件生命周期接口

通过 `UniversalBoot::core` 链接 C11 SDK，包含 [`uff/app.h`](../../include/uff/app.h)。
每台设备的引擎和槽只有一个写入 owner。单地址空间参考配置由产品控制调用顺序。
隔离 APP 和 Boot 的产品通过自己的受保护调用门传递请求、识别调用者，并在
可信域保存当前启动 handoff。不要从通信协议接收自检结果或构造确认凭据。

| 入口 | 持久化或可观察效果 |
|---|---|
| `uff_app_request_update` | 记录进入维护服务的请求。产品完成安全停机后再复位，维护通信权限仍由设备端决定 |
| `uff_app_cancel_update_request` | 由可信本地调用方在 IDLE 撤销维护请求。存在请求时先认证旧图，再提交清除标志。重复取消成功且无额外写入 |
| `uff_app_set_pending` | 由 APP 同步完成写入非活动槽后提交。Boot 重新认证槽中完整镜像并在通过后进入 READY |
| `uff_app_confirm_running` | 仅在产品自检完成时传入真实启动 handoff 和 `true`。Boot 核对当前试运行身份并提交安全版本 |
| `uff_app_request_rollback` | Swap 和 XIP 在保存合法旧镜像时可回退。能力或生命周期不合适时返回明确错误 |
| `uff_app_get_image_info` | 重新读取并认证当前已确认镜像。未确认返回 `NOT_FOUND`，该调用不扣试运行次数 |
| `uff_app_get_status`、`uff_app_get_last_result` | 分别返回事务进度和最终生命周期结果，可供业务或诊断读取 |

维护请求适用于单一可信写入者。它在复位后可读，重复请求合并为同一个标志。APP 可以在交出控制权前取消。Boot 可以在已确认镜像可验证的 IDLE 阶段消费请求，再按产品策略等候接管。消费不改变事务号、结果、镜像身份和安全下限。活动事务或 RECOVERY 中取消返回 `UFF_ERR_STATE`，IDLE 请求缺少旧图时返回 `UFF_ERR_NOT_FOUND`。持久化结果未知时，重开引擎读取已提交状态。启动仍调用 `uff_boot_select` 验证当前镜像。参考装配使用本机 B1 授予当次启动的维护权限。[参考板维护与自检](../../examples/firmware/README.md#维护请求和试运行自检)

应用确认由本地产品定义。例如配置恢复、关键任务、通信与安全输出初始化均通过
后再调用 `uff_app_confirm_running()`。未达到条件时继续受 watchdog 和尝试预算
约束。固件确认与执行机构使能各由相应 owner 管理。

文件型设备在 `--app-ota` 流程中演示“APP 下载、Boot 独立认证、激活、自检、确认”。
软件回归也会修改暂存的 payload，从而验证确认的旧版本在候选认证失败后仍可用。
[Native 示例](../../ports/native/README.md)
