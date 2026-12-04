#!/usr/bin/env python3
"""Short hardware-decode probe. Never overwrites source_1080p-bench.json."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
BENCH = Path(sys.argv[1] if len(sys.argv) > 1 else REPO / "build/windows-msvc-x64-release/montaduo-media-bench.exe")
PROJECT = Path(sys.argv[2] if len(sys.argv) > 2 else REPO / "build/p0-gates/p0-1080p-2v3a")
MEDIA_MAP = Path(sys.argv[3] if len(sys.argv) > 3 else REPO / "build/p0-gates/p0-1080p-2v3a-media-map.json")
OUT = Path(sys.argv[4] if len(sys.argv) > 4 else REPO / "build/p0-gates/hw-nvdec-probe.json")
MLT_PREFIX = Path(os.environ.get("MONTADUO_MLT_PREFIX", str(REPO.parent / "montaduo-third-party" / "prefix" / "mlt")))

def nvidia_smi() -> Path | None:
    root = os.environ.get("SystemRoot") or os.environ.get("WINDIR")
    if root:
        candidate = Path(root) / "System32" / "nvidia-smi.exe"
        if candidate.exists():
            return candidate
    return None

SMI = nvidia_smi()
FORBIDDEN = REPO / "build/p0-gates/source_1080p-bench.json"


def prepare_env() -> dict:
    env = os.environ.copy()
    prefix = MLT_PREFIX
    env["MONTADUO_MLT_PREFIX"] = str(prefix)
    repo = prefix / "lib" / "mlt"
    if not repo.exists():
        repo = prefix / "lib" / "mlt-7"
    data = prefix / "share" / "mlt"
    if not data.exists():
        data = prefix / "share" / "mlt-7"
    env["MLT_REPOSITORY"] = str(repo)
    env["MLT_DATA"] = str(data)
    env["PATH"] = (
        str(prefix)
        + ";"
        + str(prefix / "bin")
        + ";"
        + str(prefix / "lib")
        + ";"
        + (str(Path(os.environ["VCPKG_ROOT"]) / "installed" / "x64-windows" / "bin") if os.environ.get("VCPKG_ROOT") else "")
        + ";"
        + env.get("PATH", "")
    )
    return env


def smi_util() -> str:
    if SMI is None or not SMI.exists():
        return ""
    r = subprocess.run(
        [str(SMI), "--query-gpu=name,utilization.decoder,utilization.gpu,utilization.encoder",
         "--format=csv,noheader"],
        capture_output=True, text=True, check=False,
    )
    return (r.stdout or r.stderr).strip()


def run_probe(hw: str, env: dict) -> dict:
    out_path = OUT if hw == "cuda" else OUT.with_name(f"hw-{hw}-probe.json")
    if out_path.resolve() == FORBIDDEN.resolve():
        raise SystemExit("refusing to overwrite released software gate json")
    cmd = [
        str(BENCH),
        "--project", str(PROJECT),
        "--media-map", str(MEDIA_MAP),
        "--out", str(out_path),
        "--mlt-prefix", str(MLT_PREFIX),
        "--label", "hw_probe",
        "--seconds", "2",
        "--seeks", "8",
        "--hw", hw,
        "--pump", "240",
    ]
    before = smi_util()
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", env=env, check=False)
    after = smi_util()
    report = {}
    if out_path.exists():
        report = json.loads(out_path.read_text(encoding="utf-8"))
    return {
        "hw": hw,
        "exit": proc.returncode,
        "cmd": cmd,
        "outPath": str(out_path),
        "stdoutTail": (proc.stdout or "")[-4000:],
        "stderrTail": (proc.stderr or "")[-4000:],
        "nvidiaUtilBefore": before,
        "nvidiaUtilAfter": after,
        "usedHardwareDecode": report.get("usedHardwareDecode"),
        "playbackUsedHardwareDecode": (report.get("playback") or {}).get("usedHardwareDecode"),
        "hwDecodePixFmt": report.get("hwDecodePixFmt") or (report.get("playback") or {}).get("hwDecodePixFmt"),
        "hwDecodeEvidence": report.get("hwDecodeEvidence") or (report.get("playback") or {}).get("hwDecodeEvidence"),
        "pump": report.get("pump"),
        "report": report,
    }


def main() -> int:
    if not BENCH.exists():
        print("bench missing", BENCH, file=sys.stderr)
        return 2
    if not PROJECT.exists() or not MEDIA_MAP.exists():
        print("project or media map missing", PROJECT, MEDIA_MAP, file=sys.stderr)
        return 2
    env = prepare_env()
    results = {"hardwareName": smi_util(), "probes": []}
    cuda = run_probe("cuda", env)
    results["probes"].append(cuda)
    claimed = bool(cuda.get("usedHardwareDecode") or cuda.get("playbackUsedHardwareDecode"))
    evidence = (cuda.get("hwDecodeEvidence") or "") + (cuda.get("stderrTail") or "")
    success_log = "av_hwdevice_ctx_create() success" in evidence
    if not claimed and not success_log:
        d3d = run_probe("d3d11va", env)
        results["probes"].append(d3d)
        claimed = bool(d3d.get("usedHardwareDecode") or d3d.get("playbackUsedHardwareDecode"))
        evidence += (d3d.get("hwDecodeEvidence") or "") + (d3d.get("stderrTail") or "")
        success_log = "av_hwdevice_ctx_create() success" in evidence
    results["claimedHardwareDecode"] = claimed
    results["mltHwDeviceSuccessLog"] = success_log
    results["ok"] = claimed or success_log
    summary = OUT.with_name("hw-nvdec-summary.json")
    if summary.resolve() == FORBIDDEN.resolve():
        raise SystemExit("refusing to overwrite released software gate json")
    summary.write_text(json.dumps(results, indent=2, ensure_ascii=False), encoding="utf-8")
    print(json.dumps({k: results[k] for k in results if k != "probes"}, indent=2, ensure_ascii=False))
    for probe in results["probes"]:
        slim = {k: probe[k] for k in probe if k not in {"report", "stdoutTail"}}
        slim["evidenceSnippet"] = (probe.get("hwDecodeEvidence") or "")[-800:]
        print(json.dumps(slim, indent=2, ensure_ascii=False))
    print("summary:", summary)
    return 0 if results["ok"] else 4


if __name__ == "__main__":
    raise SystemExit(main())

