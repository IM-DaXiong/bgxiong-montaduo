"""P1 self-tests: undo/redo, save-as, two-client contention, crash recovery."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

CLI = Path(sys.argv[1] if len(sys.argv) > 1 else "manduo-cli")
TB = {"num": 1, "den": 24}


def run(args, env=None, check=True, timeout=30):
    completed = subprocess.run(
        [str(CLI), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        env=env,
        timeout=timeout,
    )
    if check and completed.returncode != 0:
        raise AssertionError(
            f"cmd {args} exit={completed.returncode}\nstdout={completed.stdout}\nstderr={completed.stderr}"
        )
    body = completed.stdout.strip().splitlines()[-1] if completed.stdout.strip() else "{}"
    return completed.returncode, json.loads(body)


def batch(request_id, project_id, revision, operations):
    return {
        "requestId": request_id,
        "projectId": project_id,
        "sequenceId": "seq-1",
        "expectedRevision": revision,
        "operations": operations,
    }


def write_json(path: Path, obj) -> Path:
    path.write_text(json.dumps(obj, ensure_ascii=False), encoding="utf-8")
    return path


def st(pts):
    return {"pts": pts, "timeBase": TB}


def insert_op(clip_id="clip-1", begin=0, end=192, track="V1", asset="av-primary"):
    return {
        "op": "insertClip",
        "trackId": track,
        "clipId": clip_id,
        "assetVersionId": asset,
        "timeline": {"begin": begin, "end": end},
        "sourceStart": st(begin),
        "sourceEnd": st(end),
    }


def split_op(clip_id, at, right):
    return {"op": "splitClip", "clipId": clip_id, "atTimelineFrame": at, "rightClipId": right}


def lock_op(track_id, locked):
    return {"op": "setTrackLock", "trackId": track_id, "locked": locked}


def all_clips(sequence):
    clips = []
    for key in ("videoTracks", "audioTracks"):
        for track in sequence.get(key, []):
            clips.extend(track.get("clips", []))
    return clips


def main():
    with tempfile.TemporaryDirectory(prefix="manduo-p1-") as raw:
        root = Path(raw)
        proj = root / "proj"
        proj.mkdir()
        created = run(["create", str(proj), "p1-resilience", "Resilience", "24", "1"])[1]
        assert created["ok"] and created["revision"] == 0
        project_id = created["projectId"]
        fixture = Path(__file__).resolve().parents[1] / "fixtures" / "media" / "p0_1080p24_longgop.mp4"
        if not fixture.exists():
            fixture = root / "dummy.bin"
            fixture.write_bytes(b"manduo-dummy-media")
        run(["import-asset", str(proj), "av-primary", "primary", str(fixture), json.dumps({"keywords": "gate"})])

        ins = run(["commit", str(proj), str(write_json(root / "insert.json", batch("req-insert", project_id, 0, [insert_op()])))])[1]
        assert ins["ok"] and ins["revision"] == 1, ins

        dumped = run(["dump-sequence", str(proj), "seq-1"])[1]["sequence"]
        clips = all_clips(dumped)
        assert clips, dumped
        clip_id = clips[0]["clipId"]
        mid = (clips[0]["timeline"]["begin"] + clips[0]["timeline"]["end"]) // 2
        spl = run(["commit", str(proj), str(write_json(root / "split.json", batch("req-split", project_id, 1, [split_op(clip_id, mid, clip_id + "-b")])))])[1]
        assert spl["ok"] and spl["revision"] == 2, spl
        token = spl["undoToken"]
        assert len(all_clips(run(["dump-sequence", str(proj), "seq-1"])[1]["sequence"])) == 2

        und = run(["undo", str(proj), token, "req-undo-1"])[1]
        assert und["ok"], und
        assert len(all_clips(run(["dump-sequence", str(proj), "seq-1"])[1]["sequence"])) == 1
        red = run(["redo", str(proj), token, "req-redo-1"])[1]
        assert red["ok"], red
        assert len(all_clips(run(["dump-sequence", str(proj), "seq-1"])[1]["sequence"])) == 2
        print("PASS: CLI undo/redo round-trip")

        dest = root / "copy"
        saved = run(["save-as", str(proj), str(dest)])[1]
        assert saved["ok"] and saved["originalUnchanged"] is True, saved
        orig_db = proj / "project.manduo"
        dest_db = dest / "project.manduo"
        assert dest_db.exists()
        orig_rev = run(["open", str(proj)])[1]["revision"]
        dest_rev_before = run(["open", str(dest)])[1]["revision"]
        assert dest_rev_before == orig_rev
        after = run(["commit", str(proj), str(write_json(root / "after-saveas.json", batch(
            "req-after-saveas", project_id, orig_rev, [lock_op("V2", True)]
        )))])[1]
        assert after["ok"], after
        dest_status = run(["open", str(dest)])[1]
        orig_status = run(["open", str(proj)])[1]
        assert dest_status["revision"] == dest_rev_before
        assert orig_status["revision"] == dest_rev_before + 1
        # writing the copy must not change the original
        run(["commit", str(dest), str(write_json(root / "copy-edit.json", batch(
            "req-copy-edit", project_id, dest_status["revision"], [lock_op("A1", True)]
        )))])
        orig_after_copy_edit = run(["open", str(proj)])[1]
        assert orig_after_copy_edit["revision"] == orig_status["revision"]
        print("PASS: save-as leaves original in place and diverges on later commits")

        current = run(["open", str(proj)])[1]["revision"]
        write_json(root / "race-a.json", batch("req-race-a", project_id, current, [lock_op("A2", True)]))
        write_json(root / "race-b.json", batch("req-race-b", project_id, current, [lock_op("A3", True)]))
        pa = subprocess.Popen([str(CLI), "commit", str(proj), str(root / "race-a.json")], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        pb = subprocess.Popen([str(CLI), "commit", str(proj), str(root / "race-b.json")], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        out_a, err_a = pa.communicate(timeout=30)
        out_b, err_b = pb.communicate(timeout=30)
        ja = json.loads(out_a.strip().splitlines()[-1])
        jb = json.loads(out_b.strip().splitlines()[-1])
        ok_count = sum(1 for x in (ja, jb) if x.get("ok"))
        conflict_count = sum(1 for x in (ja, jb) if x.get("conflictCode") == "revision_conflict" or (x.get("error") or {}).get("code") == "revision_conflict")
        assert ok_count == 1 and conflict_count == 1, (ja, jb, err_a, err_b)
        print("PASS: two-client revision conflict")

        crash_proj = root / "crash"
        crash_proj.mkdir()
        run(["create", str(crash_proj), "p1-crash", "Crash", "24", "1"])
        run(["import-asset", str(crash_proj), "av-primary", "primary", str(fixture)])
        run(["commit", str(crash_proj), str(write_json(root / "crash-insert.json", batch(
            "crash-insert", "p1-crash", 0, [insert_op("clip-c", 0, 96)]
        )))])
        before = run(["open", str(crash_proj)])[1]
        assert before["revision"] == 1
        env = os.environ.copy()
        env["MANDUO_TEST_CRASH"] = "before_commit"
        code, body = run(
            ["commit", str(crash_proj), str(write_json(root / "crash-split.json", batch(
                "crash-split", "p1-crash", 1, [split_op("clip-c", 48, "clip-c-b")]
            )))],
            env=env,
            check=False,
        )
        assert code != 0, body
        recovered = run(["open", str(crash_proj)])[1]
        assert recovered["revision"] == 1, recovered
        dumped = run(["dump-sequence", str(crash_proj), "seq-1"])[1]["sequence"]
        assert len(all_clips(dumped)) == 1, dumped
        done = run(["commit", str(crash_proj), str(write_json(root / "crash-split-ok.json", batch(
            "crash-split-complete", "p1-crash", 1, [split_op("clip-c", 48, "clip-c-b")]
        )))])[1]
        assert done["ok"] and done["revision"] == 2
        recovered2 = run(["open", str(crash_proj)])[1]
        assert recovered2["revision"] == 2
        assert len(all_clips(run(["dump-sequence", str(crash_proj), "seq-1"])[1]["sequence"])) == 2
        print("PASS: crash recovery restores complete old or new state, never a torn split")

    print("PASS: P1 resilience (undo/redo, save-as, contention, crash)")


if __name__ == "__main__":
    main()
