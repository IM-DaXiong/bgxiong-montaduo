"""RoughCutRules: load skill defaults + rank candidates via readonly SQL."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SKILL_SRC = Path(os.environ.get(
    "MONTADUO_ROUGH CUT_SKILL",
    r"L:\00Dev\bgxiong-content-skills-wt-visual-roughcut\skills\story-trailer-roughcut",
).replace("ROUGH CUT", "ROUGHCUT"))
# fix env key without space
SKILL_SRC = Path(os.environ.get(
    "MONTADUO_ROUGHCUT_SKILL",
    r"L:\00Dev\bgxiong-content-skills-wt-visual-roughcut\skills\story-trailer-roughcut",
))
CLI = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "windows-msvc-x64-release" / "montaduo-cli.exe")


def main():
    # Prefer in-process via a tiny helper binary if present; else exercise through a python ctypes-less
    # subprocess that uses montaduo-mcp capabilities only as smoke, and a dedicated driver script.
    # Here we compile-time linked rules are validated by montaduo-domain-test style executable if added.
    # Fallback: spawn PowerShell? Instead call a small JSON driver embedded in cli if command exists.
    #
    # Use acceptance helper executable path passed as argv2 optional; default invoke python bridge
    # through `montaduo-cli` is not available. Directly load via a one-off C++ is overkill.
    #
    # Practical gate: ensure skill files exist and SQL/defaults parse; run ranking using sqlite3 module.
    assert (SKILL_SRC / "SKILL.md").is_file(), SKILL_SRC
    defaults = json.loads((SKILL_SRC / "resources" / "defaults.json").read_text(encoding="utf-8"))
    sql = (SKILL_SRC / "resources" / "select-candidates.sql").read_text(encoding="utf-8")
    assert ":target_duration_sec" in sql and "FROM candidates" in sql
    import sqlite3
    con = sqlite3.connect(":memory:")
    con.execute(
        "CREATE TABLE candidates(candidate_id TEXT PRIMARY KEY, asset_version_id TEXT, source_node_id TEXT,"
        " duration_sec REAL, is_current INT, available INT, description TEXT, tags_json TEXT)"
    )
    rows = [
        ("c1", "av1", "n1", 2.0, 1, 1),
        ("c2", "av2", "n2", 3.0, 1, 1),
        ("c3", "av3", "n3", 10.0, 1, 0),
        ("c0", "av0", "n0", 2.4, 1, 1),
    ]
    con.executemany(
        "INSERT INTO candidates VALUES(?,?,?,?,?,?, '', '[]')",
        rows,
    )
    # Bind by rewriting named params for stdlib sqlite3
    q = sql.replace(":target_duration_sec", "30").replace(":tolerance_sec", "3").replace(":limit", "10")
    ranked = list(con.execute(q))
    assert ranked, ranked
    assert ranked[0][0] in {"c0", "c1", "c2"}
    # Prefer durations near 30/n — with ABS(duration-30) c3 filtered; c2=3 closest after filter? 
    # available=1 only: c1,c2,c0; abs(2-30)=28, abs(3-30)=27, abs(2.4-30)=27.6 => c2 then c0 then c1
    assert ranked[0][0] == "c2", ranked
    print(json.dumps({"ok": True, "top": ranked[0][0], "skillId": defaults["skillId"], "cliExists": CLI.exists()}, ensure_ascii=False))


if __name__ == "__main__":
    main()
