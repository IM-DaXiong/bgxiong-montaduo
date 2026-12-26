"""Resolve 21 script API. Use only in an isolated headless empty Resolve instance.
Arguments are directories emitted by test_timeline_exchange.py or timeline-exchange.
"""
import json
import time
import sys
import uuid
from fractions import Fraction
from pathlib import Path
from urllib.parse import urlsplit
from urllib.request import url2pathname
import DaVinciResolveScript as dvr


def inspect(timeline, manifest):
    seq = manifest["sequence"]
    mismatches = []
    actual = []
    if timeline is None:
        return {"issues": ["import_failed"]}
    rate = Fraction(seq["frameRate"]["num"], seq["frameRate"]["den"])
    if abs(float(timeline.GetSetting("timelineFrameRate")) - float(rate)) > 0.005:
        mismatches.append("rate")
    origin = timeline.GetStartFrame()
    marker_frames = sorted(int(k) for k in timeline.GetMarkers())
    if marker_frames != sorted(m["frame"] for m in seq["markers"]):
        mismatches.append("marker")
    for kind in ["video", "audio"]:
        tracks = seq[kind + "Tracks"]
        count = timeline.GetTrackCount(kind)
        if len(tracks) != count:
            mismatches.append(kind + "_track_count")
        for index in range(1, count + 1):
            track = tracks[index-1] if index <= len(tracks) else {}
            clips = track.get("clips", [])
            items = timeline.GetItemListInTrack(kind, index) or []
            label = kind + str(index)
            if len(items) != len(clips):
                mismatches.append(label + "_count")
            row = {"track": label, "count": len(items), "items": []}
            actual.append(row)
            for i, (item, clip) in enumerate(zip(items, clips)):
                source = manifest["sources"][clip["assetVersionId"]]
                fps = source["identity"]["fps"] or seq["frameRate"]
                file = Path(url2pathname(urlsplit(source["uri"]).path))
                media = item.GetMediaPoolItem()
                real = media and media.GetClipProperty("File Path")
                key = label + "." + str(i)
                def stamp(field):
                    time = clip[field]
                    return Fraction(time["pts"] * time["timeBase"]["num"] * fps["num"],
                                    time["timeBase"]["den"] * fps["den"])
                got = [item.GetStart()-origin, item.GetEnd()-origin, item.GetSourceStartFrame(), item.GetSourceEndFrame()]
                expected = [clip["timeline"]["begin"], clip["timeline"]["end"], stamp("sourceStart"), stamp("sourceEnd")]
                links = len(item.GetLinkedItems() or [])
                enabled = bool(item.GetClipEnabled())
                if got != expected:
                    mismatches.append(key + "_range")
                if not real or not Path(real).exists() or not Path(real).samefile(file):
                    mismatches.append(key + "_offline")
                if clip.get("linkGroupId") and not links:
                    mismatches.append(key + "_link")
                if enabled != (clip["enabled"] and not track.get("hidden", False)
                               and not (kind == "audio" and (clip["audio"]["muted"] or track["muted"]))):
                    mismatches.append(key + "_enabled")
                row["items"].append([*got, links, enabled])
    return {"issues": mismatches, "tracks": actual, "markers": marker_frames}


def witness(project, timeline):
    # Only the known 25 fps test generator. Never render external media by default.
    import array
    import subprocess
    import tempfile
    from PIL import Image
    assert timeline.GetStartFrame() == 0 and timeline.GetEndFrame() == 52
    assert float(timeline.GetSetting("timelineFrameRate")) == 25
    with tempfile.TemporaryDirectory() as root:
        readings = []
        for frame in (0, 17, 18, 28, 29, 32, 33, 51):
            assert timeline.SetCurrentTimecode(f"00:00:{frame//25:02d}:{frame%25:02d}")
            time.sleep(.25)
            png = Path(root)/f"frame{frame}.png"
            assert project.ExportCurrentFrameAsStill(str(png))
            with Image.open(png) as image:
                readings.append(sum(1 << i for i in range(8)
                    if image.getpixel(((2*i+1)*image.width//16, image.height//2))[0] > 127))
        assert readings == [5, 22, 48, 58, 0, 0, 76, 94], readings
        assert app.OpenPage("deliver") and project.LoadRenderPreset("Audio Only")
        settings = {"SelectAllFrames": True, "ExportVideo": False, "ExportAudio": True,
                    "AudioSampleRate": 48000, "AudioBitDepth": 16, "TargetDir": root, "CustomName": "pulse"}
        for key, value in settings.items():
            assert project.SetRenderSettings({key: value}), key
        job = project.AddRenderJob()
        assert job and project.StartRendering(job)
        for _ in range(120):
            if not project.IsRenderingInProgress():
                break
            time.sleep(.25)
        if project.IsRenderingInProgress():
            project.StopRendering()
            raise RuntimeError("Resolve audio render timed out")
        assert project.GetRenderJobStatus(job)["JobStatus"] == "Complete"
        pcm = array.array("h", subprocess.check_output(["ffmpeg", "-v", "error", "-i", Path(root)/"pulse.wav",
                          "-map", "0:a:0", "-f", "s16le", "-ac", "1", "-ar", "48000", "-"]))
        pulses = [i for i in range(1,len(pcm)) if abs(pcm[i])>1000 and abs(pcm[i-1])<=1000]
        assert len(pcm) == 99840 and pulses == [14400, 38400, 85440], pulses
        return {"frameIds": readings, "pulses": pulses}


def verify(folder):
    manifest = json.loads((folder/"manifest.json").read_text(encoding="utf8"))
    file = folder / manifest["timeline"]["file"]
    if not __debug__:
        raise RuntimeError("Run without Python optimization to enable integration checks.")
    name = "ManduoExchange" + uuid.uuid4().hex
    assert pm.GetCurrentProject().GetName() == "Untitled Project"
    assert not pm.GetCurrentProject().GetTimelineCount()
    assert not pm.GetCurrentProject().GetMediaPool().GetRootFolder().GetClipList()
    assert name not in pm.GetProjectListInCurrentFolder()
    project = pm.CreateProject(name)
    assert project and project.GetName() == name
    try:
        timeline = project.GetMediaPool().ImportTimelineFromFile(str(file), {
            "timelineName": "exchange", "importSourceClips": True, "setProjectSettings": True})
        result = inspect(timeline, manifest)
        if timeline and reopen:
            assert pm.SaveProject() and pm.CloseProject(project)
            project = pm.LoadProject(name)
            assert project and project.GetName() == name
            time.sleep(1)
            again = inspect(project.GetCurrentTimeline(), manifest)
            if result != again:
                result["issues"].append("reopen")
        if switch_camera and timeline:
            live = project.GetCurrentTimeline()
            assert live.GetTrackCount("video") >= 2
            items = live.GetItemListInTrack("video", 2)
            target = items[len(items)//2]
            initial = bool(target.GetClipEnabled())
            before = inspect(live, manifest)
            assert target.SetClipEnabled(not initial)
            assert bool(target.GetClipEnabled()) != initial
            assert target.SetClipEnabled(initial)
            if inspect(live, manifest) != before:
                result["issues"].append("switch_camera")
            result["switchFrame"] = target.GetStart() - live.GetStartFrame()
        if check_media and timeline:
            assert folder.parent.name == "25"
            result["media"] = witness(project, project.GetCurrentTimeline())
        return result
    finally:
        current = pm.GetCurrentProject()
        if current and current.GetName() == name:
            for _ in range(3):
                current = pm.GetCurrentProject()
                if not current or current.GetName() != name or pm.CloseProject(current):
                    break
                time.sleep(1)
            else:
                raise RuntimeError(f"Close the scratch project and remove only {name}")
        if name in pm.GetProjectListInCurrentFolder():
            assert pm.DeleteProject(name)
        assert name not in pm.GetProjectListInCurrentFolder()


switch_camera = "--switch-camera" in sys.argv
if switch_camera:
    sys.argv.remove("--switch-camera")
check_media = "--witness" in sys.argv
if check_media:
    sys.argv.remove("--witness")
reopen = "--reopen" in sys.argv
if reopen:
    sys.argv.remove("--reopen")
app = dvr.scriptapp("Resolve")
assert app and app.GetVersion()[0] >= 21
pm = app.GetProjectManager()
failed = False
for arg in sys.argv[1:]:
    target = Path(arg).resolve()
    record = verify(target)
    print(json.dumps({"version": app.GetVersionString(), "case": target.parent.name,
                      "format": target.name, **record}), flush=True)
    failed |= bool(record["issues"])
sys.exit(int(failed))
