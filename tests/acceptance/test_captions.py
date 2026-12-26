import json, pathlib, subprocess, sys, tempfile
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
    call("create","demo","Demo","24","1")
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
    commit(0,insert("V1"),insert("A1"))
    cue=dict(begin=24,end=48,text="中文字幕 😀\nSecond line",size=94,y=50,font="Missing-font-123")
    token=commit(1,dict(op="setCaptions",cues=[cue]))
    seq=call("dump-sequence")["sequence"]
    assert seq["captions"][0]["text"]==cue["text"]
    assert call("undo",token,"undo-caption")["ok"]
    assert call("dump-sequence")["sequence"]["captions"]==[]
    seq.update(width=320,height=240)
    def render(name,start,end,captions):
        path=root/name
        run(cli,"export-snapshot","-",path,data=dict(sequence=dict(seq,captions=captions),beginFrame=start,endFrame=end,
            media={"av":dict(kind="video",hasAudio=True,path=str(media))}))
        return run("ffmpeg","-v","error","-i",path,"-pix_fmt","gray","-f","rawvideo","-").stdout
    def diff(a,b):
        assert len(a)==len(b)==320*240
        return sum(abs(x-y)>55 for x,y in zip(a,b))
    for start in (23,24,47,48):
        delta=diff(render("off.png",start,start+1,[]),render("on.png",start,start+1,[cue]))
        print(start,delta,flush=True)
        assert (delta>100)==(24<=start<48)
    a,b=[render(str(i)+".mp4",20,52,c) for i,c in enumerate([[],[cue]])]
    n=320*240
    assert len(a)==len(b)==32*n
    changes=[diff(a[i:i+n],b[i:i+n]) for i in range(0,len(a),n)]
    print(changes,flush=True)
    assert [i+20 for i,d in enumerate(changes) if d>100]==list(range(24,48))
    for ext in ["mp4","wav"]:
        path=root/("custom."+ext)
        data=dict(sequence=seq,media={"av":dict(kind="video",hasAudio=True,path=str(media))},beginFrame=24,endFrame=96,
            output=dict(width=180,height=320,fps=30,kbps=900,channels=1,rate=44100,captions=False,progress=True))
        rendered=run(cli,"export-snapshot","-",path,data=data)
        assert b"MD_PROGRESS " in rendered.stderr
        streams=json.loads(run("ffprobe","-v","error","-show_streams","-of","json",path).stdout)["streams"]
        audio=next(s for s in streams if s["codec_type"]=="audio")
        assert int(audio["sample_rate"])==44100 and audio["channels"]==1
        assert abs(float(audio["duration"])-3)<.03
        if ext=="mp4":
            video=next(s for s in streams if s["codec_type"]=="video")
            assert (video["width"],video["height"],video["r_frame_rate"],int(video["nb_frames"]))==(180,320,"30/1",90)
        else:
            assert int(audio["duration_ts"])==132300
        print("PASS output overrides",ext)
