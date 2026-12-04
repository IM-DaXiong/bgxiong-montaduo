#!/usr/bin/env python3
"""Headless CLI acceptance for P1 edit transactions and P2 search."""
from __future__ import annotations
import json, os, shutil, subprocess, sys, tempfile
from pathlib import Path

def run(cli: Path, args: list[str], input_text: str | None = None) -> dict:
    completed = subprocess.run(
        [str(cli), *args], input=input_text, text=True, capture_output=True, check=False
    )
    if completed.returncode not in (0, 3):
        raise AssertionError(f"{args} exited {completed.returncode}: {completed.stdout}\n{completed.stderr}")
    return json.loads(completed.stdout)

def main() -> int:
    cli = Path(sys.argv[1])
    work = Path(tempfile.mkdtemp(prefix="montaduo-cli-"))
    try:
        created = run(cli, ["create", str(work / "proj"), "demo", "Demo"])
        assert created["ok"] and created["revision"] == 0
        source_start = {"pts": 0, "timeBase": {"num": 1, "den": 24}}
        def src(a, b):
            return {"pts": a, "timeBase": {"num": 1, "den": 24}}, {"pts": b, "timeBase": {"num": 1, "den": 24}}
        # Import two same-named assets as distinct versions (current vs history).
        meta_current = work / "cur.json"
        meta_history = work / "hist.json"
        meta_current.write_text(json.dumps({"mood": "压抑", "prompt": "current unique token alpha", "isCurrent": True, "keywords": "dusk"}), encoding="utf-8")
        meta_history.write_text(json.dumps({"mood": "明快", "prompt": "history unique token beta", "isCurrent": False, "keywords": "dawn"}), encoding="utf-8")
        dummy = work / "dummy.bin"
        dummy.write_bytes(b"media")
        run(cli, ["import-asset", str(work / "proj"), "av-current", "同名镜头", str(dummy), str(meta_current)])
        run(cli, ["import-asset", str(work / "proj"), "av-history", "同名镜头", str(dummy), str(meta_history)])
        s0, e0 = src(192, 288)
        batch = {
            "projectId": "demo",
            "sequenceId": "seq-1",
            "expectedRevision": 0,
            "requestId": "roughcut-07",
            "operations": [{
                "op": "insertClip",
                "trackId": "V1",
                "clipId": "clip-7",
                "assetVersionId": "av-current",
                "timeline": {"begin": 192, "end": 288},
                "sourceStart": s0,
                "sourceEnd": e0,
            }],
        }
        preview = run(cli, ["preview", str(work / "proj"), "-"], input_text=json.dumps(batch))
        assert preview["ok"] and preview["revision"] == 0
        first = run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(batch))
        assert first["ok"] and first["revision"] == 1
        again = run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(batch))
        assert again["ok"] and again["revision"] == 1
        # Conflicting payload with the same request id.
        conflict_batch = json.loads(json.dumps(batch))
        conflict_batch["operations"][0]["timeline"] = {"begin": 0, "end": 24}
        conflict = run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(conflict_batch))
        assert not conflict["ok"] and conflict.get("conflictCode") == "request_payload_conflict"
        split = {
            "projectId": "demo",
            "sequenceId": "seq-1",
            "expectedRevision": 1,
            "requestId": "roughcut-07-split",
            "operations": [{"op": "splitClip", "clipId": "clip-7", "atTimelineFrame": 240, "rightClipId": "clip-7b"}],
        }
        split_result = run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(split))
        assert split_result["ok"] and split_result["revision"] == 2
        dumped = run(cli, ["dump-sequence", str(work / "proj"), "seq-1"])
        clips = dumped["sequence"]["videoTracks"][0]["clips"]
        ranges = {c["clipId"]: (c["timeline"]["begin"], c["timeline"]["end"]) for c in clips}
        assert ranges["clip-7"] == (192, 240)
        assert ranges["clip-7b"] == (240, 288)
        # Reopen
        reopened = run(cli, ["open", str(work / "proj")])
        assert reopened["revision"] == 2
        # Stale revision is rejected and does not increment.
        stale = json.loads(json.dumps(split))
        stale["requestId"] = "stale"
        stale["expectedRevision"] = 1
        stale_result = run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(stale))
        assert not stale_result["ok"]
        assert run(cli, ["open", str(work / "proj")])["revision"] == 2
        # Search: two-character Chinese mood, history-only prompt, current-only prompt.
        mood = run(cli, ["search", str(work / "proj"), "压抑", "all"])
        assert any(h["assetVersionId"] == "av-current" for h in mood["hits"])
        hist = run(cli, ["search", str(work / "proj"), "beta", "history"])
        assert any(h["assetVersionId"] == "av-history" for h in hist["hits"])
        cur = run(cli, ["search", str(work / "proj"), "alpha", "current"])
        assert any(h["assetVersionId"] == "av-current" for h in cur["hits"])
        print("PASS: CLI create, preview, idempotent commit, payload conflict, split, reopen, stale revision, search")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)

if __name__ == "__main__":
    raise SystemExit(main())
