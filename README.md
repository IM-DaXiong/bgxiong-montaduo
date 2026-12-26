# bgxiong-montaduo

比格熊官网 [www.bgxiong.com](https://www.bgxiong.com)｜微信公众号：天途影像｜[比格熊开发治理 Skill](https://www.bgxiong.com/goods/9p65SRB2Sl)

bgxiong-montaduo 是面向剪辑师与 AI 智能体的独立非线性剪辑台。两者共用同一份可编辑时间线。Windows 优先，生产技术路线为 C++、Qt 6 Quick、MLT。工程、数据库和保存流程独立；比格熊提供可选的画布、主题与生成服务连接。

[Manduo 品牌备忘录](docs/dev/notes/20261226-NOTE-Manduo品牌备忘录.md) · 中文名「漫朵」，宣传语「慢无边界，朵朵生花。」

- [项目愿景](docs/dev/reqs/20261203-REQ-产品愿景与范围.md)
- [开发文档总导航](docs/dev/INDEX.md)
- [总计划与 P0–P6 阶段入口](docs/dev/plans/20261203-PLAN-MontaDuo独立剪辑台开发与验收.md)
- [通用开发规范](docs/dev/guides/20261203-GUIDE-开发规范与文档治理.md)

## 启动工作台

在本仓根目录或开发包目录双击 `bgxiong-montaduo-启动.cmd`。若开发包还不完整，启动文件会自动打包；若缺少 Visual C++ 运行库，会自动弹出官方安装程序（可能出现用户账户控制提示），安装成功后自动打开工作台。请不要直接运行构建目录里的 `montaduo-app.exe`（缺少随包 DLL）。

开发包位置：`../bgxiong-00-release/dev-bgxiong-montaduo/`

## 运行交互样机

在本仓根运行 `python -m http.server 2913 --bind 127.0.0.1 --directory prototype`，浏览器打开 [本地预览](http://127.0.0.1:2913/)。需要换端口时同时修改打开地址。样片随仓，浏览器本地保存。已安装 Python Playwright 和 Edge 的开发机可以运行 `python prototype/verify.py http://127.0.0.1:2913/` 定向回放。

## 本机 MCP 接入

Windows 已提供独立的 C++ stdio 接入组件。开发归集目录 `../bgxiong-00-release/dev-bgxiong-montaduo/mcp/` 内双击「复制给智能体.cmd」，再将剪贴板内容交给智能体即可。原型顶部的同名按钮使用相同指引。比格熊 Creator 的复制入口也能指向该目录的本机登记说明。目录位置和授权范围详见[连接指南](src/agent/接入说明.md)。

从仓库根重建及登记（PowerShell，CMake 和 MSVC x64）：

```powershell
cmake -S . -B build/mcp -A x64
cmake --build build/mcp --config Release
cmake --install build/mcp --config Release --prefix ../bgxiong-00-release/dev-bgxiong-montaduo/mcp
& ../bgxiong-00-release/dev-bgxiong-montaduo/mcp/register-mcp.ps1
python tests/acceptance/mcp_connection.py
```

当前 MCP 开放只读连接状态与接入说明；原生剪辑窗口、工程编辑工具、成片编码与客户端业务回写按分阶段计划交付。

## 关于比格熊

比格熊官网 [www.bgxiong.com](https://www.bgxiong.com)｜微信公众号：天途影像｜[比格熊开发治理 Skill](https://www.bgxiong.com/goods/9p65SRB2Sl)
