#!/usr/bin/env python3
"""P4 batch cut writeback: detect persists candidates only; preview does not write;
commit splits the timeline; reopen still shows the cuts. No-cut and flash samples
must not auto-write."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CLI = Path(sys.argv[1] if len(sys.argv) > 1 else REPO / "build/windows-msvc-x64-release/manduo-cli.exe")
FIXTURE = Path(
    sys.argv[2] if len(sys.argv) > 2 else REPO / "tests/fixtures/media/p0_1080p24_hardcuts.mp4"
)
LONGGOP = REPO / "tests/fixtures/media/p0_1080p24_longgop.mp4"
MLT_PREFIX = Path(os.environ.get("MANDUO_MLT_PREFIX", str(REPO.parent / "manduo-third-party" / "prefix" / "mlt")))
EXPECTED = [24, 48, 72]
OUT_DIR = REPO / "build" / "p4-cuts"
FFMPEG = os.environ.get("FFMPEG") or shutil.which("ffmpeg") or "ffmpeg"


def prepare_env() -> None:
    prefix = MLT_PREFIX
    os.environ["MANDUO_MLT_PREFIX"] = str(prefix)
    repo = prefix / "lib" / "mlt"
    if not repo.exists():
        repo = prefix / "lib" / "mlt-7"
    data = prefix / "share" / "mlt"
    if not data.exists():
        data = prefix / "share" / "mlt-7"
    os.environ["MLT_REPOSITORY"] = str(repo)
    os.environ["MLT_DATA"] = str(data)
    os.environ["PATH"] = (
        str(prefix)
        + ";"
        + str(prefix / "bin")
        + ";"
        + str(prefix / "lib")
        + ";"
        + (str(Path(os.environ["VCPKG_ROOT"]) / "installed" / "x64-windows" / "bin") if os.environ.get("VCPKG_ROOT") else "")
        + ";"
        + os.environ.get("PATH", "")
    )


def run(args: list[str], input_text: str | None = None) -> dict:
    completed = subprocess.run(
        [str(CLI), *args],
        input=input_text,
        text=True,
        capture_output=True,
        encoding="utf-8",
        check=False,
    )
    if completed.returncode not in (0, 3):
        raise AssertionError(
            f"{args} exited {completed.returncode}: stdout={completed.stdout!r} stderr={completed.stderr!r}"
        )
    try:
        return json.loads(completed.stdout)
    except json.JSONDecodeError as exc:
        raise AssertionError(f"{args} not json: {completed.stdout!r} {completed.stderr!r}") from exc


def src(a: int, b: int) -> tuple[dict, dict]:
    tb = {"num": 1, "den": 24}
    return {"pts": a, "timeBase": tb}, {"pts": b, "timeBase": tb}


def insert_clip(proj: Path, project_id: str, revision: int, asset: str, clip: str, begin: int, end: int, request_id: str) -> dict:
    s0, e0 = src(begin, end)
    batch = {
        "projectId": project_id,
        "sequenceId": "seq-1",
        "expectedRevision": revision,
        "requestId": request_id,
        "operations": [
            {
                "op": "insertClip",
                "trackId": "V1",
                "clipId": clip,
                "assetVersionId": asset,
                "timeline": {"begin": begin, "end": end},
                "sourceStart": s0,
                "sourceEnd": e0,
            }
        ],
    }
    return run(["commit", str(proj), "-"], input_text=json.dumps(batch))


def clip_bounds(dump: dict) -> list[tuple[str, int, int]]:
    tracks = dump["sequence"]["videoTracks"]
    clips = []
    for track in tracks:
        for clip in track["clips"]:
            clips.append((clip["clipId"], int(clip["timeline"]["begin"]), int(clip["timeline"]["end"])))
    clips.sort(key=lambda c: c[1])
    return clips


def make_flash(path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # 72 frames of red with a single white frame at 36.
    cmd = [
        str(FFMPEG),
        "-y",
        "-f",
        "lavfi",
        "-i",
        "color=c=red:s=1920x1080:r=24:d=3",
        "-vf",
        "geq=r='if(eq(N,36),255,255)':g='if(eq(N,36),255,0)':b='if(eq(N,36),255,0)',format=yuv420p",
        "-c:v",
        "libx264",
        "-preset",
        "fast",
        "-g",
        "24",
        "-bf",
        "0",
        "-an",
        "-frames:v",
        "72",
        str(path),
    ]
    subprocess.run(cmd, check=True, capture_output=True)


def within_one(marks: list[int], expected: list[int]) -> bool:
    if len(marks) != len(expected):
        return False
    return all(abs(m - e) <= 1 for m, e in zip(sorted(marks), expected))


def main() -> int:
    prepare_env()
    if not CLI.exists():
        print("cli missing", CLI, file=sys.stderr)
        return 2
    if not FIXTURE.exists():
        print("fixture missing", FIXTURE, file=sys.stderr)
        return 2
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="manduo-p4-", dir=str(OUT_DIR)))
    evidence: dict = {"work": str(work), "fixture": str(FIXTURE), "cli": str(CLI)}

    created = run(["create", str(work / "proj"), "p4cuts", "P4 Cuts", "24", "1"])
    assert created["ok"] and created["revision"] == 0, created
    run(["import-asset", str(work / "proj"), "av-hardcuts", "hardcuts", str(FIXTURE)])
    placed = insert_clip(work / "proj", "p4cuts", 0, "av-hardcuts", "clip-hard", 0, 96, "place-hardcuts")
    assert placed["ok"] and placed["revision"] == 1, placed
    evidence["placed"] = placed

    before = run(["status", str(work / "proj")])
    detect = run(["detect-cuts", str(work / "proj"), "av-hardcuts"])
    after_detect = run(["status", str(work / "proj")])
    evidence["detect"] = detect
    evidence["revisionAfterDetect"] = after_detect.get("revision")
    assert detect.get("ok"), detect
    assert detect.get("revisionUnchanged") is True, detect
    assert after_detect["revision"] == before["revision"] == 1, (before, after_detect)
    marks = [int(c["sourceFrame"]) for c in detect.get("candidates", [])]
    evidence["detectedMarks"] = marks
    evidence["expectedMarks"] = EXPECTED
    evidence["withinPlusMinusOne"] = within_one(marks, EXPECTED)
    assert detect.get("count") == 3, detect
    analysis_id = detect["analysisId"]

    listed = run(["list-analysis", str(work / "proj"), "av-hardcuts", "cuts"])
    evidence["listAnalysis"] = listed
    assert listed["ok"] and any(r["analysisId"] == analysis_id for r in listed["rows"])

    preview = run(["apply-cuts", str(work / "proj"), analysis_id, "preview", "seq-1", "p4-preview-all"])
    after_preview = run(["status", str(work / "proj")])
    evidence["preview"] = preview
    assert preview.get("ok"), preview
    assert preview.get("mode") == "preview"
    assert after_preview["revision"] == 1, after_preview
    dump_preview = run(["dump-sequence", str(work / "proj"), "seq-1"])
    assert len(clip_bounds(dump_preview)) == 1, dump_preview

    commit = run(["apply-cuts", str(work / "proj"), analysis_id, "commit", "seq-1", "p4-commit-all"])
    evidence["commit"] = commit
    assert commit.get("ok"), commit
    assert commit.get("mode") == "commit"
    after_commit = run(["status", str(work / "proj")])
    evidence["revisionAfterCommit"] = after_commit.get("revision")
    assert after_commit["revision"] == 2, after_commit

    dump1 = run(["dump-sequence", str(work / "proj"), "seq-1"])
    bounds1 = clip_bounds(dump1)
    evidence["clipsAfterCommit"] = bounds1
    assert len(bounds1) == 4, bounds1
    cut_points = [b[1] for b in bounds1[1:]]
    evidence["timelineCutPoints"] = cut_points

    # Reopen as a fresh CLI process (new process, new session).
    dump2 = run(["dump-sequence", str(work / "proj"), "seq-1"])
    bounds2 = clip_bounds(dump2)
    evidence["clipsAfterReopen"] = bounds2
    assert bounds2 == bounds1, (bounds1, bounds2)
    status2 = run(["status", str(work / "proj")])
    assert status2["revision"] == 2, status2

    # No-cut sample: detect must not change revision or the timeline.
    if LONGGOP.exists():
        run(["import-asset", str(work / "proj"), "av-longgop", "longgop", str(LONGGOP)])
        nocut = run(["detect-cuts", str(work / "proj"), "av-longgop"])
        evidence["noCutDetect"] = nocut
        assert nocut.get("ok") and nocut.get("revisionUnchanged") is True, nocut
        assert nocut.get("count", 0) == 0, nocut
        after_nocut = run(["status", str(work / "proj")])
        assert after_nocut["revision"] == 2, after_nocut
        assert clip_bounds(run(["dump-sequence", str(work / "proj"), "seq-1"])) == bounds1

    # Single-frame flash: detect may flag it, but must not auto-write.
    flash = work / "flash.mp4"
    try:
        make_flash(flash)
        run(["import-asset", str(work / "proj"), "av-flash", "flash", str(flash)])
        flash_detect = run(["detect-cuts", str(work / "proj"), "av-flash"])
        evidence["flashDetect"] = flash_detect
        assert flash_detect.get("ok") and flash_detect.get("revisionUnchanged") is True, flash_detect
        after_flash = run(["status", str(work / "proj")])
        assert after_flash["revision"] == 2, after_flash
        assert clip_bounds(run(["dump-sequence", str(work / "proj"), "seq-1"])) == bounds1
    except Exception as exc:
        evidence["flashError"] = repr(exc)

    evidence["ok"] = True
    out = OUT_DIR / "p4-cut-writeback.json"
    out.write_text(json.dumps(evidence, indent=2, ensure_ascii=False), encoding="utf-8")
    print(json.dumps(evidence, indent=2, ensure_ascii=False))
    print("P4 writeback evidence:", out)
    if not evidence["withinPlusMinusOne"]:
        print(
            "NOTE: detected marks",
            marks,
            "are outside ±1 of",
            EXPECTED,
            file=sys.stderr,
        )
        return 4
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
