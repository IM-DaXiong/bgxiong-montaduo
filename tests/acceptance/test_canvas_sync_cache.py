#!/usr/bin/env python3
"""Acceptance: canvas sync cache hot/cold/invalidate via --self-test-canvas-sync and a cold relaunch."""
from __future__ import annotations
import json, os, shutil, subprocess, sys, tempfile, time, hashlib
from pathlib import Path

def reopen(app, repo, media):
    with tempfile.TemporaryDirectory() as tmp:
        fixture = Path(tmp) / "canvas.json"
        video = Path(tmp) / "clip.mp4"
        shutil.copyfile(media, video)
        canvas = json.loads((repo / "tests/fixtures/canvas/mixed-canvas-v2.json").read_text(encoding="utf8"))
        project = hashlib.sha256(os.urandom(32)).hexdigest()
        row = canvas["versions"][0]
        row.update(mediaPath=str(video), width=768, height=432, hasAudio=False,
                   durationPts=98304, timeBase={"num": 1, "den": 12288})
        canvas.update(projectId=project, versions=[row], unavailable=[])

        def launch(*options):
            fixture.write_text(json.dumps(canvas), encoding="utf8")
            p = subprocess.run([app, "--self-test-canvas-reopen", *options, fixture], cwd=app.parent,
                               capture_output=True, text=True, encoding="utf8", errors="replace", timeout=45)
            assert not p.returncode, (p.returncode, p.stdout, p.stderr[-1500:])
            result = json.loads(next(line[7:] for line in p.stdout.splitlines() if line.startswith("reopen ")))
            print("segment", {k: result[k] for k in ("prompts", "coldHits", "sourceHashes", "cacheHashes", "importCalls", "mediaCopyBytes")})
            assert result["mediaSha"] == hashlib.sha256(video.read_bytes()).hexdigest(), result
            return result

        first = launch()
        cache = Path(first["cache"])
        assert cache.name == project and cache.parent.name == "managed"
        assert (cache / "project.manduo").is_file() and (cache / "cache" / "sync.json").is_file()
        try:
            assert first["prompts"] == first["fullSyncs"] == first["mediaCopyFiles"] == 1, first
            row["x"] = 42
            cold = launch()
            assert cold["coldHits"] == 1 and cold["prompts"] == cold["importCalls"] == 0, cold
            if os.name == "nt":
                assert cold["mediaCopyBytes"] == cold["sourceHashes"] == cold["cacheHashes"] == 0, cold
                again = launch()
                assert again["coldHits"] == 1 and again["cacheHashes"] == 0, again
            row["alias"] = "updated"
            renamed = launch()
            assert renamed["title"] == "updated" and renamed["mediaCopyFiles"] == 0, renamed
            original_time = video.stat().st_mtime_ns
            time.sleep(.03)
            data = video.read_bytes()
            video.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
            os.utime(video, ns=(original_time, original_time))
            changed = launch()
            assert changed["fullSyncs"] == changed["mediaCopyFiles"] == 1, changed
            assert Path(changed["cache"]) == cache
            blob = Path(changed["blob"])
            assert blob.parent == cache / "media" and not blob.is_symlink()
            blob.write_bytes(data)
            rebuilt = launch()
            assert rebuilt["fullSyncs"] == rebuilt["mediaCopyFiles"] == 1, rebuilt
            if os.name == "nt":
                assert launch("--save-test-edit")["savedEdit"]
                saved = launch()
                assert saved["coldHits"] == 1 and saved["savedEdit"] and saved["mediaCopyBytes"] == 0, saved
        finally:
            if cache.is_dir() and not cache.is_symlink():
                shutil.rmtree(cache)
            saves = cache.parent.parent / "canvas-saves" / project
            if saves.is_dir() and not saves.is_symlink() and saves.name == project and "qttest" in saves.parts:
                shutil.rmtree(saves)

def main() -> int:
    app = Path(sys.argv[1]).resolve(strict=True)
    repo = Path(__file__).resolve().parents[2]
    media = repo / "prototype" / "media" / "lake.mp4"
    assert media.is_file(), media
    reopen(app, repo, media)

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
