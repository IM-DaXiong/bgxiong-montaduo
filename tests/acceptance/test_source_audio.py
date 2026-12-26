import array, json, math, os, pathlib, shutil, subprocess, sys, tempfile, re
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
    media = root/"av.mp4"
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
    def measure(label,trackMute=False,embedded=False,trackPan=0,solo=False,**audio):
        seq=call("dump-sequence")["sequence"]
        seq.update(width=320,height=240)
        seq["audioTracks"][0]["muted"]=trackMute
        seq["audioTracks"][0]["pan"]=trackPan
        seq["videoTracks"][0]["solo"]=solo
        seq["audioTracks"][0]["clips"][0]["audio"].update(audio)
        if embedded:
            video = seq["videoTracks"][0]["clips"][0]
            video.pop("linkGroupId", None)
            video["pictureOnly"] = False
            if label == "video-alone":
                seq["audioTracks"][0]["clips"].clear()
        out=root/(label+".mp4")
        run(cli,"export-snapshot","-",out,data=dict(sequence=seq,media={"av":dict(kind="video",hasAudio=True,path=str(media))}))
        probe=run("ffmpeg","-hide_banner","-ss","0.5","-t","1","-i",out,"-af","volumedetect","-f","null","-")
        level=float(re.search(rb"mean_volume: ([-.0-9]+)",probe.stderr)[1])
        print(label,level,flush=True)
        return level
    commit(0,insert("V1"),insert("A1"))
    ref=measure("linked")
    commit(1,dict(op="unlinkClip",clipId="V1"))
    single=measure("unlinked")
    assert abs(measure("video-alone",embedded=True)-ref)<0.5
    assert abs(measure("intentional-double",embedded=True)-ref-6.02)<0.5
    quiet=measure("quiet",gainDb=-12)
    mute=measure("mute",muted=True)
    assert measure("trackmute",trackMute=True) < -85
    fade=measure("fade",fadeInFrames=48)
    def mono(label):
        pcm=run("ffmpeg","-v","error","-i",root/(label+".mp4"),"-vn","-ac","1","-ar","48000",
                "-f","f32le","-").stdout
        return array.array("f",pcm)
    measure("solo-video",solo=True)
    measure("pan-left",pan=-1)
    measure("pan-right",trackPan=1)
    for name,channel in [("pan-left",0),("pan-right",1)]:
        pcm=run("ffmpeg","-v","error","-i",root/(name+".mp4"),"-vn","-ac","2","-ar","48000",
                "-f","f32le","-").stdout
        stereo=array.array("f",pcm)
        peaks=[max(map(abs,stereo[i::2])) for i in range(2)]
        print(name,peaks,flush=True)
        assert peaks[channel]>.01 and peaks[1-channel]<.001
    for name in ("mute","trackmute","solo-video"):
        assert not any(mono(name)), name
    reference=mono("linked")
    ramp=mono("fade")
    def rms(samples):
        return math.sqrt(sum(x*x for x in samples)/len(samples))
    for second in (.125,.5,1,1.5,1.875,2.25):
        offset=int(second*48000)
        a=slice(offset-1200,offset+1200)
        ratio=rms(ramp[a])/rms(reference[a])
        assert abs(ratio-min(1,second/2))<.05,(second,ratio)
    print("PASS zero samples and six fade windows")
    over=insert("V1")
    del over["linkGroupId"]
    over.update(op="overwriteClip",clipId="cut",timeline=dict(begin=24,end=48),sourceEnd=src(24))
    token=commit(2,over)
    right=call("dump-sequence")["sequence"]["videoTracks"][0]["clips"][-1]
    print("right",right["sourceStart"])
    assert right["sourceStart"]==src(48)
    assert call("undo",token,"undo1")["ok"]
    assert len(call("dump-sequence")["sequence"]["videoTracks"][0]["clips"])==1
    assert call("redo",token,"redo1")["ok"]
    assert call("dump-sequence")["sequence"]["videoTracks"][0]["clips"][-1]==right
    project=root/"moved-project"
    call("create","demo","Demo","24","1")
    call("import-asset","av","test",media,meta)
    commit(0,insert("V1"),insert("A1"))
    commit(1,dict(op="unlinkClip",clipId="V1"))
    token=commit(2,dict(op="moveClip",clipId="V1",toTrackId="V2",toBegin=0))
    assert abs(measure("video-moved")-ref)<.5
    assert call("undo",token,"undo-move")["ok"]
    assert abs(measure("move-undone")-ref)<.5
    assert call("redo",token,"redo-move")["ok"]
    assert abs(measure("move-redone")-ref)<.5
    # Repeat the overwrite on a sequence with nonzero source origin.
    project = root / "offset-project"
    call("create","demo","Demo","24","1")
    call("import-asset","av","test",media,meta)
    base=insert("V1")
    del base["linkGroupId"]
    base.update(sourceStart=src(12),sourceEnd=src(108))
    commit(0,base)
    commit(1,over)
    clips=call("dump-sequence")["sequence"]["videoTracks"][0]["clips"]
    assert [(c["sourceStart"]["pts"],c["sourceEnd"]["pts"]) for c in clips]==[(12,36),(0,24),(60,108)]
    seq=call("dump-sequence")["sequence"]
    seq.update(width=320,height=240)
    snapshot=dict(sequence=seq,media={"av":dict(kind="video",hasAudio=True,path=str(media))})
    target=root/"existing.mp4"
    target.write_bytes(b"previous movie")
    def rejected(path):
        result=subprocess.run([cli,"export-snapshot","-",path],input=json.dumps(snapshot).encode(),capture_output=True,timeout=45)
        assert result.returncode!=0, result.stdout
    before=media.read_bytes()
    rejected(media)
    assert media.read_bytes()==before
    snapshot["media"]["av"]["path"]=str(root/"missing.mp4")
    rejected(target)
    assert target.read_bytes()==b"previous movie"
    snapshot["media"]["av"]["path"]=str(media)
    rejected(root)
    # Exclude the core mix/composite module in an isolated copy.
    modules=cli.parent/"lib"/"mlt"
    if modules.is_dir():
        stripped=root/"missing-core"
        shutil.copytree(modules,stripped/"lib"/"mlt",ignore=shutil.ignore_patterns("*core*"))
        env=dict(os.environ,MANDUO_MLT_PREFIX=str(stripped))
        failed=subprocess.run([cli,"export-snapshot","-",target],input=json.dumps(snapshot).encode(),
                              env=env,capture_output=True,timeout=30)
        assert failed.returncode==2, (failed.returncode,failed.stdout,failed.stderr[-200:])
        failure=json.loads(failed.stdout)
        assert failure["ok"] is False and failure["code"] in {"media_graph","export"} and failure["message"]
        assert target.read_bytes()==b"previous movie"
        print("PASS missing mix module rejected")
    run(cli,"export-snapshot","-",target,data=snapshot)
    assert not list(root.glob(".manduo-export-*"))
    decoded=run("ffmpeg","-v","error","-i",target,"-vf","scale=8:1:flags=neighbor",
                "-pix_fmt","gray","-f","rawvideo","-").stdout
    numbers=[sum((value>128)<<k for k,value in enumerate(decoded[i:i+8])) for i in range(0,len(decoded),8)]
    expected=list(range(12,36))+list(range(24))+list(range(60,108))
    assert numbers==expected, (len(numbers),[(i,a,b) for i,(a,b) in enumerate(zip(numbers,expected)) if a!=b][:8])
    print("PASS all 96 source frame IDs, invalid targets and preservation")
    import wave
    for ext in ("png","wav","mp4"):
        output=root/("range."+ext)
        run(cli,"export-snapshot","-",output,data=dict(snapshot,beginFrame=24,endFrame=48))
        if ext=="wav":
            with wave.open(str(output)) as wav:
                assert (wav.getnchannels(),wav.getframerate(),wav.getnframes())==(2,48000,48000)
                assert any(wav.readframes(48000))
        else:
            decoded=run("ffmpeg","-v","error","-i",output,"-vf","scale=8:1:flags=neighbor",
                        "-pix_fmt","gray","-f","rawvideo","-").stdout
            ids=[sum((v>128)<<k for k,v in enumerate(decoded[i:i+8])) for i in range(0,len(decoded),8)]
            assert ids==expected[24:25 if ext=="png" else 48],ids
    print("PASS PNG/WAV/MP4 nonzero range")
    for pos,end in [(0,24),(72,96),(0,96)]:
        project=root/f"cut-{pos}-{end}"
        call("create","demo","Demo","24","1")
        call("import-asset","av","test",media,meta)
        commit(0,base)
        commit(1,dict(over,timeline=dict(begin=pos,end=end),sourceEnd=src(end-pos)))
        clips=call("dump-sequence")["sequence"]["videoTracks"][0]["clips"]
        windows=[(c["sourceStart"]["pts"],c["sourceEnd"]["pts"]) for c in clips]
        expected=([(12,12+pos)] if pos else [])+[(0,end-pos)]+([(12+end,108)] if end<96 else [])
        assert windows==expected,(windows,expected)
    print("PASS front, tail and full overwrite")
    assert -60<ref<-10 and abs(single-ref)<0.5 and abs(quiet-ref+12)<0.5 and mute<-85 and fade<ref-3
