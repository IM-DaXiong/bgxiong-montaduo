"""Exercise the real older CLI against disposable files only."""
import os, pathlib, shutil, sqlite3, subprocess, sys, tempfile
from contextlib import closing
new,old=map(lambda a:pathlib.Path(a).resolve(strict=True),sys.argv[1:3])
def call(cli,command,project,*args,fail=False):
    env=dict(os.environ,PATH=str(cli.parent)+os.pathsep+os.environ["PATH"],
             MLT_REPOSITORY=str(cli.parent/"lib/mlt"),QT_PLUGIN_PATH=str(cli.parent))
    res=subprocess.run([cli,command,project,*args],env=env,capture_output=True,timeout=30)
    assert bool(res.returncode)==fail,(res.returncode,res.stdout[-400:],res.stderr[-200:])
    return res.stdout+res.stderr
with tempfile.TemporaryDirectory() as temp:
    base=pathlib.Path(temp)
    root=base/"中文工程"
    call(old,"create",root,"before","original")
    db=root/"project.montaduo"
    with closing(sqlite3.connect(db)) as d:
        version=d.execute("select schema_version from project").fetchone()[0]
        assert version<6
        d.executescript("CREATE TRIGGER stop_upgrade BEFORE UPDATE OF schema_version ON project BEGIN SELECT RAISE(ABORT,'migration-interrupted');END;")
        original=d.execute("select type,name,sql from sqlite_master order by type,name").fetchall()
    assert b"migration-interrupted" in call(new,"open",root,fail=True)
    with closing(sqlite3.connect(db)) as d:
        assert d.execute("select type,name,sql from sqlite_master order by type,name").fetchall()==original
        assert d.execute("pragma quick_check").fetchone()[0]=="ok"
        d.execute("drop trigger stop_upgrade")
        d.commit()
    call(old,"open",root)
    call(new,"open",root)
    assert b"unsupported schema_version 6" in call(old,"open",root,fail=True)
    call(new,"open",root)
    copies=list(root.glob("pre-v6-*.montaduo"))
    assert len(copies)==2
    for i,backup in enumerate(copies):
        dest=base/str(i)
        dest.mkdir()
        shutil.copyfile(backup,dest/"project.montaduo")
        call(old,"open",dest)
    print("PASS v%d -> interrupted rollback -> v6, old rejection, two old backups reopened"%version)
