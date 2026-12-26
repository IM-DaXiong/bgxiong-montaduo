# bgxiong-manduo

比格熊官网 [www.bgxiong.com](https://www.bgxiong.com)｜微信公众号：天途影像｜[比格熊开发治理 Skill](https://www.bgxiong.com/goods/9p65SRB2Sl)

bgxiong-manduo 是面向剪辑师与 AI 智能体的独立非线性剪辑台。两者共用同一份可编辑时间线。Windows 优先，生产技术路线为 C++、Qt 6 Quick、MLT。工程、数据库和保存流程独立；比格熊提供可选的画布、主题与生成服务连接。

[Manduo 品牌备忘录](docs/dev/notes/20261226-NOTE-Manduo品牌备忘录.md) · 中文名「漫朵」，宣传语「慢无边界，朵朵生花。」

- [项目愿景](docs/dev/reqs/20261203-REQ-产品愿景与范围.md)
- [开发文档总导航](docs/dev/INDEX.md)
- [总计划与 P0–P6 阶段入口](docs/dev/plans/20261203-PLAN-Manduo独立剪辑台开发与验收.md)
- [通用开发规范](docs/dev/guides/20261203-GUIDE-开发规范与文档治理.md)

## 启动工作台

在本仓根目录或开发包目录双击「bgxiong-manduo-启动.cmd」。开发版从同级交付目录 `../bgxiong-00-release/dev-bgxiong-manduo/current.txt` 读取批次，核验应用、CLI、MCP 及运行依赖。缺失或不完整时，先在已配置好 Qt 与 MLT 的开发机上执行 `scripts/publish-dev.ps1`。使用 `--probe` 可只核对路径、源码提交和程序摘要。

Manduo 使用独立工程文件 `project.manduo`，请为新工程选择新目录。首次从比格熊画布打开时确认同步，再次打开会复用未变素材。保存过的工程以已保存的编辑为准。

## 运行交互样机

在本仓根运行 `python -m http.server 2913 --bind 127.0.0.1 --directory prototype`，浏览器打开 [本地预览](http://127.0.0.1:2913/)。需要换端口时同时修改打开地址。样片随仓，浏览器本地保存。已安装 Python Playwright 和 Edge 的开发机可以运行 `python prototype/verify.py http://127.0.0.1:2913/` 定向回放。

## 本机 MCP 接入

Windows 开发版发布和安装版安装时，会先探测当前批次的工具，再将接入说明和 `mcp.json` 登记到 `%LOCALAPPDATA%\BGXiong\Manduo\mcp-connect`。在剪辑台使用「复制给智能体」，或按[接入说明](src/agent/接入说明.md)读取本机登记。连接后执行 `python tests/acceptance/mcp_connection.py` 核验服务身份、工具清单和说明资源。

## 安装与分发

新产品使用 `%LOCALAPPDATA%\Programs\BGXiong\Manduo`，旧工具和历史工程独立保留。开发人员在修改 [分发配置](contracts/manduo-distribution.json) 后运行 `python scripts/sync-distribution.py` 生成主程序和发布器副本，跨仓交付前执行 `python scripts/sync-distribution.py --check`。构建与验签流程见[更名与安装计划](docs/dev/plans/20261226-PLAN-Manduo更名与新工具安装.md)。

## 关于比格熊

比格熊官网 [www.bgxiong.com](https://www.bgxiong.com)｜微信公众号：天途影像｜[比格熊开发治理 Skill](https://www.bgxiong.com/goods/9p65SRB2Sl)
