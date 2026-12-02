# 在电脑上完成一次可断电重启的签名固件升级

从仓库根目录完成 README 的 Native Debug 构建，并激活安装了两个工具包的虚拟环境。本例只操作临时目录中的文件型设备。传入 `--self-test pass` 让 Native 应用模型在本地确认，真实产品应由应用自检决定何时调用 APP SDK。

```sh
workdir=$(mktemp -d)
native="$PWD/build/native-debug/ports/native/uff_native"
python -c 'import pathlib,sys; pathlib.Path(sys.argv[1]).write_bytes(bytes(range(256))*35)' "$workdir/payload.bin"
uff-image keygen --private "$workdir/dev.pem" --public "$workdir/dev.pub"
uff-image pack --private "$workdir/dev.pem" --input "$workdir/payload.bin" \
    --output "$workdir/app.ufi" --vendor 1 --product 1 --component 1 \
    --version 2.1.0 --counter 7 --key-id 1 --link-address relocatable
uff-image verify --public "$workdir/dev.pub" --input "$workdir/app.ufi"
uff-update --native "$native" --flash "$workdir/flash.bin" \
    --public-key "$workdir/dev.pub" --strategy swap --maintenance \
    --self-test pass upgrade "$workdir/app.ufi"
uff-update --native "$native" --flash "$workdir/flash.bin" \
    --public-key "$workdir/dev.pub" --strategy swap status
```

第二个主机命令启动了一个新的设备进程。它重新打开同一片持久介质，读回应为已确认、软件安全计数器 7 的事务。签名可搬迁负载是 Native 的能力。Cortex-M 参考板使用板卡生成的精确地址和预留头部大小。

`tests/integration/protocol_native.py` 还覆盖下载中途退出、按检查点续传、错误签名、失败试启动和单槽救援。真实总线的时序、电源下降沿和看门狗复位需要单独观测。[Native 端到端用例](../../tests/integration/protocol_native.py)
