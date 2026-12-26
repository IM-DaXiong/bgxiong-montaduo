#!/usr/bin/env python3
"""Exercise the packaged Qt timeline with disposable 24 fps projects."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import wave


def invoke(runtime: Path, executable: str, *args: object, expected: int = 0) -> str:
    result = subprocess.run(
        [str(runtime / executable), *map(str, args)],
        cwd=runtime, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=45,
    )
    if result.stdout:
        print(result.stdout.rstrip())
    if result.returncode != expected or "qml-warning:" in result.stderr:
        raise RuntimeError(f"{executable} {args}: {result.returncode}\n{result.stderr}")
    return result.stdout


def fixture_media(folder: Path) -> tuple[Path, Path]:
    video, audio = folder / "360p.mp4", folder / "audio.wav"
    ffmpeg = os.environ.get("FFMPEG") or shutil.which("ffmpeg") or "ffmpeg"
    colors = ("0xbe232d", "0x1eb428", "0x182dc3", "0xdcb414")
    inputs = [arg for color in colors for arg in ("-f", "lavfi", "-i", f"color={color}:s=640x360:r=24:d=1")]
    subprocess.run([ffmpeg, "-v", "error", *inputs, "-filter_complex", "concat=n=4:v=1:a=0",
                    "-c:v", "mpeg4", "-q:v", "3", str(video)], check=True, timeout=30)
    with wave.open(str(audio), "wb") as stream:
        stream.setparams((1, 2, 48000, 0, "NONE", ""))
        stream.writeframes(bytes(48000 * 2 * 4))
    return video, audio


def clip(track: str, key: str, asset: str, begin: int, end: int, source: int = 0) -> dict:
    def pts(frame: int) -> dict:
        return {"pts": frame, "timeBase": {"num": 1, "den": 24}}

    return {"op": "insertClip", "trackId": track, "clipId": key, "assetVersionId": asset,
            "timeline": {"begin": begin, "end": end}, "sourceStart": pts(source),
            "sourceEnd": pts(source + end - begin)}


def project(runtime: Path, folder: Path, name: str, media: tuple[Path, Path], operations: list[dict],
            rate: tuple[int, int] = (24, 1)) -> Path:
    dest = folder / name
    invoke(runtime, "manduo-cli.exe", "create", dest, name, "Timeline QA", *rate)
    for asset, path in zip(("video", "audio"), media):
        invoke(runtime, "manduo-cli.exe", "import-asset", dest, asset, path.stem, path, '{"isCurrent":true}')
    batch = folder / f"{name}.json"
    batch.write_text(json.dumps({"requestId": name, "projectId": name, "sequenceId": "seq-1",
                                 "expectedRevision": 0, "operations": operations}), encoding="utf-8")
    invoke(runtime, "manduo-cli.exe", "commit", dest, batch)
    return dest


def verify_gesture_gate(runtime: Path, folder: Path) -> None:
    dest = folder / "lease"
    cli = "manduo-cli.exe"
    invoke(runtime, cli, "create", dest, "lease", "Lease")
    batch = folder / "lease.json"
    batch.write_text(json.dumps({"requestId": "lease", "projectId": "lease", "sequenceId": "seq-1",
                                 "expectedRevision": 0, "operations": [
                                     {"op": "addTrack", "trackId": "V3", "kind": "video"}]}), encoding="utf-8")
    lock_path = dest / ".timeline-gesture"
    gate = sqlite3.connect(lock_path, timeout=0)
    try:
        gate.execute("BEGIN IMMEDIATE")
        assert json.loads(invoke(runtime, cli, "preview", dest, batch))["revision"] == 0
        for mode, params in (("commit", (batch,)), ("undo", ("undo-1", "hold-u")), ("redo", ("redo-1", "hold-r"))):
            result = json.loads(invoke(runtime, cli, mode, dest, *params, expected=3))
            assert result["conflictCode"] == "timeline_gesture_active" and not result["ok"]
    finally:
        gate.close()
    # A dead editor must not leave the project blocked by the sidecar file.
    subprocess.run([sys.executable, "-c", "import os,sqlite3,sys; db=sqlite3.connect(sys.argv[1]); "
                    "db.execute('BEGIN IMMEDIATE'); os._exit(0)", str(lock_path)], check=True, timeout=10)
    committed = json.loads(invoke(runtime, cli, "commit", dest, batch))
    assert committed["revision"] == 1
    undone = json.loads(invoke(runtime, cli, "undo", dest, committed["undoToken"], "undo-test"))
    assert undone["revision"] == 2
    assert json.loads(invoke(runtime, cli, "redo", dest, undone["undoToken"], "redo-test"))["revision"] == 3


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--fractional", action="store_true", help="Exercise 24 fps sources on a 24000/1001 timeline")
    args = parser.parse_args()
    runtime = args.runtime.resolve()
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="timeline-", dir=evidence))
    verify_gesture_gate(runtime, folder)
    media = fixture_media(folder)
    multi = project(runtime, folder, "multitrack", media, [
        {"op": "addTrack", "trackId": "V3", "kind": "video"},
        clip("V1", "first", "video", 0, 48), clip("V2", "overlay", "video", 12, 24, 48),
        clip("V3", "second", "video", 72, 120, 48), clip("V1", "tail", "video", 500, 548),
        clip("A1", "audio-clip", "audio", 0, 72),
    ], rate=(24000, 1001) if args.fractional else (24, 1))
    os.environ["MANDUO_TIMELINE_GESTURE_QA"] = "1"
    result = invoke(runtime, "manduo-app.exe", "--open", multi, "--self-test-timeline", folder)
    assert "PASS gesture lease, retained draft, explicit preview, apply, undo and redo" in result
    assert "PASS Esc, collision, lock, 2+2 and 1+1 track layouts" in result
    assert "PASS pane fill, reset, 1px ticks, 20 live edge trims and stale guards" in result
    audio = project(runtime, folder, "audio-only", media, [clip("A1", "audio-only", "audio", 0, 72)])
    audio_evidence = folder / "audio-only-frames"
    invoke(runtime, "manduo-app.exe", "--open", audio, "--self-test-monitors", audio_evidence, expected=5)
    for frame in ("program-0.ppm", "program-24.ppm"):
        blob = (audio_evidence / frame).read_bytes()
        header, pixels = blob.split(b"\n255\n", 1)
        assert header.startswith(b"P6\n") and len(pixels) == 1920 * 1080 * 3 and not any(pixels)
    print("Audio-only program frames are black.")

    if args.baseline:
        tail = project(runtime, folder, "tail", media, [clip("V1", "only-video", "video", 0, 24)])
        baseline = folder / "baseline"
        invoke(args.baseline.resolve(), "manduo-app.exe", "--open", tail, "--self-test-monitors", baseline, expected=5)
        assert (baseline / "program-0.ppm").read_bytes() == (baseline / "program-24.ppm").read_bytes()
        fixed = folder / "fixed-tail"
        invoke(runtime, "manduo-app.exe", "--open", tail, "--self-test-monitors", fixed, expected=6)
        pixels = (fixed / "program-24.ppm").read_bytes().split(b"\n255\n", 1)[1]
        assert not any(pixels)
        print("Exclusive endpoint wrapped to frame 0 on the baseline and is black on the candidate.")
    print(f"Evidence: {folder}")


if __name__ == "__main__":
    main()
