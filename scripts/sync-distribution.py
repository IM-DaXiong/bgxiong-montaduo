"""Propagate the public distribution contract. Run --check before packaging."""
from pathlib import Path
import hashlib
import json
import re
import sys
from urllib.parse import urlsplit


def validate(data):
    c = json.loads(data)
    assert c["schemaVersion"] == 1 and c["product"] == "bgxiong-manduo" and c["platform"] == "windows-x64"
    u = urlsplit(c["cdnBase"])
    assert u.scheme == "https" and u.hostname and not (u.username or u.password or u.query or u.fragment)
    assert re.fullmatch(r"https://[A-Za-z0-9.-]+(:[0-9]+)?/([A-Za-z0-9_-][A-Za-z0-9._-]*/)*", c["cdnBase"])
    assert c["installer"].count("{version}") == 1 and c["installer"].endswith(".exe")
    assert re.fullmatch(r"[.][a-zA-Z0-9_-]+", c["signatureSuffix"])
    for key in ("directory", "manifest", "installer", "checksums", "stageDir", "releaseDir"):
        name = c[key].replace("{version}", "1") if key == "installer" else c[key]
        assert re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9_.-]*", name) and not name.endswith(".")
    assert c["stageDir"].startswith("cdn-") and c["releaseDir"].startswith("release-")
    assert len({c["manifest"], c["manifest"] + c["signatureSuffix"], c["checksums"]}) == 3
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
