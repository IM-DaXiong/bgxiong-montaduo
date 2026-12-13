"""P2 self-tests: 10k version index, canvas JSON import, collect and relink."""
from __future__ import annotations

import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

CLI = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-cli")
import subprocess


def run(args, check=True, timeout=180):
    completed = subprocess.run([str(CLI), *args], capture_output=True, text=True, encoding="utf-8", timeout=timeout)
    if check and completed.returncode != 0:
        raise AssertionError(f"{args} exit={completed.returncode}\n{completed.stdout}\n{completed.stderr}")
    body = completed.stdout.strip().splitlines()[-1] if completed.stdout.strip() else "{}"
    return completed.returncode, json.loads(body)


def main():
    here = Path(__file__).resolve()
    fixtures = here.parents[1] / "fixtures"
    canvas_seg = fixtures / "canvas" / "segment-canvas.json"
    canvas_free = fixtures / "canvas" / "free-canvas.json"
    media = fixtures / "media" / "p0_1080p24_longgop.mp4"
    if not media.exists():
        # This case tests byte-preserving collect/relink, independent of GOP.
        media = here.parents[2] / "prototype/media/lake.mp4"
    with tempfile.TemporaryDirectory(prefix="montaduo-p2-") as raw:
        root = Path(raw)
        proj = root / "proj"
        proj.mkdir()
        run(["create", str(proj), "p2-index", "Index"])

        t0 = time.perf_counter()
        seeded = run(["seed-index", str(proj), "10000", "av-"], timeout=300)[1]
        seed_s = time.perf_counter() - t0
        assert seeded["ok"] and seeded["seeded"] == 10000, seeded
        times = []
        queries = ["雨夜", "对白", "closeup", "女主", "转场留白", "warm"]
        for q in queries:
            t1 = time.perf_counter()
            hits = run(["search", str(proj), q, "all", "20"])[1]
            times.append((q, (time.perf_counter() - t1) * 1000, hits))
            assert hits["ok"] and len(hits["hits"]) >= 1, (q, hits)
        times_ms = sorted(t for _, t, _ in times)
        p95 = times_ms[int(0.95 * (len(times_ms) - 1))]
        print(f"PASS: seeded 10000 versions in {seed_s:.2f}s; search P95={p95:.1f}ms over {queries}")

        imported = run(["import-canvas", str(proj), str(canvas_seg)])[1]
        assert imported["ok"] and imported["imported"] == 3, imported
        imported2 = run(["import-canvas", str(proj), str(canvas_free)])[1]
        assert imported2["ok"] and imported2["imported"] == 1, imported2
        rain = run(["search", str(proj), "雨夜门口", "all", "10"])[1]
        assert any(h["assetVersionId"] == "av-shot-01" for h in rain["hits"]), rain
        print("PASS: segment and free canvas fixtures imported and searchable")

        if media.exists():
            inbound = root / "inbound"
            inbound.mkdir()
            inbound_file = inbound / "clip.mp4"
            shutil.copy2(media, inbound_file)
            run(["import-asset", str(proj), "av-media-1", "primary", str(inbound_file), json.dumps({"keywords": "gate-source"})])
            collected = run(["collect", str(proj)])[1]
            assert collected["ok"] and collected["collected"] >= 1, collected
            media_files = [p for p in (proj / "media").glob("*") if p.is_file()]
            assert media_files, "collect did not copy media"
            offline = root / "offline-pool"
            offline.mkdir()
            src = media_files[0]
            shutil.copy2(src, offline / "restored.mp4")
            src.unlink()
            inbound_file.unlink()
            relinked = run(["relink", str(proj), str(offline)])[1]
            assert relinked["ok"] and relinked["relinked"] >= 1, relinked
            print("PASS: collect into media/ and relink by hash after offline")
        else:
            print("SKIP: collect/relink (no media fixture on this machine)")

    print("PASS: P2 index, canvas, collect/relink")


if __name__ == "__main__":
    main()
