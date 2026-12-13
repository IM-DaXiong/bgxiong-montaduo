import json, pathlib, subprocess, sys, tempfile, re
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
    run("ffmpeg","-v","error","-f","lavfi","-i","color=green:size=320x240:rate=24:duration=5",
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
    def measure(label,trackMute=False,embedded=False,**audio):
        seq=call("dump-sequence")["sequence"]
        seq.update(width=320,height=240)
        seq["audioTracks"][0]["muted"]=trackMute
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
    # Repeat the overwrite on a sequence with nonzero source origin.
    project = root / "offset-project"
    call("create","demo","Demo")
    call("import-asset","av","test",media,meta)
    base=insert("V1")
    del base["linkGroupId"]
    base.update(sourceStart=src(12),sourceEnd=src(108))
    commit(0,base)
    commit(1,over)
    clips=call("dump-sequence")["sequence"]["videoTracks"][0]["clips"]
    assert [(c["sourceStart"]["pts"],c["sourceEnd"]["pts"]) for c in clips]==[(12,36),(0,24),(60,108)]
    assert -60<ref<-10 and abs(single-ref)<0.5 and abs(quiet-ref+12)<0.5 and mute<-85 and fade<ref-3
