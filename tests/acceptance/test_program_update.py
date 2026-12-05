"""Program update parsing, plus MCP read-only channel queries when an exe is passed."""
from __future__ import annotations
import hashlib, json, subprocess, sys, tempfile
from pathlib import Path

def parse_latest(latest, current, platform="windows-x64"):
    version = latest.get("version") or ""
    if not version:
        return {"ok": False, "error": {"code": "missing_version"}}
    if version == current:
        return {"ok": True, "upToDate": True, "version": version}
    asset = next((a for a in latest.get("assets") or [] if a.get("platform")==platform), None)
    if not asset:
        return {"ok": False, "error": {"code": "platform_mismatch"}}
    return {"ok": True, "upToDate": False, "version": version, "sha256": asset.get("sha256"), "url": asset.get("url")}

def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()

def rpc(mcp: Path, arguments: dict):
    messages = [
        {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25", "capabilities": {},
                                                     "clientInfo": {"name": "update-status", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {"name": "montaduo_update_status", "arguments": arguments}},
    ]
    proc = subprocess.run(
        [str(mcp)],
        input="\n".join(json.dumps({"jsonrpc": "2.0", **m}) for m in messages) + "\n",
        capture_output=True, text=True, encoding="utf-8", timeout=30,
    )
    if proc.returncode != 0:
        raise AssertionError(f"mcp exit={proc.returncode} stdout={proc.stdout} stderr={proc.stderr}")
    replies = [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
    body = json.loads(next(r for r in replies if r.get("id") == 2)["result"]["content"][0]["text"])
    return body

def mcp_cases(mcp: Path):
    with tempfile.TemporaryDirectory(prefix="montaduo-update-") as raw:
        root = Path(raw)
        newer = root / "newer.json"
        same = root / "same.json"
        older = root / "older.json"
        bad_platform = root / "mac.json"
        broken = root / "broken.json"
        asset = {"platform": "windows-x64", "url": "https://example/a.exe", "sha256": "ab"}
        newer.write_text(json.dumps({"version": "2.0.0", "assets": [asset]}), encoding="utf-8")
        same.write_text(json.dumps({"version": "1.2.0", "assets": [asset]}), encoding="utf-8")
        older.write_text(json.dumps({"version": "1.0.0", "assets": [asset]}), encoding="utf-8")
        bad_platform.write_text(json.dumps({"version": "2.0.0", "assets": [{"platform": "mac", "sha256": "ab"}]}), encoding="utf-8")
        broken.write_text("{", encoding="utf-8")
        before = {path.name: sha256(path) for path in (newer, same, older, bad_platform, broken)}
        up = rpc(mcp, {"programManifest": str(newer), "currentVersion": "1.2.0", "platform": "windows-x64"})
        assert up["program"]["updatable"] is True, up
        same_body = rpc(mcp, {"programManifest": str(same), "currentVersion": "1.2.0"})
        assert same_body["program"]["updatable"] is False and same_body["program"]["reason"] == "same_version", same_body
        old_body = rpc(mcp, {"programManifest": str(older), "currentVersion": "1.2.0"})
        assert old_body["program"]["updatable"] is False and old_body["program"]["reason"] == "older_or_same", old_body
        platform = rpc(mcp, {"programManifest": str(bad_platform), "currentVersion": "1.2.0", "platform": "windows-x64"})
        assert platform["program"]["query"] == "error" and platform["program"]["reason"] == "platform_mismatch", platform
        bad = rpc(mcp, {"programManifest": str(broken), "currentVersion": "1.2.0"})
        assert bad["program"]["error"]["code"] == "bad_manifest", bad
        bare = rpc(mcp, {"currentVersion": "1.2.0"})
        assert bare["program"]["query"] == "channel_unconfigured", bare
        after = {path.name: sha256(path) for path in (newer, same, older, bad_platform, broken)}
        assert before == after
    return {"updatable": True, "sameVersion": True, "older": True, "platform": True, "badManifest": True, "unconfigured": True, "hashesUnchanged": True}

def main():
    latest = {"version": "1.2.0", "assets": [{"platform": "windows-x64", "url": "https://example/a.exe", "sha256": "ab"}]}
    assert parse_latest(latest, "1.2.0")["upToDate"] is True
    assert parse_latest(latest, "1.1.0")["upToDate"] is False
    assert parse_latest(latest, "1.1.0", "mac")["ok"] is False
    report = {"pure": True}
    if len(sys.argv) > 1:
        report["mcp"] = mcp_cases(Path(sys.argv[1]))
    print(json.dumps({"ok": True, **report}, ensure_ascii=False))

if __name__ == "__main__":
    main()
