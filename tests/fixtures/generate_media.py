#!/usr/bin/env python3
"""Generate deterministic P0/P1 media fixtures with frame numbers and audio pulses."""
from __future__ import annotations
import argparse, array, hashlib, json, os, shutil, subprocess, sys, wave
from pathlib import Path

FFMPEG = os.environ.get("FFMPEG") or shutil.which("ffmpeg") or "ffmpeg"
FFPROBE = os.environ.get("FFPROBE") or shutil.which("ffprobe") or "ffprobe"

def font_candidates() -> list[str]:
    found = []
    windir = os.environ.get("WINDIR") or os.environ.get("SystemRoot")
    if windir:
        fonts = Path(windir) / "Fonts"
        found.extend(str(fonts / name) for name in ("arial.ttf", "msyh.ttc", "consola.ttf"))
    found.append("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
    return found


def run(args: list[str]) -> None:
    print("+", " ".join(args))
    subprocess.run(args, check=True)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def probe(path: Path) -> dict:
    raw = subprocess.check_output([
        FFPROBE, "-v", "error", "-show_format", "-show_streams", "-print_format", "json", str(path)
    ], text=True)
    return json.loads(raw)


def font() -> str:
    for p in font_candidates():
        if Path(p).exists():
            return p.replace("\\", "/").replace(":", "\\:")
    return ""


def pulse_lavfi(seconds: int, audio_hz: int = 48000, frame_dur: float = 1 / 24) -> str:
    """1 kHz sine for one video frame at the start of each second.

    Do not use volume=expr here: the volume filter defaults to eval=once, so t is
    not a per-sample timestamp and the expression collapses to 0 for the whole
    stream (that is why earlier fixtures were silent, absmax=0).
    """
    return (
        f"aevalsrc=exprs='sin(2*PI*1000*t)*lt(mod(t\\,1)\\,{frame_dur})'"
        f":sample_rate={audio_hz}:duration={seconds}"
    )


def audio_absmax(path: Path, sr: int = 48000) -> tuple[int, list[float]]:
    wav = path.with_suffix(path.suffix + ".pulse.wav")
    subprocess.check_call(
        [FFMPEG, "-y", "-i", str(path), "-ac", "1", "-ar", str(sr), "-vn", str(wav)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    with wave.open(str(wav), "rb") as w:
        data = w.readframes(w.getnframes())
        samples = array.array("h")
        samples.frombytes(data)
    if not samples:
        return 0, []
    absmax = max(abs(s) for s in samples)
    threshold = absmax * 0.5 if absmax else 0
    times: list[float] = []
    armed = True
    for i, s in enumerate(samples):
        if armed and threshold > 0 and abs(s) >= threshold:
            times.append(i / sr)
            armed = False
        if abs(s) < threshold * 0.2:
            armed = True
    return absmax, times


def encode_numbered(out: Path, width: int, height: int, fps: str, seconds: int, gop: int,
                    audio_hz: int = 48000, bframes: int = 2, extra: list[str] | None = None,
                    hue: str | None = None, src: str = "testsrc2") -> None:
    # Video: frame-number in the centre. Audio: 1-frame 1 kHz pulse every second.
    draw = (
        f"drawtext=fontfile='{font()}':text='%{{frame_num}}':x=(w-tw)/2:y=(h-th)/2:"
        f"fontsize=h/6:fontcolor=white:box=1:boxcolor=black@0.6"
        if font() else "drawbox=x=0:y=0:w=iw:h=ih:color=red@0.2:t=fill"
    )
    vf = f"scale={width}:{height},fps={fps}"
    if hue:
        vf += f",{hue}"
    vf += f",{draw},format=yuv420p"
    frame_dur = 1 / 24
    if fps == "24000/1001":
        frame_dur = 1001 / 24000
    elif "/" in str(fps):
        n, d = fps.split("/")
        frame_dur = float(d) / float(n)
    else:
        frame_dur = 1 / float(fps)
    audio = pulse_lavfi(seconds, audio_hz, frame_dur)
    lavfi_src = f"{src}=size={width}x{height}:rate={fps}:duration={seconds}"
    cmd = [
        FFMPEG, "-y",
        "-f", "lavfi", "-i", lavfi_src,
        "-f", "lavfi", "-i", audio,
        "-filter_complex", f"[0:v]{vf}[v]",
        "-map", "[v]", "-map", "1:a",
        "-c:v", "libx264", "-preset", "medium", "-crf", "18",
        "-g", str(gop), "-bf", str(bframes), "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "192k", "-ar", str(audio_hz), "-ac", "2",
        "-movflags", "+faststart",
    ]
    if extra:
        cmd.extend(extra)
    cmd.append(str(out))
    run(cmd)
    absmax, times = audio_absmax(out)
    print(f"audio {out.name}: absmax={absmax} pulses={times}")
    if absmax <= 0 or not times:
        raise SystemExit(f"fixture audio is silent: {out}")


def encode_vfr_rotated(out: Path, seconds: int = 4) -> None:
    cmd = [
        FFMPEG, "-y",
        "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=30:duration=%d" % seconds,
        "-f", "lavfi", "-i", pulse_lavfi(seconds, 48000, 1 / 30),
        "-vf", "setpts=PTS+0.01*mod(N\\,3)/TB,format=yuv420p",
        "-c:v", "libx264", "-g", "30", "-bf", "2",
        "-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "192k",
        "-metadata:s:v:0", "rotate=90",
        "-movflags", "+faststart", str(out),
    ]
    run(cmd)
    absmax, times = audio_absmax(out)
    print(f"audio {out.name}: absmax={absmax} pulses={times}")
    if absmax <= 0:
        raise SystemExit(f"fixture audio is silent: {out}")


def proxy_720(src: Path, dest: Path) -> None:
    run([
        FFMPEG, "-y", "-i", str(src),
        "-vf", "scale=-2:720", "-c:v", "libx264", "-preset", "fast", "-crf", "20",
        "-g", "24", "-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "192k",
        "-movflags", "+faststart", str(dest),
    ])
    absmax, times = audio_absmax(dest)
    print(f"audio {dest.name}: absmax={absmax} pulses={times}")
    if absmax <= 0 or not times:
        raise SystemExit(f"proxy audio is silent: {dest}")


def encode_hardcuts(out: Path, width: int = 1920, height: int = 1080, fps: int = 24,
                    segment: int = 24, colors: tuple[str, ...] = ("red", "green", "blue", "yellow")) -> list[int]:
    """Concat solid-color segments so histogram-diff has known hard cuts."""
    tmp = out.parent / "_hardcut_parts"
    tmp.mkdir(parents=True, exist_ok=True)
    parts = []
    seconds = segment / fps
    for i, color in enumerate(colors):
        part = tmp / f"part{i}.mp4"
        draw = (
            f"drawtext=fontfile='{font()}':text='CUT{i} F%{{frame_num}}':x=(w-tw)/2:y=(h-th)/2:"
            f"fontsize=h/8:fontcolor=white:box=1:boxcolor=black@0.6"
            if font() else f"format=yuv420p"
        )
        run([
            FFMPEG, "-y",
            "-f", "lavfi", "-i", f"color=c={color}:s={width}x{height}:r={fps}:d={seconds}",
            "-f", "lavfi", "-i", pulse_lavfi(int(seconds) if seconds >= 1 else 1, 48000, 1 / fps),
            "-vf", f"{draw},format=yuv420p",
            "-c:v", "libx264", "-preset", "fast", "-crf", "18", "-g", str(segment), "-bf", "0",
            "-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "192k",
            "-t", str(seconds), str(part),
        ])
        parts.append(part)
    lst = tmp / "concat.txt"
    lst.write_text("".join(f"file '{part.as_posix()}'\n" for part in parts), encoding="utf-8")
    run([
        FFMPEG, "-y", "-f", "concat", "-safe", "0", "-i", str(lst),
        "-c:v", "libx264", "-preset", "fast", "-crf", "18", "-g", "24", "-bf", "0",
        "-c:a", "aac", "-ar", "48000", "-ac", "2",
        "-movflags", "+faststart", str(out),
    ])
    cuts = [segment * i for i in range(1, len(colors))]
    print(f"hardcuts {out.name}: expected frames {cuts}")
    return cuts


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out: Path = args.out
    out.mkdir(parents=True, exist_ok=True)
    if not shutil.which(FFMPEG) and not Path(FFMPEG).exists():
        print("ffmpeg not found:", FFMPEG, file=sys.stderr)
        return 2

    manifest = {"generator": "tests/fixtures/generate_media.py", "clips": []}
    p1080 = out / "p0_1080p24_longgop.mp4"
    encode_numbered(p1080, 1920, 1080, "24", seconds=8, gop=48, bframes=3)
    p_alt = out / "p0_1080p24_source_b.mp4"
    # Different length, hue, and source pattern so sha256 cannot match the primary.
    encode_numbered(p_alt, 1920, 1080, "24", seconds=6, gop=48, bframes=3,
                    hue="hue=h=140:s=1.4", src="testsrc")
    p1080p = out / "p0_1080p24_proxy720.mp4"
    proxy_720(p1080, p1080p)
    p_altp = out / "p0_1080p24_source_b_proxy720.mp4"
    proxy_720(p_alt, p_altp)
    p4k = out / "p0_4k24_source.mp4"
    encode_numbered(p4k, 3840, 2160, "24", seconds=4, gop=24, bframes=2)
    p720 = out / "p0_4k24_proxy720.mp4"
    proxy_720(p4k, p720)
    p_cuts = out / "p0_1080p24_hardcuts.mp4"
    expected_cuts = encode_hardcuts(p_cuts)
    p_vfr = out / "p0_1080p30_vfr_rotated.mp4"
    encode_vfr_rotated(p_vfr)
    p23976 = out / "p1_1080p23976.mp4"
    encode_numbered(p23976, 1920, 1080, "24000/1001", seconds=4, gop=24, bframes=2)

    for path, role, extra in [
        (p1080, "1080p24_longgop_primary", None),
        (p_alt, "1080p24_longgop_secondary", None),
        (p1080p, "1080p24_proxy_720", None),
        (p_altp, "1080p24_source_b_proxy_720", None),
        (p4k, "4k24_source", None),
        (p720, "4k24_proxy_720", None),
        (p_cuts, "1080p24_hardcuts", {"expectedCutFrames": expected_cuts}),
        (p_vfr, "1080p_vfr_rotated", None),
        (p23976, "1080p_23.976", None),
    ]:
        info = probe(path)
        absmax, pulses = audio_absmax(path)
        entry = {
            "role": role,
            "path": path.name,
            "sha256": sha256(path),
            "bytes": path.stat().st_size,
            "audioAbsmax": absmax,
            "audioPulses": pulses,
            "probe": {
                "duration": info.get("format", {}).get("duration"),
                "size": info.get("format", {}).get("size"),
                "streams": [
                    {k: s.get(k) for k in ("codec_type", "codec_name", "width", "height", "avg_frame_rate",
                                           "r_frame_rate", "nb_frames", "pix_fmt", "sample_rate", "channels",
                                           "tags", "side_data_list")}
                    for s in info.get("streams", [])
                ],
            },
        }
        if extra:
            entry.update(extra)
        manifest["clips"].append(entry)

    primary = next(c for c in manifest["clips"] if c["role"] == "1080p24_longgop_primary")
    secondary = next(c for c in manifest["clips"] if c["role"] == "1080p24_longgop_secondary")
    if primary["sha256"] == secondary["sha256"]:
        raise SystemExit("primary and source_b hashes must differ")
    if primary["audioAbsmax"] <= 0 or secondary["audioAbsmax"] <= 0:
        raise SystemExit("primary or source_b audio is still silent")
    (out / "MANIFEST.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("wrote", out / "MANIFEST.json")
    print("primary", primary["sha256"], "absmax", primary["audioAbsmax"], "pulses", primary["audioPulses"])
    print("source_b", secondary["sha256"], "absmax", secondary["audioAbsmax"], "pulses", secondary["audioPulses"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
