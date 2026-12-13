#!/usr/bin/env python3
"""CLI-level P3 edit operations: ripple/plain delete, trim, insert, reopen."""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(cli: Path, args: list[str], input_text: str | None = None) -> dict:
    proc = subprocess.run(
        [str(cli), *args],
        input=input_text,
        text=True,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        raise SystemExit(f"cli failed {args}: rc={proc.returncode}\n{proc.stdout}\n{proc.stderr}")
    return json.loads(proc.stdout)


def source(frames: int) -> dict:
    return {"pts": frames, "timeBase": {"num": 1, "den": 24}}


def main() -> int:
    repo = Path(__file__).resolve().parents[2]
    cli = Path(sys.argv[1]) if len(sys.argv) > 1 else repo / "build/windows-msvc-x64-release/montaduo-cli.exe"
    work = Path(tempfile.mkdtemp(prefix="montaduo-p3-edits-"))
    try:
        created = run(cli, ["create", str(work / "proj"), "p3", "P3 Edits"])
        assert created["ok"] and created["revision"] == 0
        dummy = work / "dummy.bin"
        dummy.write_bytes(b"media")
        meta = work / "av.json"
        meta.write_text('{"isCurrent": true, "alias": "fixture"}', encoding="utf-8")
        run(cli, ["import-asset", str(work / "proj"), "av-1", "fixture", str(dummy), str(meta)])
        opened = run(cli, ["open", str(work / "proj")])
        seq = run(cli, ["dump-sequence", str(work / "proj"), "seq-1"])
        project_id = opened.get("projectId") or seq.get("projectId") or "p3"
        def commit(ops, request, rev):
            payload = {
                "projectId": project_id,
                "sequenceId": "seq-1",
                "expectedRevision": rev,
                "requestId": request,
                "operations": ops,
            }
            return run(cli, ["commit", str(work / "proj"), "-"], input_text=json.dumps(payload))

        def ins(clip, begin, end):
            return {
                "op": "insertClip",
                "trackId": "V1",
                "clipId": clip,
                "assetVersionId": "av-1",
                "timeline": {"begin": begin, "end": end},
                "sourceStart": source(begin),
                "sourceEnd": source(end),
            }

        # Asset may be required by store; domain tests upsert first. Try commit, if asset is optional, fine.
        r = commit([ins("c1", 0, 10), ins("c2", 10, 20), ins("c3", 20, 30)], "seed", 0)
        if not r.get("ok"):
            print("seed failed (may need asset):", r)
            # Continue only if ok
            raise SystemExit(f"seed commit failed: {r}")
        assert r["revision"] == 1
        rip = commit([{"op": "rippleDeleteClip", "clipId": "c2"}], "ripple", 1)
        assert rip["ok"] and rip["revision"] == 2
        dumped = run(cli, ["dump-sequence", str(work / "proj"), "seq-1"])
        clips = {c["clipId"]: (c["timeline"]["begin"], c["timeline"]["end"]) for c in dumped["sequence"]["videoTracks"][0]["clips"]}
        assert "c2" not in clips
        assert clips["c1"] == (0, 10)
        assert clips["c3"] == (10, 20)
        # Reopen must retain ripple result.
        run(cli, ["open", str(work / "proj")])
        dumped = run(cli, ["dump-sequence", str(work / "proj"), "seq-1"])
        clips = {c["clipId"]: (c["timeline"]["begin"], c["timeline"]["end"]) for c in dumped["sequence"]["videoTracks"][0]["clips"]}
        assert clips["c3"] == (10, 20)
        def splice(action, b, e, prefix):
            return dict(op=action, timeline=dict(begin=b,end=e), tracks=[], splitPrefix=prefix)
        def ranges():
            seq = run(cli, ["dump-sequence",str(work / "proj")])["sequence"]
            return [(c["timeline"]["begin"],c["timeline"]["end"]) for c in seq["videoTracks"][0]["clips"]]
        push = splice("openSpace",5,9,"push")
        assert commit([push,ins("inside",5,9)],"push-insert",2)["ok"]
        assert ranges()==[(0,5),(5,9),(9,14),(14,24)]
        assert commit([splice("extractRange",5,9,"cut")],"extract",3)["ok"]
        assert ranges()==[(0,5),(5,10),(10,20)]
        assert commit([splice("openSpace",10,15,"open")],"open-gap",4)["ok"]
        assert commit([splice("closeGap",10,15,"close")],"close-gap",5)["ok"]
        assert ranges()==[(0,5),(5,10),(10,20)]
        keys=[dict(frame=20,opacity=.1,easing="smooth"),dict(frame=30,opacity=.9,gainDb=-6)]
        fx=dict(scale=1.1,rotationDeg=45,x=3,y=4,mirror=True,cropLeft=.2,keys=keys)
        cmd=dict(op="setTransform",clipId="c3",transform=fx)
        assert commit([cmd],"fx",6)["ok"]
        split=dict(op="splitClip",clipId="c3",atTimelineFrame=15,rightClipId="c4")
        undo=commit([split],"split-fx",7)["undoToken"]
        def visualClips():
            seq=run(cli,["dump-sequence",str(work / "proj")])["sequence"]
            return {c["clipId"]:c["transform"] for c in seq["videoTracks"][0]["clips"]}
        saved=visualClips()
        assert saved["c3"]==saved["c4"] and saved["c4"]["mirror"] and saved["c4"]["cropLeft"]==.2
        assert [k["frame"] for k in saved["c4"]["keys"]]==[20,30]
        assert saved["c4"]["keys"][1]["gainDb"]==-6
        assert run(cli,["undo",str(work / "proj"),undo,"undo-split-fx"])["ok"]
        restored=visualClips()
        assert "c4" not in restored and restored["c3"]==saved["c3"]
        print("PASS transform, keyframes, split and undo")
        print("PASS: CLI ripple delete, splice with insert, extract, close gap and reopen")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
