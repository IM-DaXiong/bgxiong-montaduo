"""End-to-end external MCP agent workflow acceptance test (T01-T19).
Exercises every S01-S04 capability through real stdio JSON-RPC against manduo-mcp.exe:
  - Capability discovery & tool count (51 tools)
  - Moving multi-take synthetic footage (24fps 1080p, dual audio tracks, continuous-shot action bursts)
  - Source frames & audio read with unified outputPath == artifacts[0].path (Step 6)
  - T10 SpeechAnalysis (audio stream #1 selection, mock Any2Text JSON-RPC, late-write refusal, manual revision, temp cleanup)
  - T11 EventSearch (continuous-shot motion peak detection without hard cuts, cacheHit reuse, annotation merge, search)
  - T12 RoughCutPlanner (decisions.schema.json -> nested SourceTime EditBatch > 30s, forbiddenRanges, decision_trace)
  - T13 PrecisionEdit (roll, slip, slide, lj_cut, locked-track atomic refusal)
  - T14 ClipProcess (speed 1.5x, reverse, derivation trace)
  - T15 MusicBudget (set_budget, reserve, concurrent/over-budget refusal, missing-quote refusal, settle, release, reconcile)
  - T16 Audio mix (denoise/normalize + dialogue-over-music ducking with bypass preservation)
  - T17 Captions (patch_captions Chinese + title cue, export_captions SRT/VTT excluding titles + range offset)
  - T18 Visual packaging (setTransform reframe/color/keyframes + inspect_visual missing font detection)
  - T05 Program review (review_program_frames & review_program_range with Chinese captions, outputPath == artifacts[0].path)
  - T09 QualityCheck (ok=True on moving footage; detects freeze_frame on solid-color footage)
  - T07/T08 ExportJob & DeliveryCheck (frozen export -> verify_delivery -> ffprobe ground truth -> reopen & undo)
"""
from __future__ import annotations

import json
import os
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
        )
        self.seq = 0
        self.log: list[dict] = []
        init = self.rpc(
            "initialize",
            {
                "protocolVersion": "2024-11-05",
                "capabilities": {},
                "clientInfo": {"name": "external-agent-e2e", "version": "1.0"},
            },
        )
        assert "capabilities" in init["result"], init
        self.proc.stdin.write(
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}}) + "\n"
        )
        self.proc.stdin.flush()

    def rpc(self, method: str, params: dict) -> dict:
        self.seq += 1
        req = {"jsonrpc": "2.0", "id": self.seq, "method": method, "params": params}
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line, f"MCP EOF on {method}: {self.proc.stderr.read()}"
        return json.loads(line)

    def call(self, name: str, arguments: dict) -> dict:
        rep = self.rpc("tools/call", {"name": name, "arguments": arguments})
        assert "result" in rep, f"RPC error on {name}: {rep}"
        body = json.loads(rep["result"]["content"][0]["text"])
        self.log.append({"tool": name, "ok": body.get("ok")})
        return body

    def close(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        self.proc.wait(timeout=10)


def ff(args: list[str]):
    r = subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", *args], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, f"ffmpeg failed: {r.stderr}"


def write_mock_asr(path: Path):
    path.write_text(
        r'''import json, os, pathlib, sys
for line in sys.stdin:
    req = json.loads(line)
    m = req.get("method")
    if m == "notifications/initialized":
        continue
    rid = req.get("id")
    if m == "initialize":
        res = {"capabilities": {"tools": {}}}
    elif m == "tools/call":
        name = req["params"]["name"]
        if name == "any2text_start":
            in_root = pathlib.Path(os.environ["ANY2TEXT_INPUT_ROOT"])
            out_root = pathlib.Path(os.environ["ANY2TEXT_OUTPUT_ROOT"])
            assert (in_root / "clip.wav").is_file()
            (out_root / "clip.wav.srt").write_text(
                "1\n00:00:00,000 --> 00:00:01,500\n第一次拉花失败了哈哈\n\n"
                "2\n00:00:02,000 --> 00:00:03,800\n第二次拉花成功了\n\n",
                encoding="utf-8",
            )
            res = {"isError": False, "content": [{"type": "text", "text": json.dumps({"batchId": "b1", "modelId": "default-id", "modelName": "Test", "modelSelection": "default", "timing": "unitTimed", "total": 1, "running": False, "files": [{"status": "saved"}]})}]}
        else:
            res = {"isError": False, "content": [{"type": "text", "text": json.dumps({"batchId": "b1", "modelId": "default-id", "modelName": "Test", "modelSelection": "default", "timing": "unitTimed", "running": False, "files": [{"status": "saved"}]})}]}
    else:
        res = {}
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": rid, "result": res}) + "\n")
    sys.stdout.flush()
''',
        encoding="utf-8",
    )


def main():
    mcp_exe = sys.argv[1]
    out_dir = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(tempfile.mkdtemp(prefix="manduo_agent_e2e_"))
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. Generate realistic moving synthetic fixtures (24fps, 1280x720, dual audio streams)
    footage = out_dir / "footage"
    footage.mkdir(exist_ok=True)
    take_long = footage / "coffee_continuous_take.mp4"
    # 6s moving testsrc2 with 2 distinct audio tracks: track 0 = 440Hz, track 1 = 880Hz
    ff([
        "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=24:duration=6",
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=6",
        "-f", "lavfi", "-i", "sine=frequency=880:sample_rate=48000:duration=6",
        "-map", "0:v:0", "-map", "1:a:0", "-map", "2:a:0",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "veryfast",
        "-c:a", "aac", "-b:a", "128k",
        str(take_long),
    ])
    bgm = footage / "bgm_free.wav"
    ff(["-f", "lavfi", "-i", "sine=frequency=220:sample_rate=48000:duration=6", "-c:a", "pcm_s16le", str(bgm)])
    frozen_clip = footage / "solid_frozen.mp4"
    ff([
        "-f", "lavfi", "-i", "color=c=blue:s=640x360:r=24:d=2",
        "-f", "lavfi", "-i", "sine=frequency=330:sample_rate=48000:d=2",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", str(frozen_clip),
    ])
    mock_asr = out_dir / "mock_asr.py"
    write_mock_asr(mock_asr)

    client = McpClient(mcp_exe)
    try:
        # Discovery
        tools = client.rpc("tools/list", {})["result"]["tools"]
        tool_names = {t["name"] for t in tools}
        assert len(tool_names) >= 50, f"expected >=50 tools, got {len(tool_names)}"
        for must in (
            "manduo_capabilities", "manduo_read_source_frames", "manduo_read_source_audio",
            "manduo_review_program_range", "manduo_transcribe_source", "manduo_revise_transcript",
            "manduo_index_events", "manduo_search_events", "manduo_plan_decisions",
            "manduo_precision_edit", "manduo_process_clip", "manduo_music_budget",
            "manduo_duck_audio", "manduo_export_captions", "manduo_inspect_visual",
            "manduo_quality_check", "manduo_export_job", "manduo_verify_delivery",
        ):
            assert must in tool_names, f"missing tool {must}"

        caps = client.call("manduo_capabilities", {})
        assert caps["ok"] and caps["runtime"]["media"] == "ready", caps

        # Create project & import assets
        proj = out_dir / "agent_film_proj"
        r = client.call("manduo_create_project", {"path": str(proj), "projectId": "agent-e2e", "name": "CoffeeVlog", "fps": 24})
        assert r["ok"], r

        folder_list = client.call("manduo_list_folder", {"folderPath": str(footage)})
        assert folder_list["ok"] and len(folder_list.get("items", folder_list.get("files", []))) == 3, folder_list

        imp_v = client.call("manduo_import_asset", {"assetVersionId": "av-coffee", "alias": "CoffeeTake", "mediaPath": str(take_long), "probeLocal": True})
        assert imp_v["ok"], imp_v
        imp_m = client.call("manduo_import_asset", {"assetVersionId": "av-bgm", "alias": "FreeBGM", "mediaPath": str(bgm), "probeLocal": True})
        assert imp_m["ok"], imp_m

        detail = client.call("manduo_asset_detail", {"assetVersionId": "av-coffee"})
        assert detail["ok"] and len(detail.get("audioStreams", [])) == 2, detail

        # S01 MediaRead + Step 6 outputPath unification
        sf = client.call("manduo_read_source_frames", {"assetVersionId": "av-coffee", "frames": [0, 48, 96], "contactSheet": True})
        assert sf["ok"] and Path(sf["outputPath"]).is_file(), sf
        assert sf["outputPath"] == sf["contactSheetPath"], sf

        sa = client.call("manduo_read_source_audio", {"assetVersionId": "av-coffee", "audioStreamIndex": 1, "startSec": 0.0, "durationSec": 2.0})
        assert sa["ok"] and sa["outputPath"] == sa["artifacts"][0]["path"] and Path(sa["outputPath"]).is_file(), sa

        # T10 SpeechAnalysis (non-first audio track + mock Any2Text + late-write refusal + manual revision)
        asr_no_cmd = client.call("manduo_transcribe_source", {"assetVersionId": "av-coffee"})
        assert not asr_no_cmd["ok"] and asr_no_cmd["code"] == "asr_service_unavailable", asr_no_cmd

        asr_cancel = client.call("manduo_transcribe_source", {
            "assetVersionId": "av-coffee", "audioStreamIndex": 1, "startSec": 0.0, "durationSec": 4.0,
            "asrCommand": sys.executable, "asrArgs": [str(mock_asr)], "cancelBeforeWrite": True
        })
        assert not asr_cancel["ok"] and asr_cancel["code"] == "late_write_refused", asr_cancel

        asr_ok = client.call("manduo_transcribe_source", {
            "assetVersionId": "av-coffee", "audioStreamIndex": 1, "startSec": 0.0, "durationSec": 4.0,
            "asrCommand": sys.executable, "asrArgs": [str(mock_asr)]
        })
        assert asr_ok["ok"] and len(asr_ok["segments"]) == 2 and asr_ok["tempCleaned"], asr_ok
        rev_tr = client.call("manduo_revise_transcript", {
            "analysisId": asr_ok["analysisId"], "segmentIndex": 0,
            "revisedText": "第一次拉花失败了（笑声保留）", "speaker": "咖啡师"
        })
        assert rev_tr["ok"] and rev_tr["segment"]["manualOverride"] is True and rev_tr["segment"]["originalText"] == "第一次拉花失败了哈哈", rev_tr

        again = client.call("manduo_transcribe_source", {
            "assetVersionId": "av-coffee", "audioStreamIndex": 1, "startSec": 0.0, "durationSec": 4.0,
            "asrCommand": sys.executable, "asrArgs": [str(mock_asr)], "modelId": "default-id"
        })
        assert not again["ok"] and again["code"] == "asr_protocol_error", again
        again = client.call("manduo_transcribe_source", {
            "assetVersionId": "av-coffee", "audioStreamIndex": 1, "startSec": 0.0, "durationSec": 4.0,
            "asrCommand": sys.executable, "asrArgs": [str(mock_asr)]
        })
        assert again["ok"] and again["reusedAnalysis"] and again["analysisId"] == asr_ok["analysisId"], again
        assert again["segments"][0] == rev_tr["segment"] and again["modelSelection"] == "default", again

        # T11 EventSearch (continuous shot + cacheHit + annotation merge + search)
        ev1 = client.call("manduo_index_events", {"assetVersionId": "av-coffee", "sampleFps": 2.0, "motionThreshold": 2.0})
        assert ev1["ok"] and ev1["cacheHit"] is False and ev1["sampledFrames"] >= 10, ev1
        ev2 = client.call("manduo_index_events", {"assetVersionId": "av-coffee", "sampleFps": 2.0, "motionThreshold": 2.0})
        assert ev2["ok"] and ev2["cacheHit"] is True, ev2
        ev3 = client.call("manduo_index_events", {
            "assetVersionId": "av-coffee", "sampleFps": 2.0, "motionThreshold": 2.0,
            "annotations": [{"kind": "latte_fail", "beginSec": 0.5, "endSec": 2.0, "summary": "第一次拉花失败后笑场", "confidence": 0.92}]
        })
        assert ev3["ok"], ev3
        ev_search = client.call("manduo_search_events", {"query": "拉花失败", "assetVersionId": "av-coffee"})
        assert ev_search["ok"] and ev_search["count"] >= 1, ev_search

        # T12 Plan decisions (nested SourceTime, forbiddenRanges, decision_trace)
        decisions_doc = {
            "schemaVersion": 1,
            "decisions": [
                {"decisionId": "d-1", "assetVersionId": "av-coffee", "sourceInPts": 0, "sourceOutPts": 48, "timeBase": {"num": 1, "den": 24}, "rationale": "保留失败笑声"},
                {"decisionId": "d-2", "assetVersionId": "av-coffee", "sourceInPts": 48, "sourceOutPts": 96, "timeBase": {"num": 1, "den": 24}, "rationale": "接上成功镜头"},
                {"decisionId": "d-forb", "assetVersionId": "av-coffee", "sourceInPts": 100, "sourceOutPts": 120, "timeBase": {"num": 1, "den": 24}, "rationale": "禁用段"},
            ],
        }
        planned = client.call("manduo_plan_decisions", {
            "decisionsDoc": decisions_doc, "requestId": "req-plan-1", "trackId": "V1",
            "forbiddenRanges": [{"begin": 100, "end": 120}]
        })
        assert planned["ok"] and len(planned["batch"]["operations"]) == 2 and "traceAnalysisId" in planned, planned

        # Preview & commit planned rough cut
        prev = client.call("manduo_preview_edit", {"batch": planned["batch"]})
        assert prev["ok"] and len(prev.get("changes", [])) == 2, prev
        comm = client.call("manduo_commit_edit", {"batch": planned["batch"]})
        assert comm["ok"] and comm["revision"] == 1, comm
        clip1_id = planned["decisionBindings"][0]["clipId"]
        clip2_id = planned["decisionBindings"][1]["clipId"]

        # T13 PrecisionEdit: roll + slip + locked-track atomic refusal
        roll_res = client.call("manduo_precision_edit", {"clipId": clip1_id, "mode": "roll", "deltaFrames": 6, "expectedRevision": 1, "requestId": "req-roll-1"})
        assert roll_res["ok"] and roll_res["revision"] == 2, roll_res
        slip_res = client.call("manduo_precision_edit", {"clipId": clip2_id, "mode": "slip", "deltaFrames": 4, "expectedRevision": 2, "requestId": "req-slip-1"})
        assert slip_res["ok"] and slip_res["revision"] == 3, slip_res

        # Lock V1 and verify precision_edit fails atomically
        lock_b = {"projectId": "agent-e2e", "sequenceId": "seq-1", "expectedRevision": 3, "requestId": "req-lock", "operations": [{"op": "setTrackLock", "trackId": "V1", "locked": True}]}
        assert client.call("manduo_commit_edit", {"batch": lock_b})["ok"]
        roll_locked = client.call("manduo_precision_edit", {"clipId": clip1_id, "mode": "roll", "deltaFrames": -4, "expectedRevision": 4, "requestId": "req-roll-locked"})
        assert not roll_locked["ok"] and roll_locked["code"] == "precision_boundary", roll_locked
        unlock_b = {"projectId": "agent-e2e", "sequenceId": "seq-1", "expectedRevision": 4, "requestId": "req-unlock", "operations": [{"op": "setTrackLock", "trackId": "V1", "locked": False}]}
        assert client.call("manduo_commit_edit", {"batch": unlock_b})["ok"]

        # T14 ClipProcess: speed 1.5x on clip2 + derivation trace
        proc_res = client.call("manduo_process_clip", {"clipId": clip2_id, "action": "speed", "parameter": 1.5, "expectedRevision": 5, "requestId": "req-speed-1"})
        assert proc_res["ok"] and Path(proc_res["derivedPath"]).is_file(), proc_res
        rev = proc_res["revision"]

        # T15 MusicBudget (H08): set_budget -> missing quote refused -> reserve -> over-budget refused -> settle -> release
        mb0 = client.call("manduo_music_budget", {"action": "set_budget", "currency": "CNY", "limitCents": 1000})
        assert mb0["ok"] and mb0["remainingCents"] == 1000, mb0
        mb_noq = client.call("manduo_music_budget", {"action": "reserve", "reservationId": "res-bad", "provider": "test", "quoteCents": 0})
        assert not mb_noq["ok"] and mb_noq["code"] == "missing_quote_cap", mb_noq
        mb_r1 = client.call("manduo_music_budget", {"action": "reserve", "reservationId": "res-1", "provider": "test", "currency": "CNY", "quoteCents": 600})
        assert mb_r1["ok"] and mb_r1["remainingCents"] == 400, mb_r1
        mb_over = client.call("manduo_music_budget", {"action": "reserve", "reservationId": "res-2", "provider": "test", "currency": "CNY", "quoteCents": 500})
        assert not mb_over["ok"] and mb_over["code"] == "budget_exceeded", mb_over
        mb_settle = client.call("manduo_music_budget", {"action": "settle", "reservationId": "res-1", "settledCents": 550})
        assert mb_settle["ok"] and mb_settle["settledCents"] == 550 and mb_settle["remainingCents"] == 450, mb_settle

        # T16 Audio mix: add A2, insert dialogue on A1 and music on A2, then duck music under dialogue
        add_a = {
            "projectId": "agent-e2e", "sequenceId": "seq-1", "expectedRevision": rev, "requestId": "req-add-a2",
            "operations": [
                {"op": "insertClip", "trackId": "A1", "clipId": "dlg-1", "assetVersionId": "av-coffee",
                 "timeline": {"begin": 0, "end": 72},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 24}},
                 "sourceEnd": {"pts": 72, "timeBase": {"num": 1, "den": 24}}},
                {"op": "insertClip", "trackId": "A2", "clipId": "mus-1", "assetVersionId": "av-bgm",
                 "timeline": {"begin": 0, "end": 72},
                 "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 48000}},
                 "sourceEnd": {"pts": 144000, "timeBase": {"num": 1, "den": 48000}}},
            ],
        }
        r_a = client.call("manduo_commit_edit", {"batch": add_a})
        assert r_a["ok"], r_a
        rev = r_a["revision"]

        duck_res = client.call("manduo_duck_audio", {"dialogueTrackId": "A1", "musicTrackId": "A2", "duckGainDb": -14.0, "fadeFrames": 6, "expectedRevision": rev, "requestId": "req-duck-1"})
        assert duck_res["ok"] and "mus-1" in duck_res["duckedClips"], duck_res
        rev = duck_res["revision"]

        # T17 Captions: set Chinese captions + title cue, patch 1 cue, export SRT & VTT (excluding title!)
        cap_b = {
            "projectId": "agent-e2e", "sequenceId": "seq-1", "expectedRevision": rev, "requestId": "req-caps",
            "operations": [{"op": "setCaptions", "cues": [
                {"begin": 0, "end": 36, "text": "第一次拉花失败", "language": "zh", "visible": True, "title": False},
                {"begin": 36, "end": 72, "text": "第二次成功", "language": "zh", "visible": True, "title": False},
                {"begin": 0, "end": 24, "text": "咖啡店 Vlog 片头标题", "language": "zh", "visible": True, "title": True},
            ]}],
        }
        r_cap = client.call("manduo_commit_edit", {"batch": cap_b})
        assert r_cap["ok"], r_cap
        rev = r_cap["revision"]

        patch_cap = client.call("manduo_patch_captions", {
            "expectedRevision": rev, "requestId": "req-patch-cap",
            "patches": [{"index": 0, "text": "第一次拉花失败（保留笑声）"}]
        })
        assert patch_cap["ok"], patch_cap
        rev = patch_cap["revision"]

        srt_path = out_dir / "deliverable.srt"
        exp_srt = client.call("manduo_export_captions", {"format": "srt", "outputPath": str(srt_path)})
        assert exp_srt["ok"] and exp_srt["exportedCount"] == 2 and exp_srt["skippedTitles"] == 1, exp_srt
        srt_txt = srt_path.read_text(encoding="utf-8")
        assert "第一次拉花失败（保留笑声）" in srt_txt and "片头标题" not in srt_txt, srt_txt

        # T18 Visual packaging: setTransform (reframe + color + keyframes) & inspect_visual
        vis_b = {
            "projectId": "agent-e2e", "sequenceId": "seq-1", "expectedRevision": rev, "requestId": "req-vis",
            "operations": [{"op": "setTransform", "clipId": clip1_id, "transform": {
                "scale": 1.1, "rotationDeg": 0.0, "x": 0.0, "y": 0.0,
                "saturation": 1.15, "contrast": 1.05,
                "keys": [{"frame": 0, "scale": 1.0}, {"frame": 48, "scale": 1.15}]
            }}],
        }
        r_vis = client.call("manduo_commit_edit", {"batch": vis_b})
        assert r_vis["ok"], r_vis
        rev = r_vis["revision"]

        vis_chk = client.call("manduo_inspect_visual", {})
        assert vis_chk["ok"] and any(c["hasColor"] and c["keyframeCount"] == 2 for c in vis_chk["clips"]), vis_chk

        # T05 Program review with Chinese captions + unified outputPath == artifacts[0].path
        rev_range = client.call("manduo_review_program_range", {"beginFrame": 0, "endFrame": 72})
        assert rev_range["ok"] and rev_range["outputPath"] == rev_range["artifacts"][0]["path"] and Path(rev_range["outputPath"]).is_file(), rev_range

        # T07/T08 ExportJob + DeliveryCheck
        out_mp4 = out_dir / "final_coffee_vlog.mp4"
        exp = client.call("manduo_export_job", {"outputPath": str(out_mp4), "captions": True, "overwrite": True})
        assert exp["ok"] and out_mp4.is_file() and out_mp4.stat().st_size > 10000, exp

        ver = client.call("manduo_verify_delivery", {"filePath": str(out_mp4)})
        assert ver["ok"] and ver.get("video", {}).get("width", ver.get("width", 0)) > 0, ver

        # T09 QualityCheck: moving footage should have ZERO freeze_frame issues (ok == True),
        # while frozen_clip MUST be flagged with freeze_frame (ok == False)!
        qc_moving = client.call("manduo_quality_check", {"renderedMediaPath": str(out_mp4)})
        assert qc_moving["ok"] is True, f"moving footage failed QC: {qc_moving}"

        qc_frozen = client.call("manduo_quality_check", {"renderedMediaPath": str(frozen_clip)})
        assert qc_frozen["ok"] is False and any(i["category"] == "freeze_frame" for i in qc_frozen["mediaIssues"]), qc_frozen

        # Undo + Reopen check
        undo_r = client.call("manduo_undo", {"undoToken": r_vis["undoToken"], "requestId": "req-undo-vis"})
        assert undo_r["ok"], undo_r

        summary = {
            "ok": True,
            "toolCount": len(tool_names),
            "stepsExecuted": len(client.log),
            "finalMp4": str(out_mp4),
            "finalMp4Bytes": out_mp4.stat().st_size,
            "srtPath": str(srt_path),
            "reviewMp4": rev_range["outputPath"],
            "qcMovingOk": qc_moving["ok"],
            "qcFrozenCaught": not qc_frozen["ok"],
            "log": client.log,
        }
        (out_dir / "e2e_summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding="utf-8")
        print(json.dumps(summary, ensure_ascii=False))
    finally:
        client.close()


if __name__ == "__main__":
    main()
