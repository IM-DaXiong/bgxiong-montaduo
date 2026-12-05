"""Import canvas/story snapshot: stable id merge + missing media report."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

MCP = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-mcp")


def rpc(messages):
    proc = subprocess.run(
        [str(MCP)],
        input="\n".join(json.dumps(dict(jsonrpc="2.0", **m), ensure_ascii=False) for m in messages) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=90,
        cwd=str(MCP.parent),
        env=os.environ.copy(),
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stderr={proc.stderr[-1000:]}")
    return [json.loads(s) for s in proc.stdout.splitlines() if s.strip()]


def payload(replies, id_):
    by = {r["id"]: r for r in replies if "id" in r}
    return json.loads(by[id_]["result"]["content"][0]["text"])


def main():
    with tempfile.TemporaryDirectory(prefix="montaduo-story-src-") as raw:
        root = Path(raw)
        proj = root / "proj"
        media = root / "有中文" / "clip.mp4"
        media.parent.mkdir(parents=True)
        media.write_bytes(b"\x00\x00\x00\x18ftypmp42" + b"\x00" * 64)
        snap = {
            "schemaVersion": 1,
            "projectId": "story-proj",
            "name": "建国",
            "canvasKind": "segment",
            "canvasId": "ws-1",
            "episodeId": "ep-1",
            "versions": [
                {
                    "assetVersionId": "av-stable-1",
                    "sourceNodeId": "node-a",
                    "alias": "镜1",
                    "isCurrent": True,
                    "shotIndex": 1,
                    "mediaPath": str(media),
                    "available": True,
                },
                {
                    "assetVersionId": "av-missing-1",
                    "sourceNodeId": "node-b",
                    "alias": "缺文件",
                    "isCurrent": True,
                    "shotIndex": 2,
                    "mediaPath": str(root / "nope.mp4"),
                    "available": False,
                },
            ],
            "unavailable": [{"assetVersionId": "av-missing-1", "reason": "media_file_missing"}],
        }
        created = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "story-src", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_create_project",
                                                         "arguments": {"path": str(proj), "projectId": "story-p1", "name": "Story"}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_import_canvas",
                                                         "arguments": {"snapshot": snap, "refreshCurrent": True}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_import_canvas",
                                                         "arguments": {"snapshot": snap, "refreshCurrent": True}}},
        ])
        assert payload(created, 2)["ok"]
        r1 = payload(created, 3)
        assert r1["ok"] and r1["imported"] == 2, r1
        assert r1["missingMedia"] >= 1, r1
        r2 = payload(created, 4)
        assert r2["imported"] == 2
        partial = json.loads(json.dumps(snap))
        partial["partial"] = True
        partial["page"] = 1
        refused = rpc([
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                         "clientInfo": {"name": "story-src", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_import_canvas",
                                                         "arguments": {"snapshot": partial, "refreshCurrent": True}}},
        ])
        denied = payload(refused, 3)
        assert denied["ok"] is False and denied["code"] == "partial_snapshot_cannot_refresh", denied
        print(json.dumps({"ok": True, "first": r1, "second": r2, "partial": denied["code"]}, ensure_ascii=False))


if __name__ == "__main__":
    main()
