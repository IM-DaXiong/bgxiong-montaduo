"""RoughCutPlanner: ranked candidates -> insertClip ops within ~30s."""
from __future__ import annotations
import json, math

def plan_inserts(rows, sequence_id="seq-1", track_id="V1", fps=24):
    ops = []
    timeline = 0
    for i, row in enumerate(rows, 1):
        asset = row.get("assetVersionId") or ""
        if not asset:
            continue
        frames = max(1, int(round(float(row.get("durationSec", 2)) * fps)))
        begin, end = timeline, timeline + frames
        ops.append({
            "op": "insertClip",
            "clipId": f"rc-{i}",
            "trackId": track_id,
            "assetVersionId": asset,
            "timelineBegin": begin,
            "timelineEnd": end,
            "sequenceId": sequence_id,
        })
        timeline = end
        if timeline >= fps * 30:
            break
    return {"ok": True, "operations": ops, "timelineEnd": timeline, "fps": fps}

def main():
    rows = [
        {"candidateId": "c2", "assetVersionId": "av2", "durationSec": 3},
        {"candidateId": "c0", "assetVersionId": "av0", "durationSec": 2.4},
        {"candidateId": "c1", "assetVersionId": "av1", "durationSec": 2},
    ]
    out = plan_inserts(rows)
    assert out["ok"] and len(out["operations"]) == 3
    assert out["timelineEnd"] == 24*3 + int(round(2.4*24)) + 24*2
    print(json.dumps(out, ensure_ascii=False))

if __name__ == "__main__":
    main()
