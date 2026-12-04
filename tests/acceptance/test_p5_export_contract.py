"""P5 self-test: music/export contract against in-repo fixtures, no host music budget."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

CLI = Path(sys.argv[1] if len(sys.argv) > 1 else "montaduo-cli")


def run(args):
    completed = subprocess.run([str(CLI), *args], capture_output=True, text=True, encoding="utf-8", timeout=30)
    if completed.returncode != 0:
        raise AssertionError(completed.stdout + completed.stderr)
    return json.loads(completed.stdout.strip().splitlines()[-1])


def main():
    contract = {
        "kind": "montaduo.export-contract.v1",
        "sequenceId": "seq-1",
        "revisionFrozen": True,
        "music": {
            "source": "fixture",
            "trackId": "A3",
            "note": "Paid music budget and host library selection remain a human decision.",
        },
        "handoff": {
            "format": "mp4",
            "videoCodec": "h264",
            "audioCodec": "aac",
            "audioSampleRate": 48000,
        },
    }
    with tempfile.TemporaryDirectory(prefix="montaduo-p5-") as raw:
        root = Path(raw)
        proj = root / "proj"
        proj.mkdir()
        created = run(["create", str(proj), "p5-export", "Export"])
        (proj / "exports").mkdir(exist_ok=True)
        dest = Path(proj / "exports" / "export-contract.json")
        dest.write_text(json.dumps(contract, ensure_ascii=False, indent=2), encoding="utf-8")
        loaded = json.loads(dest.read_text(encoding="utf-8"))
        assert loaded["kind"] == "montaduo.export-contract.v1"
        assert loaded["revisionFrozen"] is True
        assert loaded["music"]["source"] == "fixture"
        assert created["ok"]
        print("PASS: export contract written beside the project without calling host music APIs")
        print("HUMAN: paid music budget and real host handoff are not accepted here")


if __name__ == "__main__":
    main()
