"""Generate a 30 fps source and check native source transport and actual SDL output."""
import array
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as td:
    clip = Path(td) / "source.mov"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                    "testsrc2=size=320x180:rate=30:duration=10", "-f", "lavfi", "-i",
                    "aevalsrc=0.1*sin(2*PI*t*if(between(t\\,2\\,3)\\,440\\,1100)):s=48000:d=10",
                    "-c:v", "mpeg4", "-c:a", "pcm_s16le", clip], check=True, timeout=30)
    raw = Path(td) / "audio.raw"
    env = dict(os.environ, SDL_AUDIODRIVER="disk", SDL_DISKAUDIOFILE=str(raw))
    proc = subprocess.run([sys.argv[1], "--self-test-source-clock", clip],
                          capture_output=True, env=env, timeout=90)
    print(proc.stdout, proc.stderr[-260:])
    assert proc.returncode == 0
    # In-range is 440 Hz, outside is 1100 Hz. Verify the actual rendered sound
    # across all loop boundaries, separately from the playhead counters.
    loop = array.array("f", Path(str(raw)+".loop").read_bytes())[::2]
    first=next(i for i,x in enumerate(loop) if abs(x)>0.001)
    loop=loop[first:first+959999]
    assert len(loop)>=959900
    for offset in range(0,len(loop)-2399,2400):
        part=loop[offset:offset+2400]
        crossings=sum(x<0<=y for x,y in zip(part,part[1:]))
        assert 20<=crossings<=24, (offset,crossings)
        power=math.sqrt(sum(x*x for x in part)/len(part))
        assert .012<power<.035,(offset,power)
    print("PASS tagged loop audio",len(loop))
    samples = array.array("f", raw.read_bytes())
    window = 4800
    rms = [math.sqrt(sum(x*x for x in samples[i:i+window])/window)
           for i in range(0, len(samples)-window, window)]
    print("monitor RMS", [round(x,4) for x in rms])
    peak = max(rms)
    assert peak > .005
    a = next(i for i,x in enumerate(rms) if x >= peak*.95)
    b = next(i for i,x in enumerate(rms) if i>a and peak*.22 < x < peak*.28)
    assert any(x==0 for x in rms[b+1:])
    assert any(x>=peak*.95 for x in rms[b+1:])
