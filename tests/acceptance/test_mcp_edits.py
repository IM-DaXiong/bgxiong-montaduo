"""Drive MCP stdio write tools against the same ProjectStore used by the CLI."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-mcp")
CLI = Path(sys.argv[2] if len(sys.argv) > 2 else "montaduo-cli")
TB = {"num": 1, "den": 24}


def rpc(messages):
    proc = subprocess.run(
        [str(MCP)],
        input="\n".join(json.dumps(dict(jsonrpc="2.0", **m)) for m in messages) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=30,
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stderr={proc.stderr} stdout={proc.stdout}")
    return [json.loads(s) for s in proc.stdout.splitlines() if s.strip()]


def payload(reply):
    return json.loads(reply["result"]["content"][0]["text"])


def main():
    with tempfile.TemporaryDirectory(prefix="montaduo-mcp-") as raw:
        root = Path(raw)
        proj = root / "proj"
        media = root / "dummy.bin"
        media.write_bytes(b"montaduo-mcp-dummy")
        insert = {
            "requestId": "mcp-ins",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 0,
            "operations": [{
                "op": "insertClip",
                "trackId": "V1",
                "clipId": "clip-m",
                "assetVersionId": "av-1",
                "timeline": {"begin": 0, "end": 96},
                "sourceStart": {"pts": 0, "timeBase": TB},
                "sourceEnd": {"pts": 96, "timeBase": TB},
            }],
        }
        split = {
            "requestId": "mcp-split",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 1,
            "operations": [{"op": "splitClip", "clipId": "clip-m", "atTimelineFrame": 48, "rightClipId": "clip-m-b"}],
        }
        messages = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "mcp-edits", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/list"},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_connection_status", "arguments": {}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(proj), "projectId": "mcp-p1", "name": "MCP"}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_import_asset",
                                                         "arguments": {"assetVersionId": "av-1", "alias": "clip",
                                                                       "mediaPath": str(media), "keywords": "test"}}},
            {"id": 6, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": insert}}},
            {"id": 7, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": split}}},
            {"id": 8, "method": "tools/call", "params": {"name": "montaduo_dump_sequence", "arguments": {"sequenceId": "seq-1"}}},
        ]
        replies = rpc(messages)
        by_id = {r["id"]: r for r in replies}
        names = [t["name"] for t in by_id[2]["result"]["tools"]]
        assert names[0] == "montaduo_connection_status" and "montaduo_commit_edit" in names, names
        created = payload(by_id[4])
        assert created["ok"] and created["projectId"] == "mcp-p1", created
        committed = payload(by_id[6])
        assert committed["ok"] and committed["revision"] == 1, committed
        split_result = payload(by_id[7])
        assert split_result["ok"] and split_result["revision"] == 2, split_result
        dumped = payload(by_id[8])
        clips = [c for key in ("videoTracks", "audioTracks") for t in dumped["sequence"][key] for c in t.get("clips", [])]
        assert len(clips) == 2, dumped
        cli = subprocess.run([str(CLI), "open", str(proj)], capture_output=True, text=True, encoding="utf-8", timeout=15)
        assert cli.returncode == 0, cli.stderr
        status = json.loads(cli.stdout.strip().splitlines()[-1])
        assert status["revision"] == 2 and status["projectId"] == "mcp-p1", status
        preview_tool = next(t for t in by_id[2]["result"]["tools"] if t["name"] == "montaduo_preview_edit")
        batch_schema = preview_tool["inputSchema"]["properties"]["batch"]
        choices=batch_schema["properties"]["operations"]["items"]["oneOf"]
        ops={item["properties"]["op"]["const"] for item in choices}
        assert {"setCaptions","setClipMembership","openSpace","closeGap","extractRange","editTrack"} <= ops
        assert "projectId" in batch_schema["properties"] and "operations" in batch_schema["required"], batch_schema
        insert_schema = next(item for item in batch_schema["properties"]["operations"]["items"]["oneOf"] if item["properties"]["op"]["const"] == "insertClip")
        assert {"trackId", "clipId", "assetVersionId", "timeline", "sourceStart", "sourceEnd"} <= set(insert_schema["required"])
        conflict = {
            "requestId": "mcp-ins",
            "projectId": "mcp-p1",
            "sequenceId": "seq-1",
            "expectedRevision": 0,
            "operations": [{"op": "deleteClip", "clipId": "missing"}],
        }
        stale = dict(insert)
        stale["requestId"] = "mcp-stale"
        stale["expectedRevision"] = 0
        extra = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "mcp-edits", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "resources/read", "params": {"uri": "montaduo://contracts/roughcut/v1/edit-batch.schema.json"}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": conflict}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": stale}}},
            {"id": 6, "method": "tools/call", "params": {"name": "montaduo_project_status", "arguments": {}}},
        ])
        extra_by = {r["id"]: r for r in extra}
        assert "insertClip" in extra_by[3]["result"]["contents"][0]["text"]
        payload_conflict = payload(extra_by[4])
        assert payload_conflict["ok"] is False and payload_conflict["conflictCode"] == "request_payload_conflict", payload_conflict
        revision_conflict = payload(extra_by[5])
        assert revision_conflict["ok"] is False and revision_conflict["error"]["code"] == "revision_conflict", revision_conflict
        assert revision_conflict["error"]["expected"] == 0 and revision_conflict["error"]["actual"] == 2, revision_conflict
        assert payload(extra_by[6])["revision"] == 2
        print("PASS: MCP write tools share ProjectStore with CLI; split visible after reopen")


if __name__ == "__main__":
    main()
