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
    with sqlite3.connect(project / "project.montaduo") as db:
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
