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
        "-f","lavfi","-i","aevalsrc=0.2*sin(2*PI*440*t)|0.15*sin(2*PI*440*t+0.3+t):d=10:s=48000","-ac","2","-c:v","mpeg4","-c:a","pcm_s16le",source)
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
        if action=="reverse":
            def stereo(file):
                # Each 32-bit word contains the original pair of 16-bit samples.
                return array.array("I",run("ffmpeg","-v","error","-i",file,"-vn","-f","s16le","-"))
            expected=stereo(source)
            expected.reverse()
            assert stereo(path)==expected
            print("reverse stereo sample pairs",len(expected))
        if action=="freeze": assert max(map(abs,pcm))==0
        if action=="speed":
            crossings=sum(x<0<=y for x,y in zip(pcm[48000:96000],pcm[48001:96001]))
            assert abs(crossings-440)<3,crossings

    if "--long" in sys.argv:
        import wave, random
        original=root/"long.wav"
        rng=random.Random(29)
        with wave.open(str(original),"wb") as wav:
            wav.setparams((2,2,48000,0,"NONE","not compressed"))
            for _ in range(600):
                wav.writeframesraw(rng.randbytes(48000*4))
        run(app,"--self-test-reverse-audio","--evidence",root,original)
        with wave.open(str(original)) as src, wave.open(str(root/"reversed.wav")) as dst:
            assert src.getparams()==dst.getparams()
            for i in range(600):
                src.setpos((599-i)*48000)
                expected=array.array("I",src.readframes(48000))
                expected.reverse()
                assert dst.readframes(48000)==expected.tobytes(),i
        print("reverse 600s stereo sample pairs",600*48000,"undo redo OK")
