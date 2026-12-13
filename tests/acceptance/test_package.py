import hashlib, json, pathlib, sqlite3, subprocess, sys, tempfile
cli = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as folder:
    root = pathlib.Path(folder)
    project = root / "project"
    def run(*cmd, data=None):
        p = subprocess.run(cmd, input=json.dumps(data).encode(), capture_output=True, timeout=60)
        assert not p.returncode, (cmd, p.stdout, p.stderr[-300:])
        return p
    def call(action,*args,data=None):
        return json.loads(run(cli,action,project,*args,data=data).stdout)
    media = root/"原始视频.mp4"
    # Seven black/white bands encode the source frame even after lossy compression.
    raw = root/"numbered.gray"
    with raw.open("wb") as pixels:
        for frame in range(120):
            row=b"".join(bytes([235 if frame & (1<<bit) else 16])*40 for bit in range(8))
            pixels.write(row*240)
    run("ffmpeg","-v","error","-f","rawvideo","-pix_fmt","gray","-s","320x240","-r","24","-i",raw,
        "-f","lavfi","-i","sine=frequency=440:duration=5:sample_rate=48000","-c:v","mpeg4","-c:a","aac",media)
    call("create","demo","Demo")
    meta=root/"meta.json"
    meta.write_text('{"isCurrent":true}')
    call("import-asset","av","test",media,meta)
    def src(i):
        return dict(pts=i,timeBase=dict(num=1,den=24))
    def insert(track):
        return dict(op="insertClip",trackId=track,clipId=track,assetVersionId="av",timeline=dict(begin=0,end=96),
                    sourceStart=src(0),sourceEnd=src(96),linkGroupId="g")
    def commit(i,*ops):
        batch=dict(projectId="demo",sequenceId="seq-1",expectedRevision=i,requestId="r"+str(i),operations=ops)
        for action in ("preview","commit"):
            result=call(action,"-",data=batch)
            assert result["ok"]
        return result["undoToken"]
    call("import-asset","again","test",media,meta)
    commit(0,insert("V1"),insert("A1"))
    first=root/"工程包"
    assert call("package",first)["uniqueFiles"]==1
    assert subprocess.run([cli,"package",project,first],capture_output=True).returncode
    moved=root/"另一个目录"
    first.rename(moved)
    original=project
    project=moved
    media.rename(root/"offline.mp4")
    manifest=json.loads((moved/"manifest.json").read_bytes())
    db=moved/"project.montaduo"
    assert manifest["projectSha256"]==hashlib.sha256(db.read_bytes()).hexdigest()
    assert len(manifest["media"])==2
    with sqlite3.connect(db) as conn:
        rows=conn.execute("select relative_path, original_path from media_object").fetchall()
        assert len(rows)==2 and all(not path for _,path in rows)
    conn.close()
    item=manifest["media"][0]
    retained=moved/item["path"]
    assert not pathlib.Path(item["path"]).is_absolute()
    assert hashlib.sha256(retained.read_bytes()).hexdigest()==item["sha256"]
    seq=call("dump-sequence")["sequence"]
    seq.update(width=320,height=240)
    out=root/"render.mp4"
    run(cli,"export-snapshot","-",out,data=dict(sequence=seq,media={"av":dict(kind="video",hasAudio=True,path=str(retained))}))
    run("ffmpeg","-v","error","-xerror","-i",out,"-f","null","-")
    assert call("package",root/"再打包")["uniqueFiles"]==1
    for bad in ["missing","changed"]:
        if bad=="changed":
            media.write_bytes(b"changed")
        result=subprocess.run([cli,"package",original,root/bad],capture_output=True)
        assert result.returncode and not (root/bad).exists() and not list(root.glob(".montaduo-packing-*")), result
    print("PASS portable project, dedup, relocation, render, repackage, missing and changed")
