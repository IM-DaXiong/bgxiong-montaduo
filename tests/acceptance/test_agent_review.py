"""S01/S02 acceptance test: external MCP client end-to-end source evidence, safe edit, review & delivery."""
import argparse
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time
import wave

import jsonschema


def run_ffmpeg(args):
    subprocess.run(["ffmpeg", "-y", "-hide_banner", "-loglevel", "error"] + args, check=True)


def run_ffprobe(path):
    p = subprocess.run(
        ["ffprobe", "-v", "error", "-print_format", "json", "-show_format", "-show_streams", str(path)],
        capture_output=True, text=True, check=True,
    )
    return json.loads(p.stdout)


class McpClient:
    def __init__(self, mcp_exe: pathlib.Path, env=None):
        self.proc = subprocess.Popen(
            [str(mcp_exe)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=str(mcp_exe.parent),
            env=env,
        )
        self._id = 0
        self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "test_agent_review", "version": "1.0"},
        })
        self.notify("notifications/initialized", {})

    def notify(self, method, params):
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()

    def rpc(self, method, params=None):
        self._id += 1
        req = {"jsonrpc": "2.0", "id": self._id, "method": method}
        if params is not None:
            req["params"] = params
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read()
            raise RuntimeError(f"MCP exited unexpectedly on {method}: {err}")
        resp = json.loads(line)
        if "error" in resp:
            raise RuntimeError(f"MCP RPC error on {method}: {resp['error']}")
        return resp["result"]

    def call(self, name, arguments=None):
        res = self.rpc("tools/call", {"name": name, "arguments": arguments or {}})
        return json.loads(res["content"][0]["text"])

    def close(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        self.proc.wait(timeout=10)


def make_fixtures(out_dir: pathlib.Path):
    fx = out_dir / "agent_fixtures"
    fx.mkdir(parents=True, exist_ok=True)
    # 1. Continuous 6s two-attempt clip (0-2s fail red + 2-3s laugh 880Hz + 3-6s success green 440Hz), 1080p24
    latte = fx / "latte_two_attempts.mp4"
    if not latte.exists():
        run_ffmpeg([
            "-f", "lavfi", "-i", "color=c=red:s=640x360:r=24:d=2",
            "-f", "lavfi", "-i", "color=c=yellow:s=640x360:r=24:d=1",
            "-f", "lavfi", "-i", "color=c=green:s=640x360:r=24:d=3",
            "-f", "lavfi", "-i", "sine=f=300:r=48000:d=2",
            "-f", "lavfi", "-i", "sine=f=880:r=48000:d=1",
            "-f", "lavfi", "-i", "sine=f=440:r=48000:d=3",
            "-filter_complex", "[0:v][1:v][2:v]concat=n=3:v=1:a=0[v];[3:a][4:a][5:a]concat=n=3:v=0:a=1[a]",
            "-map", "[v]", "-map", "[a]", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2",
            str(latte),
        ])
    # 2. Dual-audio-stream clip (stream 0 = 440Hz loud, stream 1 = quiet 220Hz)
    dual = fx / "dual_audio.mov"
    if not dual.exists():
        run_ffmpeg([
            "-f", "lavfi", "-i", "color=c=blue:s=320x180:r=24:d=2",
            "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2,volume=0.5",
            "-f", "lavfi", "-i", "sine=f=220:r=48000:d=2,volume=0.05",
            "-map", "0:v", "-map", "1:a", "-map", "2:a",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le",
            str(dual),
        ])
    # 3. 1080p24 4s pulse source for S02 pulses.mp4
    pulse_src = fx / "pulse_source.mov"
    if not pulse_src.exists():
        run_ffmpeg([
            "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=24:duration=4",
            "-f", "lavfi", "-i", "aevalsrc='if(lt(mod(t,1),0.05),0.8*sin(2*PI*1000*t),0)':s=48000:d=4",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "-ac", "2",
            str(pulse_src),
        ])
    # 4. Speech fixture for S03
    speech = out_dir / "speech.mov"
    if not speech.exists():
        run_ffmpeg([
            "-f", "lavfi", "-i", "color=c=navy:s=640x360:r=24:d=3",
            "-f", "lavfi", "-i", "sine=f=520:r=48000:d=3,volume=0.25",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "-ac", "1",
            str(speech),
        ])
    return latte, dual, pulse_src, speech


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True)
    ap.add_argument("--sources", required=False, default="")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    rt = pathlib.Path(args.runtime).resolve()
    out = pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    mcp_exe = rt / "montaduo-mcp.exe"
    assert mcp_exe.exists(), f"Missing {mcp_exe}"

    latte, dual, pulse_src, speech = make_fixtures(out)

    env = os.environ.copy()
    if "MLT_PREFIX" not in env and (rt / "lib" / "mlt").exists():
        env["MLT_PREFIX"] = str(rt)

    client = McpClient(mcp_exe, env=env)
    try:
        # T01: discovery + capabilities + schema validation (H01)
        tools = client.rpc("tools/list")["tools"]
        tool_names = {t["name"] for t in tools}
        for req_t in (
            "montaduo_capabilities", "montaduo_list_assets", "montaduo_asset_detail",
            "montaduo_list_folder", "montaduo_inspect_cut", "montaduo_read_source_frames",
            "montaduo_read_source_audio", "montaduo_analyze_source_audio",
            "montaduo_review_program_frames", "montaduo_review_program_range",
            "montaduo_job_status", "montaduo_job_list",
        ):
            assert req_t in tool_names, f"Missing tool {req_t}"

        resources = client.rpc("resources/list")["resources"]
        res_uris = {r["uri"] for r in resources}
        assert "montaduo://contracts/roughcut/v1/media-read.schema.json" in res_uris
        assert "montaduo://contracts/roughcut/v1/job.schema.json" in res_uris

        eb_text = client.rpc("resources/read", {"uri": "montaduo://contracts/roughcut/v1/edit-batch.schema.json"})["contents"][0]["text"]
        eb_schema = json.loads(eb_text)
        # H01 negative test: bare integer sourceStart must be rejected
        bad_batch = {
            "projectId": "p1", "sequenceId": "seq-1", "requestId": "r1", "expectedRevision": 0,
            "operations": [{
                "op": "insertClip", "trackId": "V1", "clipId": "c1", "assetVersionId": "a1",
                "timeline": {"begin": 0, "end": 24},
                "sourceStart": 0, "sourceEnd": {"pts": 24, "timeBase": {"num": 1, "den": 24}}
            }]
        }
        try:
            jsonschema.validate(bad_batch, eb_schema)
            raise AssertionError("H01 regression: bare integer sourceStart was accepted")
        except jsonschema.ValidationError:
            pass

        caps = client.call("montaduo_capabilities")
        assert caps["ok"] and caps["compile"]["media"] is True
        assert caps["runtime"]["media"] == "ready", f"Expected runtime.media=ready, got {caps}"

        # Create isolated project
        proj_dir = out / f"agent_review_proj_{int(time.time())}"
        created = client.call("montaduo_create_project", {
            "path": str(proj_dir), "projectId": "agent-review-1", "name": "AgentReview",
            "fpsNum": 24, "fpsDen": 1,
        })
        assert created["ok"]

        # T02: list folder + import + paginated inventory + stale cursor + detail (dual audio)
        fl = client.call("montaduo_list_folder", {"folderPath": str(latte.parent)})
        assert fl["ok"] and len(fl["files"]) >= 3

        imp1 = client.call("montaduo_import_asset", {
            "assetVersionId": "av-latte", "alias": "01_latte_attempts", "mediaPath": str(latte),
            "keywords": "latte laugh success",
        })
        assert imp1["ok"] and imp1["online"] is True
        imp2 = client.call("montaduo_import_asset", {
            "assetVersionId": "av-dual", "alias": "02_dual_audio", "mediaPath": str(dual),
        })
        assert imp2["ok"]

        page1 = client.call("montaduo_list_assets", {"limit": 1})
        assert page1["ok"] and page1["total"] == 2 and page1["nextCursor"]
        stale_cursor = page1["nextCursor"]
        # Add another asset (offline) without changing sequence revision -> cursor MUST become stale!
        imp3 = client.call("montaduo_import_asset", {
            "assetVersionId": "av-offline", "alias": "03_missing", "mediaPath": str(out / "does_not_exist.mp4"),
        })
        assert imp3["ok"] and imp3["online"] is False
        stale_res = client.call("montaduo_list_assets", {"limit": 1, "cursor": stale_cursor})
        assert stale_res["ok"] is False and stale_res["code"] == "stale_cursor", f"Expected stale_cursor, got {stale_res}"

        full_list = client.call("montaduo_list_assets", {"limit": 50})
        assert full_list["ok"] and full_list["total"] == 3 and full_list["offlineCount"] == 1

        det = client.call("montaduo_asset_detail", {"assetVersionId": "av-dual"})
        assert det["ok"] and det["online"] is True
        assert len(det["audioStreams"]) == 2, f"Expected 2 audio streams, got {det}"

        # T03: source frames + contact sheet + dual stream WAV + audio analysis
        sf = client.call("montaduo_read_source_frames", {
            "assetVersionId": "av-latte", "frames": [12, 54, 108], "maxDimension": 320, "contactSheet": True,
        })
        assert sf["ok"] and len(sf["artifacts"]) == 3 and sf.get("contactSheetPath")
        assert pathlib.Path(sf["contactSheetPath"]).exists()
        for a in sf["artifacts"]:
            assert pathlib.Path(a["path"]).exists()
            assert "rawPts" in a and "streamStart" in a and "offsetPts" in a and "timeBase" in a

        sa0 = client.call("montaduo_read_source_audio", {
            "assetVersionId": "av-dual", "startSec": 0.0, "durationSec": 1.0,
            "audioStreamIndex": det["audioStreams"][0]["streamIndex"],
        })
        sa1 = client.call("montaduo_read_source_audio", {
            "assetVersionId": "av-dual", "startSec": 0.0, "durationSec": 1.0,
            "audioStreamIndex": det["audioStreams"][1]["streamIndex"],
        })
        assert sa0["ok"] and sa1["ok"]
        assert sa0["peakDb"] > sa1["peakDb"] + 10.0, f"Stream 0 should be louder than Stream 1: {sa0['peakDb']} vs {sa1['peakDb']}"
        with wave.open(sa0["artifacts"][0]["path"], "rb") as wf:
            assert wf.getnframes() > 40000

        aa = client.call("montaduo_analyze_source_audio", {"assetVersionId": "av-latte", "buckets": 24})
        assert aa["ok"] and len(aa["waveform"]) == 24 and aa["capabilities"]["mlVad"] is False

        # T04: preview (must return changes!) -> commit -> inspect cut -> idempotency -> conflict -> undo/redo token check
        batch = {
            "projectId": "agent-review-1",
            "sequenceId": "seq-1",
            "requestId": "req-latte-cut-1",
            "expectedRevision": 0,
            "operations": [
                {
                    "op": "insertClip", "trackId": "V1", "clipId": "c-laugh", "assetVersionId": "av-latte",
                    "timeline": {"begin": 0, "end": 24},
                    "sourceStart": {"pts": 48, "timeBase": {"num": 1, "den": 24}},
                    "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}},
                },
                {
                    "op": "insertClip", "trackId": "V1", "clipId": "c-success", "assetVersionId": "av-latte",
                    "timeline": {"begin": 24, "end": 72},
                    "sourceStart": {"pts": 72, "timeBase": {"num": 1, "den": 24}},
                    "sourceEnd": {"pts": 120, "timeBase": {"num": 1, "den": 24}},
                },
            ],
        }
        prev = client.call("montaduo_preview_edit", {"batch": batch})
        assert prev["ok"] and len(prev["changes"]) == 2, f"H03: preview must return changes, got {prev}"

        com = client.call("montaduo_commit_edit", {"batch": batch})
        assert com["ok"] and com["revision"] == 1
        # Idempotent replay
        com_replay = client.call("montaduo_commit_edit", {"batch": batch})
        assert com_replay["ok"] and com_replay["revision"] == 1
        # Same requestId with different payload -> conflict
        bad_replay = dict(batch)
        bad_replay["operations"] = batch["operations"][:1]
        com_conflict = client.call("montaduo_commit_edit", {"batch": bad_replay})
        assert com_conflict["ok"] is False and com_conflict["error"]["code"] == "request_payload_conflict"

        cut_info = client.call("montaduo_inspect_cut", {"clipId": "c-laugh"})
        assert cut_info["ok"] and len(cut_info["matches"]) == 1
        assert cut_info["matches"][0]["nextClipId"] == "c-success"

        # Undo + redo token mismatch check (H03)
        und = client.call("montaduo_undo", {"undoToken": com["undoToken"], "requestId": "req-undo-1"})
        assert und["ok"] and und["revision"] == 2
        bad_redo = client.call("montaduo_redo", {"undoToken": "redo-999", "requestId": "req-redo-bad"})
        assert bad_redo["ok"] is False and bad_redo["error"]["code"] == "redo_conflict"
        good_redo = client.call("montaduo_redo", {"undoToken": und["undoToken"], "requestId": "req-redo-ok"})
        assert good_redo["ok"] and good_redo["revision"] == 3

        # T05: Program composite review frames & mixed audio/video range clip
        pf = client.call("montaduo_review_program_frames", {
            "sequenceId": "seq-1", "frames": [23, 24, 25], "maxDimension": 320, "contactSheet": True,
        })
        assert pf["ok"] and pf["revision"] == 3 and len(pf["artifacts"]) == 3
        for a in pf["artifacts"]:
            assert pathlib.Path(a["path"]).exists()

        pr = client.call("montaduo_review_program_range", {
            "sequenceId": "seq-1", "beginFrame": 0, "endFrame": 72,
        })
        assert pr["ok"] and pr["revision"] == 3
        mp4_path = pathlib.Path(pr["artifacts"][0]["path"])
        assert mp4_path.exists() and mp4_path.stat().st_size > 1000
        probe = run_ffprobe(mp4_path)
        st_types = {s["codec_type"] for s in probe["streams"]}
        assert "video" in st_types and "audio" in st_types, f"Expected video+audio in {mp4_path}: {st_types}"

        # Job lookup check
        js = client.call("montaduo_job_status", {"jobId": pr["jobId"]})
        assert js["ok"] and js["status"] == "succeeded" and js["frozenRevision"] == 3
        jl = client.call("montaduo_job_list", {"limit": 10})
        assert jl["ok"] and len(jl["jobs"]) >= 4

        print(json.dumps({
            "ok": True,
            "tools": len(tools),
            "resources": len(resources),
            "runtimeMedia": caps["runtime"]["media"],
            "reviewMp4": str(mp4_path),
            "speechFixture": str(speech),
        }, ensure_ascii=False))
    finally:
        client.close()


if __name__ == "__main__":
    main()
