# bgxiong-manduo

比格熊官网 [www.bgxiong.com](https://www.bgxiong.com)｜微信公众号：天途影像｜[比格熊开发治理 Skill](https://www.bgxiong.com/goods/9p65SRB2Sl)

<p align="center">
  <img src="assets/brand/manduo-128.png" width="96" alt="Manduo 五瓣花标志">
</p>

<h1 align="center">Manduo（漫朵）</h1>

<p align="center"><strong>漫无边界，朵朵生花。</strong></p>

**Manduo（漫朵）** 是比格熊旗下、面向剪辑师与 AI 智能体的独立非线性剪辑台。Windows 优先，以 C++、Qt 6 Quick 与 MLT 原生构建。剪辑师和智能体共用同一张可编辑时间线：智能体可以读意图、看帧、听音、规划剪点、批量落轨并验片，剪辑师随时接手细修，人的改动智能体也能继续接力。

[Manduo 品牌备忘录](docs/dev/notes/20261226-NOTE-Manduo品牌备忘录.md) · 中文名「漫朵」，宣传语「漫无边界，朵朵生花。」

- [项目愿景](docs/dev/reqs/20261203-REQ-产品愿景与范围.md)
- [开发文档总导航](docs/dev/INDEX.md)
- [总计划与 P0–P6 阶段入口](docs/dev/plans/20261203-PLAN-Manduo独立剪辑台开发与验收.md)
- [通用开发规范](docs/dev/guides/20261203-GUIDE-开发规范与文档治理.md)

## 与传统剪辑台有什么不同

- **人与 AI 智能体共用同一张可编辑时间线。** 它不是黑盒生成、事后难以微调的工具，也不只靠人手拖动鼠标。智能体通过标准 MCP 协议读意图、看帧、听音、规划剪点、批量落轨与质检；剪辑师可以随时无缝接手细修，人的改动智能体也能继续接力。所有写入都带 `requestId` / `expectedRevision` 并发保护，随时可以 `undo` / `redo`。
- **离线独立的原生工程，可选接入比格熊创作闭环。** 工程使用独立文件 `project.manduo`，工程、数据库与保存流程完全独立于云端，可以离线新建、保存、重新打开和导出。同时原生支持连接比格熊画布与生成服务，再次打开时自动复用未变素材。
- **让 AI 真正“看得见、听得到、验得清”的成片工作流。** 内置原片抽帧与联系表、分音轨独听与静音/能量段分析、参考视频拆镜与镜帧分析、离屏带字幕成片回看、结构与媒体信号质检（空隙、黑帧、冻结、削波、声道偏置），以及冻结修订的原子导出与交付复验。

## 核心特点与主要功能

**专业原生剪辑工作台**

- 双监视器（源监视器与节目监视器）与入点、出点取段
- 多轨非线性剪辑，波纹剪辑与磁吸落片
- roll / slip / slide / L-J Cut 精剪
- 关键帧与坡度变速，变速可保持音调，支持倒放与定格
- 媒体池显示时长、分辨率、帧率与码率，支持动态模板发现与导入

**音频、字幕与包装**

- 多音轨解析与分音轨独听
- 对白压乐、降噪与响度标准化
- 转写与人工修订，侧车 SRT / VTT 字幕导出
- 受管云端音效按主瞬态预演与挂轨，切镜后提示复听

**本机 MCP 一键接入**

- 发布与安装时自动探测工具，并把接入说明和 `mcp.json` 登记到 `%LOCALAPPDATA%\BGXiong\Manduo\mcp-connect`
- 剪辑台内可一键「复制给智能体」
- 无窗 CLI 与图形界面共用同一命令内核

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
