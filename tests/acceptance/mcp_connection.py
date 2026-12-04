"""Drive the server referenced by the user's installed MCP connection manifest."""
import json
import os
from pathlib import Path
import subprocess
import sys

directory = (Path(sys.argv[1]) if len(sys.argv) > 1 else
             Path(os.environ["LOCALAPPDATA"]) / "BGXiong/MontaDuo/mcp-connect")
entry = json.loads((directory / "mcp.json").read_text(encoding="utf-8"))["mcpServers"]["bgxiong-montaduo"]
guide = (directory / "接入说明.md").read_text(encoding="utf-8").strip()
for version in ("2025-11-25", "2025-06-18"):
    messages = [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": version, "capabilities": {},
                                                     "clientInfo": {"name": "connection-acceptance", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/list"},
        {"id": 3, "method": "tools/call", "params": {"name": "montaduo_connection_status", "arguments": {}}},
        {"id": 4, "method": "resources/list"},
        {"id": 5, "method": "resources/read", "params": {"uri":"montaduo://docs/connect"}},
        {"id": 6, "method": "tools/call", "params": {"name": "unknown"}},
    ]
    lines = (json.dumps(dict(jsonrpc="2.0", **m)) for m in messages)
    proc = subprocess.run([entry["command"], *entry["args"]], input="\n".join(lines)+"\n",
                          capture_output=True, encoding="utf-8", timeout=10, check=True)
    replies = [json.loads(s) for s in proc.stdout.splitlines()]
    assert [r["id"] for r in replies] == list(range(1,7))
    init, catalog, call, resources, read = [r["result"] for r in replies[:5]]
    assert init["serverInfo"]["name"] == "bgxiong-montaduo" and init["protocolVersion"] == version
    names = [t["name"] for t in catalog["tools"]]
    assert "montaduo_connection_status" in names and names[0] == "montaduo_connection_status"
    assert json.loads(call["content"][0]["text"])["scope"] == "connection-discovery"
    assert resources["resources"][0]["uri"] == "montaduo://docs/connect"
    assert read["contents"][0]["text"].strip() == guide
    assert replies[-1]["error"]["code"] == -32602
print("PASS: installed stdio identity, both handshakes, discovery, read-only call and canonical guide")
