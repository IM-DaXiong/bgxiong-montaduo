"""Exercise the installed renderer with timebase conversion, a gap, and a transform."""
import json
import math
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path


def run(args, **options):
    return subprocess.run(args, capture_output=True, timeout=120, check=True, **options).stdout


def main():
    cli = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="montaduo-render-") as scratch:
        root = Path(scratch)
        source = root / "source.mp4"
        music = root / "music.wav"
        output = root / "output.mp4"
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=c=red:s=320x180:r=24:d=2",
             "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=2",
             "-c:v", "libx264", "-c:a", "aac", "-shortest", str(source)])
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
             "sine=frequency=660:sample_rate=48000:duration=2", str(music)])

        def clip(name, begin, end, scale, asset="source", track="V1"):
            def source_time(pts):
                return dict(pts=pts, timeBase=dict(num=1, den=24000))
            return dict(clipId=name, assetVersionId=asset, trackId=track,
                        timeline=dict(begin=begin, end=end), sourceStart=source_time(2500),
                        sourceEnd=source_time(2500 + 1000 * (end - begin)),
                        transform=dict(scale=scale, rotationDeg=0, x=0, y=0),
                        audio=dict(gainDb=0, fadeInFrames=0, fadeOutFrames=0, muted=False), enabled=True)

        sequence = dict(sequenceId="qa", revision=3, frameRate=dict(num=24, den=1), width=1920, height=1080,
                        audioSampleRate=48000, audioChannels=2, colorSpace="Rec.709",
                        audioTracks=[dict(trackId="A1", index=0, locked=False, muted=False, gainDb=0,
                                          clips=[clip("music", 0, 28, 1, "music", "A1")])],
                        videoTracks=[dict(trackId="V1", index=0, locked=False, muted=False, gainDb=0,
                                          clips=[clip("before-gap", 0, 12, 1), clip("after-gap", 16, 28, 0.5)])])
        try:
            rendered = json.loads(run([str(cli), "export-snapshot", "-", str(output)],
                                      input=json.dumps(dict(sequence=sequence,
                                                            media=dict(source=str(source), music=str(music)))).encode()))
        except subprocess.CalledProcessError as error:
            raise SystemExit(f"Renderer exit {error.returncode:#x}: "
                             + error.stdout.decode(errors="replace") + error.stderr.decode(errors="replace"))
        assert rendered == {"ok": True, "frames": 28, "revision": 3}
        probe = json.loads(run(["ffprobe", "-v", "error", "-count_frames", "-show_streams", "-of", "json", str(output)]))
        video, audio = sorted(probe["streams"], key=lambda row: row["codec_type"], reverse=True)
        assert (video["width"], video["height"], video["codec_name"], int(video["nb_read_frames"])) == (1920, 1080, "h264", 28)
        assert (audio["codec_name"], audio["sample_rate"]) == ("aac", "48000")

        def sample(frame):
            return run(["ffmpeg", "-v", "error", "-i", str(output), "-vf",
                        f"select=eq(n\\,{frame}),scale=5:5", "-frames:v", "1", "-f",
                        "rawvideo", "-pix_fmt", "rgb24", "-"])

        assert sample(8)[36] > 150, "The untransformed clip did not fill the project profile"
        assert max(sample(14)) < 30, "Timeline gap was filled by another clip"
        resized = sample(22)
        assert resized[0] < 40 and resized[36] > 150, "Export did not apply the same transform as the preview graph"

        samples = array("f", run(["ffmpeg", "-v", "error", "-i", str(output), "-vn", "-ac", "1",
                                  "-f", "f32le", "-"]))

        def frequency_level(start, frequency):
            interval = samples[start:start + 4800]
            angles = [2 * math.pi * frequency * index / 48000 for index in range(len(interval))]
            return math.hypot(sum(sample * math.cos(angle) for sample, angle in zip(interval, angles)),
                              sum(sample * math.sin(angle) for sample, angle in zip(interval, angles)))

        assert frequency_level(8000, 440) > 25, "Video clip audio was lost"
        assert frequency_level(8000, 660) > 25, "The independent music track was lost in the mix"
        assert frequency_level(25000, 440) < 5 and frequency_level(25000, 660) > 25, "Gap audio mix is incorrect"
        print("28 ordered frames, retained gap, affine transform, H.264 1080p and mixed AAC at 48 kHz")


if __name__ == "__main__":
    main()
