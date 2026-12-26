"""Run with manduo-cli.exe manduo-mcp.exe fresh-output-dir [real-main real-side offset-ms]."""
from __future__ import annotations
import json
import random
import struct
import subprocess
import sys
import wave
from pathlib import Path


def run(*cmd, data=None, ok=True):
    p = subprocess.run(cmd, input=json.dumps(data) if data is not None else None,
                       encoding="utf-8", capture_output=True, timeout=600)
    assert p.stdout.strip(), (cmd[1:3], p.returncode, p.stderr[-600:])
    result = json.loads(p.stdout)
    assert result.get("ok") is ok, (cmd[1:3], result)
    return result


def mcp(tool, args):
    requests = [
        dict(id=1, method="initialize", params=dict(protocolVersion="2025-11-25",
             capabilities={}, clientInfo=dict(name="multicam", version="1"))),
        dict(method="notifications/initialized"),
        dict(id=2, method="tools/call", params=dict(name="manduo_open_project", arguments={"path": str(project)})),
        dict(id=3, method="tools/call", params=dict(name=tool, arguments=args))]
    p = subprocess.run([server], input="".join(json.dumps(dict(jsonrpc="2.0", **r)) + "\n" for r in requests),
                       capture_output=True, encoding="utf-8", timeout=600)
    response = json.loads(p.stdout.splitlines()[-1])
    assert response.get("id") == 3 and "result" in response, response
    return json.loads(response["result"]["content"][0]["text"])


def mc(args, ok=True):
    return run(cli, "multicam", project, "-", data=args, ok=ok)


def camera(name, asset, **values):
    return {"cameraId": name, "parts": [dict(assetVersionId=asset, **values)]}


def add(name, file):
    run(cli, "call", "manduo_import_asset", project, "-",
        data=dict(assetVersionId=name, mediaPath=str(file), alias=name))


def make_media():
    # Aperiodic clicks give independently known start, middle and end anchors.
    rng = random.Random(14)
    data = bytearray(16000 * 12 * 2)
    for i in (40, 190, 380, 605, 680, 825, 941, 1098):
        block = [rng.randint(-18000, 18000) for _ in range(160 * rng.randint(2, 8))]
        data[320*i:320*i+len(block)*2] = struct.pack("<%dh" % len(block), *block)
    late = data[12800:]
    # Secondary-only noise at 4.2 seconds in project time must not leak into the main mix.
    late[320*380:320*388] = data[320*190:320*198]
    for name, content in [("field", data), ("late", late), ("quiet", bytes(len(data)))]:
        with wave.open(str(root / (name + ".wav")), "wb") as f:
            f.setparams((1, 2, 16000, 0, "NONE", ""))
            f.writeframes(content)
    for name, color, rate, audio, tc in [("a", "red", 25, "field", "01:00:00:00"),
                                        ("b", "blue", 50, "late", "01:00:00:20")]:
        file = root / (name + ".mov")
        markers = [10, 151, 275] if name == "a" else [0, 282, 530]
        flash = "+".join("eq(n,%d)" % f for f in markers)
        video = f"drawbox=w=iw:h=ih:color=white:t=fill:enable='{flash}'"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", f"color={color}:s=320x180:r={rate}",
                        "-i", root / (audio + ".wav"), "-vf", video, "-t", "12" if name == "a" else "11.6", "-c:v", "libx264", "-preset", "ultrafast",
                        "-g", "10", "-c:a", "pcm_s16le", "-timecode", tc, file], check=True, timeout=60)
        add(name, file)
    # Cross a 65536-sample envelope boundary and enter the >131072 FFT case.
    with wave.open(str(root / "long.wav"), "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", ""))
        second = bytes(32000)
        for _ in range(650):
            stream.writeframesraw(second)
        stream.writeframesraw(data)
        for _ in range(650):
            stream.writeframesraw(second)
    for name in ("field", "late", "quiet", "long"):
        add(name, root / (name + ".wav"))


def failure(args, code):
    r = mc(args, False)
    assert r["code"] == code, r


def check():
    cameras = [camera("primary", "a"), camera("secondary", "b")]
    base = dict(action="align", cameras=cameras)
    audio = dict(base, alignMode="audio")
    if not real:
        tc = mc(base)
        assert tc["alignments"][1]["offsetMs"] == -400, tc
        failure(dict(base, cameras=[cameras[0], camera("silent", "quiet")]), "missing_timecode")
        failure(dict(audio, cameras=[cameras[0], camera("silent", "quiet")]), "audio_unusable")
        failure(dict(base, cameras=[cameras[0]]), "need_cameras")
        failure(dict(base, cameras=[cameras[0], camera("dup", "a")]), "duplicate_asset")
        failure(dict(base, inputPath="unsafe"), "unknown_field")
        failure(dict(base, alignMode="manual"), "missing_offset")
        extended = mc(dict(audio, cameras=[cameras[0], camera("long", "long")], maxOffsetMs=700000))
        assert extended["alignments"][1]["offsetMs"] == 650000
        assert extended["alignments"][1]["audioStreamIndex"] == 0
        swapped = mc(dict(audio, cameras=cameras[::-1]))
        assert swapped["alignments"][1]["offsetMs"] == 400
        multi = [cameras[0], dict(cameraId="alt", parts=[dict(assetVersionId="b", offsetMs=-200),
                                                         dict(assetVersionId="late", offsetMs=-500)])]
        failure(dict(base, alignMode="manual", cameras=multi), "media_kind_mismatch")
        multi[1]["parts"][1]["assetVersionId"] = "a"
        failure(dict(base, alignMode="manual", cameras=multi), "duplicate_asset")
        split = [cameras[0], dict(cameraId="mic", parts=[
            dict(assetVersionId="late", offsetMs=11000),
            dict(assetVersionId="field", offsetMs=-1000)])]
        parts = mc(dict(base, action="suggest", alignMode="manual", cameras=split))
        assert parts["gaps"] == [dict(cameraId="mic", frame=0, partial=True)]
        failure(dict(base, action="suggest", alignMode="manual", cameras=split,
                     audioCameraId="mic"), "audio_gap")
        split[1]["parts"][1]["offsetMs"] = 0
        failure(dict(base, alignMode="manual", cameras=split), "camera_overlap")
        gap = [cameras[0], camera("late", "b", offsetMs=30000)]
        failure(dict(base, action="suggest", alignMode="manual", cameras=gap), "no_overlap")
        only = mc(dict(audio, action="suggest", cameras=[camera("rec", "field"), *cameras],
                       cutFrames=[1, 2, 3, 4, 75, 150, 225, 299]))
        assert only["audioCameraId"] == "rec" and only["sttAssetVersionIds"] == ["field"]
        assert [x["begin"] for x in only["segments"]] == [0, 2, 4, 75, 150, 225], only
        assert [x["cameraId"] for x in only["segments"]][-3:] == ["secondary", "primary", "secondary"]
        hint = dict(frame=75, cameraId="primary", reason="speaker")
        guided = mc(dict(audio, action="suggest", cutFrames=[75,150], suggestions=[hint]))
        assert guided["segments"][1]["reason"] == "speaker"
        assert guided["segments"][1]["cameraId"] == "primary"
        short = mc(dict(audio, action="suggest", cutFrames=[75,150,242]))
        assert short["segments"][-1]["cameraId"] == short["segments"][-2]["cameraId"]
        assert mc(dict(audio, action="suggest", ranges=[dict(begin=25, end=100), dict(begin=120,end=201)]))["segments"][1]["source"] == 120
    alignment = mc(audio)
    assert mcp("manduo_multicam", audio) == alignment
    angle = alignment["alignments"][1]
    delta = abs(angle["offsetMs"]-offset)
    assert delta <= (40 if real else 0), angle
    print("offset (ms), error, confidence, drift samples", angle["offsetMs"], delta,
          angle["confidence"], angle["residualsMs"], flush=True)
    opts = dict(audio, action="preview", expectedRevision=0, requestId="multi-create",
                cutFrames=[75, 150, 225] if not real else [60, 120, 180], minConfidence=1)
    before = mc(opts)
    assert before == mcp("manduo_multicam", opts)
    assert before["revision"] == 0 and len(before["segments"]) >= 2
    failure(dict(opts, action="commit", previewRef="bad"), "stale_preview")
    submit = dict(opts, action="commit", previewRef=before["previewRef"])
    if before["reviewRequired"]:
        failure(submit, "review_required")
        submit["confirmReview"] = True
    result = mcp("manduo_multicam", submit)
    assert result["ok"] and result["revision"] == 1, result
    assert mc(submit)["replayed"]
    failure(dict(submit, cutFrames=[10]), "request_payload_conflict")
    failure(dict(opts, requestId="other"), "revision_conflict")
    info = mc(dict(action="inspect"))
    assert len(info["groups"]) == 1 and info["revision"] == 1
    g = info["groups"][0]
    shot = next(s for s in g["segments"] if len(s["available"]) > 1)
    new = next(a for a in shot["available"] if a!=shot["cameraId"])
    update = dict(action="switch", groupId=g["groupId"], frame=shot["begin"], cameraId=new,
                  requestId="multi-switch", expectedRevision=1)
    failure(dict(update, cameraId="absent"), "angle_unavailable")
    updated = mc(update)
    assert updated["revision"] == 2 and mcp("manduo_multicam", update)["replayed"]
    def at():
        group = mc(dict(action="inspect"))["groups"][0]
        return next(s["cameraId"] for s in group["segments"] if s["begin"] == shot["begin"])
    assert at() == new
    undo = run(cli, "undo", project, updated["undoToken"], "undo-switch")
    assert at() == shot["cameraId"]
    exported = mcp("manduo_review_program_range", dict(beginFrame=0,endFrame=180 if real else 300))
    assert exported["ok"], exported
    movie = Path(exported["artifacts"][0]["path"])
    assert movie.is_file()
    if not real:
        # Actual program colour must switch, not just the membership bit.
        pixels = subprocess.check_output(["ffmpeg", "-v", "error", "-i", movie, "-vf", "scale=1:1",
                                          "-pix_fmt", "rgb24", "-f", "rawvideo", "-"])
        assert len(pixels) == 900
        for n in [0,74,75,149,150,224,225,299]:
            red, _, blue = pixels[n*3:n*3+3]
            assert (red > blue) == (n//75%2 == 0), (n, red, blue)
        pcm = subprocess.check_output(["ffmpeg", "-v", "error", "-i", movie, "-ac", "1", "-ar", "16000", "-f", "s16le", "-"])
        white = [n for n in range(300) if min(pixels[n*3:n*3+3]) > 150]
        assert len(white) == 3 and all(abs(n-m) <= 1 for n,m in zip(white, [10, 151, 275])), white
        for n in [40,605,1098]:
            samples = struct.unpack("<3200h",pcm[n*320-3200:n*320+3200])
            onset = next(i for i,x in enumerate(samples) if abs(x)>1200)-1600
            assert abs(onset) <= 640, (n, onset)
        assert max(map(abs, struct.unpack("<1280h", pcm[420*320:428*320]))) < 300
        redo = run(cli, "redo", project, undo["undoToken"], "redo-switch")
        assert at() == new
        final = run(cli, "undo", project, redo["undoToken"], "restore-switch")
        assert at() == shot["cameraId"]
        lock = dict(requestId="lock-angle", projectId="multicam26", sequenceId="seq-1",
                    expectedRevision=final["revision"], operations=[dict(op="setTrackLock", trackId="V2", locked=True)])
        locked = run(cli, "commit", project, "-", data=lock)
        failure(dict(update, requestId="locked", expectedRevision=locked["revision"]), "track_locked")
        assert at() == shot["cameraId"]
        unlatched = run(cli, "undo", project, locked["undoToken"], "restore-lock")
        timings = [0, 75, 150, 225]
        captions = [dict(begin=n, end=n+25, text=str(n)) for n in timings]
        with_captions = dict(lock, requestId="subtitle-cuts", expectedRevision=unlatched["revision"],
                             operations=[dict(op="setCaptions", cues=captions)])
        applied = run(cli, "commit", project, "-", data=with_captions)
        turns = mc(dict(base, action="suggest"))["segments"]
        assert [s["begin"] for s in turns] == timings
        assert [s["cameraId"] for s in turns] == ["primary", "secondary"]*2
        protected = mc(dict(base, action="suggest", ranges=[
            dict(begin=0, end=74), dict(begin=74, end=75, review=True), dict(begin=75, end=300)]))
        assert [s["begin"] for s in protected["segments"]] == [0, 74, 75, 150, 225]
        run(cli, "undo", project, applied["undoToken"], "restore-subtitles")
        side = root / "b.mov"
        # This file is always a private synthetic fixture.
        offline = side.with_suffix(".offline")
        side.rename(offline)
        try:
            failure(base, "media_offline")
        finally:
            offline.rename(side)
    print("PASS alignment, preview, commit, switch, reopen, undo and program render", flush=True)


if __name__ == "__main__":
    cli, server, root = [Path(x).resolve() for x in sys.argv[1:4]]
    real = len(sys.argv) == 7
    offset = float(sys.argv[6]) if real else -400
    root.mkdir(parents=True, exist_ok=False)
    project = root / "project"
    run(cli, "create", project, "multicam26", "Multi", "25", "1", "320", "180")
    if real:
        add("a", Path(sys.argv[4]).resolve(strict=True))
        add("b", Path(sys.argv[5]).resolve(strict=True))
    else:
        make_media()
    check()
