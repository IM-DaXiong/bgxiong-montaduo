"""Generate a 30 fps source and check native source transport and actual SDL output."""
import array
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as td:
    clip = Path(td) / "source.mp4"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                    "testsrc2=size=320x180:rate=30:duration=10", "-f", "lavfi", "-i",
                    "sine=frequency=440:sample_rate=48000:duration=10",
                    "-c:v", "mpeg4", "-c:a", "aac", clip], check=True, timeout=30)
    raw = Path(td) / "audio.raw"
    env = dict(os.environ, SDL_AUDIODRIVER="disk", SDL_DISKAUDIOFILE=str(raw))
    proc = subprocess.run([sys.argv[1], "--self-test-source-clock", clip],
                          capture_output=True, env=env, timeout=90)
    print(proc.stdout, proc.stderr[-260:])
    assert proc.returncode == 0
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
