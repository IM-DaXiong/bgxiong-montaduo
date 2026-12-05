#!/usr/bin/env python3
"""Exercise the packaged Qt timeline with disposable 24 fps projects."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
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


def project(runtime: Path, folder: Path, name: str, media: tuple[Path, Path], operations: list[dict]) -> Path:
    dest = folder / name
    invoke(runtime, "montaduo-cli.exe", "create", dest, name, "Timeline QA")
    for asset, path in zip(("video", "audio"), media):
        invoke(runtime, "montaduo-cli.exe", "import-asset", dest, asset, path.stem, path, '{"isCurrent":true}')
    batch = folder / f"{name}.json"
    batch.write_text(json.dumps({"requestId": name, "projectId": name, "sequenceId": "seq-1",
                                 "expectedRevision": 0, "operations": operations}), encoding="utf-8")
    invoke(runtime, "montaduo-cli.exe", "commit", dest, batch)
    return dest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--baseline", type=Path)
    args = parser.parse_args()
    runtime = args.runtime.resolve()
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="timeline-", dir=evidence))
    media = fixture_media(folder)
    multi = project(runtime, folder, "multitrack", media, [
        {"op": "addTrack", "trackId": "V3", "kind": "video"},
        clip("V1", "first", "video", 0, 48), clip("V2", "overlay", "video", 12, 24, 48),
        clip("V3", "second", "video", 72, 120, 48), clip("V1", "tail", "video", 500, 548),
        clip("A1", "audio-clip", "audio", 0, 72),
    ])
    invoke(runtime, "montaduo-app.exe", "--open", multi, "--self-test-timeline", folder)
    audio = project(runtime, folder, "audio-only", media, [clip("A1", "audio-only", "audio", 0, 72)])
    audio_evidence = folder / "audio-only-frames"
    invoke(runtime, "montaduo-app.exe", "--open", audio, "--self-test-monitors", audio_evidence, expected=5)
    for frame in ("program-0.ppm", "program-24.ppm"):
        blob = (audio_evidence / frame).read_bytes()
        header, pixels = blob.split(b"\n255\n", 1)
        assert header.startswith(b"P6\n") and len(pixels) == 1920 * 1080 * 3 and not any(pixels)
    print("Audio-only program frames are black.")

    if args.baseline:
        tail = project(runtime, folder, "tail", media, [clip("V1", "only-video", "video", 0, 24)])
        baseline = folder / "baseline"
        invoke(args.baseline.resolve(), "montaduo-app.exe", "--open", tail, "--self-test-monitors", baseline, expected=5)
        assert (baseline / "program-0.ppm").read_bytes() == (baseline / "program-24.ppm").read_bytes()
        fixed = folder / "fixed-tail"
        invoke(runtime, "montaduo-app.exe", "--open", tail, "--self-test-monitors", fixed, expected=6)
        pixels = (fixed / "program-24.ppm").read_bytes().split(b"\n255\n", 1)[1]
        assert not any(pixels)
        print("Exclusive endpoint wrapped to frame 0 on the baseline and is black on the candidate.")
    print(f"Evidence: {folder}")


if __name__ == "__main__":
    main()
