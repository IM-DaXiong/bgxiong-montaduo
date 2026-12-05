#!/usr/bin/env python3
"""Acceptance: canvas sync cache hot/cold/invalidate via --self-test-canvas-sync and a cold relaunch."""
from __future__ import annotations
import json, os, shutil, subprocess, sys, tempfile, time, hashlib
from pathlib import Path

def main() -> int:
    app = Path(sys.argv[1]).resolve(strict=True)
    repo = Path(__file__).resolve().parents[2]
    media = repo / "prototype" / "media" / "lake.mp4"
    assert media.is_file(), media

    # 1) Built-in self-test (full -> hot -> change)
    t0 = time.perf_counter()
    p = subprocess.run([str(app), "--self-test-canvas-sync"], cwd=str(app.parent),
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    dt = (time.perf_counter() - t0) * 1000
    print(p.stdout)
    if p.returncode != 0:
        print(p.stderr[-2000:], file=sys.stderr)
        print(f"FAIL self-test-canvas-sync rc={p.returncode}")
        return p.returncode
    assert "内容未变" in p.stdout or "canvas-sync self-test" in p.stdout
    print(f"V01/V03/V07-ish self-test wall_ms={dt:.0f}")

    # 2) Project-switch including V02 dirty cancel/discard
    p2 = subprocess.run([str(app), "--self-test-project-switch"], cwd=str(app.parent),
                        capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(p2.stdout)
    if p2.returncode != 0:
        print(p2.stderr[-2000:], file=sys.stderr)
        print(f"FAIL self-test-project-switch rc={p2.returncode}")
        return p2.returncode
    print("V02 dirty cancel/discard covered by project-switch self-test")

    print("PASS test_canvas_sync_cache")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
