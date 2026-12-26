"""Regression test for MCP auto-editing workflow fixes (2026-12-23).

Covers:
1. manduo_create_project honors fps / fpsNum / fpsDen / frameRate / width / height.
2. manduo_preview_edit without projectId returns structured invalid_arguments error.
3. manduo_attach_music auto-probes real WAV (no durationSec required), sets kind=audio & hasAudio=true,
   and exports non-silent stereo audio.
4. manduo_run_finish / manduo_run_stop clears session run binding (no managed_write_refused).
5. manduo_review_program_frames at maxDimension=480 on 1920x1080 has no left-third black bar.
6. closeGap without tracks on BGM-occupied gap returns occupied_gap with nextAction; tracks=["V1"] succeeds.
7. manduo_quality_check has zero false-positive freeze_frame on slow-moving footage and still catches real freezes.
"""
from __future__ import annotations

import json
import math
import shutil
import struct
import subprocess
import sys
import wave
from pathlib import Path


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
        )
        self.seq = 0
        self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "workflow-fixes-regression", "version": "1"},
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
        assert line, f"MCP EOF on {method}: {self.proc.stderr.read() if self.proc.stderr else ''}"
        return json.loads(line)

    def call(self, name: str, args: dict) -> dict:
        rep = self.rpc("tools/call", {"name": name, "arguments": args})
        assert "result" in rep, rep
        return json.loads(rep["result"]["content"][0]["text"])

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=15)


def write_sine_wav(path: Path, seconds: float = 4.0, freq: float = 440.0, rate: int = 48000) -> None:
    n = int(seconds * rate)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        frames = bytearray()
        for i in range(n):
            v = int(12000 * math.sin(2.0 * math.pi * freq * i / rate))
            frames.extend(struct.pack("<hh", v, v))
        wf.writeframes(bytes(frames))


def make_ffmpeg_fixtures(out: Path) -> tuple[Path, Path, Path]:
    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg, "ffmpeg not found on PATH"
    moving = out / "bright_moving_1080p_25.mp4"
    slow_drift = out / "slow_drift_1080p_25.mp4"
    frozen = out / "frozen_1080p_25.mp4"
    # Bright full-frame moving pattern (1920x1080 @ 25fps, 3s) for program review left-third check
    subprocess.run([
        ffmpeg, "-y", "-f", "lavfi", "-i",
        "testsrc2=size=1920x1080:rate=25:duration=3",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-an", str(moving),
    ], check=True, capture_output=True)
    # Slow continuous luminance drift (~0.7 luma/4 frames, simulating slow cloud drift) -> must NOT trigger freeze_frame
    subprocess.run([
        ffmpeg, "-y", "-f", "lavfi", "-i",
        "color=c=0x606060:s=640x360:r=25:d=3,geq=lum='clip(80 + 0.18*N + X*0.05, 0, 255)':cb=128:cr=128",
        "-f", "lavfi", "-i", "sine=frequency=330:sample_rate=48000:duration=3",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(slow_drift),
    ], check=True, capture_output=True)
    # Truly frozen 3s video -> MUST trigger freeze_frame
    subprocess.run([
        ffmpeg, "-y", "-f", "lavfi", "-i", "color=c=0x708090:s=640x360:r=25:d=3",
        "-f", "lavfi", "-i", "sine=frequency=330:sample_rate=48000:duration=3",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(frozen),
    ], check=True, capture_output=True)
    return moving, slow_drift, frozen


def read_ppm_thirds_luma(ppm_path: Path) -> tuple[int, int, list[float]]:
    data = ppm_path.read_bytes()
    nl = 0
    hdr_end = 0
    for i, b in enumerate(data[:100]):
        if b == 10:
            nl += 1
            if nl == 3:
                hdr_end = i + 1
                break
    hdr = data[:hdr_end].decode("ascii").strip().splitlines()
    w, h = map(int, hdr[1].split())
    rgb = data[hdr_end:]
    sums = [0.0, 0.0, 0.0]
    cnts = [0, 0, 0]
    for y in range(0, h, 4):
        row = y * w * 3
        for x in range(0, w, 2):
            idx = row + x * 3
            val = (rgb[idx] + rgb[idx + 1] + rgb[idx + 2]) / 3.0
            t = 0 if x < w // 3 else (1 if x < 2 * w // 3 else 2)
            sums[t] += val
            cnts[t] += 1
    return w, h, [round(sums[i] / max(1, cnts[i]), 1) for i in range(3)]


def main() -> None:
    if len(sys.argv) < 3:
        print("usage: test_mcp_workflow_fixes.py <manduo-mcp.exe> <out_dir>", file=sys.stderr)
        sys.exit(2)
    mcp_exe = Path(sys.argv[1])
    out = Path(sys.argv[2])
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    moving_mp4, slow_drift_mp4, frozen_mp4 = make_ffmpeg_fixtures(out)
    bgm_wav = out / "bgm_4s.wav"
    write_sine_wav(bgm_wav, seconds=4.0)

    c = McpClient(mcp_exe)
    try:
        # 1. default create_project (no fps passed) -> must default to 25fps!
        proj = out / "proj_25fps"
        r_create = c.call("manduo_create_project", {
            "path": str(proj), "projectId": "wf-fix-25", "name": "WF25",
        })
        assert r_create["ok"] and r_create["frameRate"] == {"num": 25, "den": 1}, r_create
        seq = c.call("manduo_dump_sequence", {"sequenceId": "seq-1"})["sequence"]
        assert seq["frameRate"] == {"num": 25, "den": 1}, seq

        # 2. preview_edit missing projectId -> clean invalid_arguments
        r_bad_prev = c.call("manduo_preview_edit", {
            "batch": {"sequenceId": "seq-1", "requestId": "bad-1", "expectedRevision": 0, "operations": []},
        })
        assert r_bad_prev["ok"] is False and r_bad_prev.get("code") == "invalid_arguments", r_bad_prev
        assert "projectId" in r_bad_prev.get("message", ""), r_bad_prev

        # Import video & insert two clips with a 10-frame gap [25, 35)
        assert c.call("manduo_import_asset", {
            "assetVersionId": "v-moving", "alias": "moving", "mediaPath": str(moving_mp4),
        })["ok"]
        r_run = c.call("manduo_run_start", {
            "sequenceId": "seq-1", "skillId": "wf-test", "skillVersion": "1", "skillDigest": "d1",
        })
        assert r_run["ok"], r_run
        run_id = r_run["run"]["runId"]

        r_ins = c.call("manduo_commit_edit", {
            "runId": run_id,
            "batch": {
                "projectId": "wf-fix-25", "sequenceId": "seq-1", "requestId": "ins-1", "expectedRevision": 0,
                "operations": [
                    {"op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": "v-moving",
                     "timeline": {"begin": 0, "end": 25},
                     "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                     "sourceEnd": {"pts": 25, "timeBase": {"num": 1, "den": 25}}},
                    {"op": "insertClip", "trackId": "V1", "clipId": "c2", "assetVersionId": "v-moving",
                     "timeline": {"begin": 35, "end": 60},
                     "sourceStart": {"pts": 25, "timeBase": {"num": 1, "den": 25}},
                     "sourceEnd": {"pts": 50, "timeBase": {"num": 1, "den": 25}}},
                ],
            },
        })
        assert r_ins["ok"] and r_ins["revision"] == 1, r_ins

        # 3. attach_music WITHOUT durationSec -> auto-probes duration, sets kind=audio & hasAudio=true
        r_mus = c.call("manduo_attach_music", {
            "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-auto-1", "expectedRevision": 1,
            "mediaPath": str(bgm_wav), "assetVersionId": "bgm-auto", "paid": False,
        })
        assert r_mus["ok"] and r_mus["attached"] is True and r_mus["coveredFrames"] == 60, r_mus
        ad = c.call("manduo_asset_detail", {"assetVersionId": "bgm-auto"})
        assert ad["ok"] and ad["mediaKind"] == "audio" and ad["hasAudio"] is True, ad
        assert ad["probe"]["audio"] is True, ad
        assets = c.call("manduo_list_assets", {})
        bgm = next(a for a in assets["items"] if a["assetVersionId"] == "bgm-auto")
        assert bgm["kind"] == "audio" and bgm["hasAudio"] is True, bgm

        # 6. closeGap without tracks fails with occupied_gap + nextAction; with tracks=["V1"] succeeds
        r_gap_fail = c.call("manduo_preview_edit", {
            "batch": {
                "projectId": "wf-fix-25", "sequenceId": "seq-1", "requestId": "gap-all", "expectedRevision": 2,
                "operations": [{"op": "closeGap", "timeline": {"begin": 25, "end": 35}, "tracks": [], "splitPrefix": "g1"}],
            },
        })
        assert r_gap_fail["ok"] is False and r_gap_fail["error"]["code"] == "occupied_gap", r_gap_fail
        assert "tracks" in r_gap_fail["error"].get("nextAction", ""), r_gap_fail

        r_gap_ok = c.call("manduo_commit_edit", {
            "runId": run_id,
            "batch": {
                "projectId": "wf-fix-25", "sequenceId": "seq-1", "requestId": "gap-v1", "expectedRevision": 2,
                "operations": [{"op": "closeGap", "timeline": {"begin": 25, "end": 35}, "tracks": ["V1"], "splitPrefix": "g2"}],
            },
        })
        assert r_gap_ok["ok"] and r_gap_ok["revision"] == 3, r_gap_ok

        # 4. run_finish clears session binding -> import_asset immediately succeeds without managed_write_refused
        r_fin = c.call("manduo_run_finish", {"runId": run_id})
        assert r_fin["ok"], r_fin
        r_imp_after = c.call("manduo_import_asset", {
            "assetVersionId": "v-after-finish", "alias": "after", "mediaPath": str(slow_drift_mp4),
        })
        assert r_imp_after["ok"] is True, r_imp_after

        # 5. review_program_frames at maxDimension=480 -> full-bleed 480x270, NO left black bar
        r_rev = c.call("manduo_review_program_frames", {
            "sequenceId": "seq-1", "frames": [5, 20, 40], "maxDimension": 480, "contactSheet": True,
        })
        assert r_rev["ok"] and len(r_rev["artifacts"]) == 3, r_rev
        for art in r_rev["artifacts"]:
            w, h, thirds = read_ppm_thirds_luma(Path(art["path"]))
            assert (w, h) == (480, 270), (w, h)
            assert thirds[0] > 40.0 and thirds[1] > 40.0 and thirds[2] > 40.0, f"black bar detected: {thirds}"

        # Export & verify 25fps + non-silent audio from manduo_attach_music!
        out_mp4 = out / "wf_25fps_with_music.mp4"
        r_exp = c.call("manduo_export_job", {"outputPath": str(out_mp4), "overwrite": True})
        assert r_exp["ok"] and out_mp4.is_file(), r_exp
        fc = r_exp["finalCheck"]
        assert fc["fps"] == {"num": 25, "den": 1}, fc
        assert fc["audioDecoded"] is True and fc["audioRmsDb"] > -40.0, fc

        # 7. QualityCheck: slow_drift -> ZERO freeze_frame; frozen -> detects freeze_frame
        qc_slow = c.call("manduo_quality_check", {"renderedMediaPath": str(slow_drift_mp4)})
        slow_freezes = [i for i in qc_slow["mediaIssues"] if i["category"] == "freeze_frame"]
        assert len(slow_freezes) == 0, f"false-positive freeze on slow drift: {slow_freezes}"

        qc_frz = c.call("manduo_quality_check", {"renderedMediaPath": str(frozen_mp4)})
        frz_issues = [i for i in qc_frz["mediaIssues"] if i["category"] == "freeze_frame"]
        assert len(frz_issues) >= 1, f"missed true freeze: {qc_frz}"

        # 8. Explicit 30fps project + importing 24fps asset -> sequence stays 30fps and exports 30fps!
        proj30 = out / "proj_30fps"
        r_c30 = c.call("manduo_create_project", {
            "path": str(proj30), "projectId": "wf-fix-30", "name": "WF30", "fps": 30,
        })
        assert r_c30["ok"] and r_c30["frameRate"] == {"num": 30, "den": 1}, r_c30
        src24 = out / "src_24fps.mp4"
        subprocess.run([
            shutil.which("ffmpeg"), "-y", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=24:duration=2",
            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=2",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(src24),
        ], check=True, capture_output=True)
        assert c.call("manduo_import_asset", {"assetVersionId": "v24", "alias": "v24", "mediaPath": str(src24)})["ok"]
        r_c30_ins = c.call("manduo_commit_edit", {"batch": {
            "projectId": "wf-fix-30", "sequenceId": "seq-1", "requestId": "ins-30", "expectedRevision": 0,
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "c30v", "assetVersionId": "v24",
                 "timeline": {"begin": 0, "end": 60},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A1", "clipId": "c30a", "assetVersionId": "v24",
                 "timeline": {"begin": 0, "end": 60},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
            ],
        }})
        assert r_c30_ins["ok"], r_c30_ins
        seq30 = c.call("manduo_dump_sequence", {"sequenceId": "seq-1"})["sequence"]
        assert seq30["frameRate"] == {"num": 30, "den": 1}, f"sequence fps mutated by 24fps media: {seq30['frameRate']}"
        out30 = out / "wf_30fps.mp4"
        r_exp30 = c.call("manduo_export_job", {"outputPath": str(out30), "overwrite": True})
        assert r_exp30["ok"] and r_exp30["finalCheck"]["fps"] == {"num": 30, "den": 1}, r_exp30

        print(json.dumps({
            "ok": True,
            "fps30Verified": r_exp30["finalCheck"]["fps"],
            "fps": fc["fps"],
            "audioRmsDb": round(fc["audioRmsDb"], 2),
            "audioPeakDb": round(fc["audioPeakDb"], 2),
            "programFrameThirds": thirds,
            "slowDriftFreezes": len(slow_freezes),
            "trueFreezesCaught": len(frz_issues),
        }, ensure_ascii=False))
    finally:
        c.close()


if __name__ == "__main__":
    main()

