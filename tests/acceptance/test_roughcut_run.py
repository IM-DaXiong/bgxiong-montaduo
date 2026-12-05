"""Contract and lifecycle checks for rough-cut runs over MCP stdio."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-mcp")
ROOT = Path(__file__).resolve().parents[2]
SCHEMAS = ROOT / "contracts" / "roughcut" / "v1"


def rpc(messages, cwd=None):
    proc = subprocess.run(
        [str(MCP)],
        input="\n".join(json.dumps(dict(jsonrpc="2.0", **m), ensure_ascii=False) for m in messages) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=60,
        cwd=str(cwd) if cwd else None,
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stderr={proc.stderr} stdout={proc.stdout}")
    return [json.loads(s) for s in proc.stdout.splitlines() if s.strip()]


def payload(reply):
    return json.loads(reply["result"]["content"][0]["text"])


def validate_run(obj):
    required = {"runId", "projectId", "sequenceId", "status", "revision", "skill"}
    assert required <= set(obj), obj
    assert obj["status"] in {"running", "waiting", "stopping", "stopped", "completed", "failed"}
    assert {"skillId", "version", "digest"} <= set(obj["skill"])


def main():
    for name in ("run.schema.json", "event.schema.json", "sources.schema.json", "decisions.schema.json"):
        assert (SCHEMAS / name).is_file(), name
        json.loads((SCHEMAS / name).read_text(encoding="utf-8"))

    with tempfile.TemporaryDirectory(prefix="montaduo-run-") as raw:
        root = Path(raw)
        proj = root / "proj"
        other = root / "other"
        skill = {"skillId": "story-trailer-roughcut", "skillVersion": "0.0.1", "skillDigest": "sha256:test"}
        messages = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/list"},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(proj), "projectId": "run-p1", "name": "Run"}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **skill}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **skill}}},
            {"id": 6, "method": "tools/call", "params": {"name": "montaduo_run_observe",
                                                         "arguments": {"runId": "PLACEHOLDER",
                                                                       "observation": {"note": "view B 3-6s"}}}},
        ]
        # first pass without observe placeholder
        first = messages[:5]
        replies = rpc(first, cwd=MCP.parent)
        by_id = {r["id"]: r for r in replies if "id" in r}
        names = [t["name"] for t in by_id[2]["result"]["tools"]]
        for required in ("montaduo_run_start", "montaduo_run_status", "montaduo_run_observe",
                         "montaduo_run_stop", "montaduo_run_finish"):
            assert required in names, names
        created = payload(by_id[3])
        assert created["ok"]
        started = payload(by_id[4])
        assert started["ok"], started
        validate_run(started["run"])
        run_id = started["run"]["runId"]
        rev0 = started["run"]["revision"]

        # duplicate start must conflict
        dup = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **skill}}},
        ], cwd=MCP.parent)
        dup_body = payload({r["id"]: r for r in dup if "id" in r}[3])
        assert not dup_body.get("ok"), dup_body
        assert dup_body["error"]["code"] == "run_conflict"

        # observe does not bump revision
        obs = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_observe",
                                                         "arguments": {"runId": run_id, "observation": {"view": "B", "in": 3, "out": 6}}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_status",
                                                         "arguments": {"runId": run_id, "afterEventSeq": 0}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_project_status", "arguments": {}}},
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in obs if "id" in r}
        observed = payload(by[3])
        assert observed["ok"] and observed["revision"] == rev0, observed
        status = payload(by[4])
        assert status["ok"] and any(e["phase"] == "observe" for e in status["events"]), status
        assert payload(by[5])["revision"] == rev0

        # stop is idempotent
        stop1 = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in stop1 if "id" in r}
        s1 = payload(by[3]); s2 = payload(by[4])
        assert s1["ok"] and s1["run"]["status"] == "stopped"
        assert s2["ok"] and s2.get("idempotent") and s2["run"]["status"] == "stopped"
        refused = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {
                "runId": run_id,
                "batch": {
                    "requestId": "after-stop",
                    "projectId": "run-p1",
                    "sequenceId": "seq-1",
                    "expectedRevision": rev0,
                    "operations": [],
                },
            }}},
        ], cwd=MCP.parent)
        refused_body = payload({r["id"]: r for r in refused if "id" in r}[3])
        assert not refused_body.get("ok"), refused_body

        # other project can start independently; save-as reopen upgrades schema
        other_flow = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(other), "projectId": "run-p2", "name": "Other"}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **skill}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_finish",
                                                         "arguments": {"runId": "WILLSET"}}},
        ], cwd=MCP.parent)
        # fix finish with actual run id from start
        by = {r["id"]: r for r in other_flow if "id" in r}
        other_start = payload(by[3])
        assert other_start["ok"], other_start
        other_run = other_start["run"]["runId"]
        finish = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "roughcut-run", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(other)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_finish", "arguments": {"runId": other_run}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_save_as", "arguments": {"path": str(root / "copy")}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(root / "copy")}}},
            {"id": 6, "method": "tools/call", "params": {"name": "montaduo_run_status", "arguments": {"runId": other_run}}},
        ], cwd=MCP.parent)
        by = {r["id"]: r for r in finish if "id" in r}
        assert payload(by[3])["ok"] and payload(by[3])["run"]["status"] == "completed"
        assert payload(by[4])["ok"]
        copied = payload(by[6])
        assert copied["ok"] and copied["run"]["status"] == "completed"
        validate_run(copied["run"])

    print("PASS: roughcut run contracts, conflict, observe, stop idempotent, finish, save-as reopen")


if __name__ == "__main__":
    main()
