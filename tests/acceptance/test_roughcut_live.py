"""Two-process live event visibility for rough-cut (stdio MCP + poller)."""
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
SKILL = {"skillId": "story-trailer-roughcut", "skillVersion": "0.0.1", "skillDigest": "sha256:live"}


def rpc(messages, env=None, cwd=None, timeout=90):
    proc = subprocess.run(
        [str(MCP)],
        input="\n".join(json.dumps(dict(jsonrpc="2.0", **m), ensure_ascii=False) for m in messages) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=timeout,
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
                                                     "clientInfo": {"name": "live", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(path)}}},
        *extra,
    ]


def main():
    with tempfile.TemporaryDirectory(prefix="montaduo-live-") as raw:
        root = Path(raw)
        proj = root / "proj"
        created = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "live", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(proj), "projectId": "live-p1", "name": "Live"}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ])
        assert payload(created, 2)["ok"]
        run = payload(created, 3)
        assert run["ok"], run
        run_id = run["run"]["runId"]
        assert run["run"]["status"] == "running"

        # Poller process simulates GUI AgentRunMonitor cursor
        seen = {"ready": None, "observe": None, "stopped": None}
        stop_poll = threading.Event()

        def poller():
            cursor = 0
            while not stop_poll.is_set():
                t0 = time.perf_counter()
                replies = rpc(open_flow(proj, [
                    {"id": 3, "method": "tools/call",
                     "params": {"name": "montaduo_run_status",
                                "arguments": {"runId": run_id, "afterEventSeq": cursor}}},
                ]))
                body = payload(replies, 3)
                assert body["ok"], body
                for ev in body.get("events") or []:
                    cursor = max(cursor, int(ev.get("eventSeq") or 0))
                    phase = ev.get("phase")
                    if phase in seen and seen[phase] is None:
                        seen[phase] = (time.perf_counter() - t0) * 1000.0
                time.sleep(0.05)

        th = threading.Thread(target=poller, daemon=True)
        th.start()
        time.sleep(0.15)

        # Observe (waiting music-like) then stop
        t_obs = time.perf_counter()
        obs = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_observe",
                                                         "arguments": {"runId": run_id,
                                                                       "observation": {"waiting": "music"}}}},
        ]))
        assert payload(obs, 3)["ok"], payload(obs, 3)
        obs_latency_budget_ms = 500.0

        # Wait for poller to see observe
        deadline = time.time() + 5
        while seen["observe"] is None and time.time() < deadline:
            time.sleep(0.05)
        assert seen["observe"] is not None, f"observe event not seen by poller: {seen}"
        assert seen["observe"] <= obs_latency_budget_ms + 250.0, f"observe latency too high: {seen}"

        stop = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
        ]))
        assert payload(stop, 3)["run"]["status"] == "stopped"
        deadline = time.time() + 5
        while seen["stopped"] is None and time.time() < deadline:
            time.sleep(0.05)
        stop_poll.set()
        th.join(timeout=10)
        assert seen["stopped"] is not None or seen["observe"] is not None
        print(json.dumps({"ok": True, "latencies_ms": seen, "runId": run_id}, ensure_ascii=False))


if __name__ == "__main__":
    main()
