"""Music attach plan: trim long, refuse when stopped, keep host history."""
from __future__ import annotations
import json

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

def main():
    assert music_attach_plan({"ok": True, "stopped": True}, 720)["attached"] is False
    r = music_attach_plan({"ok": True, "mediaPath": "x.wav", "durationSec": 40}, 24*30)
    assert r["attached"] and r["frames"] == 24*30
    print(json.dumps({"ok": True, "cases": 2}, ensure_ascii=False))

if __name__ == "__main__":
    main()
