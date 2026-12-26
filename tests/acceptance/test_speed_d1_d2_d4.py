"""Acceptance Test for D1 (Pitch Preservation), D2 (0% Freeze/Hold Segment), and D4 #4 (Ripple Markers & Captions)."""
from __future__ import annotations

import array
import cmath
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def build_runtime_env(mcp_exe: Path) -> dict[str, str]:
    env = os.environ.copy()
    if any((mcp_exe.parent / "lib" / d).is_dir() for d in ("mlt", "mlt-7")):
        env["MANDUO_MLT_PREFIX"] = str(mcp_exe.parent)
        return env
    repo = mcp_exe.parent.parent.parent
    bins = [
        repo / "third-party" / "qt" / "6.8.3" / "msvc2022_64" / "bin",
        repo / "third-party" / "prefix" / "mlt",
        repo / "third-party" / "vcpkg-ffmpeg-9.0.2-install" / "x64-windows" / "bin",
        repo / "third-party" / "vcpkg-installed" / "x64-windows" / "bin",
    ]
    extra = [str(p) for p in bins if p.is_dir()]
    if extra:
        env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
    env["MANDUO_MLT_PREFIX"] = str(repo / "third-party" / "prefix" / "mlt")
    mlt_repo = repo / "third-party" / "prefix" / "mlt" / "lib" / "mlt"
    if mlt_repo.is_dir():
        env.setdefault("MLT_REPOSITORY", str(mlt_repo))
    mlt_data = repo / "third-party" / "prefix" / "mlt" / "share" / "mlt-7"
    if not mlt_data.is_dir():
        mlt_data = repo / "third-party" / "prefix" / "mlt" / "share" / "mlt"
    if mlt_data.is_dir():
        env.setdefault("MLT_DATA", str(mlt_data))
    return env


def find_ffmpeg(repo: Path) -> str:
    for cand in [
        repo / "third-party" / "vcpkg-ffmpeg-9.0.2-install" / "x64-windows" / "tools" / "ffmpeg" / "ffmpeg.exe",
        repo / "third-party" / "vcpkg-ffmpeg-9.0.2-install" / "x64-windows" / "bin" / "ffmpeg.exe",
    ]:
        if cand.is_file():
            return str(cand)
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    raise RuntimeError("ffmpeg not found")


class McpClient:
    def __init__(self, mcp_exe: Path):
        self.env = build_runtime_env(mcp_exe)
        self.proc = subprocess.Popen(
            [str(mcp_exe)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=str(mcp_exe.parent),
            env=self.env,
        )
        self.seq = 0
        self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "d1-d2-d4-test", "version": "1"},
        })
        assert self.proc.stdin is not None
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}}) + "\n")
        self.proc.stdin.flush()

    def rpc(self, method: str, params: dict) -> dict:
        self.seq += 1
        assert self.proc.stdin is not None and self.proc.stdout is not None
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.seq, "method": method, "params": params}, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise RuntimeError(f"MCP EOF; stderr={err}")
        return json.loads(line)

    def call(self, name: str, args: dict) -> dict:
        res = self.rpc("tools/call", {"name": name, "arguments": args})
        if "error" in res:
            raise RuntimeError(f"MCP error {name}: {res['error']}")
        content = res["result"]["content"]
        text = content[0]["text"]
        return json.loads(text)

    def close(self) -> None:
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()


def fft_radix2(x: list[complex]) -> list[complex]:
    n = len(x)
    if n <= 1:
        return x
    even = fft_radix2(x[0::2])
    odd = fft_radix2(x[1::2])
    factor = [cmath.exp(-2j * math.pi * k / n) * odd[k] for k in range(n // 2)]
    return [even[k] + factor[k] for k in range(n // 2)] + [even[k] - factor[k] for k in range(n // 2)]


def extract_mono_pcm(ffmpeg: str, media_path: Path, env: dict[str, str], sr: int = 48000) -> array.array:
    proc = subprocess.run(
        [ffmpeg, "-v", "error", "-i", str(media_path), "-vn", "-ac", "1", "-ar", str(sr), "-f", "f32le", "pipe:1"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=True,
    )
    samples = array.array("f")
    samples.frombytes(proc.stdout)
    return samples


def dominant_freq_hz(samples: array.array, start_s: float, sr: int = 48000, n_fft: int = 16384) -> float:
    i0 = int(start_s * sr)
    if i0 + n_fft > len(samples):
        i0 = max(0, len(samples) - n_fft)
    seg = samples[i0 : i0 + n_fft]
    assert len(seg) == n_fft, f"audio too short: {len(samples)} samples"
    windowed = [complex(seg[i] * (0.5 - 0.5 * math.cos(2 * math.pi * i / (n_fft - 1))), 0.0) for i in range(n_fft)]
    spec = fft_radix2(windowed)
    k_lo = max(1, int(100 * n_fft / sr))
    k_hi = min(n_fft // 2, int(4000 * n_fft / sr))
    best_k = max(range(k_lo, k_hi), key=lambda k: abs(spec[k]))
    return best_k * sr / n_fft


def rms_dbfs(samples: array.array, start_s: float, end_s: float, sr: int = 48000) -> float:
    i0 = max(0, int(start_s * sr))
    i1 = min(len(samples), int(end_s * sr))
    assert i1 > i0
    s2 = sum(samples[i] * samples[i] for i in range(i0, i1))
    rms = math.sqrt(s2 / (i1 - i0))
    return -120.0 if rms <= 1e-6 else 20.0 * math.log10(rms)


def make_indexed_sine_clip(ffmpeg: str, out_path: Path, env: dict[str, str], n_frames: int = 100, fps: int = 25, freq: float = 440.0) -> None:
    """Create 160x90 video where frame idx is encoded in R=idx*2, G=255-idx*2, B=128, plus 440Hz sine audio."""
    w, h = 160, 90
    raw_vid = bytearray()
    for i in range(n_frames):
        r = min(255, i * 2)
        g = max(0, 255 - i * 2)
        b = 128
        raw_vid.extend(bytes([r, g, b]) * (w * h))

    sr = 48000
    dur = n_frames / fps
    n_samp = int(round(dur * sr))
    wav_raw = array.array("h", [int(20000 * math.sin(2 * math.pi * freq * t / sr)) for t in range(n_samp)])

    with tempfile.TemporaryDirectory() as td:
        vid_raw = Path(td) / "v.rgb"
        aud_raw = Path(td) / "a.s16"
        vid_raw.write_bytes(raw_vid)
        aud_raw.write_bytes(wav_raw.tobytes())
        subprocess.run(
            [
                ffmpeg, "-y", "-v", "error",
                "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{w}x{h}", "-r", str(fps), "-i", str(vid_raw),
                "-f", "s16le", "-ar", str(sr), "-ac", "1", "-i", str(aud_raw),
                "-c:v", "libx264", "-preset", "ultrafast", "-crf", "10", "-pix_fmt", "yuv420p",
                "-c:a", "aac", "-b:a", "192k",
                str(out_path),
            ],
            env=env,
            check=True,
        )


def decode_frame_red_means(ffmpeg: str, media_path: Path, env: dict[str, str], w: int = 160, h: int = 90) -> list[float]:
    proc = subprocess.run(
        [ffmpeg, "-v", "error", "-i", str(media_path), "-vf", f"scale={w}:{h}", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=True,
    )
    frame_bytes = w * h * 3
    n = len(proc.stdout) // frame_bytes
    off = ((h // 2) * w + (w // 2)) * 3
    return [float(proc.stdout[i * frame_bytes + off]) for i in range(n)]


def main() -> int:
    repo = Path(__file__).resolve().parents[2]
    mcp_exe = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else repo / "build" / "windows-msvc-x64-release" / "manduo-mcp.exe"
    if not mcp_exe.is_file():
        print(f"SKIP/FAIL: {mcp_exe} not found")
        return 1
    env = build_runtime_env(mcp_exe)
    ffmpeg = find_ffmpeg(repo)

    with tempfile.TemporaryDirectory(prefix="manduo_d1_d2_d4_") as td:
        tmp = Path(td)
        src_clip = tmp / "sine440_100f.mp4"
        make_indexed_sine_clip(ffmpeg, src_clip, env, n_frames=100, fps=25, freq=440.0)

        cli = McpClient(mcp_exe)
        try:
            # --- Project 1: D1 & D2 single-clip export tests ---
            proj1 = tmp / "proj1"
            c = cli.call("manduo_create_project", {
                "path": str(proj1),
                "projectId": "d1d2-test",
                "name": "D1 D2 Test",
                "fps": 25,
                "width": 160,
                "height": 90,
            })
            assert c.get("ok"), f"create_project failed: {c}"
            seq_id = c.get("sequenceId", "seq-1")
            rev = c.get("revision", 0)

            imp = cli.call("manduo_import_asset", {
                "assetVersionId": "av-sine",
                "alias": "sine440",
                "mediaPath": str(src_clip),
            })
            assert imp.get("ok"), f"import failed: {imp}"

            ins = cli.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "d1d2-test",
                    "sequenceId": seq_id,
                    "expectedRevision": rev,
                    "requestId": "ins-1",
                    "operations": [{
                        "op": "insertClip",
                        "trackId": "V1",
                        "clipId": "c1",
                        "assetVersionId": "av-sine",
                        "timeline": {"begin": 0, "end": 100},
                        "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                        "sourceEnd": {"pts": 100, "timeBase": {"num": 1, "den": 25}},
                    }],
                }
            })
            assert ins.get("ok"), f"insert failed: {ins}"

            # D1.1: 2x speed, omit preservePitch -> must default to True -> dominant freq ~440Hz
            r_2x_def = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 2.0, "preset": "linear"},
                    {"source": 100, "speed": 2.0, "preset": "linear"},
                ],
                "durationMode": "ripple",
            })
            assert r_2x_def.get("ok"), f"set_speed_curve 2x default failed: {r_2x_def}"
            assert r_2x_def.get("preservePitch") is True, f"default preservePitch should be True: {r_2x_def}"

            out_2x_keep = tmp / "out_2x_keep.mp4"
            ex1 = cli.call("manduo_export_job", {"outputPath": str(out_2x_keep), "overwrite": True})
            assert ex1.get("ok"), f"export 2x keep failed: {ex1}"
            pcm_2x_keep = extract_mono_pcm(ffmpeg, out_2x_keep, env)
            f_2x_keep = dominant_freq_hz(pcm_2x_keep, 0.5)
            print(f"[D1] 2x preservePitch=True (default) dominant freq = {f_2x_keep:.1f} Hz (exp ~440 Hz), dur={len(pcm_2x_keep)/48000:.2f}s")
            assert abs(f_2x_keep - 440.0) < 18.0, f"2x preservePitch=True freq mismatch: {f_2x_keep}"

            # D1.2: 2x speed, preservePitch=False -> dominant freq ~880Hz
            r_2x_false = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 2.0, "preset": "linear"},
                    {"source": 100, "speed": 2.0, "preset": "linear"},
                ],
                "preservePitch": False,
                "durationMode": "ripple",
            })
            assert r_2x_false.get("ok") and r_2x_false.get("preservePitch") is False, f"2x false failed: {r_2x_false}"
            out_2x_shift = tmp / "out_2x_shift.mp4"
            ex2 = cli.call("manduo_export_job", {"outputPath": str(out_2x_shift), "overwrite": True})
            assert ex2.get("ok"), f"export 2x shift failed: {ex2}"
            pcm_2x_shift = extract_mono_pcm(ffmpeg, out_2x_shift, env)
            f_2x_shift = dominant_freq_hz(pcm_2x_shift, 0.5)
            print(f"[D1] 2x preservePitch=False          dominant freq = {f_2x_shift:.1f} Hz (exp ~880 Hz), dur={len(pcm_2x_shift)/48000:.2f}s")
            assert abs(f_2x_shift - 880.0) < 20.0, f"2x preservePitch=False freq mismatch: {f_2x_shift}"

            # D1.3: 0.5x speed, preservePitch=True -> dominant freq ~440Hz
            r_half = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 0.5, "preset": "linear"},
                    {"source": 100, "speed": 0.5, "preset": "linear"},
                ],
                "preservePitch": True,
                "durationMode": "ripple",
            })
            assert r_half.get("ok"), f"0.5x failed: {r_half}"
            out_half_keep = tmp / "out_half_keep.mp4"
            ex3 = cli.call("manduo_export_job", {"outputPath": str(out_half_keep), "overwrite": True})
            assert ex3.get("ok"), f"export 0.5x keep failed: {ex3}"
            pcm_half_keep = extract_mono_pcm(ffmpeg, out_half_keep, env)
            f_half_keep = dominant_freq_hz(pcm_half_keep, 2.0)
            print(f"[D1] 0.5x preservePitch=True         dominant freq = {f_half_keep:.1f} Hz (exp ~440 Hz), dur={len(pcm_half_keep)/48000:.2f}s")
            assert abs(f_half_keep - 440.0) < 18.0, f"0.5x preservePitch=True freq mismatch: {f_half_keep}"

            # D2.1: speed=0 without holdFrames MUST be rejected
            bad_zero = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 1.0, "preset": "linear"},
                    {"source": 50, "speed": 0.0, "preset": "linear"},
                    {"source": 100, "speed": 1.0, "preset": "linear"},
                ],
                "durationMode": "ripple",
            })
            assert not bad_zero.get("ok"), f"expected speed=0 without holdFrames to fail: {bad_zero}"
            print(f"[D2] speed=0 without holdFrames rejected: {bad_zero.get('code') or bad_zero.get('message')}")

            # D2.2: valid 25-frame (1s) 0% hold at source frame 50 -> 125f export, frames 50..74 frozen, audio muted
            good_hold = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 1.0, "preset": "linear"},
                    {"source": 50, "speed": 0.0, "preset": "linear", "holdFrames": 25},
                    {"source": 100, "speed": 1.0, "preset": "linear"},
                ],
                "preservePitch": True,
                "durationMode": "ripple",
            })
            assert good_hold.get("ok"), f"valid 0% hold failed: {good_hold}"

            out_hold = tmp / "out_hold.mp4"
            ex_hold = cli.call("manduo_export_job", {"outputPath": str(out_hold), "overwrite": True})
            assert ex_hold.get("ok"), f"export hold failed: {ex_hold}"

            src_reds = decode_frame_red_means(ffmpeg, src_clip, env)
            reds = decode_frame_red_means(ffmpeg, out_hold, env)
            print(f"[D2] hold export frames={len(reds)}, red[20]={reds[20]:.1f} (src={src_reds[20]:.1f}), red[50..74]={min(reds[50:75]):.1f}..{max(reds[50:75]):.1f} (src50={src_reds[50]:.1f}), red[100]={reds[100]:.1f} (src75={src_reds[75]:.1f})")
            assert len(reds) == 125, f"expected 125 frames, got {len(reds)}"
            # Frames 50..74 must all freeze identically on source frame 50 (allowing YUV roundtrip tolerance)
            hold_ref = reds[50]
            assert abs(hold_ref - src_reds[50]) <= 10.0, f"hold frame 50 diverged from source 50: {hold_ref} vs {src_reds[50]}"
            for idx in range(50, 75):
                assert abs(reds[idx] - hold_ref) <= 2.0, f"frame {idx} not frozen identically: {reds[idx]} vs {hold_ref}"
            assert abs(reds[20] - src_reds[20]) <= 10.0, f"frame 20 mismatch: {reds[20]} vs {src_reds[20]}"
            assert abs(reds[100] - src_reds[75]) <= 10.0, f"frame 100 mismatch: {reds[100]} vs {src_reds[75]}"

            pcm_hold = extract_mono_pcm(ffmpeg, out_hold, env)
            db_before = rms_dbfs(pcm_hold, 0.5, 1.5)
            db_during = rms_dbfs(pcm_hold, 2.15, 2.85)
            db_after = rms_dbfs(pcm_hold, 3.5, 4.5)
            print(f"[D2] hold audio dBFS: before={db_before:.1f}, during_hold={db_during:.1f}, after={db_after:.1f}")
            assert db_before > -15.0, f"audio before hold too quiet: {db_before}"
            assert db_during < -55.0, f"audio during 0% hold not muted: {db_during}"
            assert db_after > -15.0, f"audio after hold too quiet: {db_after}"

            # --- D4 #4 via MCP: ripple speed hold shifts markers & captions ---
            proj2 = tmp / "proj2"
            c2 = cli.call("manduo_create_project", {
                "path": str(proj2),
                "projectId": "d4-mcp",
                "name": "D4 Ripple MCP",
                "fps": 25,
                "width": 160,
                "height": 90,
            })
            assert c2.get("ok"), f"create proj2 failed: {c2}"
            seq2 = c2.get("sequenceId", "seq-1")
            rev2 = c2.get("revision", 0)
            cli.call("manduo_import_asset", {"assetVersionId": "av-s2", "alias": "s2", "mediaPath": str(src_clip)})
            ins2 = cli.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "d4-mcp",
                    "sequenceId": seq2,
                    "expectedRevision": rev2,
                    "requestId": "d4-init",
                    "operations": [
                        {
                            "op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": "av-s2",
                            "timeline": {"begin": 0, "end": 100},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                            "sourceEnd": {"pts": 100, "timeBase": {"num": 1, "den": 25}},
                        },
                        {
                            "op": "insertClip", "trackId": "V1", "clipId": "c2", "assetVersionId": "av-s2",
                            "timeline": {"begin": 100, "end": 200},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                            "sourceEnd": {"pts": 100, "timeBase": {"num": 1, "den": 25}},
                        },
                        {
                            "op": "setCaptions",
                            "cues": [
                                {"begin": 10, "end": 40, "text": "early"},
                                {"begin": 110, "end": 150, "text": "late"},
                            ],
                        },
                        {
                            "op": "setMarker",
                            "frame": 120,
                            "name": "beat",
                        },
                    ],
                }
            })
            assert ins2.get("ok"), f"d4-init failed: {ins2}"

            r_rip = cli.call("manduo_set_speed_curve", {
                "sequenceId": seq2,
                "clipId": "c1",
                "keys": [
                    {"source": 0, "speed": 1.0, "preset": "linear"},
                    {"source": 50, "speed": 0.0, "preset": "linear", "holdFrames": 25},
                    {"source": 100, "speed": 1.0, "preset": "linear"},
                ],
                "durationMode": "ripple",
            })
            assert r_rip.get("ok"), f"ripple hold failed: {r_rip}"

            dump = cli.call("manduo_dump_sequence", {"sequenceId": seq2})
            seq_obj = dump.get("sequence", dump)
            markers = seq_obj.get("markers", [])
            captions = seq_obj.get("captions", [])
            assert len(markers) == 1 and markers[0]["frame"] == 145, f"marker did not ripple to 145: {markers}"
            assert len(captions) == 2 and captions[0]["begin"] == 10 and captions[1]["begin"] == 135 and captions[1]["end"] == 175, f"captions did not ripple: {captions}"
            print(f"[D4#4] MCP ripple +25f: marker 120->{markers[0]['frame']}, late caption 110..150->{captions[1]['begin']}..{captions[1]['end']}")

            print("PASS: D1 (preservePitch FFT 2x/0.5x), D2 (0% hold frame freeze + audio silence + reject), D4#4 (MCP ripple markers/captions)")
            return 0
        finally:
            cli.close()


if __name__ == "__main__":
    sys.exit(main())
