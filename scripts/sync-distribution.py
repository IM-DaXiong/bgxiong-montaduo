"""Propagate the public distribution contract. Run --check before packaging."""
from pathlib import Path
import hashlib
import json
import re
import sys
from urllib.parse import urlsplit


def validate(data):
    c = json.loads(data)
    if not (c["schemaVersion"] == 1 and c["product"] == "bgxiong-manduo" and c["platform"] == "windows-x64"):
        raise ValueError("Invalid Manduo distribution configuration")
    u = urlsplit(c["cdnBase"])
    if not (u.scheme == "https" and u.hostname and not (u.username or u.password or u.query or u.fragment)):
        raise ValueError("Invalid Manduo distribution configuration")
    if not (re.fullmatch(r"https://[A-Za-z0-9.-]+(:[0-9]+)?/([A-Za-z0-9_-][A-Za-z0-9._-]*/)*", c["cdnBase"])):
        raise ValueError("Invalid Manduo distribution configuration")
    if not (c["installer"].count("{version}") == 1 and c["installer"].endswith(".exe")):
        raise ValueError("Invalid Manduo distribution configuration")
    if not (re.fullmatch(r"[.][a-zA-Z0-9_-]+", c["signatureSuffix"])):
        raise ValueError("Invalid Manduo distribution configuration")
    for key in ("directory", "manifest", "installer", "checksums", "stageDir", "releaseDir"):
        name = c[key].replace("{version}", "1") if key == "installer" else c[key]
        assert re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9_.-]*", name) and not name.endswith(".")
    if not (c["stageDir"].startswith("cdn-") and c["releaseDir"].startswith("release-")):
        raise ValueError("Invalid Manduo distribution configuration")
    if not (len({c["manifest"], c["manifest"] + c["signatureSuffix"], c["checksums"]}) == 3):
        raise ValueError("Invalid Manduo distribution configuration")
    return c


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    source = root / "contracts/manduo-distribution.json"
    data = source.read_bytes()
    config = validate(data)
    if "--validate" not in sys.argv:
        for folder in ("bgxiong-ai-story/resources", "bgxiong-cdn-publisher/support"):
            target = root.parent / folder / source.name
            if "--check" not in sys.argv:
                target.write_bytes(data)
            if target.read_bytes() != data:
                sys.exit(f"Distribution mismatch: {target}")
    print(hashlib.sha256(data).hexdigest())
