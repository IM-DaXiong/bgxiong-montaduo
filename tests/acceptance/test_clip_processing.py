"""Frame-accurate checks for the native clip derivative workflow."""
import array, pathlib, subprocess, sys, tempfile
app=pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as folder:
    root=pathlib.Path(folder)
    def run(*cmd):
        p=subprocess.run(cmd,timeout=180,capture_output=True)
        assert p.returncode==0,(p.returncode,p.stdout[-700:],p.stderr[-350:])
        return p.stdout
    source=root/"source.mov"
    raw=root/"numbered.gray"
    with raw.open("wb") as file:
        for frame in range(300):
            row=b"".join(bytes([225 if frame&(1<<i) else 16])*32 for i in range(10))
            file.write(row*180)
    run("ffmpeg","-nostdin","-v","error","-f","rawvideo","-pix_fmt","gray","-s","320x180","-r","30","-i",raw,
        "-f","lavfi","-i","sine=frequency=440:duration=10:sample_rate=48000","-ac","2","-c:v","mpeg4","-c:a","pcm_s16le",source)
    print(run(app,"--self-test-processing","--evidence",root,source).decode(errors="replace"))
    for action,ids in [("speed",range(0,300,2)),("reverse",range(299,-1,-1)),("freeze",[70]*300),
                       ("denoise",range(300)),("normalize",range(300))]:
        path=root/(action+".mov")
        pixels=run("ffmpeg","-v","error","-i",path,"-an","-vf","scale=10:1:flags=area","-pix_fmt","gray","-f","rawvideo","-")
        found=[sum((v>120)<<i for i,v in enumerate(pixels[k:k+10])) for k in range(0,len(pixels),10)]
        assert len(found)==len(ids),(action,len(found),len(ids))
        errors=[(n,x,y) for n,(x,y) in enumerate(zip(ids,found)) if x!=y]
        print(action,len(errors),errors[:4],flush=True)
        assert not errors
        pcm=array.array("h",run("ffmpeg","-v","error","-i",path,"-vn","-ac","1","-ar","48000","-f","s16le","-"))
        assert len(pcm)==len(ids)*1600,(action,len(pcm))
        if action=="freeze": assert max(map(abs,pcm))==0
        if action=="speed":
            crossings=sum(x<0<=y for x,y in zip(pcm[48000:96000],pcm[48001:96001]))
            assert abs(crossings-440)<3,crossings
