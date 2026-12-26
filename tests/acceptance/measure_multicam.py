"""Read-only checks for 25 fps, two-camera, continuous master, mixed review clips.

Run with CLI project primary-video secondary-video begin:frames [begin:frames ...].
Use the review clips made from the same sequence revision. Needs NumPy, SciPy
and ffmpeg. No media, samples, or paths are transmitted or saved by this check.
"""
import json
from pathlib import Path
import subprocess
import sys

import numpy as np
from scipy.signal import correlate


def decode(path, start, frames, picture):
    cmd = ["ffmpeg", "-v", "error", "-ss", str(start / 25), "-threads", "2", "-i", path,
           "-t", str(frames / 25)]
    if picture:
        cmd += ["-map", "0:v:0", "-vf", "scale=32:18:flags=area", "-pix_fmt", "gray", "-f", "rawvideo", "-"]
        data = np.frombuffer(subprocess.check_output(cmd, timeout=180), dtype=np.uint8)
        assert data.size == frames * 32 * 18
        return data.astype(float).reshape(frames, 32 * 18)
    cmd += ["-map", "0:a:0", "-ar", "16000", "-ac", "1", "-f", "s16le", "-"]
    data = np.frombuffer(subprocess.check_output(cmd, timeout=180), dtype=np.int16)
    assert data.size == frames * 640
    return data.astype(float)


def peak(left, right):
    correlation = correlate(right, left, "full")
    energy = np.linalg.norm(left) * np.linalg.norm(right)
    assert energy > 0
    return float((correlation.argmax() - len(left) + 1) / 16), float(correlation.max() / energy)


def measure(project, revision, group, first, second, start, count):
    master, other = group["alignments"]
    assert group["audioCameraId"] == master["cameraId"]
    offset = other["offsetFrames"]
    assert start + offset >= 0 and count > 0
    artifact = project / "cache" / "review" / f"prog-seq-1-r{revision}-{start}_{start+count}.mp4"
    master_pcm = decode(first, start, count, False)
    secondary_pcm = decode(second, start+offset, count, False)
    program_pcm = decode(artifact, 0, count, False)
    residual, score = peak(master_pcm, secondary_pcm)
    one_sec = [peak(master_pcm[i:i+16000], program_pcm[i:i+16000]) for i in range(0, len(master_pcm), 16000)]
    worst = max(abs(ms) for ms, _ in one_sec)
    weakest = min(similarity for _, similarity in one_sec)
    video = decode(artifact, 0, count, True)
    first_error = np.mean(np.abs(video - decode(first, start, count, True)), axis=1)
    second_error = np.mean(np.abs(video - decode(second, start+offset, count, True)), axis=1)
    active = []
    for frame in range(start, start+count):
        shot = next(s for s in group["segments"] if s["begin"] <= frame < s["end"])
        assert not shot["stale"] and shot["source"] == shot["begin"]
        active.append(shot["cameraId"] == master["cameraId"])
    correct = int(np.count_nonzero((first_error < second_error) == active))
    print(json.dumps(dict(begin=start, frames=count, matchingFrames=correct, cameraResidualMs=residual,
                          cameraPeak=score, mainAudioWorstMs=worst, mainAudioWeakest=weakest)), flush=True)
    return abs(residual) <= 40 and worst <= 1 and weakest > .8 and correct == count


if __name__ == "__main__":
    cli, project, primary, secondary = map(Path, sys.argv[1:5])
    result = subprocess.check_output([cli, "multicam", project, "-"], input=b'{"action":"inspect"}', timeout=60)
    state = json.loads(result)
    assert state["ok"] and len(state["groups"]) == 1 and sys.argv[5:]
    windows = [measure(project, state["revision"], state["groups"][0], primary, secondary,
                       *map(int, item.split(":"))) for item in sys.argv[5:]]
    raise SystemExit(0 if all(windows) else 1)
