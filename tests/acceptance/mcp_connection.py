"""Drive the server referenced by the user's installed MCP connection manifest."""
import json
import os
from pathlib import Path
import subprocess
import sys

REQUIRED_EDIT_TOOLS = (
    "montaduo_create_project",
    "montaduo_open_project",
    "montaduo_import_asset",
    "montaduo_preview_edit",
    "montaduo_commit_edit",
    "montaduo_dump_sequence",
)

directory = (Path(sys.argv[1]) if len(sys.argv) > 1 else
             Path(os.environ["LOCALAPPDATA"]) / "BGXiong/MontaDuo/mcp-connect")
manifest = json.loads((directory / "mcp.json").read_text(encoding="utf-8"))
entry = manifest["mcpServers"]["bgxiong-montaduo"]
guide = (directory / "接入说明.md").read_text(encoding="utf-8").strip()
command = [entry["command"], *entry.get("args", [])]
cwd = entry.get("cwd") or str(Path(entry["command"]).resolve().parent)
meta = manifest.get("montaduo") or {}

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
    proc = subprocess.run(command, input="\n".join(lines)+"\n",
                          capture_output=True, encoding="utf-8", timeout=20, check=True, cwd=cwd)
    replies = [json.loads(s) for s in proc.stdout.splitlines()]
    assert [r["id"] for r in replies] == list(range(1,7))
    init, catalog, call, resources, read = [r["result"] for r in replies[:5]]
    assert init["serverInfo"]["name"] == "bgxiong-montaduo" and init["protocolVersion"] == version
    names = [t["name"] for t in catalog["tools"]]
    assert "montaduo_connection_status" in names and names[0] == "montaduo_connection_status"
    missing = [name for name in REQUIRED_EDIT_TOOLS if name not in names]
    assert not missing, (
        f"registered MCP is missing edit tools {missing}; got {names}. "
        f"packageRoot={meta.get('packageRoot')!r} server={entry['command']!r}. "
        "Re-run scripts/register-mcp.ps1 against the current complete development package."
    )
    assert json.loads(call["content"][0]["text"])["scope"] == "connection-discovery"
    assert resources["resources"][0]["uri"] == "montaduo://docs/connect"
    server_guide = read["contents"][0]["text"].strip()
    assert server_guide and "bgxiong-montaduo" in server_guide and "mcp-connect" in server_guide
    for required in REQUIRED_EDIT_TOOLS:
        assert required in guide, f"registered guide must document {required}"
    # Disk guide is updated by register-mcp; embedded guide updates on rebuild. Both must stay usable.
    assert replies[-1]["error"]["code"] == -32602
print("PASS: installed stdio identity, both handshakes, required edit tools by name, discovery, guide")
print("SERVER", entry["command"])
print("TOOLS", ",".join(names))
