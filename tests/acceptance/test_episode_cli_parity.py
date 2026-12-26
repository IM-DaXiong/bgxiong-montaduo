"""Same-process CLI batching vs an independent MCP session. No production services."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from test_agent_delivery import McpClient


def size(body):
    return len(json.dumps(body, separators=(",", ":"), ensure_ascii=False).encode())


def main(cli, mcp):
    with tempfile.TemporaryDirectory(prefix="manduo-parity-") as temp:
        root = Path(temp)
        left, right = root/"命令行", root/"工具"
        def run(*args, data=None, ok=True):
            p = subprocess.run([cli, *args, *(["-"] if data is not None else [])],
                               encoding="utf8", input=json.dumps(data) if data is not None else None,
                               capture_output=True, timeout=120)
            answer = json.loads(p.stdout)
            assert (p.returncode == 0) == ok, (p.returncode, str(answer)[-800:], p.stderr[-300:])
            return answer
        client = McpClient(mcp)
        try:
            schema = run("tools")["tools"]
            assert client.rpc("tools/list", {})["result"]["tools"] == schema
            ids = [t["name"] for t in schema]
            assert len(set(ids)) == len(ids)
            capabilities = client.call("manduo_capabilities", {})
            assert capabilities["toolIds"] == ids
            assert bool(capabilities["delivery"]) == ("manduo_export_job" in ids)
            assert ("detect_cuts" in capabilities["observations"]) == ("manduo_detect_cuts" in ids)
            uri = "manduo://contracts/roughcut/v1/receipt-view.schema.json"
            assert uri in {r["uri"] for r in client.rpc("resources/list", {})["result"]["resources"]}
            view = json.loads(client.rpc("resources/read", {"uri": uri})["result"]["contents"][0]["text"])
            for tool in schema:
                prop = tool["inputSchema"].get("properties", {}).get("view")
                if prop and tool["name"] in ("manduo_preview_edit", "manduo_export_job"):
                    assert prop == dict(view, default="summary" if tool["name"] == "manduo_export_job" else "full")
            assert run("call", "manduo_capabilities", "-", data={})["toolIds"] == ids
            for name in ("manduo_package", "manduo_collect", "manduo_relink", "manduo_revert_edit"):
                assert name in ids
            run("create", left, "p", "demo", "25", "1", "320", "180")
            assert client.call("manduo_create_project", dict(path=str(right), projectId="p", fps=25,
                                                            width=320, height=180))["ok"]
            if "manduo_export_job" not in ids:
                print("PASS headless", len(ids))
                return
            media = root/"source.mp4"
            subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=25",
                            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-t", "3",
                            "-c:v", "libx264", "-c:a", "aac", media], check=True)
            spec = dict(assetVersionId="av", alias="素材", mediaPath=str(media))
            assert run("call", "manduo_import_asset", left, data=spec) == client.call("manduo_import_asset", spec)
            review = dict(items=[dict(assetVersionId="av", frames=[0, 20])], maxDimension=160, contactSheet=True)
            for answer in [run("review-assets", left, data=review), client.call("manduo_read_source_frames", review)]:
                assert answer["ok"] and answer["succeededCount"] == 1, answer
            decisions = [dict(decisionId=f"d{i}", assetVersionId="av", order=i, sourceInPts=i*3,
                              sourceOutPts=i*3+3, timeBase=dict(num=1, den=25)) for i in range(24)]
            plan = dict(requestId="rough", sequenceId="seq-1", strict=True,
                        decisionsDoc={"decisions": decisions}, view="summary")
            bad = dict(plan, decisionsDoc={"decisions": [None]})
            rejected = run("plan-decisions", left, data=bad, ok=False)
            assert rejected == client.call("manduo_plan_decisions", bad) and not rejected["ok"]
            steps = [dict(name="manduo_plan_decisions", arguments=plan),
                     dict(name="manduo_preview_edit", arguments=dict(view="summary"), usePreviousRef=True),
                     dict(name="manduo_commit_edit", arguments=dict(view="summary"), usePreviousRef=True),
                     dict(name="manduo_receipt_detail", arguments=dict(section="changes", limit=1), usePreviousRef=True)]
            t0 = time.perf_counter()
            out = run("batch", left, data=steps)["results"]
            t1 = time.perf_counter()
            assert out[2]["revision"] == 1 and out[3]["ok"], out
            pl = client.call("manduo_plan_decisions", plan)
            pv = client.call("manduo_preview_edit", dict(planRef=pl["planRef"], view="summary"))
            cm = client.call("manduo_commit_edit", dict(previewRef=pv["previewRef"], view="summary"))
            detail = client.call("manduo_receipt_detail", dict(receiptRef=cm["receiptRef"], section="changes", limit=1))
            t2 = time.perf_counter()
            assert detail == out[3], (detail, out[3])
            assert run("dump-sequence", left) == client.call("manduo_dump_sequence", {})
            summary = run("dump-sequence", left, "--summary")
            assert size(summary) <= 4096, size(summary)
            assert summary == client.call("manduo_dump_sequence", {"summaryOnly": True})
            movie = root/"out.mp4"
            export = run("export-job", left, data={"outputPath": str(movie), "async": True})
            assert export["state"] == "completed" and movie.is_file(), export
            check = run("verify-delivery", left, data={"filePath": str(movie), "expectedFrames": 72})
            status = run("call", "manduo_job_status", left, data={"jobId": export["jobId"]})
            for body in [check, export, status]:
                assert body["ok"] and size(body) <= 1024, (size(body), body)
            assert run("quality-check", left, data={"renderedMediaPath": str(movie)})["ok"]
            result = client.call("manduo_export_job", {"outputPath": str(root/"async.mp4"), "async": True})
            job = {"jobId": result["jobId"]}
            assert client.call("manduo_open_project", {"path": str(left)})["ok"]
            assert not client.call("manduo_job_status", job)["ok"]
            deadline = time.monotonic() + 90
            while time.monotonic() < deadline:
                probe = run("call", "manduo_job_status", right, data=job)
                if probe["status"] != "running":
                    break
                time.sleep(.2)
            assert probe["status"] == "completed", probe
            assert client.call("manduo_open_project", {"path": str(right)})["ok"]
            assert client.call("manduo_job_status", job)["done"]
            duplicate = client.call("manduo_export_job", dict(job, outputPath=str(root/"conflict.mp4")))
            assert duplicate.get("code") == "job_id_in_use" and not (root/"conflict.mp4").exists()
            cancelled = client.call("manduo_export_job", {"outputPath": str(root/"cancel.mp4"), "async": True})
            request = {"jobId":cancelled["jobId"]}
            client.call("manduo_job_cancel", request)
            for _ in range(200):
                terminal = client.call("manduo_job_status", request)
                if terminal.get("done"):
                    break
                time.sleep(.05)
            assert terminal["status"] in ("completed","cancelled") and terminal["done"], terminal
            assert (root/"cancel.mp4").exists() == (terminal["status"] == "completed")
            original = media.read_bytes()
            media.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            changed = run("export-job", left, data={"outputPath":str(root/"bad.mp4")}, ok=False)
            assert changed["errorCode"] == "media_changed" and not (root/"bad.mp4").exists(), changed
            print("PASS", len(ids), "tools; CLI/MCP round trips 1/4; response bytes", size(out), size([pl,pv,cm,detail]),
                  "seconds", round(t1-t0, 3), round(t2-t1, 3), "24 clips/export/verify/status",
                  *map(size, (summary, export, check, status)))
        finally:
            client.close()


if __name__ == "__main__":
    main(*sys.argv[1:3])
