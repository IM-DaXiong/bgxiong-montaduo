"""Compare an exported clip against expected frame count, size, and audio pulses."""
from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path


def ffprobe(path: Path) -> dict:
    cmd = [
        "ffprobe", "-v", "error", "-print_format", "json",
        "-show_format", "-show_streams", str(path),
    ]
    out = subprocess.check_output(cmd, text=True, encoding="utf-8")
    return json.loads(out)


def pulse_times(path: Path, sr=48000, min_gap=0.25) -> list[float]:
    """Detect 1 kHz pulse onsets.

    A 1 kHz sine crosses zero every 0.5 ms, so a simple arm/disarm on amplitude
    would report dozens of hits per pulse. Require min_gap seconds between onsets.
    """
    wav = path.with_suffix(".pcm.wav")
    subprocess.check_call(["ffmpeg", "-y", "-i", str(path), "-ac", "1", "-ar", str(sr), "-vn", str(wav)],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    import wave
    import array
    with wave.open(str(wav), "rb") as w:
        data = w.readframes(w.getnframes())
        width = w.getsampwidth()
    if width != 2:
        raise SystemExit("expected s16")
    samples = array.array("h")
    samples.frombytes(data)
    absmax = max((abs(s) for s in samples), default=0)
    threshold = absmax * 0.5 if absmax else 0
    times: list[float] = []
    last = -1e9
    for i, s in enumerate(samples):
        t = i / sr
        if threshold > 0 and abs(s) >= threshold and (t - last) >= min_gap:
            times.append(t)
            last = t
    return times


def pulses_match(got: list[float], expected: list[float], tolerance: float) -> bool:
    if not expected:
        return bool(got)
    for e in expected:
        if not any(abs(g - e) <= tolerance for g in got):
            return False
    return True


def main():
    p = argparse.ArgumentParser()
    p.add_argument("export")
    p.add_argument("--expect-width", type=int, default=1920)
    p.add_argument("--expect-height", type=int, default=1080)
    p.add_argument("--expect-fps", default="24/1")
    p.add_argument("--expect-pulses", default="",
                   help="comma-separated expected onset seconds, e.g. 0,1,2,3")
    p.add_argument("--pulse-tolerance", type=float, default=0.08)
    p.add_argument("--out", required=True)
    args = p.parse_args()
    path = Path(args.export)
    info = ffprobe(path)
    video = next(s for s in info["streams"] if s["codec_type"] == "video")
    audio = next((s for s in info["streams"] if s["codec_type"] == "audio"), None)
    expected = [float(x) for x in args.expect_pulses.split(",") if x.strip()] if args.expect_pulses else []
    report = {
        "path": str(path),
        "width": int(video["width"]),
        "height": int(video["height"]),
        "avgFrameRate": video.get("avg_frame_rate"),
        "nbFrames": video.get("nb_frames"),
        "sampleRate": int(audio["sample_rate"]) if audio else None,
        "widthOk": int(video["width"]) == args.expect_width,
        "heightOk": int(video["height"]) == args.expect_height,
        "fpsOk": video.get("avg_frame_rate") == args.expect_fps,
        "expectedPulses": expected,
        "pulseToleranceSec": args.expect_pulses and args.pulse_tolerance or None,
    }
    try:
        pulses = pulse_times(path)
        report["pulses"] = pulses
        report["audioAbsmaxChecked"] = True
        report["pulsesMatch"] = pulses_match(pulses, expected, args.pulse_tolerance) if expected else bool(pulses)
    except Exception as ex:
        report["pulsesError"] = str(ex)
        report["pulses"] = []
        report["pulsesMatch"] = False
    Path(args.out).write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))
    if not (report["widthOk"] and report["heightOk"]):
        raise SystemExit(2)
    if expected and not report["pulsesMatch"]:
        raise SystemExit(3)


if __name__ == "__main__":
    main()
