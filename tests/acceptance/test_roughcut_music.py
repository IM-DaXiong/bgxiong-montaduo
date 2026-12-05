"""Music attach: pure trim gate, and the real MCP path when exe paths are passed."""
from __future__ import annotations
import json, subprocess, sys, tempfile
from pathlib import Path

def music_attach_plan(music_result, timeline_end_frames, fps=24, track_id="A_music"):
    if not music_result.get("ok"):
        return {"ok": False, "error": {"code": "music_failed"}}
    if music_result.get("cancelled") or music_result.get("stopped"):
        return {"ok": True, "attached": False, "reason": "run_stopped_keep_host_history"}
    path = music_result.get("mediaPath") or ""
    if not path:
        return {"ok": False, "error": {"code": "music_missing_file"}}
    dur = float(music_result.get("durationSec") or 0)
    frames = int(round(dur * fps)) if dur > 0 else timeline_end_frames
    if timeline_end_frames > 0 and frames > timeline_end_frames:
        frames = timeline_end_frames
    return {"ok": True, "attached": True, "frames": frames, "trackId": track_id}

def rpc(mcp: Path, messages):
    proc = subprocess.run(
        [str(mcp)],
        input="\n".join(json.dumps({"jsonrpc": "2.0", **m}) for m in messages) + "\n",
        capture_output=True, text=True, encoding="utf-8", timeout=40,
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stdout={proc.stdout[-1500:]} stderr={proc.stderr[-800:]}")
    return [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]

def body(replies, id_):
    found = next(r for r in replies if r.get("id") == id_)
    return json.loads(found["result"]["content"][0]["text"])

def mcp_cases(mcp: Path, cli: Path):
    with tempfile.TemporaryDirectory(prefix="montaduo-music-mcp-") as raw:
        root = Path(raw)
        proj = root / "proj"
        media = root / "bgm.wav"
        media.write_bytes(b"RIFFmontaduo")
        created = subprocess.run(
            [str(cli), "create", str(proj), "music-p", "Music", "30000", "1001"],
            capture_output=True, text=True, encoding="utf-8", timeout=20,
        )
        assert created.returncode == 0, created.stderr
        video = {
            "requestId": "video-1", "projectId": "music-p", "sequenceId": "seq-1", "expectedRevision": 0,
            "operations": [{
                "op": "insertClip", "trackId": "V1", "clipId": "video-a", "assetVersionId": "video-av",
                "timeline": {"begin": 0, "end": 90},
                "sourceStart": {"pts": 0, "timeBase": {"num": 1001, "den": 30000}},
                "sourceEnd": {"pts": 90, "timeBase": {"num": 1001, "den": 30000}},
            }],
        }
        skill = {"skillId": "s", "skillVersion": "1", "skillDigest": "d"}
        opened = rpc(mcp, [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "music", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project", "arguments": {"path": str(proj)}}},
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_import_asset",
                                                         "arguments": {"assetVersionId": "video-av", "alias": "镜头", "mediaPath": str(media)}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_commit_edit", "arguments": {"batch": video}}},
            {"id": 5, "method": "tools/call", "params": {"name": "montaduo_run_start",
                                                         "arguments": {"sequenceId": "seq-1", **skill}}},
        ])
        assert body(opened, 4)["ok"] and body(opened, 4)["revision"] == 1
        run_id = body(opened, 5)["run"]["runId"]
        base = [
            {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                         "clientInfo": {"name": "music", "version": "1"}}},
            {"method": "notifications/initialized"},
            {"id": 2, "method": "tools/call", "params": {"name": "montaduo_open_project",
                                                         "arguments": {"path": str(proj), "runId": run_id}}},
        ]
        short = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-short", "expectedRevision": 1,
                "mediaPath": str(media), "durationSec": 1, "assetVersionId": "bgm-av"}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_dump_sequence", "arguments": {"sequenceId": "seq-1"}}},
        ])
        attached = body(short, 3)
        assert attached["attached"] is True and attached["shortfall"] is True and attached["coveredFrames"] == 30, attached
        dumped = body(short, 4)["sequence"]
        video_ids = [c["clipId"] for t in dumped["videoTracks"] for c in t["clips"]]
        assert video_ids == ["video-a"], dumped
        music = [c for t in dumped["audioTracks"] if t["trackId"] == "A_music" for c in t["clips"]]
        assert music and music[0]["sourceStart"]["timeBase"]["num"] == 1001
        occupied = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-again", "expectedRevision": 2,
                "mediaPath": str(media), "durationSec": 10, "assetVersionId": "bgm-av"}}},
        ])
        assert body(occupied, 3)["error"]["code"] == "music_track_occupied", body(occupied, 3)
        replaced = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-long", "expectedRevision": 2,
                "mediaPath": str(media), "durationSec": 10, "assetVersionId": "bgm-av",
                "replaceClipId": music[0]["clipId"], "gainDb": -3}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_dump_sequence", "arguments": {"sequenceId": "seq-1"}}},
        ])
        long = body(replaced, 3)
        assert long["attached"] is True and long["trimmed"] is True and long["coveredFrames"] == 90, long
        after = body(replaced, 4)["sequence"]
        assert [c["clipId"] for t in after["videoTracks"] for c in t["clips"]] == ["video-a"]
        missing = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-missing", "expectedRevision": 3,
                "mediaPath": str(root / "nope.wav"), "durationSec": 1}}},
        ])
        assert body(missing, 3)["error"]["code"] == "music_missing_file"
        nodur = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-nodur", "expectedRevision": 3,
                "mediaPath": str(media)}}},
        ])
        assert body(nodur, 3)["error"]["code"] == "duration_unknown"
        budget = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-paid", "expectedRevision": 3,
                "mediaPath": str(media), "durationSec": 1, "paid": True, "budgetCents": 0, "quoteCents": 10,
                "replaceClipId": "mus-bgm-long"}}},
        ])
        assert body(budget, 3)["error"]["code"] == "no_budget"
        stale = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-stale", "expectedRevision": 1,
                "mediaPath": str(media), "durationSec": 1, "replaceClipId": "mus-bgm-long"}}},
        ])
        assert body(stale, 3)["error"]["code"] == "revision_conflict"
        stopped = rpc(mcp, base + [
            {"id": 3, "method": "tools/call", "params": {"name": "montaduo_run_stop", "arguments": {"runId": run_id}}},
            {"id": 4, "method": "tools/call", "params": {"name": "montaduo_attach_music", "arguments": {
                "runId": run_id, "sequenceId": "seq-1", "requestId": "bgm-late", "expectedRevision": 3,
                "mediaPath": str(media), "durationSec": 1}}},
        ])
        assert body(stopped, 3)["run"]["status"] == "stopped"
        assert body(stopped, 4)["attached"] is False
    return {"short": 30, "trimmed": 90, "videoKept": True, "stoppedLate": False}

def main():
    assert music_attach_plan({"ok": True, "stopped": True}, 720)["attached"] is False
    r = music_attach_plan({"ok": True, "mediaPath": "x.wav", "durationSec": 40}, 24*30)
    assert r["attached"] and r["frames"] == 24*30
    report = {"pure": 2}
    if len(sys.argv) > 2:
        report["mcp"] = mcp_cases(Path(sys.argv[1]), Path(sys.argv[2]))
    print(json.dumps({"ok": True, **report}, ensure_ascii=False))

if __name__ == "__main__":
    main()
