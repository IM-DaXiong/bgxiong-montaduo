"""P6 self-test: extension contract files and package layout, without touching other dev exes."""
from __future__ import annotations

import json
from pathlib import Path
import sys

ROOT = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[2])


def main():
    contract = ROOT / "extensions" / "contract" / "montaduo-extension.v1.json"
    assert contract.exists(), contract
    body = json.loads(contract.read_text(encoding="utf-8"))
    assert body["kind"] == "montaduo.extension-contract.v1"
    assert "permissions" in body and "entry" in body
    print("PASS: extension contract schema present")


if __name__ == "__main__":
    main()
