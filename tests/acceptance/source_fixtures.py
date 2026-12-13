"""Build numbered CFR/VFR and audio pulse references. Pass --long for 10 min 30fps."""
import argparse
import os
from fractions import Fraction
import hashlib
import json
from pathlib import Path
import subprocess

def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE).stdout

def generate(root, long):
    root.mkdir(parents=True, exist_ok=True)
    manifest = {}
    font = Path(os.environ.get("WINDIR", ".")) / "Fonts" / "arial.ttf"
    font_option = "fontfile='" + font.as_posix().replace(":", r"\:") + "':" if font.is_file() else ""
    def build(name, *args):
        path = root/name
        cmd = ["ffmpeg","-v","error","-n", *args,str(path)]
        run(*cmd)
        info = json.loads(run("ffprobe","-v","error","-show_streams","-of","json",path))
        with path.open("rb") as f:
            digest = hashlib.file_digest(f,"sha256").hexdigest()
        manifest[name] = dict(command=cmd,sha256=digest,streams=info["streams"])
        (root/"manifest.json").write_text(json.dumps(manifest,indent=2),encoding="utf8")
        return path

    duration = 600 if long else 10
    audio = ["-f","lavfi","-i",
             f"aevalsrc=0.2*sin(2*PI*440*t)*lt(mod(t\\,1)\\,0.04)|0.2*sin(2*PI*880*t)*lt(mod(t\\,1)\\,0.04):s=48000:d={duration}"]
    for rate in (["30"] if long else ["24000/1001","24","25","30000/1001","30","50","60"]):
        name = rate.replace("/","-") + ".mov"
        video = ["-f","lavfi","-i",f"testsrc2=s=320x180:r={rate}:d={duration}"]
        vf = (f"drawbox=color=white:t=fill:enable='lt(mod(t+0.000001,1),1/({rate}))',"
              "drawtext=" + font_option + "text='%{n}  %{pts\\:hms}':fontsize=18:fontcolor=yellow:box=1:boxcolor=black:x=8:y=8")
        codec = ["-c:v","mpeg4","-q:v","4","-c:a","pcm_s16le"]
        path = build(name,*video,*audio,"-vf",vf,*codec)
        frames = json.loads(run("ffprobe","-v","error","-select_streams","v","-show_entries",
                                "frame=pts_time","-of","json",path))["frames"]
        expected = [(i*Fraction(rate)).__ceil__() for i in range(duration)]
        assert len(frames) == (duration*Fraction(rate)).__ceil__()
        for second, index in enumerate(expected):
            assert abs(float(frames[index]["pts_time"])-second)<1/float(Fraction(rate))+1e-6
        pixels = run("ffmpeg","-v","error","-i",path,"-vf","crop=32:32:240:100,scale=1:1",
                     "-fps_mode","passthrough","-pix_fmt","gray","-f","rawvideo","-")
        actual = [i for i,value in enumerate(pixels) if value>248]
        assert actual == expected, (name,actual[:15],expected[:15])
        manifest[name]["flashFrames"] = expected
        if rate == "30" and not long:
            build("silent.mov","-i",str(path),"-an","-c","copy")
            build("rotate.mov","-display_rotation:v:0","90","-i",str(path),"-c","copy")
            assert any(item.get("rotation")==90 for item in
                       manifest["rotate.mov"]["streams"][0].get("side_data_list",[]))
            build("offset.mov","-i",str(path),"-output_ts_offset","2","-c","copy")
            build("vfr.mov","-i",str(path),"-vf","select='lt(t,5)+not(mod(n,2))'",
                  "-fps_mode","vfr",*codec)
            build("pulse.wav",*audio,"-c:a","pcm_s16le")
            build("alpha.png","-f","lavfi","-i","color=red@0.5:s=320x180,format=rgba","-frames:v","1")
    (root/"manifest.json").write_text(json.dumps(manifest,indent=2),encoding="utf8")

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("directory",type=Path)
    parser.add_argument("--long",action="store_true")
    options = parser.parse_args()
    generate(options.directory,options.long)
