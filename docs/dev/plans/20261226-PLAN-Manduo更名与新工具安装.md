# Manduo 更名、开发版启动与独立安装计划

2026-12-26 · 待审核，未实施。对应[需求](../reqs/需求-20261226.md#manduo-独立工具身份)。基线 e37697c783。英文品牌写作 **Manduo**，仅首字母大写。仍是比格熊旗下的剪辑工具。中文界面可保留“剪辑台”等功能说明，品牌位只放英文。

## 已查到的范围

本仓实施前 448 个跟踪文件中，269 个文本文件命中旧名，23 个路径命中，去重后 283 项，含 97 个开发文档目录条目和 48 个测试条目。路径包括带旧名父目录下的文件。命中不等于逐字替换。核对过应用 PNG 和官网插图，两者都无旧文字，沿用图形。另查安装器图标、历史截图、原型和文档内嵌图。

|对象|原值|目标|
|---|---|---|
|界面、应用名、Qt 模块|MontaDuo|Manduo|
|仓库、源码根、产品 ID|bgxiong-montaduo|bgxiong-manduo|
|启动文件|bgxiong-montaduo-启动.cmd|bgxiong-manduo-启动.cmd|
|命名空间、环境变量前缀|montaduo、MONTADUO_|manduo、MANDUO_|
|运行程序|montaduo-{app,cli,mcp}.exe|manduo-{app,cli,mcp}.exe|
|新工程、回执|project.montaduo、montaduo.build.json|project.manduo、manduo.build.json|
|工具、资源 URI|montaduo_*、montaduo://|manduo_*、manduo://|
|开发交付、安装包、分发目录|{dev,release,cdn}-bgxiong-montaduo|{dev,release,cdn}-bgxiong-manduo|
|卸载子键、开始菜单|BGXiongMontaDuo、MontaDuo.lnk|BGXiongManduo、Manduo.lnk|

## D01　用户看到的流程

~~~text
剪辑台左上角   ◩  Manduo  │  工程  /  当前工程名

比格熊更新浮层
┌────────────────────────────────────────┐
│ Manduo      剪辑台     版本 · 下载大小 │
│                 [暂不安装]  [安装]     │
└────────────────────────────────────────┘
  暂不安装 → 关闭，不下载，可在更新页重新发起
  安装 → 下载 → 验签 → 静默安装 → 回读 → 可打开
  失败 → 显示原因并允许重试，不报告已安装
~~~

首次安装自动选用独立新目录 `%LOCALAPPDATA%\Programs\BGXiong\Manduo`。后续同产品更新显示“更新”，覆盖已核实的新工具目录。无需人工选目录。仅在用户明确选中并确认后下载，不因登录、浏览或更新检查自动安装。

## T01–T06　执行顺序

1. **T01 固定基线与目录切换。** 核对正在使用的工作树、并行改动、目标占用及远端权限。将 GitHub 原仓改名，保留历史、可见性、分支与标签。同步磁盘源码根、关联工作树、origin、工作区、构建和同步工具路径。修复 worktree 关联并在新根回抓 main。清空本次专属的旧生成配置，复用依赖，禁止删除源码或其他工作树。
2. **T02 原生端与文档。** 修改 CMakeLists.txt、CMakePresets.json、cmake/MontaDuoDependencies.cmake、src/ui/workspace/qml/Main.qml 第 334 行及所有 QML import、main.cpp 模块加载、Backend.cpp、AgentRunMonitor.cpp、图标资源和皮肤。同步 src/{application,domain,media,project,agent,cli}、contracts、extensions、tests。ProjectOps.cpp 的保存、另存、临时目录和打包全部使用新工程名。移除旧品牌兼容、别名和回退，不导入旧工程。改 README、AGENTS、.cursor 规则、prototype、两份带旧名的计划文件、开发索引、有效说明及所有指向改名文件的链接。历史原始验收证据保真，不能把旧版记录伪造成新测试。
3. **T03 开发启动。** 同步根启动 CMD、scripts/package-dev.ps1、publish-dev.ps1、stage-windows-runtime.ps1、register-mcp.ps1 和宿主开发路径解析。开发模式严格执行 D02。检查脚本环境变量、根目录散落旧文件、Qt 模块、皮肤、子进程与 MCP 接入说明。无新批次时明确提示，不启动安装版。重编宿主开发 EXE 和剪辑台，不能只换文件名。
4. **T04 宿主与依赖。** 更新实验室、画布和片段菜单、更新浮层、设置、安装弹窗、通知、错误、中英文资源、IPC、粗剪、参考视频、智能体与动作合同。同步合同使用方、粗剪 Skill 及来源锁、官网开源卡片和仓库链接、发布工具的产品校验与分发文档。不得读写真实主程序项目来完成迁移。主程序项目和源素材不在清理范围内。
5. **T05 独立安装。** 按 D03 统一下载与分发配置。 更新 scripts/windows/montaduo.nsi、build-installer.ps1、stage-cdn.ps1。宿主只查新产品键、缓存和签名目录，旧版存在也按新工具未安装处理。登录联网或恢复网络后发现有效新索引时显示一次可选安装项。浮层、设置、实验室统一静默安装并等待结束。新包用 /S，默认新路径，禁止继承旧 InstallLocation。无归属的非空目录停止写入。只关闭新产品所属进程。核实本次版本、目录、文件摘要与可启动性。新快捷方式、MCP 和卸载仅指向新目录。不卸载旧工具，不操作旧安装盘。
6. **T06 交付。** 开发验证和正式分发分开。先校验新安装包、签名、校验表及恢复能力，按授权先完整包再签名索引，回读公开入口。旧宿主固定检查旧产品，单独上传新包无法让旧宿主发现更新。验证须使用已接入新产品的宿主，主程序正式发行另行安排。各仓按范围验收、提交、推送、回抓，保留并行成果。

## D02　开发版启动链

~~~text
比格熊开发版 EXE ─┐
独立开发启动 CMD ─┴→ dev-bgxiong-manduo/current.txt
                      → .builds/<32 位小写十六进制批次号>/
                          ├ manduo.build.json  核源码提交和文件摘要
                          ├ manduo-app.exe     核真实进程路径
                          └ 同批 Qt、媒体依赖、CLI 和 MCP
缺根、指针无效或文件不全 → 停止并报告错误
~~~

## D03　下载与发布配置

计划新增一个版本化配置文件 `contracts/manduo-distribution.json`。以下为建议值，尚未启用。维护者只改这一份公开分发配置，打包时自动生成宿主和发布器所需副本，校验版本与摘要。宿主运行时从随包配置读取，地址不编译进 EXE。独立运行的发布器使用同版配置，不要求安装源码仓。服务器绝对路径和凭据留在发布端私有部署配置中。

~~~json
{
  "schemaVersion": 1,
  "product": "bgxiong-manduo",
  "platform": "windows-x64",
  "cdnBase": "https://r.bgxiong.com/client/ai-story/",
  "directory": "bgxiong-manduo",
  "manifest": "latest.json",
  "signatureSuffix": ".sig",
  "installer": "bgxiong-manduo_{version}_x64-setup.exe",
  "checksums": "SHA256SUMS.txt",
  "stageDir": "cdn-bgxiong-manduo",
  "releaseDir": "release-bgxiong-manduo"
}
~~~

- 客户端将基址、发布子目录与文件名按 URL 路径段拼接。索引、索引签名、安装包、包签名、暂停续传及公开回读共用同一解析规则。包名只接受已验签清单中的合法版本。配置切换时隔离旧下载任务及缓存。已安装客户端须收到新配置才会切换。
- 构建与发布从同一份配置生成文件名、清单、签名路径、归集目录和上传目标。官网链接由配置或同源生成值提供。无效配置明确报错，禁止退回旧地址。保留独立的签名信任根、HTTPS、路径边界及安装前摘要校验。
- A7 验收（未运行）。隔离环境只改配置的域名、子目录和文件名，不改代码，跟踪发现、下载、续传、校验、上传和回读是否全部切换。核对各端实际解析结果；缺项、路径越界、非法协议、签名错误和残留硬编码均应被拦截。

## 审核与验收

|编号|实测及证据要求|状态|
|---|---|---|
|A1 / T01|新地址克隆与抓取、工作树双向可用、新目录干净配置和编译|未运行|
|A2 / T02|检查用户可见旧名零残留，复核中英文、左上角、菜单、窗口、安装属性、说明、官网、图标和链接；历史例外逐项记录|未运行|
|A3 / T02–04|新建临时工程，导入、保存、重开、画布同步、粗剪、MCP 列举与调用。用隔离样本核对主程序工程未被清理|未运行|
|A4 / T03|从独立 CMD 和新宿主实验室、画布真实拉起。记录提交、指针、PID、完整路径、SHA-256、同批资源；移除测试指针或损坏测试文件时拒绝启动|未运行|
|A5 / T05|无安装、仅有旧登记、已有新版本三组隔离测试；验证自动提示、取消零下载、确认后静默新装、同版不重复、后续原位更新、验签失败、卸载范围|未运行|
|A6 / T06|回读新索引、包、签名与摘要，复查新宿主发现及真实启动、各仓主线与文档|未运行|

本次已完成源码、文件名、入口、开发指针和安装脚本的静态调查。未进行数据清理、目录迁移或发布。切换失败时停止投放，回撤本批改动并修复 Git 关联；仅可恢复验证过的同一新产品批次，不在运行时寻找旧工具。
