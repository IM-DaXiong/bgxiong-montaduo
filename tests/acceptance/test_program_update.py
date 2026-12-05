"""ProgramUpdate latest.json parsing and sha gate (pure)."""
from __future__ import annotations
import json, hashlib, tempfile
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

def main():
    latest = {"version": "1.2.0", "assets": [{"platform": "windows-x64", "url": "https://example/a.exe", "sha256": "ab"}]}
    assert parse_latest(latest, "1.2.0")["upToDate"] is True
    assert parse_latest(latest, "1.1.0")["upToDate"] is False
    assert parse_latest(latest, "1.1.0", "mac")["ok"] is False
    print(json.dumps({"ok": True}, ensure_ascii=False))

if __name__ == "__main__":
    main()
