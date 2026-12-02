---
id: handbook.first-update
type: tutorial
audience: integrator
source_language: zh_CN
---

# 在 Native 设备上完成一次签名升级

本练习使用临时开发密钥，升级对象是本地文件型设备。你会看到一份签名镜像通过主机进入设备，在另一个设备进程中仍能读到已确认的升级结果。

## 准备设备和主机

在 POSIX 环境中准备 C11 和 C++17 编译器、CMake 3.22 或更新版本、Ninja、Python 3.11 或更新版本及 OpenSSL 3。首次检出会下载固定版本的子模块。以下命令来自设备仓的构建指南。

~~~~{literalinclude} ../../README.md
:language: sh
:start-after: ```sh
:end-before: ```
~~~~

## 签名、传输并读回

保留激活的虚拟环境，在设备仓根目录执行下列命令。两次主机调用使用同一份文件型 Flash。第一次允许 Native 应用模型在本地自检通过后确认，第二次启动新的设备进程并读取持久状态。

~~~~{literalinclude} ../guides/first-update.md
:language: sh
:start-after: ```sh
:end-before: ```
~~~~

预期状态为 `IDLE`，最近结果为 `CONFIRMED`，安全计数器为 7。参考板需要按生成的 profile 使用确切执行地址。部署方决定真实应用的自检条件与维护授权。[Native 教程与续传用例](https://github.com/X-Gen-Lab/universal-boot/blob/main/docs/guides/first-update.md)
