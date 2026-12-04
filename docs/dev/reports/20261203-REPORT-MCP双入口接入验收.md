# MontaDuo MCP 独立复制与 Creator 联合发现

2026-12-03。Windows x64 本机已交付连接与只读发现组件，编辑命令仍按 P1/P4 开发。Creator 设置和剪辑台是两个接入入口，授权和验证按服务分别记账。

- 剪辑台原型的「复制给智能体」及随包的同名 CMD 共用一份 mcp-handoff.txt。Windows 登记器按实际安装位置生成 mcp.json 和接入说明。资料在当前用户 LocalAppData 下的 BGXiong/MontaDuo/mcp-connect。双击 CMD 会刷新登记并复制指引。剪辑台浏览器按钮只操作剪贴板，不能替浏览器所在机器安装程序。
- Creator 现有本机、远程及组合复制文本附带独立服务的名称、同机目录、读取步骤与可用范围。Creator 本机/远程凭证复用原流程。纯令牌复制仍只得到原令牌。
- 对方客户端先根据自己的格式合并已有配置。若当前已有服务则复用。两种 MCP 协议版本经独立测试进程初始化、列工具、读取状态、列资源与读说明；收到的指南和磁盘版一致。当前只读工具 montaduo_connection_status。原型 Edge 独立浏览器上下文点击真实按钮、读取剪贴板，字节文本与共用接入指引一致。
- 本批编译为 Visual Studio 18、MSVC 19.50、C++20、Release x64，nlohmann/json 锁定 55f93686c01528224f448c19128836e7df245f72；依赖许可随件。程序 SHA-256 为 952DE9BACEFCA2A665BF0EEA9DB929AC7EEA7C60CF2F612DACB776DDB47570B2。本机成套交付在开发根下 bgxiong-00-release/dev-bgxiong-montaduo/mcp。
- 验收命令为 cmake 构建与 install，登记后运行 `python tests/acceptance/mcp_connection.py`；另运行浏览器按钮的剪贴板验证。主仓执行 `vitest run src/components/content-skills/__tests__/McpCreatorRemoteSettingsPanel.test.tsx`，15 项通过。本轮未打包主程序安装版，亦未把 MCP 配置写入用户实际智能体客户端。
