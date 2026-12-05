"""Rule pack switch gate, plus MCP read-only active pointer queries."""
from __future__ import annotations
import hashlib, json, subprocess, sys, tempfile
from pathlib import Path

def plan_switch(active, incoming, compile_ok):
    if not compile_ok:
        return {"ok": False, "error": {"code": "sql_compile_failed"}, "kept": active}
    if not incoming.get("digest") or not incoming.get("version"):
        return {"ok": False, "error": {"code": "bad_pack"}}
    nxt = dict(incoming)
    if isinstance(active, dict):
        nxt["previous"] = active
    return {"ok": True, "active": nxt, "switched": True}

def rpc(mcp: Path, arguments: dict):
    messages = [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                     "clientInfo": {"name": "rulepack", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {"name": "montaduo_update_status", "arguments": arguments}},
    ]
    proc = subprocess.run(
        [str(mcp)],
        input="\n".join(json.dumps({"jsonrpc": "2.0", **m}) for m in messages) + "\n",
        capture_output=True, text=True, encoding="utf-8", timeout=30,
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stdout={proc.stdout}")
    replies = [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
    return json.loads(next(r for r in replies if r.get("id") == 2)["result"]["content"][0]["text"])

def mcp_cases(mcp: Path):
    with tempfile.TemporaryDirectory(prefix="montaduo-rulepack-") as raw:
        root = Path(raw)
        missing = root / "missing-active.json"
        broken = root / "broken-active.json"
        present = root / "active.json"
        broken.write_text("{", encoding="utf-8")
        present.write_text(json.dumps({"skillId": "roughcut", "version": "0.2.0", "digest": "sha256:b"}), encoding="utf-8")
        before = hashlib.sha256(present.read_bytes()).hexdigest()
        empty = rpc(mcp, {"ruleActive": str(missing), "currentVersion": "1.0.0"})
        assert empty["rules"]["activeState"] == "empty" and empty["rules"]["active"] is None, empty
        bad = rpc(mcp, {"ruleActive": str(broken), "currentVersion": "1.0.0"})
        assert bad["rules"]["activeState"] == "unreadable" and bad["rules"]["error"]["code"] == "active_unreadable", bad
        ok = rpc(mcp, {"ruleActive": str(present), "currentVersion": "1.0.0"})
        assert ok["rules"]["activeState"] == "present" and ok["rules"]["active"]["version"] == "0.2.0", ok
        assert ok["writes"] is False
        assert hashlib.sha256(present.read_bytes()).hexdigest() == before
        none = rpc(mcp, {"currentVersion": "1.0.0"})
        assert none["rules"]["query"] == "channel_unconfigured", none
    return {"empty": True, "unreadable": True, "present": True, "hashUnchanged": True, "noWrite": True}

def main():
    a = {"version": "0.1.0", "digest": "sha256:a"}
    b = {"version": "0.2.0", "digest": "sha256:b"}
    assert plan_switch(a, b, False)["ok"] is False
    r = plan_switch(a, b, True)
    assert r["switched"] and r["active"]["previous"]["version"] == "0.1.0"
    report = {"pure": True}
    if len(sys.argv) > 1:
        report["mcp"] = mcp_cases(Path(sys.argv[1]))
    print(json.dumps({"ok": True, **report}, ensure_ascii=False))

if __name__ == "__main__":
    main()
