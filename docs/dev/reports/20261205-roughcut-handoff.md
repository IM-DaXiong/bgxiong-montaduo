# 粗剪交接入口

本页只区分两份已经存在的工程。新的 MCP 验收另记日期、批次和新工程副本，不改写下面两份旧证明。

## 真实成片 T11

- 相对位置：`t11-real/jianguo-trailer-30s`
- revision：6
- 时长：30 秒
- 镜头：10
- 配乐：独立 `A_music`，ACE-Step sidecar，任务标识 `b3203ac4`（请求 `t11-bgm-picture-b3203ac4`）
- 生成通道：宿主音乐 sidecar，不是新版 `montaduo_attach_music`
- GUI：本机门禁记录过这条成片的播放。那次播放不能代替新版 MCP 的挂轨验收。

## 夹具 T04

- 相对位置：`t04-evidence/jianguo-t04-two-shot`
- revision：5
- 用途：两镜头窗口订阅、播放和手剪夹具
- 旧运行回执保留。`tests/acceptance/test_roughcut_handoff.py` 只签确定性夹具，不签这条真实成片。

## 这次还缺的验收

- 新版 MCP 包重载后的客户端调用：未在本页记为通过。
- 新版挂轨的 GUI 重开播听：未在本页记为通过。
- 正式 CDN 与双版本签名包：未验。

仓内不放个人配置、完整机器标识、私有素材或令牌。验收目录仍在本机既有的建国粗剪证据目录下，用上面的相对位置进入。
