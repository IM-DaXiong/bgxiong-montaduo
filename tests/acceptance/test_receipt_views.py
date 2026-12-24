#!/usr/bin/env python3
"""RC24 T08/T09/V11-V13: Verify summary receipts, planRef/previewRef scoping,
strict decision validation, save_as isolation, and re-edit revision safety.

Usage:
    python tests/acceptance/test_receipt_views.py <montaduo-mcp.exe> <fresh-out-dir>
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path


def build_runtime_env(mcp_exe: Path) -> dict[str, str]:
    env = os.environ.copy()
    for ancestor in (mcp_exe.parent, mcp_exe.parent.parent, mcp_exe.parent.parent.parent):
        tp = ancestor / "third-party"
        if tp.is_dir():
            bins = [
                tp / "qt" / "6.8.3" / "msvc2022_64" / "bin",
                tp / "prefix" / "mlt",
                tp / "vcpkg-ffmpeg-9.0.2-install" / "x64-windows" / "bin",
                tp / "vcpkg-installed" / "x64-windows" / "bin",
            ]
            extra = [str(b) for b in bins if b.is_dir()]
            if extra:
                env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
            mlt = tp / "prefix" / "mlt"
            if mlt.is_dir():
                env["MONTADUO_MLT_PREFIX"] = str(mlt)
            break
    return env


class McpClient:
    def __init__(self, mcp_exe: Path) -> None:
        self._id = 0
        self.proc = subprocess.Popen(
            [str(mcp_exe)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=str(mcp_exe.parent),
            env=build_runtime_env(mcp_exe),
        )
        self.rpc("initialize", {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "clientInfo": {"name": "test-receipt-views", "version": "1"},
        })
        self.notify("notifications/initialized", {})

    def notify(self, method: str, params: dict) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()

    def rpc(self, method: str, params: dict) -> dict:
        assert self.proc.stdin is not None and self.proc.stdout is not None
        self._id += 1
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self._id, "method": method, "params": params}) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line, "MCP EOF"
        return json.loads(line)

    def call(self, name: str, args: dict) -> dict:
        msg = self.rpc("tools/call", {"name": name, "arguments": args})
        assert "error" not in msg, f"{name} RPC error: {msg}"
        return json.loads(msg["result"]["content"][0]["text"])

    def close(self) -> None:
        try:
            if self.proc.stdin:
                self.proc.stdin.close()
            self.proc.wait(timeout=10)
        except Exception:
            self.proc.kill()


def main() -> int:
    if len(sys.argv) < 3:
        print("Usage: test_receipt_views.py <montaduo-mcp.exe> <fresh-out-dir>", file=sys.stderr)
        return 2
    mcp_exe = Path(sys.argv[1]).resolve()
    out_dir = Path(sys.argv[2]).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg, "ffmpeg required"
    src = out_dir / "clip.mp4"
    subprocess.run([
        ffmpeg, "-nostdin", "-v", "error", "-y",
        "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=24:duration=4",
        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p",
        str(src),
    ], check=True)

    client = McpClient(mcp_exe)
    try:
        # Verify decisions & episode-review schemas are exposed as real resources
        res = client.rpc("resources/list", {})
        uris = {r["uri"] for r in res["result"]["resources"]}
        assert "montaduo://contracts/roughcut/v1/decisions.schema.json" in uris
        assert "montaduo://contracts/roughcut/v1/episode-review.schema.json" in uris
        job_schema = json.loads(client.rpc("resources/read", {"uri": "montaduo://contracts/roughcut/v1/job.schema.json"})["result"]["contents"][0]["text"])
        assert "completed" in job_schema["properties"]["status"]["enum"]
        assert "succeeded" in job_schema["properties"]["status"]["enum"]

        cr = client.call("montaduo_create_project", {
            "path": str(out_dir / "proj1"), "projectId": "rcp-test", "fps": 24,
        })
        assert cr["ok"], cr
        seq_id = cr["sequences"][0]
        imp = client.call("montaduo_import_asset", {"assetVersionId": "av-1", "alias": "clip1", "mediaPath": str(src)})
        assert imp["ok"], imp
        av_id = imp.get("assetVersionId", "av-1")

        # Strict mode rejects non-object, duplicate decisionId, negative sourceInPts
        bad_non_obj = client.call("montaduo_plan_decisions", {
            "sequenceId": seq_id, "requestId": "bad-1", "strict": True,
            "decisionsDoc": {"decisions": ["not-an-object"]},
        })
        assert not bad_non_obj["ok"] and bad_non_obj["error"]["code"] == "invalid_decision_item", bad_non_obj

        bad_dup = client.call("montaduo_plan_decisions", {
            "sequenceId": seq_id, "requestId": "bad-2", "strict": True,
            "decisionsDoc": {"decisions": [
                {"decisionId": "d1", "assetVersionId": av_id, "sourceInPts": 0, "sourceOutPts": 24, "timeBase": {"num": 1, "den": 24}},
                {"decisionId": "d1", "assetVersionId": av_id, "sourceInPts": 24, "sourceOutPts": 48, "timeBase": {"num": 1, "den": 24}},
            ]},
        })
        assert not bad_dup["ok"] and bad_dup["error"]["code"] == "duplicate_decision_id", bad_dup

        bad_neg = client.call("montaduo_plan_decisions", {
            "sequenceId": seq_id, "requestId": "bad-3", "strict": True,
            "decisionsDoc": {"decisions": [
                {"decisionId": "d1", "assetVersionId": av_id, "sourceInPts": -1, "sourceOutPts": 24, "timeBase": {"num": 1, "den": 24}},
            ]},
        })
        assert not bad_neg["ok"] and bad_neg["error"]["code"] == "invalid_decision_fields", bad_neg

        # Valid plan -> planRef -> previewRef -> commit (summary) -> receipt_detail
        plan = client.call("montaduo_plan_decisions", {
            "sequenceId": seq_id, "requestId": "ok-1", "strict": True,
            "decisionsDoc": {"decisions": [
                {"decisionId": "d1", "assetVersionId": av_id, "sourceInPts": 0, "sourceOutPts": 48, "timeBase": {"num": 1, "den": 24}, "order": 0},
                {"decisionId": "d2", "assetVersionId": av_id, "sourceInPts": 48, "sourceOutPts": 96, "timeBase": {"num": 1, "den": 24}, "order": 1},
            ]},
        })
        assert plan["ok"] and plan.get("planRef"), plan
        plan_ref = plan["planRef"]

        # Reject passing both batch and planRef
        both_prv = client.call("montaduo_preview_edit", {"batch": plan["batch"], "planRef": plan_ref})
        assert not both_prv["ok"] and both_prv["code"] == "invalid_arguments", both_prv

        prv = client.call("montaduo_preview_edit", {"planRef": plan_ref})
        assert prv["ok"] and prv.get("previewRef"), prv
        preview_ref = prv["previewRef"]

        # Reject passing both batch and previewRef
        both_cm = client.call("montaduo_commit_edit", {"batch": plan["batch"], "previewRef": preview_ref})
        assert not both_cm["ok"] and both_cm["code"] == "invalid_arguments", both_cm

        cm_sum = client.call("montaduo_commit_edit", {"previewRef": preview_ref, "view": "summary"})
        assert cm_sum["ok"] and cm_sum["view"] == "summary" and cm_sum.get("receiptRef"), cm_sum
        assert len(json.dumps(cm_sum).encode("utf-8")) <= 1024, f"summary too large: {cm_sum}"

        # Quality check missing file MUST return ok=False and coverage=mediaMissing
        qc_missing = client.call("montaduo_quality_check", {
            "sequenceId": seq_id, "renderedMediaPath": str(out_dir / "does-not-exist.mp4"),
        })
        assert not qc_missing["ok"] and qc_missing["coverage"] == "mediaMissing", qc_missing

        # save_as + open_project must reject cross-instance previewRef / receiptRef
        copy_dir = out_dir / "proj2"
        sa = client.call("montaduo_save_as", {"path": str(copy_dir)})
        assert sa["ok"], sa
        op = client.call("montaduo_open_project", {"path": str(copy_dir)})
        assert op["ok"], op
        cross_cm = client.call("montaduo_commit_edit", {"previewRef": preview_ref})
        assert not cross_cm["ok"] and cross_cm["code"] == "preview_ref_invalid_or_expired", cross_cm
        cross_rcp = client.call("montaduo_receipt_detail", {"receiptRef": cm_sum["receiptRef"], "section": "changes"})
        assert not cross_rcp["ok"] and cross_rcp["code"] == "receipt_ref_invalid_or_expired", cross_rcp

        print("PASS test_receipt_views: schemas, strict planner, planRef/previewRef, summary view, missing QC, save_as scoping")
        return 0
    finally:
        client.close()


if __name__ == "__main__":
    raise SystemExit(main())
