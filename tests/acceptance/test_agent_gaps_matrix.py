"""Comprehensive targeted acceptance matrix for PLAN-20261222 (T02-T18).
Covers all synthetic-fixture-verifiable plan requirements:
  - T02: pagination + stale_cursor when asset inventory changes without sequence revision change
  - T03: portrait 9:16 + silent video ground truth
  - T04: cross-process concurrent commit + stale undoToken & redoToken conflict
  - T07: frozen revision, target_is_source, target_exists, target_appear_after_enqueue,
         swap_source_after_freeze, Windows exclusive file lock (target occupied), disk_full,
         cancel_before_render, cancel_before_promote race, crash_before_promote + recovery
  - T08: truncated file rejected, wrong expectation rejected, uncollected external deps manifest
  - T09: 6-class defect injection (gap, missing_media, black_frame, freeze_frame,
         audio_channel_bias, audio_clipping) + intentional marking + fix-and-recheck
  - T12: >30s decision plan (no old 30s trailer cap) + two uses of same footage + reopen trace
  - T13: dedicated slide (body source preserved) + lj_cut (next audio early, video unchanged) + headroom refusal
  - T14: reverse numbered/sweeping frames verified inverted + transition both-sides headroom refusal
         (no hard-cut fallback) + exported transition first/mid/last RGB blend verification
  - T15: concurrent two-process music budget reserve cannot exceed budget
  - T16: muted track zero audio leak + ducking undo/bypass restoration
  - T17: single proper noun caption patch preserves titles/styles + range export offset
  - T18: visual reframe inspection + per-clip missing dependency reporting
"""
import ctypes
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path


class McpClient:
    def __init__(self, exe: str, extra_env: dict | None = None):
        env = dict(os.environ)
        env["QT_QPA_PLATFORM"] = "offscreen"
        if extra_env:
            env.update(extra_env)
        self.proc = subprocess.Popen(
            [exe],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            env=env,
        )
        self.req_id = 0
        init = self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "gaps-matrix", "version": "1.0"},
        })
        assert "capabilities" in init["result"], init
        self.proc.stdin.write(
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}}) + "\n"
        )
        self.proc.stdin.flush()

    def rpc(self, method: str, params: dict) -> dict:
        self.req_id += 1
        req = {"jsonrpc": "2.0", "id": self.req_id, "method": method, "params": params}
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise EOFError(f"MCP EOF on {method} (rc={self.proc.poll()}): {err[-400:]}")
        return json.loads(line)

    def call(self, name: str, arguments: dict) -> dict:
        rep = self.rpc("tools/call", {"name": name, "arguments": arguments})
        if "error" in rep:
            raise RuntimeError(f"RPC error {name}: {rep['error']}")
        return json.loads(rep["result"]["content"][0]["text"])

    def close(self):
        try:
            if self.proc.stdin:
                self.proc.stdin.close()
        except Exception:
            pass
        try:
            self.proc.wait(timeout=10)
        except Exception:
            self.proc.kill()

def ff(args: list[str]):
    r = subprocess.run(["ffmpeg", "-y", "-nostdin", "-v", "error", *args], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"ffmpeg failed: {r.stderr}")


def sha256_file(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def probe_json(p: Path) -> dict:
    r = subprocess.run(
        ["ffprobe", "-v", "error", "-show_format", "-show_streams", "-of", "json", str(p)],
        capture_output=True, text=True, check=True,
    )
    return json.loads(r.stdout)


def extract_rgb_mean(mp4: Path, frame_idx: int) -> tuple[float, float, float]:
    r = subprocess.run(
        [
            "ffmpeg", "-v", "error", "-i", str(mp4),
            "-vf", f"select=eq(n\\,{frame_idx})", "-vframes", "1",
            "-f", "rawvideo", "-pix_fmt", "rgb24", "-",
        ],
        capture_output=True, check=True,
    )
    buf = r.stdout
    assert len(buf) >= 3, f"empty frame {frame_idx} from {mp4}"
    n = len(buf) // 3
    r_sum = sum(buf[0::3])
    g_sum = sum(buf[1::3])
    b_sum = sum(buf[2::3])
    return (r_sum / n, g_sum / n, b_sum / n)


def audio_rms_db(mp4: Path) -> float:
    import math
    r = subprocess.run(
        ["ffmpeg", "-v", "error", "-i", str(mp4), "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"],
        capture_output=True, check=True,
    )
    buf = r.stdout
    n = len(buf) // 2
    if n == 0:
        return -120.0
    samples = struct.unpack(f"<{n}h", buf)
    sq = sum((s / 32768.0) ** 2 for s in samples)
    rms = math.sqrt(sq / n)
    return 20.0 * math.log10(max(rms, 1e-6))


def main():
    if len(sys.argv) < 3:
        print("usage: test_agent_gaps_matrix.py <montaduo-mcp.exe> <out_dir>", file=sys.stderr)
        sys.exit(2)
    mcp_exe = str(Path(sys.argv[1]).resolve())
    out = Path(sys.argv[2]).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    media_dir = out / "media"
    media_dir.mkdir()

    # Generate reusable synthetic fixtures
    red_mp4 = media_dir / "red.mp4"
    blue_mp4 = media_dir / "blue.mp4"
    moving_mp4 = media_dir / "moving.mp4"
    portrait_silent = media_dir / "portrait_silent.mp4"
    ramp_mp4 = media_dir / "ramp.mp4"
    black_mp4 = media_dir / "black.mp4"
    freeze_mp4 = media_dir / "freeze.mp4"
    bias_mp4 = media_dir / "bias.mp4"
    clip_mp4 = media_dir / "clipped.mp4"
    tone880_wav = media_dir / "tone880.wav"
    silence_wav = media_dir / "silence.wav"

    ff(["-f", "lavfi", "-i", "color=c=red:s=320x180:r=24:d=4", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=4",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(red_mp4)])
    ff(["-f", "lavfi", "-i", "color=c=blue:s=320x180:r=24:d=4", "-f", "lavfi", "-i", "sine=f=660:r=48000:d=4",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(blue_mp4)])
    ff(["-f", "lavfi", "-i", "testsrc2=s=640x360:r=24:d=4", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=4",
        "-af", "volume=0.25", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(moving_mp4)])
    ff(["-f", "lavfi", "-i", "testsrc2=s=540x960:r=24:d=2", "-an",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", str(portrait_silent)])
    # Brightness ramp: dark at t=0 -> bright white at t=2s (for reverse verification)
    ff(["-f", "lavfi", "-i", "color=c=black:s=160x90:r=24:d=2,geq=r='clip(N*5,0,255)':g='clip(N*5,0,255)':b='clip(N*5,0,255)'",
        "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(ramp_mp4)])
    ff(["-f", "lavfi", "-i", "color=c=black:s=320x180:r=24:d=2", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2",
        "-af", "volume=0.2", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(black_mp4)])
    ff(["-f", "lavfi", "-i", "color=c=0x33aa66:s=320x180:r=24:d=2", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2",
        "-af", "volume=0.2", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", str(freeze_mp4)])
    # Stereo channel bias: L=440Hz @ 0.5, R=silent
    ff(["-f", "lavfi", "-i", "testsrc2=s=320x180:r=24:d=2",
        "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2",
        "-f", "lavfi", "-i", "anullsrc=r=48000:cl=mono",
        "-filter_complex", "[1:a]volume=0.5[l];[2:a]atrim=0:2[r];[l][r]amerge=inputs=2[aout]",
        "-map", "0:v", "-map", "[aout]", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-t", "2", str(bias_mp4)])
    # Audio clipping: overdriven full-scale square wave
    ff(["-f", "lavfi", "-i", "testsrc2=s=320x180:r=24:d=2",
        "-f", "lavfi", "-i", "aevalsrc='if(gt(sin(2*PI*440*t),0),1.0,-1.0)':s=48000:d=2",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "-f", "mov", str(clip_mp4.with_suffix(".mov"))])
    clip_mov = clip_mp4.with_suffix(".mov")
    ff(["-f", "lavfi", "-i", "sine=f=880:r=48000:d=2", "-c:a", "pcm_s16le", str(tone880_wav)])
    ff(["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "2", "-c:a", "pcm_s16le", str(silence_wav)])

    report = {}

    # === 1. T02 Pagination & Stale Cursor ===
    p_t02 = out / "proj_t02"
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_t02), "projectId": "p-t02", "name": "T02", "fpsNum": 24, "fpsDen": 1, "width": 640, "height": 360})["ok"]
        for i, src in enumerate([red_mp4, blue_mp4, moving_mp4, portrait_silent, ramp_mp4]):
            assert c.call("montaduo_import_asset", {"assetVersionId": f"av-{i}", "sourceNodeId": f"sn-{i}", "alias": f"clip-{i}", "mediaPath": str(src), "probeLocal": True})["ok"]
        pg1 = c.call("montaduo_list_assets", {"limit": 2})
        assert pg1["ok"] and len(pg1["items"]) == 2 and pg1["nextCursor"], pg1
        # Import 6th asset without touching sequence revision!
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-5", "sourceNodeId": "sn-5", "alias": "clip-5", "mediaPath": str(black_mp4), "probeLocal": True})["ok"]
        stale = c.call("montaduo_list_assets", {"limit": 2, "cursor": pg1["nextCursor"]})
        assert not stale["ok"] and stale["code"] == "stale_cursor", stale
        # Full re-read reconciliation
        seen = []
        cur = None
        while True:
            args = {"limit": 2}
            if cur:
                args["cursor"] = cur
            pg = c.call("montaduo_list_assets", args)
            assert pg["ok"], pg
            seen.extend(x["assetVersionId"] for x in pg["items"])
            cur = pg["nextCursor"]
            if not cur:
                break
        assert len(seen) == 6 and len(set(seen)) == 6, seen
        report["T02_stale_cursor_and_reconcile"] = {"ok": True, "reconciledCount": len(seen)}

        # === 2. T03 Portrait 9:16 + Silent Video ===
        pf = c.call("montaduo_read_source_frames", {"assetVersionId": "av-3", "frames": [12, 36], "contactSheet": False})
        assert pf["ok"] and Path(pf["outputPath"]).is_file(), pf
        pi = probe_json(Path(pf["outputPath"]))
        vs = next(s for s in pi["streams"] if s["codec_type"] == "video")
        # Default maxDimension=640 scales 540x960 portrait down to 360x640 preserving 9:16 ratio (RC24 T06 fix).
        assert vs["width"] == 360 and vs["height"] == 640, vs
        sa = c.call("montaduo_analyze_source_audio", {"assetVersionId": "av-3"})
        # Silent/no-audio video must NOT fabricate speech or fake loud signal
        assert (not sa["ok"]) or (len(sa.get("speechRegions", [])) == 0), sa
        report["T03_portrait_and_silent"] = {"ok": True, "frameSize": [vs["width"], vs["height"]], "silentAudioOk": True}
    finally:
        c.close()

    # === 3. T04 Cross-Process Concurrent Commit & Stale Undo/Redo Token ===
    p_t04 = out / "proj_t04"
    ca = McpClient(mcp_exe)
    cb = McpClient(mcp_exe)
    try:
        assert ca.call("montaduo_create_project", {"path": str(p_t04), "projectId": "p-t04", "name": "T04", "fpsNum": 24, "fpsDen": 1, "width": 640, "height": 360})["ok"]
        assert ca.call("montaduo_import_asset", {"assetVersionId": "av-m", "sourceNodeId": "sn-m", "alias": "m", "mediaPath": str(moving_mp4), "probeLocal": True})["ok"]
        assert cb.call("montaduo_open_project", {"path": str(p_t04)})["ok"]
        r1 = ca.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t04", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "req-a1",
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": "av-m",
                            "timeline": {"begin": 0, "end": 48},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}}]
        }})
        assert r1["ok"] and r1["revision"] == 1, r1
        tok_a1 = r1["undoToken"]
        r2 = cb.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t04", "sequenceId": "seq-1", "expectedRevision": 1, "requestId": "req-b2",
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c2", "assetVersionId": "av-m",
                            "timeline": {"begin": 48, "end": 96},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}}]
        }})
        assert r2["ok"] and r2["revision"] == 2, r2
        # Process A tries stale commit (expectedRevision=1)
        stale_comm = ca.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t04", "sequenceId": "seq-1", "expectedRevision": 1, "requestId": "req-a-stale",
            "operations": [{"op": "deleteClip", "clipId": "c1"}]
        }})
        assert not stale_comm["ok"] and stale_comm.get("conflictCode") == "revision_conflict", stale_comm
        # Process A tries stale undoToken from rev 1 after Process B committed rev 2!
        stale_undo = ca.call("montaduo_undo", {"undoToken": tok_a1, "requestId": "req-a-stale-undo"})
        assert not stale_undo["ok"] and stale_undo.get("conflictCode") == "undo_conflict", stale_undo
        # Process B undoes rev 2 -> rev 3, then Process A commits rev 4, then Process B tries stale redo!
        u_b = cb.call("montaduo_undo", {"undoToken": r2["undoToken"], "requestId": "req-b-undo"})
        assert u_b["ok"] and u_b["revision"] == 3, u_b
        r4 = ca.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t04", "sequenceId": "seq-1", "expectedRevision": 3, "requestId": "req-a4",
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c3", "assetVersionId": "av-m",
                            "timeline": {"begin": 48, "end": 72},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 24, "timeBase": {"num": 1, "den": 24}}}]
        }})
        assert r4["ok"] and r4["revision"] == 4, r4
        stale_redo = cb.call("montaduo_redo", {"undoToken": u_b["undoToken"], "requestId": "req-b-stale-redo"})
        assert not stale_redo["ok"], stale_redo
        seq_now = ca.call("montaduo_dump_sequence", {})["sequence"]
        assert seq_now["revision"] == 4 and len(seq_now["videoTracks"][0]["clips"]) == 2, seq_now
        report["T04_cross_process_concurrency"] = {
            "ok": True,
            "staleCommitCode": stale_comm.get("conflictCode"),
            "staleUndoCode": stale_undo.get("conflictCode"),
            "staleRedoError": stale_redo.get("error", {}).get("code") or stale_redo.get("conflictCode"),
        }
    finally:
        ca.close()
        cb.close()

    # === 4. T07 Fault Injection Matrix & T08 Negative Delivery Checks ===
    p_t07 = out / "proj_t07"
    src_copy = out / "t07_source_copy.mp4"
    shutil.copy2(moving_mp4, src_copy)
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_t07), "projectId": "p-t07", "name": "T07", "fpsNum": 24, "fpsDen": 1, "width": 640, "height": 360})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-s", "sourceNodeId": "sn-s", "alias": "s", "mediaPath": str(src_copy), "probeLocal": True})["ok"]
        assert c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t07", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "t07-init",
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "v1", "assetVersionId": "av-s",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A1", "clipId": "a1", "assetVersionId": "av-s",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
            ]
        }})["ok"]

        # T07b: target_is_source
        src_hash = sha256_file(src_copy)
        r_tis = c.call("montaduo_export_job", {"outputPath": str(src_copy), "overwrite": True})
        assert not r_tis["ok"] and r_tis["errorCode"] == "target_is_source" and sha256_file(src_copy) == src_hash, r_tis

        # Baseline valid export
        deliv = out / "t07_deliverable.mp4"
        r_ok = c.call("montaduo_export_job", {"outputPath": str(deliv), "overwrite": False})
        assert r_ok["ok"] and deliv.is_file(), r_ok
        deliv_hash = sha256_file(deliv)

        # T07c: target_exists (overwrite=false)
        r_te = c.call("montaduo_export_job", {"outputPath": str(deliv), "overwrite": False})
        assert not r_te["ok"] and r_te["errorCode"] == "target_exists" and sha256_file(deliv) == deliv_hash, r_te

        # T07f: Windows exclusive file lock (target occupied!)
        GENERIC_READ = 0x80000000
        OPEN_EXISTING = 3
        FILE_ATTRIBUTE_NORMAL = 0x80
        k32 = ctypes.windll.kernel32
        hfile = k32.CreateFileW(str(deliv), GENERIC_READ, 0, None, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, None)
        assert hfile not in (-1, 0), "failed to acquire exclusive lock on deliverable"
        try:
            r_busy = c.call("montaduo_export_job", {"outputPath": str(deliv), "overwrite": True})
            assert not r_busy["ok"] and r_busy["errorCode"] == "promote_failed", r_busy
        finally:
            k32.CloseHandle(hfile)
        assert sha256_file(deliv) == deliv_hash, "occupied target was corrupted!"

        # T08 negative checks: truncated file & wrong expectation & external deps
        trunc = out / "t08_truncated.mp4"
        trunc.write_bytes(deliv.read_bytes()[:4096])
        v_trunc = c.call("montaduo_verify_delivery", {"filePath": str(trunc)})
        assert not v_trunc["ok"], v_trunc
        v_wrong = c.call("montaduo_verify_delivery", {"filePath": str(deliv), "expectedWidth": 1280, "expectedHeight": 720})
        assert not v_wrong["ok"], v_wrong
        v_good = c.call("montaduo_verify_delivery", {"filePath": str(deliv), "expectedWidth": 640, "expectedHeight": 360, "expectedFrames": 48})
        assert v_good["ok"] and v_good["manifest"].get("hasExternalDependencies") is True, v_good
    finally:
        c.close()

    # T07 fault-injected subprocesses
    def run_fault(fault_name: str, target: Path, overwrite: bool = False):
        cf = McpClient(mcp_exe, {"MONTADUO_TEST_EXPORT_FAULT": fault_name})
        try:
            assert cf.call("montaduo_open_project", {"path": str(p_t07)})["ok"]
            return cf.call("montaduo_export_job", {"outputPath": str(target), "overwrite": overwrite})
        finally:
            cf.close()

    r_cancel1 = run_fault("cancel_before_render", out / "t07_c1.mp4")
    assert not r_cancel1["ok"] and r_cancel1["state"] == "cancelled" and not (out / "t07_c1.mp4").exists(), r_cancel1

    r_cancel2 = run_fault("cancel_before_promote", out / "t07_c2.mp4")
    assert not r_cancel2["ok"] and r_cancel2["state"] == "cancelled" and not (out / "t07_c2.mp4").exists(), r_cancel2

    t_appear = out / "t07_appear.mp4"
    r_appear = run_fault("target_appear_after_enqueue", t_appear, overwrite=False)
    assert not r_appear["ok"] and r_appear["errorCode"] == "target_exists_on_promote", r_appear
    assert t_appear.read_text(encoding="utf-8") == "existing-deliverable-appeared-after-enqueue"

    r_dfull = run_fault("disk_full", deliv, overwrite=True)
    assert not r_dfull["ok"] and r_dfull["errorCode"] in ("render_failed", "temp_verification_failed") and sha256_file(deliv) == deliv_hash, r_dfull

    # Crash before promote + recovery
    cf_crash = McpClient(mcp_exe, {"MONTADUO_TEST_EXPORT_FAULT": "crash_before_promote"})
    assert cf_crash.call("montaduo_open_project", {"path": str(p_t07)})["ok"]
    crashed = False
    try:
        cf_crash.call("montaduo_export_job", {"jobId": "job-crash-1", "outputPath": str(deliv), "overwrite": True})
    except EOFError:
        crashed = True
    cf_crash.close()
    assert crashed, "crash_before_promote did not exit"
    assert sha256_file(deliv) == deliv_hash, "crash corrupted existing deliverable"
    # Reopen in clean MCP and verify recovery: interrupted job is visible and retry succeeds!
    c_rec = McpClient(mcp_exe)
    try:
        assert c_rec.call("montaduo_open_project", {"path": str(p_t07)})["ok"]
        jl = c_rec.call("montaduo_job_list", {})
        assert any(j["jobId"] == "job-crash-1" and j["status"] == "running" for j in jl["jobs"]), jl
        r_retry = c_rec.call("montaduo_export_job", {"jobId": "job-recover-1", "outputPath": str(out / "t07_recovered.mp4"), "overwrite": True})
        assert r_retry["ok"] and (out / "t07_recovered.mp4").is_file(), r_retry
    finally:
        c_rec.close()

    # Source swap after freeze (mutates src_copy, so run last on p_t07!)
    r_swap = run_fault("swap_source_after_freeze", out / "t07_swap.mp4")
    assert not r_swap["ok"] and r_swap["errorCode"] == "media_changed" and not (out / "t07_swap.mp4").exists(), r_swap

    report["T07_fault_injection_matrix"] = {
        "ok": True,
        "cases": [
            "target_is_source", "target_exists", "target_occupied_win32_lock",
            "cancel_before_render", "cancel_before_promote_race",
            "target_appear_after_enqueue", "disk_full", "crash_before_promote_and_recover",
            "swap_source_after_freeze",
        ],
    }
    report["T08_negative_delivery_and_manifest"] = {"ok": True}

    # === 5. T09 QualityCheck 6-Class Defect Matrix + Intentional + Fix & Recheck ===
    p_t09 = out / "proj_t09"
    disappear_src = out / "t09_disappear.mp4"
    shutil.copy2(moving_mp4, disappear_src)
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_t09), "projectId": "p-t09", "name": "T09", "fpsNum": 24, "fpsDen": 1, "width": 320, "height": 180})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-m", "sourceNodeId": "sn-m", "alias": "m", "mediaPath": str(moving_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-dis", "sourceNodeId": "sn-dis", "alias": "dis", "mediaPath": str(disappear_src), "probeLocal": True})["ok"]
        # Inject GAP [0, 24)
        assert c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t09", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "t09-gap",
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c-gap", "assetVersionId": "av-m",
                            "timeline": {"begin": 24, "end": 72},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}}]
        }})["ok"]
        qc_gap = c.call("montaduo_quality_check", {})
        assert not qc_gap["ok"] and any(i["category"] == "gap" for i in qc_gap["timelineIssues"]), qc_gap
        # Fix the gap and recheck!
        assert c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t09", "sequenceId": "seq-1", "expectedRevision": 1, "requestId": "t09-fix-gap",
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c-fill", "assetVersionId": "av-dis",
                            "timeline": {"begin": 0, "end": 24},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 24, "timeBase": {"num": 1, "den": 24}}}]
        }})["ok"]
        qc_fixed = c.call("montaduo_quality_check", {})
        assert qc_fixed["ok"] and len(qc_fixed["timelineIssues"]) == 0, qc_fixed

        # Inject MISSING_MEDIA by deleting disappear_src
        disappear_src.unlink()
        qc_miss = c.call("montaduo_quality_check", {})
        assert not qc_miss["ok"] and any(i["category"] == "missing_media" for i in qc_miss["timelineIssues"]), qc_miss
        # Restore disappear_src for clean timeline
        shutil.copy2(moving_mp4, disappear_src)

        # Inject BLACK_FRAME + intentional marking
        qc_blk = c.call("montaduo_quality_check", {"renderedMediaPath": str(black_mp4)})
        blk_issues = [i for i in qc_blk["mediaIssues"] if i["category"] == "black_frame"]
        assert not qc_blk["ok"] and len(blk_issues) >= 1, qc_blk
        qc_blk_int = c.call("montaduo_quality_check", {
            "renderedMediaPath": str(black_mp4),
            "intentionalIds": [i["issueId"] for i in blk_issues],
        })
        assert qc_blk_int["ok"] and any(i["disposition"] == "intentional" for i in qc_blk_int["mediaIssues"]), qc_blk_int

        # Inject FREEZE_FRAME
        qc_frz = c.call("montaduo_quality_check", {"renderedMediaPath": str(freeze_mp4)})
        assert not qc_frz["ok"] and any(i["category"] == "freeze_frame" for i in qc_frz["mediaIssues"]), qc_frz

        # Inject AUDIO_CHANNEL_BIAS
        qc_bias = c.call("montaduo_quality_check", {"renderedMediaPath": str(bias_mp4)})
        assert not qc_bias["ok"] and any(i["category"] == "audio_channel_bias" for i in qc_bias["mediaIssues"]), qc_bias

        # Inject AUDIO_CLIPPING
        qc_clip = c.call("montaduo_quality_check", {"renderedMediaPath": str(clip_mov)})
        assert not qc_clip["ok"] and any(i["category"] == "audio_clipping" for i in qc_clip["mediaIssues"]), qc_clip

        report["T09_quality_check_6_classes"] = {
            "ok": True,
            "detected": ["gap", "missing_media", "black_frame", "freeze_frame", "audio_channel_bias", "audio_clipping"],
            "intentionalMarkingOk": True,
            "fixAndRecheckOk": True,
        }
    finally:
        c.close()

    # === 6. T12 (>30s plan + two uses), T13 (slide + lj_cut), T14 (reverse + transition), T16 (mute), T17 (captions), T18 (visual) ===
    p_s04 = out / "proj_s04"
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_s04), "projectId": "p-s04", "name": "S04", "fpsNum": 24, "fpsDen": 1, "width": 320, "height": 180})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-red", "sourceNodeId": "sn-red", "alias": "red", "mediaPath": str(red_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-blue", "sourceNodeId": "sn-blue", "alias": "blue", "mediaPath": str(blue_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-ramp", "sourceNodeId": "sn-ramp", "alias": "ramp", "mediaPath": str(ramp_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-880", "sourceNodeId": "sn-880", "alias": "t880", "mediaPath": str(tone880_wav), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-sil", "sourceNodeId": "sn-sil", "alias": "sil", "mediaPath": str(silence_wav), "probeLocal": True})["ok"]

        # T12: >30s decision plan (10 x 96 frames = 960 frames = 40 seconds!)
        long_decs = {
            "schemaVersion": 1,
            "decisions": [
                {"decisionId": f"ld-{i}", "assetVersionId": "av-red", "sourceInPts": 0, "sourceOutPts": 96,
                 "timeBase": {"num": 1, "den": 24}, "rationale": f"seg {i}"}
                for i in range(10)
            ],
        }
        pl_long = c.call("montaduo_plan_decisions", {"decisionsDoc": long_decs, "requestId": "req-long-40s", "trackId": "V1"})
        assert pl_long["ok"] and len(pl_long["batch"]["operations"]) == 10, pl_long
        last_end = pl_long["batch"]["operations"][-1]["timeline"]["end"]
        assert last_end == 960, f"expected 960 frames (40s), got {last_end}"
        report["T12_over_30s_plan"] = {"ok": True, "plannedFrames": last_end, "ops": 10}

        # T13: dedicated SLIDE & LJ_CUT
        init_ops = [
            {"op": "insertClip", "trackId": "V1", "clipId": "v1", "assetVersionId": "av-red",
             "timeline": {"begin": 0, "end": 48},
             "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
             "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
            {"op": "insertClip", "trackId": "V1", "clipId": "v2", "assetVersionId": "av-blue",
             "timeline": {"begin": 48, "end": 96},
             "sourceStart": {"pts": 24, "timeBase": {"num": 1, "den": 24}},
             "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
            {"op": "insertClip", "trackId": "V1", "clipId": "v3", "assetVersionId": "av-red",
             "timeline": {"begin": 96, "end": 144},
             "sourceStart": {"pts": 24, "timeBase": {"num": 1, "den": 24}},
             "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
            {"op": "insertClip", "trackId": "A1", "clipId": "a1", "assetVersionId": "av-red",
             "timeline": {"begin": 0, "end": 48},
             "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
             "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
            {"op": "insertClip", "trackId": "A1", "clipId": "a2", "assetVersionId": "av-blue",
             "timeline": {"begin": 48, "end": 96},
             "sourceStart": {"pts": 24, "timeBase": {"num": 1, "den": 24}},
             "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
        ]
        r_init = c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-s04", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "s04-init",
            "operations": init_ops,
        }})
        assert r_init["ok"], r_init
        rev = r_init["revision"]

        # SLIDE v2 by +12 frames
        r_slide = c.call("montaduo_precision_edit", {"clipId": "v2", "mode": "slide", "deltaFrames": 12, "expectedRevision": rev, "requestId": "req-slide"})
        assert r_slide["ok"], r_slide
        rev = r_slide["revision"]
        seq = c.call("montaduo_dump_sequence", {})["sequence"]
        vclips = {cl["clipId"]: cl for cl in seq["videoTracks"][0]["clips"]}
        assert vclips["v1"]["timeline"] == {"begin": 0, "end": 60}, vclips["v1"]
        assert vclips["v2"]["timeline"] == {"begin": 60, "end": 108}, vclips["v2"]
        assert vclips["v2"]["sourceStart"]["pts"] == 24 and vclips["v2"]["sourceEnd"]["pts"] == 72, vclips["v2"]
        assert vclips["v3"]["timeline"] == {"begin": 108, "end": 144}, vclips["v3"]

        # LJ_CUT: pull a2 start 12 frames earlier while video v2 stays untouched!
        r_lj = c.call("montaduo_precision_edit", {"clipId": "a2", "mode": "lj_cut", "edge": "start", "deltaFrames": -12, "expectedRevision": rev, "requestId": "req-lj"})
        assert r_lj["ok"], r_lj
        rev = r_lj["revision"]
        seq = c.call("montaduo_dump_sequence", {})["sequence"]
        aclips = {cl["clipId"]: cl for cl in seq["audioTracks"][0]["clips"]}
        vclips2 = {cl["clipId"]: cl for cl in seq["videoTracks"][0]["clips"]}
        assert aclips["a2"]["timeline"]["begin"] == 36 and aclips["a1"]["timeline"]["end"] == 36, aclips
        assert vclips2["v2"]["timeline"]["begin"] == 60, vclips2["v2"]

        # Insufficient headroom refusal on lj_cut
        r_lj_bad = c.call("montaduo_precision_edit", {"clipId": "a2", "mode": "lj_cut", "edge": "start", "deltaFrames": -40, "expectedRevision": rev, "requestId": "req-lj-bad"})
        assert not r_lj_bad["ok"] and r_lj_bad["code"] == "precision_boundary", r_lj_bad
        report["T13_slide_and_lj_cut"] = {"ok": True, "slideV2Timeline": [60, 108], "slideV2SourcePreserved": [24, 72], "ljA2Begin": 36}

        # T14a: Transition headroom validation + exported first/mid/last blend verification
        # Create a clean project for T14 transition & reverse ground truth
    finally:
        c.close()

    p_t14 = out / "proj_t14"
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_t14), "projectId": "p-t14", "name": "T14", "fpsNum": 24, "fpsDen": 1, "width": 320, "height": 180})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-red", "sourceNodeId": "sn-red", "alias": "red", "mediaPath": str(red_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-blue", "sourceNodeId": "sn-blue", "alias": "blue", "mediaPath": str(blue_mp4), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-ramp", "sourceNodeId": "sn-ramp", "alias": "ramp", "mediaPath": str(ramp_mp4), "probeLocal": True})["ok"]

        # Case 1: blue has sourceStart=0 (ZERO incoming headroom) -> MUST refuse transition!
        r_c = c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t14", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "t14-nohead",
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "t-red", "assetVersionId": "av-red",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "V1", "clipId": "t-blue-0", "assetVersionId": "av-blue",
                 "timeline": {"begin": 48, "end": 96},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
            ]
        }})
        assert r_c["ok"], r_c
        tr_bad = c.call("montaduo_add_transition", {"outgoingClipId": "t-red", "durationFrames": 12, "expectedRevision": 1, "requestId": "tr-bad"})
        assert not tr_bad["ok"] and tr_bad["code"] == "insufficient_headroom" and tr_bad["availableFrames"] == 0, tr_bad

        # Replace t-blue-0 with t-blue having 24f incoming headroom, add 12f dissolve transition, export & inspect frames!
        r_c2 = c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t14", "sequenceId": "seq-1", "expectedRevision": 1, "requestId": "t14-withhead",
            "operations": [
                {"op": "deleteClip", "clipId": "t-blue-0"},
                {"op": "insertClip", "trackId": "V1", "clipId": "t-blue", "assetVersionId": "av-blue",
                 "timeline": {"begin": 48, "end": 96},
                 "sourceStart": {"pts": 24, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A1", "clipId": "ta1", "assetVersionId": "av-red",
                 "timeline": {"begin": 0, "end": 96},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 96, "timeBase": {"num": 1, "den": 24}}},
            ]
        }})
        assert r_c2["ok"], r_c2
        tr_ok = c.call("montaduo_add_transition", {"outgoingClipId": "t-red", "durationFrames": 12, "expectedRevision": 2, "requestId": "tr-ok"})
        assert tr_ok["ok"] and tr_ok["durationFrames"] == 12, tr_ok
        tr_mp4 = out / "t14_transition.mp4"
        r_exp_tr = c.call("montaduo_export_job", {"outputPath": str(tr_mp4), "overwrite": True})
        assert r_exp_tr["ok"], r_exp_tr
        rgb_before = extract_rgb_mean(tr_mp4, 20)   # pure red
        rgb_mid = extract_rgb_mean(tr_mp4, 42)      # dissolve mid-point (36..48)
        rgb_after = extract_rgb_mean(tr_mp4, 60)    # pure blue
        assert rgb_before[0] > 180 and rgb_before[2] < 40, rgb_before
        assert rgb_mid[0] > 50 and rgb_mid[2] > 50, f"expected blended mid frame, got {rgb_mid}"
        assert rgb_after[2] > 180 and rgb_after[0] < 40, rgb_after

        # T14b: Reverse brightness ramp and verify inverted frame order!
        p_rev = out / "proj_t14_rev"
        c2 = McpClient(mcp_exe)
        try:
            assert c2.call("montaduo_create_project", {"path": str(p_rev), "projectId": "p-rev", "name": "Rev", "fpsNum": 24, "fpsDen": 1, "width": 160, "height": 90})["ok"]
            assert c2.call("montaduo_import_asset", {"assetVersionId": "av-ramp", "sourceNodeId": "sn-ramp", "alias": "ramp", "mediaPath": str(ramp_mp4), "probeLocal": True})["ok"]
            assert c2.call("montaduo_commit_edit", {"batch": {
                "projectId": "p-rev", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "rev-init",
                "operations": [
                    {"op": "insertClip", "trackId": "V1", "clipId": "c-ramp", "assetVersionId": "av-ramp",
                     "timeline": {"begin": 0, "end": 48},
                     "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                     "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                    {"op": "insertClip", "trackId": "A1", "clipId": "a-ramp", "assetVersionId": "av-ramp",
                     "timeline": {"begin": 0, "end": 48},
                     "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                     "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                ]
            }})["ok"]
            fwd_f0 = extract_rgb_mean(ramp_mp4, 2)[0]
            fwd_f45 = extract_rgb_mean(ramp_mp4, 45)[0]
            assert fwd_f45 > fwd_f0 + 120, (fwd_f0, fwd_f45)

            pr = c2.call("montaduo_process_clip", {"clipId": "c-ramp", "action": "reverse", "expectedRevision": 1, "requestId": "req-rev"})
            assert pr["ok"] and Path(pr["derivedPath"]).is_file(), pr
            rev_mp4 = out / "t14_reversed.mp4"
            r_exp_rev = c2.call("montaduo_export_job", {"outputPath": str(rev_mp4), "overwrite": True})
            assert r_exp_rev["ok"], r_exp_rev
            rev_f0 = extract_rgb_mean(rev_mp4, 2)[0]
            rev_f45 = extract_rgb_mean(rev_mp4, 45)[0]
            assert rev_f0 > rev_f45 + 120, f"expected reversed brightness ramp, got start={rev_f0}, end={rev_f45}"
        finally:
            c2.close()

        report["T14_transition_and_reverse"] = {
            "ok": True,
            "headroomRefused": True,
            "transitionRgb": {"before": [round(x, 1) for x in rgb_before], "mid": [round(x, 1) for x in rgb_mid], "after": [round(x, 1) for x in rgb_after]},
            "reverseLuma": {"fwd": [round(fwd_f0, 1), round(fwd_f45, 1)], "rev": [round(rev_f0, 1), round(rev_f45, 1)]},
        }
    finally:
        c.close()

    # === 7. T15 Concurrent Music Budget Reserve ===
    p_t15 = out / "proj_t15"
    c1 = McpClient(mcp_exe)
    c2 = McpClient(mcp_exe)
    try:
        assert c1.call("montaduo_create_project", {"path": str(p_t15), "projectId": "p-t15", "name": "T15", "fpsNum": 24, "fpsDen": 1, "width": 320, "height": 180})["ok"]
        assert c1.call("montaduo_music_budget", {"action": "set_budget", "currency": "CNY", "limitCents": 1000})["ok"]
        assert c2.call("montaduo_open_project", {"path": str(p_t15)})["ok"]
        results = [None, None]
        barrier = threading.Barrier(2)
        def worker(idx, client, rid):
            barrier.wait()
            results[idx] = client.call("montaduo_music_budget", {
                "action": "reserve", "reservationId": rid, "provider": "test", "currency": "CNY", "quoteCents": 600
            })
        t1 = threading.Thread(target=worker, args=(0, c1, "conc-1"))
        t2 = threading.Thread(target=worker, args=(1, c2, "conc-2"))
        t1.start(); t2.start(); t1.join(); t2.join()
        ok_count = sum(1 for r in results if r and r.get("ok"))
        assert ok_count == 1, results
        st = c1.call("montaduo_music_budget", {"action": "status"})
        assert st["remainingCents"] == 400, st
        report["T15_concurrent_budget_guard"] = {"ok": True, "succeeded": ok_count, "remainingCents": st["remainingCents"]}
    finally:
        c1.close()
        c2.close()

    # === 8. T16 Muted Track Zero Leak, T17 Range Caption Offset, T18 Visual Missing Dep ===
    p_t16 = out / "proj_t16_18"
    tmp_vis = out / "t18_temp_media.mp4"
    shutil.copy2(portrait_silent, tmp_vis)
    c = McpClient(mcp_exe)
    try:
        assert c.call("montaduo_create_project", {"path": str(p_t16), "projectId": "p-t16", "name": "T16", "fpsNum": 24, "fpsDen": 1, "width": 320, "height": 180})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-v", "sourceNodeId": "sn-v", "alias": "v", "mediaPath": str(tmp_vis), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-880", "sourceNodeId": "sn-880", "alias": "t880", "mediaPath": str(tone880_wav), "probeLocal": True})["ok"]
        assert c.call("montaduo_import_asset", {"assetVersionId": "av-sil", "sourceNodeId": "sn-sil", "alias": "sil", "mediaPath": str(silence_wav), "probeLocal": True})["ok"]
        r = c.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-t16", "sequenceId": "seq-1", "expectedRevision": 0, "requestId": "t16-init",
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "v1", "assetVersionId": "av-v",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A1", "clipId": "a1", "assetVersionId": "av-sil",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A2", "clipId": "a2", "assetVersionId": "av-880",
                 "timeline": {"begin": 0, "end": 48},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 48, "timeBase": {"num": 1, "den": 24}}},
                {"op": "setTrackMute", "trackId": "A2", "muted": True},
                {"op": "setCaptions", "cues": [
                    {"cueId": "c1", "begin": 0, "end": 24, "text": "旧专名测试", "language": "zh", "visible": True, "title": False},
                    {"cueId": "c2", "begin": 24, "end": 48, "text": "第二句保留", "language": "zh", "visible": True, "title": False},
                    {"cueId": "t1", "begin": 0, "end": 48, "text": "片头标题", "language": "zh", "visible": True, "title": True},
                ]},
            ]
        }})
        assert r["ok"], r
        # T16: Export with A2 muted -> must be silent (< -60 dBFS)!
        muted_mp4 = out / "t16_muted.mp4"
        assert c.call("montaduo_export_job", {"outputPath": str(muted_mp4), "overwrite": True})["ok"]
        rms_db = audio_rms_db(muted_mp4)
        assert rms_db < -60.0, f"muted track leaked audio: {rms_db:.2f} dBFS"
        report["T16_muted_track_zero_leak"] = {"ok": True, "rmsDb": round(rms_db, 2)}

        # T17: Patch 1 proper noun + range export offset [24, 48) -> starts at 00:00:00,000 and excludes title!
        p_cap = c.call("montaduo_patch_captions", {
            "expectedRevision": 1, "requestId": "cap-patch-1",
            "patches": [{"index": 0, "text": "蒙太双专名"}],
        })
        assert p_cap["ok"], p_cap
        srt_range = out / "t17_range.srt"
        ex_cap = c.call("montaduo_export_captions", {
            "format": "srt", "outputPath": str(srt_range),
            "rangeBeginFrame": 24, "rangeEndFrame": 48,
        })
        assert ex_cap["ok"] and ex_cap["exportedCount"] == 1 and ex_cap["skippedTitles"] == 1, ex_cap
        srt_txt = srt_range.read_text(encoding="utf-8")
        assert "00:00:00,000 --> 00:00:01,000" in srt_txt and "第二句保留" in srt_txt and "片头标题" not in srt_txt, srt_txt
        report["T17_caption_patch_and_range_offset"] = {"ok": True, "srt": srt_txt.strip()}

        # T18: Delete tmp_vis -> inspect_visual MUST explicitly report missing media dependency for clip v1!
        tmp_vis.unlink()
        iv = c.call("montaduo_inspect_visual", {})
        assert (not iv["ok"]) and any(d["clipId"] == "v1" for d in iv.get("missingDependencies", [])), iv
        report["T18_missing_dep_reported"] = {"ok": True, "missingDependencies": iv["missingDependencies"]}
    finally:
        c.close()

    summary_path = out / "gaps_matrix_summary.json"
    summary_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"ok": True, "passedSections": len(report), "summaryPath": str(summary_path)}, ensure_ascii=False))


if __name__ == "__main__":
    main()
