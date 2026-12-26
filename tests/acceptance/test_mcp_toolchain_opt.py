import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def build_runtime_env(mcp_exe: Path) -> dict[str, str]:
    env = os.environ.copy()
    if any((mcp_exe.parent / "lib" / d).is_dir() for d in ("mlt", "mlt-7")):
        env["MANDUO_MLT_PREFIX"] = str(mcp_exe.parent)
        return env
    repo = mcp_exe.parent.parent.parent
    bins = [
        repo / "third-party" / "qt" / "6.8.3" / "msvc2022_64" / "bin",
        repo / "third-party" / "prefix" / "mlt",
        repo / "third-party" / "vcpkg-ffmpeg-9.0.2-install" / "x64-windows" / "bin",
        repo / "third-party" / "vcpkg-installed" / "x64-windows" / "bin",
    ]
    extra = [str(b) for b in bins if b.is_dir()]
    if extra:
        env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
    env["MANDUO_MLT_PREFIX"] = str(repo / "third-party" / "prefix" / "mlt")
    return env


class McpClient:
    def __init__(self, mcp_exe: Path, extra_env: dict[str, str] | None = None):
        env = build_runtime_env(mcp_exe)
        if extra_env:
            env.update(extra_env)
        self.proc = subprocess.Popen(
            [str(mcp_exe)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=str(mcp_exe.parent),
            env=env,
        )
        self._id = 0
        init = self.rpc("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "test-mcp-opt", "version": "1.0"},
        })
        assert "serverInfo" in init, f"init failed: {init}"
        self.notify("notifications/initialized", {})

    def notify(self, method: str, params: dict) -> None:
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()

    def rpc(self, method: str, params: dict) -> dict:
        self._id += 1
        req = {"jsonrpc": "2.0", "id": self._id, "method": method, "params": params}
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line, f"MCP EOF on {method}: {self.proc.stderr.read() if self.proc.stderr else ''}"
        msg = json.loads(line)
        assert "error" not in msg, f"RPC error on {method}: {msg}"
        return msg["result"]

    def call_raw(self, name: str, args: dict) -> tuple[dict, int]:
        res = self.rpc("tools/call", {"name": name, "arguments": args})
        text = res["content"][0]["text"]
        return json.loads(text), len(text.encode("utf-8"))

    def call(self, name: str, args: dict) -> dict:
        data, _ = self.call_raw(name, args)
        return data

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=15)


def run_ffmpeg(*args: str | Path) -> None:
    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg, "ffmpeg not found"
    p = subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", *[str(a) for a in args]],
                       capture_output=True, timeout=120)
    assert p.returncode == 0, f"ffmpeg failed: {p.stderr.decode('utf-8', 'replace')}"


def main() -> int:
    mcp_exe = Path(sys.argv[1]).resolve()
    cli_exe = mcp_exe.parent / "manduo-cli.exe"
    metrics: dict = {}

    with tempfile.TemporaryDirectory(prefix="manduo-opt-test-") as tmp:
        root = Path(tmp)
        media_dir = root / "media"
        media_dir.mkdir()

        # Generate 1 base 1080p25 2s test video + 15 copies (16 assets total) for P1-1 benchmark
        base_mp4 = media_dir / "clip_00.mp4"
        run_ffmpeg(
            "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=25:duration=2",
            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=2",
            "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-ar", "48000", "-ac", "2",
            base_mp4,
        )
        asset_paths = [base_mp4]
        for i in range(1, 16):
            dst = media_dir / f"clip_{i:02d}.mp4"
            shutil.copy2(base_mp4, dst)
            asset_paths.append(dst)

        # Generate 10s 1080p25 clip for P2-2 hwAccel vs sw export benchmark & P2-3 async cancel
        long_mp4 = media_dir / "long_10s.mp4"
        run_ffmpeg(
            "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=25:duration=10",
            "-f", "lavfi", "-i", "sine=frequency=520:sample_rate=48000:duration=10",
            "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-ar", "48000", "-ac", "2",
            long_mp4,
        )

        # Create folder with 250 fake media files + 30 txt files for P1-2
        big_dir = root / "big_folder"
        (big_dir / "sub1").mkdir(parents=True)
        (big_dir / "sub2").mkdir(parents=True)
        for i in range(250):
            sub = "sub1" if i % 2 == 0 else "sub2"
            ext = ".mp4" if i < 200 else ".mov"
            (big_dir / sub / f"shot_{i:04d}{ext}").write_bytes(b"0" * 16)
        for i in range(30):
            (big_dir / f"note_{i:02d}.txt").write_text("hi", encoding="utf-8")

        client = McpClient(mcp_exe)
        try:
            # Verify capabilities
            caps = client.call("manduo_capabilities", {})
            assert caps["ok"] and caps["compile"]["batchImport"] is True
            assert caps["compile"]["hwAccelExport"] is True
            assert caps["compile"]["asyncExport"] is True
            assert caps["compile"]["programEngineCache"] is True

            # P1-2: list_folder pagination & filtering
            lf_def, lf_def_bytes = client.call_raw("manduo_list_folder", {"folderPath": str(big_dir), "recursive": True})
            assert lf_def["ok"] and lf_def["totalCount"] == 250 and lf_def["count"] == 100 and lf_def["truncated"] is True
            assert lf_def_bytes < 16384, f"default list_folder too large: {lf_def_bytes}B"
            lf_page2 = client.call("manduo_list_folder", {"folderPath": str(big_dir), "recursive": True, "offset": 200, "limit": 100})
            assert lf_page2["ok"] and lf_page2["count"] == 50 and lf_page2["truncated"] is False
            lf_all = client.call("manduo_list_folder", {"folderPath": str(big_dir), "recursive": True, "mediaOnly": False, "limit": 500})
            assert lf_all["ok"] and lf_all["totalCount"] == 280 and lf_all["count"] == 280
            lf_mov = client.call("manduo_list_folder", {"folderPath": str(big_dir), "recursive": True, "extensions": ["mov"]})
            assert lf_mov["ok"] and lf_mov["totalCount"] == 50 and lf_mov["count"] == 50
            metrics["P1-2"] = {"defaultBytes": lf_def_bytes, "defaultCount": lf_def["count"], "totalCount": lf_def["totalCount"]}

            # P1-1: Sequential vs batch parallel import (16 assets + 1 missing for error isolation)
            proj_seq = root / "proj_seq"
            assert client.call("manduo_create_project", {"path": str(proj_seq), "projectId": "p-seq", "fps": 25})["ok"]
            t0 = time.perf_counter()
            for i, p in enumerate(asset_paths):
                r = client.call("manduo_import_asset", {"assetVersionId": f"s-{i:02d}", "alias": f"S{i}", "mediaPath": str(p)})
                assert r["ok"]
            seq_import_s = time.perf_counter() - t0

            proj_batch = root / "proj_batch"
            assert client.call("manduo_create_project", {"path": str(proj_batch), "projectId": "p-batch", "fps": 25})["ok"]
            batch_items = [{"assetVersionId": f"b-{i:02d}", "alias": f"B{i}", "mediaPath": str(p)} for i, p in enumerate(asset_paths)]
            batch_items.append({"assetVersionId": "b-missing", "alias": "Missing", "mediaPath": str(root / "nope.mp4")})
            t0 = time.perf_counter()
            br = client.call("manduo_import_assets", {"items": batch_items})
            batch_import_s = time.perf_counter() - t0
            assert br["ok"] is False  # 1 failed item
            assert br["importedCount"] == 16 and br["failedCount"] == 1 and br["totalCount"] == 17
            assert br["items"][-1]["code"] == "media_not_found"
            assert len(client.call("manduo_list_assets", {})["items"]) == 16
            metrics["P1-1"] = {"seq16Sec": round(seq_import_s, 3), "batch16Sec": round(batch_import_s, 3), "speedup": round(seq_import_s / max(batch_import_s, 1e-4), 2)}

            # Import long_10s for timeline tests
            assert client.call("manduo_import_asset", {"assetVersionId": "long10", "alias": "Long10", "mediaPath": str(long_mp4)})["ok"]

            # P1-4: Batch read_source_frames (4 assets + 1 missing)
            t0 = time.perf_counter()
            for i in range(4):
                r = client.call("manduo_read_source_frames", {"assetVersionId": f"b-{i:02d}", "frames": [0, 25], "maxDimension": 320})
                assert r["ok"] and len(r["artifacts"]) == 2
            single_sf_s = time.perf_counter() - t0

            t0 = time.perf_counter()
            bsf = client.call("manduo_read_source_frames", {
                "maxDimension": 320,
                "items": [
                    {"assetVersionId": "b-04", "frames": [0, 25]},
                    {"assetVersionId": "b-05", "frames": [0, 25]},
                    {"assetVersionId": "b-06", "frames": [0, 25]},
                    {"assetVersionId": "b-07", "frames": [0, 25]},
                    {"assetVersionId": "does-not-exist", "frames": [0]},
                ]
            })
            batch_sf_s = time.perf_counter() - t0
            assert bsf["kind"] == "source_frames_batch"
            assert bsf["succeededCount"] == 4 and bsf["failedCount"] == 1 and bsf["ok"] is False
            for idx in range(4):
                assert bsf["items"][idx]["ok"] and len(bsf["items"][idx]["artifacts"]) == 2
            assert bsf["items"][4]["code"] == "asset_not_found"
            metrics["P1-4"] = {"single4Sec": round(single_sf_s, 3), "batch4Sec": round(batch_sf_s, 3)}

            # Build a 10-clip timeline for P1-3 & P2-1
            ops = []
            cur = 0
            for i in range(10):
                ops.append({
                    "op": "insertClip", "trackId": "V1", "clipId": f"c-{i:02d}",
                    "assetVersionId": f"b-{i:02d}",
                    "timeline": {"begin": cur, "end": cur + 25},
                    "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                    "sourceEnd": {"pts": 25, "timeBase": {"num": 1, "den": 25}},
                })
                cur += 25
            st = client.call("manduo_project_status", {})
            c1 = client.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "p-batch", "sequenceId": "seq-1",
                    "expectedRevision": st["revision"], "requestId": "req-10clips", "operations": ops
                }
            })
            assert c1["ok"], c1

            # P1-3: dump_sequence full vs summaryOnly & trackIds
            dump_full, full_bytes = client.call_raw("manduo_dump_sequence", {"sequenceId": "seq-1"})
            dump_sum, sum_bytes = client.call_raw("manduo_dump_sequence", {"sequenceId": "seq-1", "summaryOnly": True})
            dump_v1, v1_bytes = client.call_raw("manduo_dump_sequence", {"sequenceId": "seq-1", "summaryOnly": True, "trackIds": ["V1"]})
            assert dump_full["ok"] and dump_sum["ok"] and dump_sum["summaryOnly"] is True
            assert dump_sum["sequence"]["endFrame"] == 250
            assert len(dump_v1["sequence"]["videoTracks"]) == 1 and len(dump_v1["sequence"]["audioTracks"]) == 0
            assert sum_bytes < 2048 and sum_bytes < full_bytes, f"summary too big: {sum_bytes} vs {full_bytes}"
            metrics["P1-3"] = {"fullBytes": full_bytes, "summaryBytes": sum_bytes, "v1SummaryBytes": v1_bytes}

            # P2-1: Program Engine cache hit & invalidation
            t0 = time.perf_counter()
            pf1 = client.call("manduo_review_program_frames", {"sequenceId": "seq-1", "frames": [10, 120], "maxDimension": 320})
            pf1_s = time.perf_counter() - t0
            assert pf1["ok"] and pf1["engineCacheHit"] is False

            t0 = time.perf_counter()
            pf2 = client.call("manduo_review_program_frames", {"sequenceId": "seq-1", "frames": [30, 200], "maxDimension": 320})
            pf2_s = time.perf_counter() - t0
            assert pf2["ok"] and pf2["engineCacheHit"] is True

            pr1 = client.call("manduo_review_program_range", {"sequenceId": "seq-1", "beginFrame": 0, "endFrame": 25})
            assert pr1["ok"] and pr1["engineCacheHit"] is True

            # Edit sequence -> cache must invalidate
            c2 = client.call("manduo_commit_edit", {
                "batch": {
                    "projectId": "p-batch", "sequenceId": "seq-1",
                    "expectedRevision": c1["revision"], "requestId": "req-add-long",
                    "operations": [{
                        "op": "insertClip", "trackId": "V1", "clipId": "c-long", "assetVersionId": "long10",
                        "timeline": {"begin": 250, "end": 500},
                        "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                        "sourceEnd": {"pts": 250, "timeBase": {"num": 1, "den": 25}},
                    }]
                }
            })
            assert c2["ok"]
            pf3 = client.call("manduo_review_program_frames", {"sequenceId": "seq-1", "frames": [260], "maxDimension": 320})
            assert pf3["ok"] and pf3["engineCacheHit"] is False
            metrics["P2-1"] = {"coldSec": round(pf1_s, 3), "warmSec": round(pf2_s, 3)}

            # P2-2 & P2-4: Export hwAccel="off" vs hwAccel="auto" + reusedTempVerification
            out_sw = root / "export_sw.mp4"
            t0 = time.perf_counter()
            ex_sw = client.call("manduo_export_job", {
                "sequenceId": "seq-1", "outputPath": str(out_sw), "rangeStart": 0, "rangeEnd": 250, "hwAccel": "off"
            })
            sw_s = time.perf_counter() - t0
            assert ex_sw["ok"], ex_sw
            assert ex_sw["videoCodecUsed"] == "libx264"
            assert ex_sw["usedHardwareEncode"] is False
            assert ex_sw["reusedTempVerification"] is True
            assert ex_sw["finalCheck"]["sha256"] == ex_sw["tempCheck"]["sha256"]

            out_hw = root / "export_hw.mp4"
            t0 = time.perf_counter()
            ex_hw = client.call("manduo_export_job", {
                "sequenceId": "seq-1", "outputPath": str(out_hw), "rangeStart": 0, "rangeEnd": 250, "hwAccel": "auto"
            })
            hw_s = time.perf_counter() - t0
            assert ex_hw["ok"], ex_hw
            assert ex_hw["reusedTempVerification"] is True
            assert ex_hw["finalCheck"]["ok"] is True
            metrics["P2-2"] = {
                "swSec": round(sw_s, 3), "hwSec": round(hw_s, 3),
                "hwCodec": ex_hw["videoCodecUsed"],
                "usedHwEncode": ex_hw["usedHardwareEncode"],
                "usedHwDecode": ex_hw["usedHardwareDecode"],
            }
            metrics["P2-4"] = {"reusedTempVerification": True}

            # P2-3: Async export + polling + completion
            out_async = root / "export_async.mp4"
            t0 = time.perf_counter()
            ex_a = client.call("manduo_export_job", {
                "sequenceId": "seq-1", "outputPath": str(out_async), "rangeStart": 0, "rangeEnd": 100,
                "hwAccel": "auto", "async": True
            })
            launch_s = time.perf_counter() - t0
            assert ex_a["ok"] and ex_a["async"] is True and ex_a["state"] == "running"
            assert launch_s < 2.0, f"async launch too slow: {launch_s}s"
            jid = ex_a["jobId"]
            polls = 0
            st_a = {}
            while True:
                st_a = client.call("manduo_job_status", {"jobId": jid})
                polls += 1
                assert st_a["ok"]
                if st_a.get("done"):
                    break
                time.sleep(0.05)
                assert polls < 600, f"async export did not finish: {st_a}"
            assert st_a["status"] == "completed" and st_a["progress"] == 100.0
            assert st_a["result"]["ok"] is True and out_async.is_file()

            # P2-3: Async export cancellation
            out_cancel = root / "export_cancel.mp4"
            ex_c = client.call("manduo_export_job", {
                "sequenceId": "seq-1", "outputPath": str(out_cancel), "rangeStart": 0, "rangeEnd": 500,
                "hwAccel": "off", "async": True
            })
            assert ex_c["ok"] and ex_c["state"] == "running"
            cancel_res = client.call("manduo_job_cancel", {"jobId": ex_c["jobId"]})
            assert cancel_res["ok"] and cancel_res.get("cancelRequested") is True
            for _ in range(200):
                st_c = client.call("manduo_job_status", {"jobId": ex_c["jobId"]})
                if st_c.get("done"):
                    break
                time.sleep(0.05)
            assert st_c.get("done") is True and st_c["status"] == "cancelled", st_c
            assert not out_cancel.exists()
            metrics["P2-3"] = {"asyncLaunchSec": round(launch_s, 3), "polls": polls, "cancelStatus": st_c["status"]}

        finally:
            client.close()

        # D3: Verify manduo-cli.exe commit supports setSpeedCurve via standard JSON command interface
        if cli_exe.is_file():
            cli_env = build_runtime_env(mcp_exe)
            batch_json = root / "speed_batch.json"
            batch_json.write_text(json.dumps({
                "projectId": "p-batch",
                "sequenceId": "seq-1",
                "expectedRevision": c2["revision"],
                "requestId": "cli-speed-1",
                "operations": [{
                    "op": "setSpeedCurve",
                    "clipId": "c-00",
                    "durationMode": "ripple",
                    "speed": {
                        "durationMode": "ripple",
                        "preservePitch": False,
                        "keys": [
                            {"source": 0.0, "speed": 1.0, "preset": "linear", "lastPreset": "linear"},
                            {"source": 25.0, "speed": 0.5, "preset": "linear", "lastPreset": "linear"},
                        ]
                    }
                }]
            }), encoding="utf-8")
            p_cli = subprocess.run([str(cli_exe), "commit", str(proj_batch), str(batch_json)],
                                   capture_output=True, text=True, encoding="utf-8", env=cli_env, timeout=30)
            assert p_cli.returncode == 0, f"cli commit failed: {p_cli.stdout} {p_cli.stderr}"
            p_dump = subprocess.run([str(cli_exe), "dump-sequence", str(proj_batch), "seq-1"],
                                    capture_output=True, text=True, encoding="utf-8", env=cli_env, timeout=30)
            assert p_dump.returncode == 0
            seq_after = json.loads(p_dump.stdout)
            seq_obj = seq_after.get("sequence", seq_after)
            c0 = next(c for c in seq_obj["videoTracks"][0]["clips"] if c["clipId"] == "c-00")
            assert "speed" in c0 and len(c0["speed"]["keys"]) == 2
            metrics["D3"] = {"cliCommitSetSpeedCurve": True, "keyframes": len(c0["speed"]["keys"])}

    print(json.dumps({"ok": True, "metrics": metrics}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
