"""Build a 1080p 2V+3A project and run montaduo-media-bench + export checks."""
from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

def resolve_mlt_prefix() -> Path:
    env = os.environ.get("MONTADUO_MLT_PREFIX")
    if env:
        return Path(env)
    candidates = [
        REPO.parent / "montaduo-third-party" / "prefix" / "mlt",
        REPO / "build" / "third-party" / "prefix" / "mlt",
        REPO.parent / "montaduo-third-party" / "mlt",
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate
    return candidates[0]

CLI = Path(sys.argv[1] if len(sys.argv) > 1 else REPO / "build/windows-msvc-x64-release/montaduo-cli.exe")
BENCH = Path(sys.argv[2] if len(sys.argv) > 2 else REPO / "build/windows-msvc-x64-release/montaduo-media-bench.exe")
MEDIA = REPO / "tests/fixtures/media"
OUT = REPO / "build/p0-gates"
MLT_PREFIX = resolve_mlt_prefix()
TB = {"num": 1, "den": 24}


def run(args, check=True):
    completed = subprocess.run([str(CLI), *args], capture_output=True, text=True, encoding="utf-8", timeout=60)
    if check and completed.returncode != 0:
        raise SystemExit(f"{args} exit={completed.returncode}\n{completed.stdout}\n{completed.stderr}")
    body = completed.stdout.strip().splitlines()[-1] if completed.stdout.strip() else "{}"
    return json.loads(body)


def st(pts):
    return {"pts": pts, "timeBase": TB}


def insert(track, clip, asset, begin, end):
    return {
        "op": "insertClip",
        "trackId": track,
        "clipId": clip,
        "assetVersionId": asset,
        "timeline": {"begin": begin, "end": end},
        "sourceStart": st(0),
        "sourceEnd": st(end - begin),
    }


def write_batch(path, request_id, project_id, revision, ops):
    path.write_text(json.dumps({
        "requestId": request_id,
        "projectId": project_id,
        "sequenceId": "seq-1",
        "expectedRevision": revision,
        "operations": ops,
    }), encoding="utf-8")
    return path


def prepare_project(name, videos, audio_assets):
    OUT.mkdir(parents=True, exist_ok=True)
    proj = OUT / name
    if proj.exists():
        import shutil
        shutil.rmtree(proj)
    proj.mkdir(parents=True)
    created = run(["create", str(proj), name, name])
    project_id = created["projectId"]
    ops = []
    media_map = {}
    for asset, path, track, clip, frames in videos:
        run(["import-asset", str(proj), asset, asset, str(path)])
        media_map[asset] = str(path)
        ops.append(insert(track, clip, asset, 0, frames))
    for asset, path, track, clip, frames in audio_assets:
        if asset not in media_map:
            run(["import-asset", str(proj), asset, asset, str(path)])
            media_map[asset] = str(path)
        ops.append(insert(track, clip, asset, 0, frames))
    batch = write_batch(OUT / f"{name}-insert.json", f"{name}-ins", project_id, 0, ops)
    committed = run(["commit", str(proj), str(batch)])
    if not committed.get("ok"):
        raise SystemExit(committed)
    (OUT / f"{name}-media-map.json").write_text(json.dumps(media_map, indent=2), encoding="utf-8")
    return proj, OUT / f"{name}-media-map.json"


def run_bench(proj, media_map, label, seconds, export_name, cuts=None):
    report = OUT / f"{label}-bench.json"
    export = OUT / export_name
    env = os.environ.copy()
    prefix = MLT_PREFIX
    alt = REPO.parent / "montaduo-third-party" / "mlt"
    if not (prefix / "include").exists() and (alt / "include").exists():
        prefix = alt
    vcpkg_bin = ""
    if os.environ.get("VCPKG_ROOT"):
        vcpkg_bin = str(Path(os.environ["VCPKG_ROOT"]) / "installed" / "x64-windows" / "bin") + ";"
    # runtime plugin path
    for key, val in {
        "MLT_REPOSITORY": str(prefix / "lib" / "mlt"),
        "MLT_DATA": str(prefix / "share" / "mlt"),
        "PATH": str(prefix) + ";" + str(prefix / "bin") + ";" + str(prefix / "lib") + ";" + vcpkg_bin + env.get("PATH", ""),
    }.items():
        if key == "PATH":
            env["PATH"] = val
        else:
            # also try prefix root (WINDOWS_DEPLOY)
            env[key] = val
            alt_repo = prefix / "lib" / "mlt-7"
            if key == "MLT_REPOSITORY" and alt_repo.exists():
                env[key] = str(alt_repo)
            for cand in (prefix / "lib" / "mlt", prefix / "lib" / "mlt-7", prefix / "mlt"):
                if cand.exists() and key == "MLT_REPOSITORY":
                    env[key] = str(cand)
            for cand in (prefix / "share" / "mlt", prefix / "share" / "mlt-7"):
                if cand.exists() and key == "MLT_DATA":
                    env[key] = str(cand)
    cmd = [
        str(BENCH),
        "--project", str(proj),
        "--media-map", str(media_map),
        "--out", str(report),
        "--seconds", str(seconds),
        "--seeks", "100",
        "--label", label,
        "--export", str(export),
        "--mlt-prefix", str(prefix),
    ]
    if cuts:
        cmd += ["--cuts", str(cuts)]
    print("RUN", " ".join(cmd))
    completed = subprocess.run(cmd, env=env, text=True, encoding="utf-8", capture_output=True, timeout=900)
    print(completed.stdout[-4000:] if completed.stdout else "")
    if completed.stderr:
        print("STDERR", completed.stderr[-2000:])
    print("bench_exit", completed.returncode)
    return completed.returncode, report, export



def check_exported(export, width, height, out_json, pulses="0,1,2,3"):
    script = REPO / "scripts" / "check_export.py"
    cmd = [
        sys.executable, str(script), str(export),
        "--expect-width", str(width), "--expect-height", str(height),
        "--expect-fps", "24/1",
        "--expect-pulses", pulses,
        "--pulse-tolerance", "0.08",
        "--out", str(out_json),
    ]
    print("CHECK", " ".join(cmd))
    completed = subprocess.run(cmd, text=True, encoding="utf-8", capture_output=True, timeout=120)
    print(completed.stdout)
    if completed.stderr:
        print("STDERR", completed.stderr[-2000:])
    print("check_exit", completed.returncode)
    return completed.returncode, out_json


def main():
    a = MEDIA / "p0_1080p24_longgop.mp4"
    b = MEDIA / "p0_1080p24_source_b.mp4"
    k4 = MEDIA / "p0_4k24_source.mp4"
    # 8s * 24 = 192; 6s * 24 = 144
    proj, mmap = prepare_project(
        "p0-1080p-2v3a",
        videos=[
            ("av-a", a, "V1", "clip-v1", 192),
            ("av-b", b, "V2", "clip-v2", 144),
        ],
        audio_assets=[
            ("av-a", a, "A1", "clip-a1", 192),
            ("av-b", b, "A2", "clip-a2", 144),
            ("av-a", a, "A3", "clip-a3", 192),
        ],
    )
    code, report, export = run_bench(proj, mmap, "source_1080p", 60, "export_1080p.mp4")
    print("1080p report", report, "export", export, "exit", code)
    check_exported(export, 1920, 1080, OUT / "export_1080p-check.json", "0,1,2,3")

    pa = MEDIA / "p0_1080p24_proxy720.mp4"
    pb = MEDIA / "p0_1080p24_source_b_proxy720.mp4"
    if pa.exists() and pb.exists():
        prox, pmmap = prepare_project(
            "p0-1080p-2v3a-proxy",
            videos=[
                ("av-a", pa, "V1", "clip-v1", 192),
                ("av-b", pb, "V2", "clip-v2", 144),
            ],
            audio_assets=[
                ("av-a", pa, "A1", "clip-a1", 192),
                ("av-b", pb, "A2", "clip-a2", 144),
                ("av-a", pa, "A3", "clip-a3", 192),
            ],
        )
        import sqlite3
        dbp = sqlite3.connect(prox / "project.montaduo")
        dbp.execute("UPDATE sequence SET width=1280, height=720")
        dbp.execute("UPDATE project SET width=1280, height=720")
        dbp.commit()
        dbp.close()
        code_p, report_p, export_p = run_bench(prox, pmmap, "proxy", 15, "export_proxy.mp4")
        print("proxy report", report_p, "export", export_p, "exit", code_p, "label=proxy (not source_1080p)")

    hard = MEDIA / "p0_1080p24_hardcuts.mp4"
    if hard.exists():
        code_c, report_c, _ = run_bench(proj, mmap, "hardcuts", 1, "export_hardcuts.mp4", cuts=hard)
        print("hardcuts report", report_c, "exit", code_c)
    if k4.exists():
        proj4, mmap4 = prepare_project(
            "p0-4k-source",
            videos=[("av-4k", k4, "V1", "clip-4k", 96)],
            audio_assets=[("av-4k", k4, "A1", "clip-4k-a", 96)],
        )
        import sqlite3
        db = sqlite3.connect(proj4 / "project.montaduo")
        db.execute("UPDATE sequence SET width=3840, height=2160")
        db.execute("UPDATE project SET width=3840, height=2160")
        db.commit()
        db.close()
        code4, report4, export4 = run_bench(proj4, mmap4, "source_4k", 15, "export_4k.mp4")
        print("4K report", report4, "export", export4, "exit", code4, "label=source_4k (not proxy)")
        check_exported(export4, 3840, 2160, OUT / "export_4k-check.json", "0,1,2,3")


if __name__ == "__main__":
    main()
