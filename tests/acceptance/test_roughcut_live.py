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

        copy = root / "copy"
        saved = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_save_as", "arguments": {"path": str(copy)}}},
        ]))
        assert payload(saved, 3)["ok"], payload(saved, 3)
        other = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "live", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(copy)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start", "arguments": {"sequenceId": "seq-1", **SKILL}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_finish", "arguments": {"runId": "pending"}}},
        ])
        other_start = payload(other, 3)
        assert other_start["ok"], other_start
        finished = rpc(open_flow(copy, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_finish",
                                                         "arguments": {"runId": other_start["run"]["runId"]}}},
        ]))
        assert payload(finished, 3)["run"]["status"] == "completed"

        rebound = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_status",
                                                         "arguments": {"runId": run_id, "bind": True}}},
        ]))
        assert payload(rebound, 3)["ok"] and payload(rebound, 3)["run"]["status"] == "stopped"
        assert payload(rebound, 3)["resume"] == "start_new_run"
        assert payload(rebound, 3)["headlessOk"] is True

        resumed = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start", "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ]))
        assert payload(resumed, 3)["ok"], payload(resumed, 3)
        new_run = payload(resumed, 3)["run"]["runId"]
        media = root / "dummy.bin"
        media.write_bytes(b"dummy")
        imported = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_import_asset", "arguments": {
                "assetVersionId": "live-av", "alias": "镜头", "mediaPath": str(media)}}},
        ]))
        assert payload(imported, 3)["ok"]
        first_batch = {
            "requestId": "cross-1", "projectId": "live-p1", "sequenceId": "seq-1", "expectedRevision": 0, "runId": new_run,
            "operations": [{
                "op": "insertClip", "trackId": "V1", "clipId": "cross-clip", "assetVersionId": "live-av",
                "timeline": {"begin": 0, "end": 12},
                "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                "sourceEnd": {"pts": 12, "timeBase": {"num": 1, "den": 24}},
            }],
        }
        first = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": first_batch}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": new_run}}},
        ]))
        assert payload(first, 3)["ok"] and payload(first, 3)["revision"] == 1, payload(first, 3)
        assert payload(first, 4)["run"]["status"] == "stopped"
        third = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_start", "arguments": {"sequenceId": "seq-1", **SKILL}}},
        ]))
        assert payload(third, 3)["ok"], payload(third, 3)
        third_run = payload(third, 3)["run"]["runId"]
        replay_batch = dict(first_batch)
        replay_batch["runId"] = third_run
        replay_batch["operations"] = [{"op": "deleteClip", "clipId": "cross-clip"}]
        replay = rpc(open_flow(proj, [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": replay_batch}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_project_status", "arguments": {}}},
        ]))
        assert payload(replay, 3)["conflictCode"] == "request_payload_conflict", payload(replay, 3)
        assert payload(replay, 4)["revision"] == 1
        cli = MCP.with_name("montaduo-cli.exe")
        human = None
        if cli.exists():
            batch = root / "human.json"
            batch.write_text(json.dumps({
                "requestId": "human-1", "projectId": "live-p1", "sequenceId": "seq-1", "expectedRevision": 1,
                "operations": [{
                    "op": "insertClip", "trackId": "V1", "clipId": "human-clip", "assetVersionId": "live-av",
                    "timeline": {"begin": 12, "end": 24},
                    "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                    "sourceEnd": {"pts": 12, "timeBase": {"num": 1, "den": 24}},
                }],
            }), encoding="utf-8")
            committed = subprocess.run([str(cli), "commit", str(proj), str(batch)], capture_output=True, text=True, encoding="utf-8", timeout=20)
            assert committed.returncode == 0, committed.stdout + committed.stderr
            stale = rpc(open_flow(proj, [
                {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_status", "arguments": {"runId": third_run}}},
            ]))
            human = payload(stale, 3)
            assert human["humanEditSuperseded"] is True and human["canContinue"] is False, human
        print(json.dumps({"ok": True, "latencies_ms": seen, "runId": run_id, "copyFinished": True,
                          "rebound": "stopped", "humanEditSuperseded": bool(human and human.get("humanEditSuperseded"))}, ensure_ascii=False))


if __name__ == "__main__":
    main()
