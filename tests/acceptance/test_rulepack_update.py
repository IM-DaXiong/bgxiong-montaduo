"""RulePackUpdate: switch active pointer only after compile ok; keep previous."""
from __future__ import annotations
import json

def plan_switch(active, incoming, compile_ok):
    if not compile_ok:
        return {"ok": False, "error": {"code": "sql_compile_failed"}, "kept": active}
    if not incoming.get("digest") or not incoming.get("version"):
        return {"ok": False, "error": {"code": "bad_pack"}}
    nxt = dict(incoming)
    if isinstance(active, dict):
        nxt["previous"] = active
    return {"ok": True, "active": nxt, "switched": True}

def main():
    a = {"version": "0.1.0", "digest": "sha256:a"}
    b = {"version": "0.2.0", "digest": "sha256:b"}
    assert plan_switch(a, b, False)["ok"] is False
    r = plan_switch(a, b, True)
    assert r["switched"] and r["active"]["previous"]["version"] == "0.1.0"
    print(json.dumps({"ok": True}, ensure_ascii=False))

if __name__ == "__main__":
    main()
