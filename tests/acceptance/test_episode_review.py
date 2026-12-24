#!/usr/bin/env python3
"""RC24 T06/V08: Verify source frame downscaling and distinct sheet cache keys.

Usage:
    python tests/acceptance/test_episode_review.py <montaduo-mcp.exe> <fresh-out-dir>
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import time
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


def read_ppm_size(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    header_end = 0
    tokens: list[bytes] = []
    i = 0
    while len(tokens) < 4 and i < len(data):
        while i < len(data) and data[i] in b" \t\r\n":
            i += 1
        if i < len(data) and data[i] == ord("#"):
            while i < len(data) and data[i] != ord("\n"):
                i += 1
            continue
        start = i
        while i < len(data) and data[i] not in b" \t\r\n":
            i += 1
        if i > start:
            tokens.append(data[start:i])
        header_end = i
    assert tokens[0] == b"P6", f"expected P6 PPM header, got {tokens!r}"
    return int(tokens[1]), int(tokens[2])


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
            "clientInfo": {"name": "test-episode-review", "version": "1"},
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
        print("Usage: test_episode_review.py <montaduo-mcp.exe> <fresh-out-dir>", file=sys.stderr)
        return 2
    mcp_exe = Path(sys.argv[1]).resolve()
    out_dir = Path(sys.argv[2]).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    ffmpeg = shutil.which("ffmpeg")
    assert ffmpeg, "ffmpeg required"
    src_mp4 = out_dir / "shot_1280x736.mp4"
    subprocess.run([
        ffmpeg, "-nostdin", "-v", "error", "-y",
        "-f", "lavfi", "-i", "testsrc2=size=1280x736:rate=24:duration=8",
        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p",
        str(src_mp4),
    ], check=True)

    client = McpClient(mcp_exe)
    try:
        cr = client.call("montaduo_create_project", {
            "path": str(out_dir / "proj"), "projectId": "review-t06", "fps": 24,
        })
        assert cr.get("ok"), cr
        imp = client.call("montaduo_import_asset", {
            "assetVersionId": "av-01",
            "alias": "01",
            "mediaPath": str(src_mp4),
        })
        assert imp.get("ok"), imp
        av_id = imp.get("assetVersionId", "av-01")

        # 1) First request: [0, 84, 170] with maxDimension=240
        r1 = client.call("montaduo_read_source_frames", {
            "assetVersionId": av_id,
            "frames": [0, 84, 170],
            "maxDimension": 240,
            "contactSheet": True,
        })
        assert r1.get("ok"), r1
        sheet1 = Path(r1["contactSheetPath"])
        w1, h1 = read_ppm_size(sheet1)
        assert w1 <= 240 * 3 and h1 <= 240, f"contact sheet exceeded maxDimension=240 per tile: got {w1}x{h1}"
        assert w1 != 3840 and h1 != 736, f"reproduced old B06 bug: {w1}x{h1}"
        for art in r1["artifacts"]:
            fw, fh = read_ppm_size(Path(art["path"]))
            assert max(fw, fh) <= 240, f"single frame exceeded 240: {fw}x{fh}"

        # 2) Second request with different frame list must NOT overwrite sheet1
        r2 = client.call("montaduo_read_source_frames", {
            "assetVersionId": av_id,
            "frames": [10, 50, 120],
            "maxDimension": 240,
            "contactSheet": True,
        })
        assert r2.get("ok"), r2
        sheet2 = Path(r2["contactSheetPath"])
        assert sheet1 != sheet2, f"different frame lists collided on cache path: {sheet1}"
        assert sheet1.is_file() and sheet2.is_file()

        print(f"PASS test_episode_review: sheet1={w1}x{h1} ({sheet1.name}), sheet2=({sheet2.name})")
        return 0
    finally:
        client.close()


if __name__ == "__main__":
    raise SystemExit(main())
