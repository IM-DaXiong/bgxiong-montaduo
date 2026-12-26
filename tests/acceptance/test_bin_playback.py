"""Test real media-pool clicks, source picture and captured SDL audio in the editor."""
import array
import os
import subprocess
import sys
import tempfile
from pathlib import Path

app = Path(sys.argv[1]).resolve(strict=True)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    clips = root / "素材"
    clips.mkdir()
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i",
                    "testsrc2=size=640x360:rate=30:duration=4", "-f", "lavfi", "-i",
                    "anoisesrc=duration=4:amplitude=0.08:sample_rate=48000",
                    "-c:v", "libx264", "-c:a", "aac", clips / "片段.mp4"], check=True)
    for view in ("list", "card"):
        raw = root / (view + ".raw")
        (root / "test.ini").write_text("[layout]\nbinView=" + view + "\n")
        env = dict(os.environ, SDL_AUDIODRIVER="disk", SDL_DISKAUDIOFILE=str(raw),
                   MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
        p = subprocess.run([app, "--self-test-bin-playback", clips], cwd=app.parent,
                           capture_output=True, env=env, timeout=45)
        log = p.stderr.decode("utf-8", errors="replace")
        print(view, p.returncode, log[-650:], flush=True)
        assert not p.returncode and "qml-warning:" not in log, log
        samples = array.array("f", raw.read_bytes())
        assert len(samples) > 9600 and max(map(abs, samples)) > .001
        print("PASS", view, len(samples), "samples", flush=True)
