#!/usr/bin/env python3
"""M00-M04 Acceptance: B01-B05, red-green same-luma cut, 24->25fps exact rational mapping,
EventSearch parameter isolation, multi-instance targetClipId, explicit empty selection,
stale previewDigest, short-flash and dissolve classification."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


class McpClient:
    def __init__(self, exe: str):
        self.proc = subprocess.Popen(
            [exe],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        self._id = 0
        self._rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test-ref", "version": "1.0"}})

    def _rpc(self, method: str, params: dict):
        self._id += 1
        req = {"jsonrpc": "2.0", "id": self._id, "method": method, "params": params}
        assert self.proc.stdin and self.proc.stdout
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise RuntimeError(f"MCP EOF on {method}: {err}")
        resp = json.loads(line)
        if "error" in resp:
            raise RuntimeError(f"MCP RPC error on {method}: {resp['error']}")
        return resp["result"]

    def call(self, name: str, args: dict):
        res = self._rpc("tools/call", {"name": name, "arguments": args})
        content = res.get("content", [])
        if content and content[0].get("type") == "text":
            return json.loads(content[0]["text"])
        return res

    def close(self):
        try:
            if self.proc.stdin:
                self.proc.stdin.close()
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()


def make_color_concat_mp4(out_path: Path, segments: list[tuple[str, float]], fps: int = 24, size: str = "320x180"):
    inputs = []
    filters = []
    for idx, (color, dur) in enumerate(segments):
        inputs += ["-f", "lavfi", "-i", f"color=c={color}:s={size}:r={fps}:d={dur}"]
        filters.append(f"[{idx}:v]")
    fc = "".join(filters) + f"concat=n={len(segments)}:v=1:a=0[v]"
    cmd = ["ffmpeg", "-y", "-hide_banner", "-loglevel", "error", *inputs, "-filter_complex", fc,
           "-map", "[v]", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "1", str(out_path)]
    subprocess.run(cmd, check=True)


def make_dissolve_mp4(out_path: Path, fps: int = 24):
    cmd = [
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", f"color=c=0xFF0000:s=320x180:r={fps}:d=1.5",
        "-f", "lavfi", "-i", f"color=c=0x0000FF:s=320x180:r={fps}:d=1.5",
        "-filter_complex", "[0:v][1:v]xfade=transition=fade:duration=0.5:offset=1.0[v]",
        "-map", "[v]", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "1", str(out_path)
    ]
    subprocess.run(cmd, check=True)


def main():
    if len(sys.argv) < 3:
        print("Usage: test_reference_breakdown.py <MCP_EXE> <OUT_DIR>")
        sys.exit(2)
    mcp_exe = sys.argv[1]
    out_dir = Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)

    rwb_mp4 = out_dir / "rwb_24.mp4"
    rgb_mp4 = out_dir / "rgb_same_luma_24.mp4"
    flash_mp4 = out_dir / "flash_24.mp4"
    dissolve_mp4 = out_dir / "dissolve_24.mp4"

    make_color_concat_mp4(rwb_mp4, [("0xFF0000", 1.0), ("0xFFFFFF", 1.0), ("0x0000FF", 1.0)], fps=24)
    # B02: red (254,0,0) luma ~76, green (1,128,1) luma ~77, blue (0,0,255)
    make_color_concat_mp4(rgb_mp4, [("0xFE0000", 1.0), ("0x018001", 1.0), ("0x0000FF", 1.0)], fps=24)
    # Short 1-frame flash in the middle of red
    make_color_concat_mp4(flash_mp4, [("0xFF0000", 1.0), ("0xFFFFFF", 1.0 / 24.0), ("0xFF0000", 1.0)], fps=24)
    make_dissolve_mp4(dissolve_mp4, fps=24)

    cli = McpClient(mcp_exe)
    try:
        # === B01: Red/White/Blue in 24fps project ===
        proj_b01 = out_dir / "proj_b01"
        if proj_b01.exists():
            shutil.rmtree(proj_b01)
        r = cli.call("montaduo_create_project", {"path": str(proj_b01), "projectId": "p-b01", "name": "B01", "frameRate": {"num": 24, "den": 1}})
        assert r["ok"], r
        imp = cli.call("montaduo_import_asset", {"assetVersionId": "av-rwb", "mediaPath": str(rwb_mp4), "alias": "rwb"})
        assert imp["ok"], imp
        av = imp["assetVersionId"]
        c = cli.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-b01", "sequenceId": "seq-1", "requestId": "ins-b01", "expectedRevision": 0,
            "operations": [{"op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": av,
                            "timeline": {"begin": 0, "end": 72},
                            "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                            "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}}]
        }})
        assert c["ok"], c
        det = cli.call("montaduo_detect_cuts", {"assetVersionId": av, "threshold": 0.35})
        assert det["ok"] and det["revisionUnchanged"], det
        frames = [x["sourceFrame"] for x in det["candidates"]]
        assert frames == [24, 48], f"B01 expected [24, 48], got {frames}"
        prev = cli.call("montaduo_apply_cuts", {"analysisId": det["analysisId"], "mode": "preview", "sequenceId": "seq-1", "targetClipId": "c1"})
        assert prev["ok"] and prev.get("previewDigest"), prev
        # Test explicit empty candidateIds -> no-op
        noop = cli.call("montaduo_apply_cuts", {"analysisId": det["analysisId"], "mode": "commit", "sequenceId": "seq-1", "targetClipId": "c1", "candidateIds": []})
        assert noop["ok"] and noop["applied"] == 0, noop
        # Test stale previewDigest rejection
        stale = cli.call("montaduo_apply_cuts", {"analysisId": det["analysisId"], "mode": "commit", "sequenceId": "seq-1", "targetClipId": "c1", "previewDigest": "deadbeef"})
        assert not stale["ok"] and stale.get("code") == "stale_preview", stale
        # Commit with valid previewDigest
        app = cli.call("montaduo_apply_cuts", {"analysisId": det["analysisId"], "mode": "commit", "sequenceId": "seq-1", "targetClipId": "c1", "requestId": "app-b01", "previewDigest": prev["previewDigest"]})
        assert app["ok"] and app["applied"] == 2, app
        dump = cli.call("montaduo_dump_sequence", {"sequenceId": "seq-1"})
        clips = dump["sequence"]["videoTracks"][0]["clips"]
        ranges = [(x["timeline"]["begin"], x["timeline"]["end"]) for x in clips]
        assert ranges == [(0, 24), (24, 48), (48, 72)], f"B01 ranges {ranges}"
        print("PASS B01 + empty-selection + stale-preview:", ranges)

        # === B02: Red/Green/Blue (same luminance red vs green) ===
        imp2 = cli.call("montaduo_import_asset", {"assetVersionId": "av-rgb", "mediaPath": str(rgb_mp4), "alias": "rgb"})
        assert imp2["ok"], imp2
        det2 = cli.call("montaduo_detect_cuts", {"assetVersionId": imp2["assetVersionId"], "threshold": 0.35})
        assert det2["ok"], det2
        frames2 = [x["sourceFrame"] for x in det2["candidates"]]
        assert frames2 == [24, 48], f"B02 expected [24, 48], got {frames2} ({det2})"
        print("PASS B02 (same-luma red/green cut):", frames2)

        # === B03: 24fps source in 25fps project -> exact cuts at 25 and 50 ===
        proj_b03 = out_dir / "proj_b03"
        if proj_b03.exists():
            shutil.rmtree(proj_b03)
        r3 = cli.call("montaduo_create_project", {"path": str(proj_b03), "projectId": "p-b03", "name": "B03", "frameRate": {"num": 25, "den": 1}})
        assert r3["ok"], r3
        imp3 = cli.call("montaduo_import_asset", {"assetVersionId": "av-rwb24", "mediaPath": str(rwb_mp4), "alias": "rwb24"})
        av3 = imp3["assetVersionId"]
        # Put TWO instances of the SAME asset on v1 to also test M04 targetClipId isolation!
        c3 = cli.call("montaduo_commit_edit", {"batch": {
            "projectId": "p-b03", "sequenceId": "seq-1", "requestId": "ins-b03", "expectedRevision": 0,
            "operations": [
                {"op": "insertClip", "trackId": "V1", "clipId": "inst-A", "assetVersionId": av3,
                 "timeline": {"begin": 0, "end": 75},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "V1", "clipId": "inst-B", "assetVersionId": av3,
                 "timeline": {"begin": 100, "end": 175},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}}
            ]
        }})
        assert c3["ok"], c3
        det3 = cli.call("montaduo_detect_cuts", {"assetVersionId": av3, "threshold": 0.35})
        assert det3["ok"], det3
        app3 = cli.call("montaduo_apply_cuts", {
            "analysisId": det3["analysisId"], "mode": "commit", "sequenceId": "seq-1",
            "targetClipId": "inst-A", "requestId": "app-b03"
        })
        assert app3["ok"] and app3["applied"] == 2, app3
        dump3 = cli.call("montaduo_dump_sequence", {"sequenceId": "seq-1"})
        clips3 = dump3["sequence"]["videoTracks"][0]["clips"]
        ranges3 = [(x["clipId"], x["timeline"]["begin"], x["timeline"]["end"]) for x in clips3]
        assert ranges3[0][1:] == (0, 25) and ranges3[1][1:] == (25, 50) and ranges3[2][1:] == (50, 75), f"B03 inst-A ranges {ranges3}"
        assert len(ranges3) == 4 and ranges3[3] == ("inst-B", 100, 175), f"M04 inst-B should be untouched! {ranges3}"
        print("PASS B03 (24->25fps cuts at 25,50) + M04 multi-instance isolation:", ranges3)

        # === B04: EventSearch motionThreshold cache isolation ===
        e1 = cli.call("montaduo_index_events", {"assetVersionId": av3, "motionThreshold": 1.0})
        e2 = cli.call("montaduo_index_events", {"assetVersionId": av3, "motionThreshold": 10000.0})
        e3 = cli.call("montaduo_index_events", {"assetVersionId": av3, "motionThreshold": 10000.0, "forceRecompute": True})
        e4 = cli.call("montaduo_index_events", {"assetVersionId": av3, "motionThreshold": 10000.0})
        assert e1["ok"] and e2["ok"] and e3["ok"] and e4["ok"], (e1, e2, e3, e4)
        assert e1["analysisId"] != e2["analysisId"], "B04: different motionThreshold must produce different analysisId"
        assert e2["cacheHit"] is False, "B04: second call with new threshold must NOT hit old cache"
        assert e2["eventCount"] == e3["eventCount"], f"B04: threshold=10000 count mismatch {e2['eventCount']} vs {e3['eventCount']}"
        assert e4["cacheHit"] is True, "B04: repeated same params should hit cache"
        print("PASS B04 (EventSearch parameter isolation):", e1["analysisId"], e2["analysisId"], "counts:", e1["eventCount"], e2["eventCount"])

        # === Short flash & dissolve ===
        imp_f = cli.call("montaduo_import_asset", {"assetVersionId": "av-flash", "mediaPath": str(flash_mp4), "alias": "flash"})
        det_f = cli.call("montaduo_detect_cuts", {"assetVersionId": imp_f["assetVersionId"], "threshold": 0.35})
        hard_f = [x for x in det_f["candidates"] if x.get("type") == "hard"]
        low_f = [x for x in det_f.get("lowConfidenceCandidates", []) if x.get("type") == "flash_candidate"]
        assert len(hard_f) == 0 and len(low_f) >= 1, f"Flash should be flash_candidate, not hard cut: {det_f}"
        print("PASS short-flash classification:", low_f)

        imp_d = cli.call("montaduo_import_asset", {"assetVersionId": "av-dissolve", "mediaPath": str(dissolve_mp4), "alias": "dissolve"})
        det_d = cli.call("montaduo_detect_cuts", {"assetVersionId": imp_d["assetVersionId"], "threshold": 0.35})
        diss = [x for x in det_d["candidates"] if x.get("type") == "dissolve"]
        assert len(diss) >= 1, f"Dissolve should be detected: {det_d}"
        print("PASS dissolve classification:", diss)

        print("ALL M00-M04 CHECKS PASSED!")
    finally:
        cli.close()


if __name__ == "__main__":
    main()
