"""CLI + MCP contract test. Run with CLI, fresh directory and optional 25 fps real MOV."""
import argparse
from fractions import Fraction
import hashlib
import json
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

parser = argparse.ArgumentParser()
parser.add_argument("cli", type=Path)
parser.add_argument("root", type=Path)
parser.add_argument("--real", type=Path)
parser.add_argument("--otio-reader", action="store_true")
args = parser.parse_args()
cli, root = args.cli.resolve(), args.root.resolve()
root.mkdir(parents=True)


def call(cmd, project, *rest, data=None, error=None):
    proc = subprocess.run([cli, cmd, project, *map(str, rest)], encoding="utf8", capture_output=True,
                          input=json.dumps(data) if data else None, timeout=180)
    assert proc.stdout.strip(), (cmd, proc.returncode, proc.stderr[-500:])
    response = json.loads(proc.stdout)
    if error:
        assert proc.returncode != 0 and not response["ok"] and response["errorCode"] == error, response
    else:
        assert proc.returncode == 0 and response["ok"], response
    return response


def mcp_preview(project, data):
    requests = [
        dict(id=1, method="initialize", params=dict(protocolVersion="2025-11-25",
             capabilities={}, clientInfo=dict(name="exchange", version="1"))),
        dict(method="notifications/initialized"),
        dict(id=2, method="tools/call", params=dict(name="manduo_open_project", arguments={"path": str(project)})),
        dict(id=3, method="tools/call", params=dict(name="manduo_timeline_exchange", arguments=data))]
    p = subprocess.run([cli.with_name("manduo-mcp" + cli.suffix)],
                       input="".join(json.dumps(dict(jsonrpc="2.0", **r)) + "\n" for r in requests),
                       capture_output=True, encoding="utf8", timeout=180)
    response = json.loads(p.stdout.splitlines()[-1])
    assert response.get("id") == 3 and "result" in response, response
    return json.loads(response["result"]["content"][0]["text"])


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


# Eight vertical stripes encode the independent frame ordinal.
raw = root / "counter.gray"
with raw.open("wb") as out:
    for n in range(120):
        out.write(b"".join(bytes([225 if n & (1 << i) else 16]) * 40 for i in range(8)) * 180)


def video(path, num, den, tc, width=320):
    path.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-f", "rawvideo", "-pix_fmt", "gray",
                    "-s", "320x180", "-r", f"{num}/{den}", "-i", raw, "-f", "lavfi", "-i",
                    "aevalsrc=if(lt(mod(t\\,0.5)\\,0.01)\\,0.2\\,0):s=48000:d=6",
                    "-vf", f"scale={width}:-2:flags=neighbor", "-pix_fmt", "yuv420p",
                    "-c:v", "libx264", "-threads", "4", "-g", "12", "-preset", "veryfast",
                    "-c:a", "pcm_s16le", "-ac", "2", "-shortest",
                    "-metadata", "reel_name=R1", "-movflags", "use_metadata_tags",
                    *(["-timecode", tc] if tc else []), path], check=True, timeout=90)


def exercise(num, den, tc, source=None):
    real = source is not None
    name = "real" if real else str(num) + ("-df" if tc and ";" in tc else "")
    folder = root / name
    project = folder / "project"
    if not source:
        source = folder / "测试 #1 & A.mov"
        video(source, num, den, tc, 3840 if num == 30000 and ";" in tc else 320)
    src_hash = sha(source)
    create = call("create", project, "test", "test", num, den, 1920, 1080)
    call("import-asset", project, "a", "A", source)
    seq = create["sequences"][0]
    edits = []

    def stamp(frame):
        return dict(pts=frame, timeBase=dict(num=den, den=num))

    for index, (start, first, length) in enumerate([(0, 5, 18), (18, 48, 11), (33, 76, 19)]):
        for kind in ["V", "A"]:
            edits.append(dict(op="insertClip", trackId=kind + "1", clipId=kind + str(index),
                              assetVersionId="a", timeline=dict(begin=start, end=start + length),
                              sourceStart=stamp(first), sourceEnd=stamp(first + length), linkGroupId=f"av{index}"))
    edits.extend([dict(op="setMarker", frame=18, name="切点 & 1"),
                  dict(op="setCaptions", cues=[dict(begin=0, end=18, text="字幕", visible=True, title=False)])])
    rev = call("commit", project, "-", data=dict(projectId="test", sequenceId=seq,
               requestId="setup", expectedRevision=create["revision"], operations=edits))["revision"]
    probe = dict(expectedRevision=rev, sequenceId=seq, format="otio", preview=True)
    exchange = "timeline-exchange"
    preview = call(exchange, project, "-", data=probe)
    assert preview["preview"] and preview["clipCount"] == 6
    assert mcp_preview(project, probe) == preview
    call(exchange, project, "-", data=dict(probe, expectedRevision=0), error="revision_conflict")
    for fmt in ["otio", "fcpxml", "xmeml"]:
        dest = folder / fmt
        req = dict(probe, format=fmt, preview=False, outputDir=str(dest))
        reply = call(exchange, project, "-", data=req)
        path = Path(reply["timelinePath"])
        manifest = json.loads((dest/"manifest.json").read_text("utf8"))
        assert manifest["timeline"]["sha256"] == sha(path)
        assert sum(t["clipCount"] for t in manifest["tracks"]) == 6
        assert all(w["message"] for w in reply["warnings"])
        src = manifest["sources"]["a"]
        identity = src["identity"]
        assert src["sha256"] == src_hash and src["uri"].lower() == source.as_uri().lower()
        assert identity["timecode"] == tc and identity["streamIndex"] == 0, identity
        if not real:
            assert identity["reel"] == "R1", identity
        assert identity["dropFrame"] == (None if not tc else ";" in tc)
        if tc:
            h, m, s, f = map(int, tc.replace(";", ":").split(":"))
            code = ((h*60+m)*60+s)*round(num/den)+f
            if ";" in tc:
                minutes = h*60+m
                code -= 2*(minutes-minutes//10)
            assert identity["timecodeFrame"] == code, identity
        else:
            assert identity["timecodeFrame"] is None
            code = 0
        assert "字幕" in (dest/"captions.srt").read_text("utf8")
        assert reply["exchangeClipCount"] == 6
        if fmt == "otio":
            ot = json.loads(path.read_text("utf8"))
            tracks = ot["tracks"]
            assert tracks["markers"][0]["marked_range"]["start_time"]["value"] == 18
            if args.otio_reader:
                import opentimelineio as otio
                timeline = otio.adapters.read_from_file(str(path))
                clips = list(timeline.find_clips())
                assert len(clips) == 6
                assert all(Path(c.media_reference.target_url).samefile(source) for c in clips)
                assert [c.source_range.start_time.value-code for c in clips] == [5, 48, 76]*2
                assert [c.range_in_parent().start_time.value for c in clips] == [0, 18, 33]*2
        elif fmt == "fcpxml":
            tree = ET.parse(path)
            assert tree.find(".//media-rep").get("src") == src["uri"]
            clips = tree.findall(".//video") + tree.findall(".//audio")
            for attr, expected in [("start", [5+code, 48+code, 76+code]),
                                   ("offset", [0, 18, 33]), ("duration", [18, 11, 19])]:
                assert [Fraction(c.get(attr)[:-1])*num/den for c in clips] == expected*2
        else:
            tree = ET.parse(path)
            assert tree.findtext(".//pathurl") == src["uri"]
            clips = tree.findall(".//clipitem")
            assert all(len(c.findall("link")) == 2 for c in clips)
            for attr, expected in [("in", [5, 48, 76]), ("out", [23, 59, 95]),
                                   ("start", [0, 18, 33]), ("end", [18, 29, 52])]:
                assert [int(c.findtext(attr)) for c in clips] == expected*2
        call(exchange, project, "-", data=req, error="target_exists")
        assert manifest["timeline"]["sha256"] == sha(path)
    assert call("status", project)["revision"] == rev
    if not real and num == 25:
        package = folder / "packed"
        call("package", project, package)
        moved = folder / "moved"
        package.rename(moved)
        # Only this synthetic source may be moved or replaced.
        backup = source.with_suffix(".saved")
        source.rename(backup)
        call(exchange, project, "-", data=probe, error="media_offline")
        source.write_bytes(b"MDP1" + bytes(256))
        call(exchange, project, "-", data=probe, error="media_changed")
        source.unlink()
        relocated = folder / "relocated"
        call(exchange, moved, "-", data=dict(probe, preview=False, outputDir=str(relocated)))
        remap = json.loads((relocated/"manifest.json").read_text("utf8"))["sources"]["a"]
        assert remap["sha256"] == src_hash and remap["uri"] != source.as_uri()
        # Relink searches by digest. The decoy has the same name and length.
        library = folder / "relocated-files"
        decoy = library / "bad" / source.name
        correct = library / "ok" / source.name
        decoy.parent.mkdir(parents=True)
        correct.parent.mkdir(parents=True)
        decoy.write_bytes(bytes(backup.stat().st_size))
        backup.rename(correct)
        call("relink", project, library)
        recovered = folder / "relinked"
        call(exchange, project, "-", data=dict(probe, preview=False, outputDir=str(recovered)))
        remap = json.loads((recovered/"manifest.json").read_text("utf8"))["sources"]["a"]
        assert remap["sha256"] == src_hash and remap["uri"].lower() == correct.as_uri().lower()
    print("PASS", name, "formats=3", "revision", rev, flush=True)


for parameters in [(24, 1, "00:00:00:00"), (25, 1, "01:13:24:06"), (30, 1, None),
                   (24000, 1001, "01:13:24:06"), (30000, 1001, "01:13:24:06"), (30000, 1001, "01:13:24;06")]:
    exercise(*parameters)
# A dropped-frame VFR fixture cannot be silently conformed to a uniform grid.
vfr = root / "variable.mov"
subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-i", root/"24"/"测试 #1 & A.mov", "-map", "0:v:0",
                "-vf", "select='not(eq(mod(n,5),2))'", "-fps_mode", "vfr", "-c:v", "libx264",
                "-map_metadata", "-1", vfr], check=True, timeout=90)
project = root/"vfr-project"
call("create", project, "test", "test", 24, 1)
call("import-asset", project, "vfr", "VFR", vfr)
op = dict(op="insertClip", trackId="V1", clipId="vfr-cut", assetVersionId="vfr",
          timeline=dict(begin=0, end=12), sourceStart=dict(pts=0, timeBase=dict(num=1, den=24)),
          sourceEnd=dict(pts=12, timeBase=dict(num=1, den=24)))
call("commit", project, "-", data=dict(projectId="test", sequenceId="seq-1", expectedRevision=0,
                                        requestId="vfr", operations=[op]))
dest = root/"should-not-exist"
call("timeline-exchange", project, "-", data=dict(sequenceId="seq-1", expectedRevision=1, format="otio",
     outputDir=str(dest)), error="variable_rate_not_representable")
assert not dest.exists()
print("PASS VFR rejected", flush=True)

project = root/"speed-project"
call("create", project, "test", "test", 24, 1)
call("import-asset", project, "a", "A", root/"24"/"测试 #1 & A.mov")
plain = dict(op, clipId="cut", assetVersionId="a")
call("commit", project, "-", data=dict(projectId="test", sequenceId="seq-1", expectedRevision=0,
                                        requestId="plain", operations=[plain]))
embedded = dict(sequenceId="seq-1", expectedRevision=1, preview=True, format="otio")
assert call("timeline-exchange", project, "-", data=embedded)["exchangeClipCount"] == 2
speed = dict(op="setSpeedCurve", clipId="cut", durationMode="ripple", speed=dict(durationMode="ripple",
             preservePitch=False, keys=[dict(source=0., speed=1., preset="linear", lastPreset="linear"),
                                       dict(source=12., speed=.5, preset="linear", lastPreset="linear")]))
call("commit", project, "-", data=dict(projectId="test", sequenceId="seq-1", expectedRevision=1,
                                        requestId="speed", operations=[speed]))
call("timeline-exchange", project, "-", data=dict(embedded, expectedRevision=2), error="speed_not_representable")
print("PASS embedded sound and variable speed rejected", flush=True)
if args.real:
    file = args.real.resolve()
    tc = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                  "-show_entries", "stream_tags=timecode", "-of", "csv=p=0", file],
                                 encoding="utf8").strip()
    exercise(25, 1, tc or None, file)
