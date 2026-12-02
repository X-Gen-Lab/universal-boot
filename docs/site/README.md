# 构建双语手册

从设备仓根目录运行。站点使用 Sphinx 8.2.3、MyST 4.0.1 和 gettext。
四份中文 Markdown 是正文，每份正文对应一份英文 PO。在线协议、设备合同、
详细操作和硬件资格仍在各自原目录。构建只生成本地 HTML。

## 准备工具

以下命令在 Python 3.12 的 Linux 环境准备当前平台的锁定工具。首次下载需要网络。
轮子目录可以复制到相同平台的离线构建机。源树中的 `requirements.txt`
固定了全部运行依赖的版本。

```sh
python3 -m venv build/docs-tools
build/docs-tools/bin/python -m pip download --only-binary=:all: \
    -r docs/site/requirements.txt -d build/docs-wheels
build/docs-tools/bin/python -m pip install --no-index --find-links build/docs-wheels \
    -r docs/site/requirements.txt
```

## 严格验收

```sh
build/docs-tools/bin/python docs/site/check.py --output build/docs
```

打开 `build/docs/zh_CN/index.html` 或 `build/docs/en/index.html`。页面侧栏可在
同一页的中英文之间切换。检查先从当前源提取 POT，验证每条英文译文、源码
摘要、代码标识与外部链接，然后在临时目录编译 MO。两种语言都使用
`sphinx-build -n -W -a -E`，构建过程不会安装依赖、访问网络或操作设备。
Native 快速开始的两段命令直接包含设备仓已有的示例。

## 更新英文译文

修改中文正文或图示后，先提取真实消息。

```sh
build/docs-tools/bin/python -m sphinx -n -W -a -E -b gettext \
    docs/site build/docs-gettext
```

对照对应的 POT 更新 `docs/site/locale/en/LC_MESSAGES/<page>.po`。正文与英文
独立核对语义、箭头、命令、成功条件和验证范围后，使用正文文件的 SHA-256 更新
该 PO 的 `X-UFF-Source-SHA256`。保留外部链接和反引号中的代码标识。
缺失、多余、fuzzy、未翻译或过期的内容会使完整检查失败。
