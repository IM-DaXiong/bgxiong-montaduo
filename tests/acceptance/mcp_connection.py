"""Drive the server referenced by the user's installed MCP connection manifest."""
import json
import os
from pathlib import Path
import subprocess
import sys

REQUIRED_EDIT_TOOLS = (
    "manduo_create_project",
    "manduo_open_project",
    "manduo_import_asset",
    "manduo_preview_edit",
    "manduo_commit_edit",
    "manduo_dump_sequence",
)
REQUIRED_ROUGHCUT_TOOLS = (
    "manduo_import_canvas",
    "manduo_run_start",
    "manduo_run_status",
    "manduo_run_observe",
    "manduo_run_stop",
    "manduo_run_finish",
)


def run_register_self_test() -> None:
    """Probe stubs and Cursor-fragment behavior without touching the installed package."""
    import tempfile
    import textwrap
    root = Path(tempfile.mkdtemp(prefix="manduo-register-"))
    stub = root / "stub.py"
    stub.write_text(textwrap.dedent('''
        import json, os, sys
        mode = os.environ.get("MANDUO_STUB_MODE", "full")
        tools = [
            "manduo_connection_status",
            "manduo_create_project", "manduo_open_project", "manduo_import_asset",
            "manduo_preview_edit", "manduo_commit_edit", "manduo_dump_sequence",
        ]
        if mode == "old16":
            tools += ["manduo_project_status", "manduo_undo", "manduo_redo", "manduo_search",
                      "manduo_save_as", "manduo_capabilities", "manduo_list_analysis",
                      "manduo_detect_cuts", "manduo_apply_cuts"]
        elif mode == "full":
            tools += ["manduo_import_canvas", "manduo_run_start", "manduo_run_status",
                      "manduo_run_observe", "manduo_run_stop", "manduo_run_finish"]
        elif mode == "sleep":
            import time
            time.sleep(30)
        sys.stdin.read()
        if mode != "sleep":
            print(json.dumps({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"bgxiong-manduo"}}}))
            print(json.dumps({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name": name} for name in tools]}}))
    ''').strip() + "\n", encoding="utf-8")
    cmd = root / "stub.cmd"
    cmd.write_text('@echo off\r\npython "%~dp0stub.py"\r\n', encoding="ascii")
    guide = root / "guide.md"
    guide.write_text("bgxiong-manduo mcp-connect " + " ".join(REQUIRED_EDIT_TOOLS) + "\n", encoding="utf-8")
    script = Path(__file__).resolve().parents[2] / "scripts" / "register-mcp.ps1"
    def invoke(mode: str, extra: list[str], timeout: int = 30) -> subprocess.CompletedProcess:
        env = os.environ.copy()
        env["MANDUO_STUB_MODE"] = mode
        return subprocess.run(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
             "-Server", str(cmd), "-Guide", str(guide), *extra],
            capture_output=True, text=True, encoding="utf-8", errors="replace", env=env, timeout=timeout,
        )
    old = invoke("old16", ["-ProbeOnly"])
    assert old.returncode != 0, old.stdout + old.stderr
    assert "MissingRoughCut" in (old.stderr + old.stdout)
    assert "manduo_run_start" in (old.stderr + old.stdout)
    assert "BaseEditComplete: True" in (old.stderr + old.stdout)
    full = invoke("full", ["-ProbeOnly"])
    assert full.returncode == 0, full.stderr
    assert "full-roughcut" in full.stdout
    cursor = root / "cursor.json"
    cursor.write_text(json.dumps({"mcpServers": {"other": {"command": "creator"}}, "keep": True}), encoding="utf-8")
    diff = invoke("full", ["-CursorConfig", str(cursor), "-ProbeOnly"])
    assert diff.returncode != 0 and "CURSOR_DIFF" in (diff.stdout + diff.stderr)
    original = cursor.read_text(encoding="utf-8")
    assert "creator" in original and "bgxiong-manduo" not in original
    applied = invoke("full", ["-CursorConfig", str(cursor), "-ApplyCursor", "-ProbeOnly"])
    assert applied.returncode == 0, applied.stderr
    merged = json.loads(cursor.read_text(encoding="utf-8"))
    assert "other" in merged["mcpServers"] and merged["keep"] is True
    assert "bgxiong-manduo" in merged["mcpServers"]
    again = invoke("full", ["-CursorConfig", str(cursor), "-ApplyCursor", "-ProbeOnly"])
    assert "CURSOR_UNCHANGED" in (again.stdout + again.stderr)
    bad = root / "bad.json"
    bad.write_text("{", encoding="utf-8")
    broken = invoke("full", ["-CursorConfig", str(bad), "-ApplyCursor", "-ProbeOnly"])
    assert broken.returncode != 0 and bad.read_text(encoding="utf-8") == "{"
    print("PASS: register probe rejects an old tool list, accepts a full list, and merges one Cursor entry")


if "--self-test" in sys.argv:
    run_register_self_test()
    raise SystemExit(0)

directory = (Path(sys.argv[1]) if len(sys.argv) > 1 else
             Path(os.environ["LOCALAPPDATA"]) / "BGXiong/Manduo/mcp-connect")
manifest = json.loads((directory / "mcp.json").read_text(encoding="utf-8"))
entry = manifest["mcpServers"]["bgxiong-manduo"]
guide = (directory / "接入说明.md").read_text(encoding="utf-8").strip()
command = [entry["command"], *entry.get("args", [])]
cwd = entry.get("cwd") or str(Path(entry["command"]).resolve().parent)
meta = manifest.get("manduo") or {}

for version in ("2025-11-25", "2025-06-18"):
    messages = [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": version, "capabilities": {},
                                                     "clientInfo": {"name": "connection-acceptance", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/list"},
        {"id": 3, "method": "tools/call", "params": {"name": "manduo_connection_status", "arguments": {}}},
        {"id": 4, "method": "resources/list"},
        {"id": 5, "method": "resources/read", "params": {"uri":"manduo://docs/connect"}},
        {"id": 6, "method": "tools/call", "params": {"name": "unknown"}},
    ]
    lines = (json.dumps(dict(jsonrpc="2.0", **m)) for m in messages)
    proc = subprocess.run(command, input="\n".join(lines)+"\n",
                          capture_output=True, encoding="utf-8", timeout=20, check=True, cwd=cwd)
    replies = [json.loads(s) for s in proc.stdout.splitlines()]
    assert [r["id"] for r in replies] == list(range(1,7))
    init, catalog, call, resources, read = [r["result"] for r in replies[:5]]
    assert init["serverInfo"]["name"] == "bgxiong-manduo" and init["protocolVersion"] == version
    names = [t["name"] for t in catalog["tools"]]
    assert "manduo_connection_status" in names and names[0] == "manduo_connection_status"
    missing = [name for name in (*REQUIRED_EDIT_TOOLS, *REQUIRED_ROUGHCUT_TOOLS) if name not in names]
    assert not missing, (
        f"registered MCP is missing edit tools {missing}; got {names}. "
        f"packageRoot={meta.get('packageRoot')!r} server={entry['command']!r}. "
        "Re-run scripts/register-mcp.ps1 against the current complete development package."
    )
    assert json.loads(call["content"][0]["text"])["scope"] == "connection-discovery"
    assert resources["resources"][0]["uri"] == "manduo://docs/connect"
    server_guide = read["contents"][0]["text"].strip()
    assert server_guide and "bgxiong-manduo" in server_guide and "mcp-connect" in server_guide
    for required in REQUIRED_EDIT_TOOLS:
        assert required in guide, f"registered guide must document {required}"
    # Disk guide is updated by register-mcp; embedded guide updates on rebuild. Both must stay usable.
    assert replies[-1]["error"]["code"] == -32602
print("PASS: installed stdio identity, both handshakes, required edit tools by name, discovery, guide")
print("SERVER", entry["command"])
print("TOOLS", ",".join(names))
