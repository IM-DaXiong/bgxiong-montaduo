"""Cross-process stop vs commit races for rough-cut runs."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-mcp")
SKILL = {"skillId": "story-trailer-roughcut", "skillVersion": "0.0.1", "skillDigest": "sha256:stop"}


def rpc(messages, env=None, cwd=None):
    proc = subprocess.run(
        [str(MCP)],
        input="\n".join(json.dumps(dict(jsonrpc="2.0", **m), ensure_ascii=False) for m in messages) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=90,
        cwd=str(cwd or MCP.parent),
        env=env or os.environ.copy(),
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stderr={proc.stderr[-1000:]} stdout={proc.stdout[-1000:]}")
    return [json.loads(s) for s in proc.stdout.splitlines() if s.strip()]


def payload(replies, id_):
    by = {r["id"]: r for r in replies if "id" in r}
    return json.loads(by[id_]["result"]["content"][0]["text"])


def open_flow(path, extra):
    return [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                     "clientInfo": {"name": "stop-race", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(path)}}},
        *extra,
    ]


def main():
    with tempfile.TemporaryDirectory(prefix="montaduo-stop-") as raw:
        root = Path(raw)
        proj = root / "proj"
        # create + start
        created = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "stop-race", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(proj), "projectId": "stop-p1", "name": "Stop"}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ])
        assert payload(created, 2)["ok"]
        run = payload(created, 3)
        assert run["ok"], run
        run_id = run["run"]["runId"]
        rev = run["run"]["revision"]

        # Double stop idempotent
        stop = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
        ]))
        assert payload(stop, 3)["run"]["status"] == "stopped"
        assert payload(stop, 4).get("idempotent")

        # New run for races
        started = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ]))
        run_id = payload(started, 3)["run"]["runId"]
        rev = payload(started, 3)["run"]["revision"]

        barrier_commit = root / "go-commit"
        barrier_stop = root / "go-stop"
        results = {}

        def do_commit():
            env = os.environ.copy()
            env["MONTADUO_ROUGHCUT_COMMIT_BARRIER"] = str(barrier_commit)
            batch = {
                "requestId": "race-commit",
                "projectId": "stop-p1",
                "sequenceId": "seq-1",
                "expectedRevision": rev,
                "runId": run_id,
                "operations": [],
            }
            replies = rpc(open_flow(proj, [
                {"id": 3, "method": "tools/call", "params": {"name": "montaduo_commit_edit",
                                                             "arguments": {"runId": run_id, "batch": batch}}},
            ]), env=env)
            results["commit"] = payload(replies, 3)

        def do_stop():
            env = os.environ.copy()
            env["MONTADUO_ROUGHCUT_STOP_BARRIER"] = str(barrier_stop)
            replies = rpc(open_flow(proj, [
                {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
            ]), env=env)
            results["stop"] = payload(replies, 3)

        # Case A: stop wins
        t1 = threading.Thread(target=do_commit)
        t2 = threading.Thread(target=do_stop)
        t1.start(); t2.start()
        time.sleep(0.3)
        barrier_stop.write_text("go", encoding="utf-8")
        time.sleep(0.2)
        barrier_commit.write_text("go", encoding="utf-8")
        t1.join(); t2.join()
        assert results["stop"]["ok"] and results["stop"]["run"]["status"] == "stopped", results
        assert not results["commit"].get("ok"), results
        assert results["commit"].get("error", {}).get("code") in {"run_not_writable", "exception"} or \
               results["commit"].get("code") == "exception" or \
               (results["commit"].get("ok") is False), results["commit"]

        # Case B: commit wins then stop
        barrier_commit.unlink(missing_ok=True)
        barrier_stop.unlink(missing_ok=True)
        started = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ]))
        run_id = payload(started, 3)["run"]["runId"]
        rev = payload(started, 3)["run"]["revision"]
        results.clear()
        t1 = threading.Thread(target=do_commit)
        t2 = threading.Thread(target=do_stop)
        t1.start(); t2.start()
        time.sleep(0.3)
        barrier_commit.write_text("go", encoding="utf-8")
        time.sleep(0.2)
        barrier_stop.write_text("go", encoding="utf-8")
        t1.join(); t2.join()
        assert results["commit"].get("ok"), results
        assert results["stop"]["ok"] and results["stop"]["run"]["status"] == "stopped", results

        # Late commit after stop still refused; status idempotent
        late = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {
                "runId": run_id,
                "batch": {"requestId": "late", "projectId": "stop-p1", "sequenceId": "seq-1",
                          "expectedRevision": results["commit"]["revision"], "operations": []},
            }}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
        ]))
        assert not payload(late, 3).get("ok")
        assert payload(late, 4).get("idempotent")

    print("PASS: roughcut stop races, idempotent stop, late commit refused")


if __name__ == "__main__":
    main()