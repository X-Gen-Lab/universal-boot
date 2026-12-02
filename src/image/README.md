# UFI1 镜像合同

设备用已签封套判定本机是否接受一次更新，再从目标槽逐字节验证实际安装的固件。UFI1 表示一个组件的一份可安装镜像。主机发布包可以包含多份 UFI1。分区布局、传输分片、擦除几何和应用确认由各自的模块维护。

## 二进制格式 v1

文件依次为 96 字节固定头、TLV、全零保留空间、64 字节签名和原始 payload。除签名分量外，多字节整数字段均按小端编码。独立镜像文件长度必须精确等于 `envelope_size + payload_size`。槽可以在该范围之后保留额外空间。

| 偏移 | 字节数 | 字段 | 合同 |
| ---: | ---: | --- | --- |
| 0 | 4 | magic | ASCII `UFI1` |
| 4 | 2 | wire_version | 固定为 1 |
| 6 | 2 | fixed_size | 固定为 96 |
| 8 | 4 | envelope_size | 包含签名，最大 1024，具体预留值由构建配置选择 |
| 12 | 4 | payload_size | 固件字节数，至少 1 |
| 16、20、24 | 各 4 | vendor_id、product_id、component_id | 必须逐一匹配本机策略 |
| 28、32 | 各 4 | hardware_min、hardware_max | 闭区间 |
| 36 | 4 | security_counter | 独立的最低安全版本比较值 |
| 40 | 4 | key_id | 选择设备预置且有效的受信签名公钥 |
| 44 | 4 | metadata_size | 从偏移 96 起的全部 TLV 字节数 |
| 48 | 8 | link_address | 最终执行槽中 payload 的链接地址；全一表示申请可搬迁执行 |
| 56 | 32 | payload_digest | 原始 payload 的 SHA-256 |
| 88 | 2 | kind | 1 为应用，2 为受 Stage 0 验证的 Stage 1 |
| 90、92 | 2、4 | reserved | 必须全零 |

每个 TLV 由两字节类型、两字节长度和值组成。两个必选类型为 `0x8001` 固件 SemVer 与 `0x8002` 最低 Boot SemVer。类型各出现一次。值为 1 至 63 字节的 ASCII SemVer 2.0.0 字符串，线格式不含终止符。实现按数值比较任意可容纳的数字标识，按 SemVer 排序预发布版本，忽略构建元数据的先后。未知类型的最高位为 1 时拒绝；最高位为 0 时跳过其已签名的、有界的值。

## 签署与验证

签署者使用 P-256 ECDSA 对 `SHA256(image[0 : envelope_size - 64])` 签名。签名位于封套结尾，按各 32 字节的大端 `r || s` 存放。算法由 UFI1 v1 固定，封套没有用于关闭验证的协商字段。这个摘要也是事务中引用的 `manifest_digest`。签名计算覆盖可影响安装和启动的字段、TLV、零填充以及 payload 摘要。

`uff_image_preflight` 接受完整封套、确定的产品信任策略和调用方输出。只有授权签名、硬件范围、签名用途、链接地址、最低 Boot 版本和安全计数器都通过，才会发布解析结果。主机可在受控签名环境中先制作封套，设备可在擦除目标分区前执行该检查。

`uff_image_verify_slot` 对持久化槽重新读取封套并验签，再流式读取指定长度的 payload，比较实际 SHA-256。调用方保证该槽在检查和交接期间不会被其他写者修改。Cortex-M 平台还要验证 MSP、向量入口和实际可执行地址区间。Staging Copy 和 Swap 传入最终执行区的 payload 链接地址，A/B 传入所选槽自己的链接地址。平台只有在具备相应地址映射或已验证的位置无关代码时才打开 `allow_relocatable`。

## 密钥与防降级

设备预置 `key_id` 与 65 字节 SEC1 非压缩公钥。公钥来源必须经过独立供应或上一级受信签名。对应 ID 缺失、被吊销或重复，设备拒绝授权。每个验证策略绑定产品、组件和用途，Stage 0 可使用单独的 Stage 1 签名密钥。更新密钥环时，应由已受信上级先部署含新旧密钥的授权表，验证新密钥镜像，再部署有权吊销旧密钥的版本，并保留该版本允许的恢复路径。

`keygen` 独占创建本地开发私钥和可供应的原始公钥。生产签名可由外部签名系统按同一字节合同完成。仓库只保存独立验证向量的公钥和签名。试运行中的持久状态和不可逆安全计数器提升应由启动事务按确认顺序协调。

MCU 和 Native 使用同一组 BearSSL SHA-256、P-256 与 i31 验签源；链接后的组件取决于实际构建。主机以 OpenSSL 3 独立签署和校验。源码依赖由 `ext/bearssl` gitlink 固定至 `8ef7680081c61b486622f2d983c0d3d21e83caad`，其 MIT 许可位于 `ext/bearssl/LICENSE.txt`。

[公共 API](../../include/uff/image.h) · [主机工具](../../tools/image/) · [SemVer 2.0.0](https://semver.org/spec/v2.0.0.html) · [RFC 9124 的 Manifest 信息模型](https://www.rfc-editor.org/rfc/rfc9124)
