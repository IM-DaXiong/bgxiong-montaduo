"""Real CLI reopen boundaries, identity-safe offline relink and bounded undo."""
from pathlib import Path
import json
import sqlite3
import tempfile
import wave
from test_p1_resilience import run, batch, write_json, lock_op

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    project = root / "project"
    pool = root / "模拟共享盘" / ("素材目录"*10) / ("拍摄备份"*10)
    pool.mkdir(parents=True)
    original = pool / "对白.wav"
    with wave.open(str(original), "wb") as w:
        w.setparams((1,2,48000,0,"NONE",""))
        w.writeframes(b"\x00\x01"*4800)
    data = original.read_bytes()
    run(["create",str(project),"history","History"])
    run(["import-asset",str(project),"av","dialogue",str(original),json.dumps({"isCurrent":True})])
    (root/"模拟共享盘").rename(root/"已断开")
    assert not original.exists()
    assert run(["open",str(project)])[1]["ok"]
    folder = root / "重连候选"
    folder.mkdir()
    (folder / original.name).write_bytes(data[:-1]+b"\x02")
    assert run(["relink",str(project),str(folder)])[1]["relinked"]==0
    exact=folder / "改名.原始音频"
    exact.write_bytes(data)
    assert run(["relink",str(project),str(folder)])[1]["relinked"]==1
    assert run(["relink",str(project),str(folder)])[1]["relinked"]==0
    with sqlite3.connect(project / "project.manduo") as db:
        assert Path(db.execute("SELECT original_path FROM media_object").fetchone()[0])==exact
    db.close()
    print("PASS same name and size rejected, matching content restored",flush=True)
    tokens=[]
    for i in range(51):
        op=batch(f"edit-{i}","history",i,[lock_op("V1",i%2==0)])
        result=run(["commit",str(project),str(write_json(root/"edit.json",op))])[1]
        tokens.append(result["undoToken"])
    for i in range(50,0,-1):
        assert run(["undo",str(project),tokens[i],f"undo-{i}"])[1]["ok"]
    assert not run(["undo",str(project),tokens[0],"too-old"],check=False)[1]["ok"]
    for i in range(1,51):
        assert run(["redo",str(project),tokens[i],f"redo-{i}"])[1]["ok"]
    print("PASS last 50 edits undo and redo across process restarts")

    # Save-as keeps the projectId. Match even the requestId and revision:
    # neither receipt may be used in the other directory.
    duplicate = root / "copy"
    run(["save-as", str(project), str(duplicate)])
    rev = run(["open", str(project)])[1]["revision"]
    edit = write_json(root / "same-edit.json", batch("same", "history", rev, [lock_op("V2", True)]))
    left, right = [run(["commit", str(p), str(edit)])[1]["undoToken"] for p in (project, duplicate)]
    assert left != right
    assert all(t.startswith("undo-v2-") for t in (left, right))
    for token in (left, f"undo-{rev+1}", ""):
        assert not run(["undo", str(duplicate), token, "wrong-undo"], check=False)[1]["ok"]
    assert run(["undo", str(duplicate), right, "right-undo"])[1]["revision"] == rev + 2
    for token in (left, tokens[1], f"redo-{rev+2}", f"undo-{rev+1}", ""):
        assert not run(["redo", str(duplicate), token, "wrong-redo"], check=False)[1]["ok"]
    assert run(["redo", str(duplicate), right, "right-redo"])[1]["revision"] == rev + 3
    assert run(["open", str(project)])[1]["revision"] == rev + 1
    print("PASS matching projectId, requestId and revision isolated across save-as")
