"""A14. Supply a fresh work directory, or reuse the immutable local fixtures."""
import json, pathlib, subprocess, sys
cli, app, root = [pathlib.Path(s).resolve() for s in sys.argv[1:4]]
root.mkdir(parents=True,exist_ok=True)
def run(*args,data=None):
    r=subprocess.run([str(a) for a in args],input=json.dumps(data).encode() if data else None,
        capture_output=True,timeout=360)
    assert r.returncode==0,(r.returncode,r.stdout[-500:],r.stderr[-400:])
    return r.stdout
project=root/"thousand"
source=root/"4k.mp4"
if not (root/"prepared").exists():
    raw=root/"counter.gray"
    with raw.open("wb") as out:
        for n in range(120):
            out.write(b"".join(bytes([225 if n&(1<<i) else 16])*40 for i in range(8))*180)
    for width,path in [(3840,source),(320,root/"small.mp4")]:
        run("ffmpeg","-y","-nostdin","-loglevel","error","-f","rawvideo","-pix_fmt","gray",
            "-s","320x180","-r",24,"-i",raw,"-vf",f"scale={width}:-2:flags=neighbor",
            "-pix_fmt","yuv420p","-c:v","libx264","-preset","veryfast","-g",12,"-threads",4,path)
    run(cli,"create",project,"bench","bench",24,1,1920,1080)
    run(cli,"import-asset",project,"id","counter",root/"small.mp4",'{"isCurrent":true}')
    def stamp(n):
        return dict(pts=n,timeBase=dict(num=1,den=24))
    ops=[dict(op="insertClip",trackId="V1",clipId=f"c{i}",assetVersionId="id",
        timeline=dict(begin=i*24,end=i*24+24),sourceStart=stamp((i%5)*24),sourceEnd=stamp((i%5)*24+24))
        for i in range(1000)]
    assert json.loads(run(cli,"commit",project,"-",data=dict(projectId="bench",sequenceId="seq-1",
        requestId="batch",expectedRevision=0,operations=ops)))["ok"]
    (root/"prepared").touch()
if "--prepare" in sys.argv: sys.exit(0)
if "--gop" in sys.argv:
    long_gop=root/"long.mp4"
    run("ffmpeg","-y","-nostdin","-loglevel","error","-f","rawvideo","-pix_fmt","gray",
        "-s","320x180","-r",24,"-i",root/"counter.gray","-vf","scale=3840:-2:flags=neighbor",
        "-pix_fmt","yuv420p","-c:v","libx264","-preset","veryfast","-g",120,"-sc_threshold",0,
        "-bf",3,"-threads",4,long_gop)
    for path in (source,long_gop):
        kinds=run("ffprobe","-v","error","-select_streams","v","-show_entries","frame=pict_type",
            "-of","csv=p=0",path)
        print(path.name,"I",kinds.count(b"I"),"B",kinds.count(b"B"),flush=True)
        assert b"B" in kinds and (path!=long_gop or kinds.count(b"I")==1)
        for mode in (["reverse-edges"] if path==source else ["source","reverse-edges"]):
            result=run(app,"--self-test-latency",mode,path)
            print(mode,result.decode(errors="replace").strip(),flush=True)
    sys.exit(0)
for seq in ([True] if "--timeline" in sys.argv else [False,True]):
    for i in range(3):
        result=run(app,"--self-test-latency","timeline" if seq else "source",project if seq else source)
        print(i,result.decode(errors="replace").strip(),flush=True)
