"""Windows offline delivery samples. Keep every input and result in a fresh evidence directory."""
import hashlib, json, pathlib, subprocess, sys, time
from win32com.client import Dispatch

cli=pathlib.Path(sys.argv[1]).resolve()
root=pathlib.Path(sys.argv[2]).resolve()
root.mkdir(parents=True,exist_ok=False)
def run(*args,data=None):
    result=subprocess.run([str(a) for a in args],input=json.dumps(data).encode() if data else None,
        capture_output=True,timeout=900)
    if result.returncode:
        raise RuntimeError((args[0:3],result.returncode,result.stdout[-500:],result.stderr[-500:]))
    return result.stdout
def digest(path):
    with path.open("rb") as inp:
        return hashlib.file_digest(inp,"sha256").hexdigest()
def ff(*args):
    run("ffmpeg","-nostdin","-v","error","-xerror",*args)

# Generate speech locally to a file. Do not play it or request synthesis services.
voices=Dispatch("SAPI.SpVoice")
stream=Dispatch("SAPI.SpFileStream")
stream.Open(str(root/"lines.wav"),3,False)
voices.AudioOutputStream=stream
for token in voices.GetVoices():
    if "Huihui" in token.GetDescription():
        voices.Voice=token
        voices.Speak("你听见远处的钟声了吗？")
    if "Zira" in token.GetDescription():
        voices.Voice=token
        voices.Speak("Yes. It is almost time to go. Let's take the train.")
stream.Close()
ff("-stream_loop","-1","-i",root/"lines.wav","-t","10","-ar","48000","-ac","2",root/"dialogue.wav")
ff("-f","lavfi","-i","sine=frequency=330:sample_rate=48000:duration=10","-af","volume=0.16",root/"bed.wav")
for name,seconds,w,h in [("portrait",60,540,960),("dialogue",180,960,540),("multitrack",600,640,360)]:
    print("START",name,flush=True)
    work=root/name
    work.mkdir()
    project=work/"project"
    video=work/"picture.mp4"
    ff("-f","lavfi","-i",f"testsrc2=s={w}x{h}:r=24:d=10","-c:v","libx264","-preset","veryfast",video)
    sources={"picture":video,"speech":root/"dialogue.wav","bed":root/"bed.wav"}
    def call(action,*args,data=None):
        return json.loads(run(cli,action,project,*args,data=data))
    call("create",name,name,24,1,w,h)
    media={}
    for key,path in sources.items():
        media[key]=dict(path=str(path),sha256=digest(path),kind="video" if key=="picture" else "audio",hasAudio=key!="picture")
        call("import-asset",key,key,path,'{"isCurrent":true}')
    ops=[]
    cues=[]
    def stamp(n):
        return dict(pts=n,timeBase=dict(num=1,den=24))
    for i in range(seconds//10):
        for track,key in [("V1","picture"),("A1","speech"),("A2","bed")]:
            clip=f"{track}-{i}"
            ops.append(dict(op="insertClip",trackId=track,clipId=clip,assetVersionId=key,
                timeline=dict(begin=i*240,end=i*240+240),sourceStart=stamp(0),sourceEnd=stamp(240)))
        if name!="multitrack":
            cues.extend([dict(begin=i*240,end=i*240+48,text="你听见远处的钟声了吗？"),
                dict(begin=i*240+50,end=i*240+140,text="Yes. It is almost time to go.",language="en")])
    if cues:
        ops.append(dict(op="setCaptions",cues=cues))
    batch=dict(projectId=name,sequenceId="seq-1",requestId="demo-1",expectedRevision=0,operations=ops)
    (work/"operations.json").write_text(json.dumps(batch,ensure_ascii=False),encoding="utf8")
    for action in ["preview","commit"]:
        assert call(action,"-",data=batch)["ok"]
    seq=call("dump-sequence")["sequence"]
    assert seq["width"]==w and seq["height"]==h
    snapshot=dict(sequence=seq,media=media)
    (work/"snapshot.json").write_text(json.dumps(snapshot),encoding="utf8")
    out=work/"result.mp4"
    start=time.monotonic()
    response=run(cli,"export-snapshot","-",out,data=snapshot)
    elapsed=time.monotonic()-start
    streams=json.loads(run("ffprobe","-v","error","-show_streams","-of","json",out))["streams"]
    v=next(t for t in streams if t["codec_type"]=="video")
    a=next(t for t in streams if t["codec_type"]=="audio")
    assert (v["width"],v["height"],v["codec_name"],int(v["nb_frames"]))==(w,h,"h264",24*seconds)
    assert a["codec_name"]=="aac" and int(a["sample_rate"])==48000 and abs(float(a["duration"])-seconds)<.05
    ff("-i",out,"-f","null","-")
    result=dict(name=name,seconds=seconds,frames=int(v["nb_frames"]),size=[w,h],elapsed=round(elapsed,3),
                cli=digest(cli),sha256=digest(out),audioDuration=a["duration"],streams=len(streams))
    print(result,flush=True)
    (work/"receipt.json").write_text(json.dumps(result,indent=2),encoding="utf8")
