"""K2 Acceptance Test: Frame-accurate speed-ramp preview, export, and variable-speed audio."""
from __future__ import annotations

import array
import json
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


class McpClient:
    def __init__(self, mcp_exe: Path):
        self.proc = subprocess.Popen(
            [str(mcp_exe)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=str(mcp_exe.parent),
            env=build_runtime_env(mcp_exe),
        )
        self.seq = 0
        self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "speed-ramp-k2-test", "version": "1"},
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
            rc = self.proc.wait(timeout=5)
            raise AssertionError(f"MCP EOF on {method} (rc={hex(rc & 0xffffffff)}): {self.proc.stderr.read() if self.proc.stderr else ''}")
        return json.loads(line)

    def call(self, name: str, args: dict) -> dict:
        rep = self.rpc("tools/call", {"name": name, "arguments": args})
        assert "result" in rep, rep
        return json.loads(rep["result"]["content"][0]["text"])

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=15)


def run_ffmpeg(*args: str | Path) -> bytes:
    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg, "ffmpeg not found in PATH"
    p = subprocess.run([ffmpeg, "-nostdin", "-v", "error", *[str(a) for a in args]], capture_output=True, timeout=120)
    assert p.returncode == 0, f"ffmpeg failed: {p.stderr.decode(errors='replace')}"
    return p.stdout


def decode_frame_ids(video_path: Path) -> list[int]:
    pixels = run_ffmpeg("-i", video_path, "-an", "-vf", "scale=10:1:flags=area", "-pix_fmt", "gray", "-f", "rawvideo", "-")
    return [sum((v > 120) << i for i, v in enumerate(pixels[k:k + 10])) for k in range(0, len(pixels), 10)]


def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="manduo-k2-speed-") as tmp:
        root = Path(tmp)
        source = root / "numbered_25fps.mov"
        raw = root / "numbered.gray"
        n_frames = 100
        with raw.open("wb") as f:
            for frame in range(n_frames):
                row = b"".join(bytes([225 if frame & (1 << i) else 16]) * 32 for i in range(10))
                f.write(row * 180)
        run_ffmpeg(
            "-f", "rawvideo", "-pix_fmt", "gray", "-s", "320x180", "-r", "25", "-i", raw,
            "-f", "lavfi", "-i", "aevalsrc=0.25*sin(2*PI*440*t)|0.25*sin(2*PI*440*t):d=4:s=48000",
            "-ac", "2", "-c:v", "mpeg4", "-q:v", "1", "-c:a", "pcm_s16le", source
        )

        client = McpClient(mcp_exe)
        try:
            proj_dir = root / "proj"
            c = client.call("manduo_create_project", {
                "path": str(proj_dir),
                "projectId": "k2-speed",
                "name": "K2 Speed Test",
                "fps": 25,
                "width": 320,
                "height": 180,
            })
            assert c.get("ok"), c

            imp = client.call("manduo_import_asset", {
                "assetVersionId": "av-num",
                "alias": "numbered_25fps",
                "mediaPath": str(source),
            })
            assert imp.get("ok"), imp

            seq_id = c.get("sequenceId", "seq-1")
            ins = client.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "k2-speed",
                    "sequenceId": seq_id,
                    "expectedRevision": 0,
                    "requestId": "k2-ins",
                    "operations": [{
                        "op": "insertClip",
                        "trackId": "V1",
                        "clipId": "c1",
                        "assetVersionId": "av-num",
                        "timeline": {"begin": 0, "end": 100},
                        "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                        "sourceEnd": {"pts": 100, "timeBase": {"num": 1, "den": 25}},
                    }],
                }
            })
            assert ins.get("ok"), ins

            # 1. Constant 50% speed -> 200 frames (8s), 440Hz audio -> ~220Hz
            half = client.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "k2-speed",
                    "sequenceId": seq_id,
                    "expectedRevision": ins.get("revision", ins.get("newRevision")),
                    "requestId": "k2-half",
                    "operations": [{
                        "op": "setSpeedCurve",
                        "clipId": "c1",
                        "durationMode": "ripple",
                        "speed": {
                            "durationMode": "ripple",
                            "preservePitch": False,
                            "keys": [{"source": 0.0, "speed": 0.5, "preset": "linear", "lastPreset": "linear"}],
                        },
                    }],
                }
            })
            assert half.get("ok"), half

            out_half = root / "export_half.mp4"
            exp1 = client.call("manduo_export_job", {
                "outputPath": str(out_half),
                "overwrite": True,
            })
            assert exp1.get("ok"), exp1
            assert out_half.exists() and out_half.stat().st_size > 1000

            ids_half = decode_frame_ids(out_half)
            assert len(ids_half) == 200, f"expected 200 frames, got {len(ids_half)}"
            mismatches = []
            for t, actual in enumerate(ids_half):
                expected = min(99, round(t * 0.5))
                if abs(actual - expected) > 1:
                    mismatches.append((t, expected, actual))
            assert not mismatches, f"50% speed frame mismatches: {mismatches[:10]}"

            pcm = array.array("h", run_ffmpeg("-i", out_half, "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"))
            dur_sec = len(pcm) / 48000.0
            assert 7.8 <= dur_sec <= 8.2, f"expected ~8.0s audio, got {dur_sec:.2f}s"
            mid_slice = pcm[48000 * 2:48000 * 3]
            peak = max(abs(x) for x in mid_slice)
            assert peak > 1000, f"audio unexpectedly silent: peak={peak}"
            crossings = sum(1 for a, b in zip(mid_slice, mid_slice[1:]) if a < 0 <= b)
            assert 205 <= crossings <= 235, f"expected ~220Hz pitch-shifted audio, got {crossings}Hz"
            print(f"50% constant speed OK: frames={len(ids_half)}, audio={dur_sec:.2f}s, pitch={crossings}Hz")

            # 2. Curved easeInOut ramp (100% -> 25% -> 100%)
            ramp = client.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "k2-speed",
                    "sequenceId": seq_id,
                    "expectedRevision": half.get("revision", half.get("newRevision")),
                    "requestId": "k2-ramp",
                    "operations": [{
                        "op": "setSpeedCurve",
                        "clipId": "c1",
                        "durationMode": "ripple",
                        "speed": {
                            "durationMode": "ripple",
                            "preservePitch": False,
                            "keys": [
                                {"source": 20.0, "speed": 1.0, "preset": "easeInOut", "lastPreset": "easeInOut"},
                                {"source": 30.0, "speed": 0.25, "preset": "linear", "lastPreset": "linear"},
                                {"source": 70.0, "speed": 0.25, "preset": "easeInOut", "lastPreset": "easeInOut"},
                                {"source": 80.0, "speed": 1.0, "preset": "linear", "lastPreset": "linear"},
                            ],
                        },
                    }],
                }
            })
            assert ramp.get("ok"), ramp

            out_ramp = root / "export_ramp.mp4"
            exp2 = client.call("manduo_export_job", {
                "outputPath": str(out_ramp),
                "overwrite": True,
            })
            assert exp2.get("ok"), exp2
            ids_ramp = decode_frame_ids(out_ramp)
            assert len(ids_ramp) > 200, f"expected >200 frames for middle slow-mo, got {len(ids_ramp)}"
            non_mono = [(i, ids_ramp[i - 1], ids_ramp[i]) for i in range(1, len(ids_ramp)) if ids_ramp[i] < ids_ramp[i - 1]]
            assert not non_mono, f"non-monotonic source frames: {non_mono[:10]}"

            rev = client.call("manduo_review_program_frames", {
                "frames": [10, len(ids_ramp) // 2, len(ids_ramp) - 10],
                "maxDimension": 320,
            })
            assert rev.get("ok"), rev
            for item in rev.get("artifacts", rev.get("frames", [])):
                img_path = Path(item["path"])
                assert img_path.exists()
                prev_ids = decode_frame_ids(img_path)
                assert len(prev_ids) == 1
                t_idx = item["frame"]
                assert abs(prev_ids[0] - ids_ramp[t_idx]) <= 1, (
                    f"preview vs export mismatch at frame {t_idx}: preview={prev_ids[0]}, export={ids_ramp[t_idx]}"
                )
            print(f"Middle slow-mo ramp OK: frames={len(ids_ramp)}, preview==export verified at 3 checkpoints")
            # K6 MCP checks: capabilities, manduo_set_speed_curve, manduo_inspect_visual
            caps = client.call("manduo_capabilities", {})
            assert caps.get("compile", {}).get("speedRamp") is True, f"speedRamp cap missing: {caps}"
            set_res = client.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "template": "middle",
                "slowSpeed": 0.25,
                "durationMode": "ripple",
            })
            assert set_res.get("ok") is True and set_res.get("afterDurationFrames", 0) > 100, f"set_speed_curve failed: {set_res}"
            dump = client.call("manduo_dump_sequence", {"sequenceId": seq_id})
            v1_clips = [cl for tr in dump.get("sequence", dump).get("videoTracks", []) for cl in tr.get("clips", []) if cl.get("clipId") == "c1"]
            assert v1_clips and len(v1_clips[0].get("speed", {}).get("keys", [])) == 4, f"dump_sequence missing speed: {v1_clips}"
            insp = client.call("manduo_inspect_visual", {"sequenceId": seq_id})
            c1_insp = [cl for cl in insp.get("clips", []) if cl.get("clipId") == "c1"]
            assert c1_insp and c1_insp[0].get("hasSpeedCurve") is True and c1_insp[0].get("speedKeyframeCount") == 4, f"inspect_visual failed: {insp}"
            # Legacy process_clip speed/reverse/freeze must reject clip with active speed ramp curve
            for act in ("speed", "reverse", "freeze"):
                conf = client.call("manduo_process_clip", {
                    "sequenceId": seq_id,
                    "clipId": "c1",
                    "action": act,
                    "parameter": 1.5 if act == "speed" else 1.0,
                })
                assert conf.get("ok") is False and conf.get("code") == "speed_curve_conflict", f"expected speed_curve_conflict for {act}: {conf}"
            clr_res = client.call("manduo_set_speed_curve", {
                "sequenceId": seq_id,
                "clipId": "c1",
                "clear": True,
            })
            assert clr_res.get("ok") is True and clr_res.get("afterDurationFrames") == 100, f"clear failed: {clr_res}"
            insp2 = client.call("manduo_inspect_visual", {"sequenceId": seq_id})
            c1_insp2 = [cl for cl in insp2.get("clips", []) if cl.get("clipId") == "c1"]
            assert c1_insp2 and c1_insp2[0].get("hasSpeedCurve") is False, f"expected cleared: {insp2}"
            print("K6 MCP checks OK: speedRamp=True, template=4 keys, inspect_visual ok, clear ok")
            print("PASS: K2+K6 speed-ramp rendering, export, preview consistency, audio resampling, and MCP tools")
            return 0
        finally:
            client.close()


if __name__ == "__main__":
    sys.exit(main())
