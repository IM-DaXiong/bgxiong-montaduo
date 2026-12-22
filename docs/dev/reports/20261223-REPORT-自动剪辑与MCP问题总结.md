# MontaDuo 自动剪辑流程与 MCP 问题总结报告（2026-12-23）

## 1. 概述

本报告总结了盘山宣传片试剪（基线批次 \`4c7b6888\`，源提交 \`e770718\`）暴露的 9 项问题、本轮 25fps 重跑新发现的 1 项核验缺陷，以及用户新增的“工程默认 25fps 与帧率设置界面”需求的处理结果、实测效率对比与未完成项。

---

## 2. 问题逐项根因、修复状态与验证证据

| 编号 | 问题 / 需求 | 核实根因 | 状态 | 修改文件 | 验证证据 |
| --- | --- | --- | --- | --- | --- |
| #1 | \`montaduo_attach_music\` 挂载配乐后导出静音 | \`src/application/MusicAttach.cpp\` 写入了未探测的空 \`AssetVersionRecord\`（\`kind=legacy\`、\`hasAudio=false\`），且不支持自动探测时长，导出跳过该音轨 | **已修复** | \`src/application/MusicAttach.cpp\`、\`src/agent/main.cpp\` | \`test_mcp_workflow_fixes.py\` 与盘山 25fps 全流程均直接调用 \`montaduo_attach_music\`（未传 \`durationSec\`，无绕行），成片音频实测 RMS **-24.28 dB**、峰值 **-9.98 dB** |
| #2 | \`montaduo_review_program_frames\` 输出回看帧左侧约 1/3 纯黑（实测 480×270 帧左侧 180px 为黑） | \`Engine::getFrameRgb\` 直接以缩放后的 \`(480, 270)\` 请求 MLT \`mlt_frame_get_image\`，与 1920×1080 profile 下 \`composite\` 转场几何基准冲突 | **已修复** | \`src/media/Engine.cpp\` | 改为先按 profile 原生分辨率渲染再做双线性缩放；盘山 25fps 实测 480×270 回看帧 \`firstNonBlackX = 0\`，\`test_mcp_workflow_fixes.py\` 左/中/右三分区亮度 \`[85.6, 127.7, 167.5]\` 无黑边 |
| #3 | 建工程传 25fps 仍落成 24fps | \`src/agent/main.cpp\` 中 \`montaduo_create_project\` 硬编码 \`Rational{24, 1}\`，忽略帧率与分辨率参数 | **已修复** | \`src/agent/main.cpp\` | 支持 \`fps\` / \`fpsNum\`+\`fpsDen\` / \`frameRate\` / \`width\` / \`height\`；盘山优化版成片实测 \`fps = 25/1\`；30fps 回归测试成片实测 \`fps = 30/1\` |
| #4 | 首轮整片导出报 \`temp_verification_failed\`（\`delivered file does not exist\`） | 双重原因：(1) \`Engine::exportRange\` 固定墙钟超时仅 \`durationSec+90 = 150s\`，60.6s 4K→1080p 导出超时中止未写出文件；(2) \`ExportJob.cpp\` 忽略 \`exportRange\` 返回值，把超时无输出误报为交付校验失败 | **已修复** | \`src/media/Engine.cpp\`、\`src/application/ExportJob.cpp\` | \`ExportJob.cpp\` 检查 \`RenderReport.frameCount\` 与输出文件并透传真实错误；\`Engine.cpp\` 改为 120s 无进度停滞检测 + 宽松上限；盘山 25fps 整片一次导出成功（149.23s） |
| #5 | \`montaduo_preview_edit\` 缺 \`projectId\` 抛 \`[json.exception.out_of_range.403]\` | \`src/agent/main.cpp\` 直接调用 \`batchFromJson\` 未校验必填字段 | **已修复** | \`src/agent/main.cpp\` | 缺 \`projectId\` 等字段返回结构化 \`{ok:false, code:"invalid_arguments", activeProjectId, nextAction}\`；\`test_mcp_workflow_fixes.py\` 通过 |
| #6 | \`montaduo_run_finish\` 后导入素材仍报 \`managed_write_refused\` | \`montaduo_run_finish\` 与 \`montaduo_run_stop\` 成功后未调用 \`session->clearRunBinding()\` | **已修复** | \`src/agent/main.cpp\` | \`test_mcp_workflow_fixes.py\` 验证 \`run_finish\` 后无需重新 \`open_project\` 即可直接 \`montaduo_import_asset\` 成功 |
| #7 | \`closeGap\` 不指定 \`tracks\` 报 \`occupied_gap\`（\`mus-bgm-attach-2\`） | \`tracks: []\` 按域模型设计检查全部轨道（含 \`A_music\`），属正确防误删行为，但缺少明确引导 | **已优化提示** | \`src/agent/main.cpp\` | \`withNext()\` 为 \`occupied_gap\` 补充 \`nextAction\`，明确提示指定 \`tracks: ["V1"]\`；\`test_mcp_workflow_fixes.py\` 验证空 \`tracks\` 返回提示、指定 \`["V1"]\` 成功 |
| #8 | \`montaduo_quality_check\` 在云海画面误报 6 段 \`freeze_frame\` | 默认 \`freezeDiffThreshold=1.2\` 过松、最短冻结仅 12 帧，且仅比较相邻 4 帧而未与冻结起始锚点比对，慢速云雾漂移被判静止 | **已修复** | \`src/media/QualityCheck.h\`、\`src/media/QualityCheck.cpp\` | 引入 \`freezeAnchor\` 锚点比对，阈值调为 \`0.5\`、最短采样 \`4\` 次并开启多线程解码；对上一轮 \`盘山宣传片_试剪_v3.mp4\` 复检误报从 **6 段降为 0 段**，对新 25fps 成片为 **0 误报**，且真实静止片仍 100% 检出 |
| #9 | 剪辑台无直接调用外部音乐服务工具 | 架构边界：MontaDuo 为独立剪辑台，不应硬编码耦合外部 ACE-Step 端口/进程 | **评估完成（不擅自接入）** | 见优化计划文档 | 已修复 \`montaduo_attach_music\` 自动探测与挂载；建议外部音乐生成留在宿主编排层或独立插件 |
| #10（本轮新发现） | \`montaduo_verify_delivery\` 在 25fps/30fps 工程传 \`expectedFrames\` 时误报时长不匹配 | \`src/agent/main.cpp\` 调用 \`verifyDeliveredFile\` 前未设置 \`exp.expectedFps = seq.frameRate\`，默认按 24fps 换算时长 | **已修复** | \`src/agent/main.cpp\` | 修复后 25fps 盘山成片（1516 帧 = 60.65s）与 30fps 测试成片均一次通过 \`montaduo_verify_delivery\` |
| 新增需求 | 工程默认 25fps、GUI 帧率设置界面、不按素材帧率改时间线 | MCP/CLI/GUI 新建工程默认值原先均为 24fps；GUI 新建工程对话框默认选中索引 1（24fps） | **已实现并验证** | \`src/agent/main.cpp\`、\`src/cli/main.cpp\`、\`src/ui/workspace/Backend.h/.cpp\`、\`src/ui/workspace/qml/Main.qml\`、\`src/ui/workspace/main.cpp\` | 1) MCP/CLI/GUI 不传帧率默认均为 **25fps**；2) GUI“新建工程”弹窗默认高亮 **25**，一键可选 **25 / 30** 及 23.976/24/29.97/50/60；3) 已有工程可通过工程菜单 **“更改帧率并另存”** 预览片段重定时并另存目标帧率副本（\`--self-test-rate-copy\` 通过）；4) 导入 24fps 素材到 30fps 工程后序列保持 30fps 且导出 30fps；5) 界面截图见下图 |

### 新建工程帧率设置界面截图

![新建工程帧率设置界面（默认 25 fps，支持 25 / 30 及其他常用帧率）](20261223-gui-project-fps-dialog.png)

> 说明：已逐项排查 \`src/ui/workspace/Backend.cpp\`、\`src/project/ProjectStore.cpp\` 与 \`src/agent/main.cpp\`，导入素材与放入时间线路径均**不会**把序列帧率修改为素材帧率；仅当用户在新建工程弹窗中主动点击“跟随视频”按钮时才会读取首条视频规格建工程。

---

## 3. 效率实测前后对比（盘山宣传片 60.6s 1080p 基准）

| 指标 | 优化前（基线试剪） | 优化后（25fps 全流程） | 变化 |
| --- | --- | --- | --- |
| 总 MCP 调用次数 | 108 次（含排障重试与绕行） | **33 次**（一次跑通） | **-69.4%** |
| 端到端总耗时 | 1479.25s（含 9 次导出） | **209.88s**（单次完整成片） | **-85.8%** |
| \`montaduo_quality_check\` 单次耗时 | 18.17s（19.65s / 16.69s） | **2.40s**（2 次共 4.79s） | **提速 7.6×** |
| \`montaduo_quality_check\` 误报数（盘山成片） | 6 段 \`freeze_frame\` 误报 | **0 段**（新成片与旧 v3 均 0 误报） | **彻底消除** |
| 导出前源素材哈希 | 媒体池全部素材哈希 2 次 | 仅时间线已用素材哈希 1 次（同步路径） | 消除未用 4K 素材冗余 I/O |
| 导出成片帧率 / 音频 | 24fps；\`attach_music\` 静音需绕行 | **25fps**；\`attach_music\` 直出 **-24.28 dB** | 全部一次走通 |
| 回看帧（480×270）有效画面 | 左侧 180px 纯黑 | \`firstNonBlackX = 0\`（满幅正常） | 彻底修复 |

---

## 4. 构建与测试验证汇总

- **构建配置**：CMake preset \`windows-msvc-x64-release\`，目标 \`montaduo-domain-test\`、\`montaduo-cli\`、\`montaduo-mcp\`、\`montaduo-app\` 全部零错误编译链接通过。
- **测试结果（全部通过，exit = 0）**：
  - \`montaduo-domain-test.exe\`：PASS
  - \`tests/acceptance/test_roughcut_music.py\`：PASS
  - \`tests/acceptance/test_mcp_edits.py\`：PASS
  - \`tests/acceptance/test_mcp_workflow_fixes.py\`（本轮新增专项回归）：PASS（覆盖默认 25fps、30fps 导出、24fps 素材不改工程帧率、\`preview_edit\` 缺 \`projectId\`、\`attach_music\` 自动探测与有声导出、\`run_finish\` 解除绑定、\`review_program_frames\` 无黑边、\`closeGap\` 提示与指定轨道、\`quality_check\` 慢速运动零误报 + 真实静止检出）
  - \`tests/acceptance/test_agent_delivery.py\`：PASS（43 步全通过）
  - \`tests/acceptance/test_agent_review.py\`：PASS
  - \`tests/acceptance/test_agent_gaps_matrix.py\`：PASS（13 个区块全通过）
  - \`montaduo-app.exe --self-test-project-fps\`：PASS（验证 GUI 默认 25fps、30fps 创建、弹窗默认索引 2 并生成截图）
  - \`montaduo-app.exe --self-test-rate-copy\`：PASS（验证已有工程“更改帧率并另存”路径）

---

## 5. 未解决 / 待确认项与缺少的条件

1. **关键帧、坡度变速、调整关键帧位置、贝塞尔缓入缓出与曲线预设 —— 等待交互图确认**
   - 状态：按用户要求“先出交互图，确认合适后再写程序”，本轮**未编写任何相关代码**。
   - 现有能力盘点：画面关键帧目前已有**保持（hold）**、**线性（linear）**、**缓入缓出（ease-in-out）**三种插值；变速目前是**生成派生片段的固定速度**，范围 **50% 到 200%**，尚不支持时间线内连续坡度变速（speed ramp）、贝塞尔手柄拖拽与曲线预设库。
   - 缺少的条件：待交互图经用户确认后进入排期开发。
2. **已发布开发包尚未更新**
   - 状态：按约束未发布开发包，改动目前仅在仓库源码与本地构建目录中验证。
   - 缺少的条件：需经用户确认后重新运行发布流程（\`scripts/publish-dev.ps1\`），才能让已发布的开发版 \`montaduo-app.exe\` / \`montaduo-mcp.exe\` 用上本次修复。
3. **MCP 工具链 P1/P2 深度效率优化尚未实施**
   - 如 \`montaduo_list_folder\` 分页（当前递归返回 276KB）、批量并行 \`montaduo_import_assets\`（当前 16 次串行 42.30s）、硬件编解码与异步导出（当前 60s 4K→1080p 软件导出 149.23s），已全部纳入 \`docs/dev/plans/20261223-PLAN-MCP工具链优化.md\`，待按阶段实施。
4. **Any2Text 命令行/服务对接未在本轮验证**
   - 本片无口播属于正常情况，未触发语音转写流程；已知 \`bgxiong-any2text.exe\` 不支持 \`--help\`（直接运行会弹出 GUI 窗口）。
   - 缺少的条件：需明确 Any2Text 的无头调用契约并配合含口播的测试素材单独验证。

5. **后续状态更新（2026-12-23）**：第 1 项关键帧与坡度变速此后已按确认的交互实现并完成自动测试，但仍有待开发和未验证项。当前完整清单见 [阶段性版本待开发项](20261223-REPORT-阶段性版本待开发项.md)。
