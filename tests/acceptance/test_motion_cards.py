"""Real MontaDuo stdio discovery, optional Creator bundle, edit/replace/export/undo."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fixture(root, revision=1, color="red", origin=None, rate=(25, 1)):
    rel = "scenes/card/frames"
    frames = root / rel
    frames.mkdir(parents=True, exist_ok=True)
    entries = []
    for i in range(20):
        path = frames / f"frame_{i:06d}.png"
        frame = Image.new("RGBA", (640, 360))
        if color:
            ImageDraw.Draw(frame).rectangle((200 + i, 100, 400 + i, 220), fill=color)
        frame.save(path)
        data = path.read_bytes()
        entries.append(dict(index=i, size=len(data), sha256=sha(data)))
    fps = dict(num=rate[0], den=rate[1])
    file = dict(relativePath=rel, kind="pngSequence", width=640, height=360, frameCount=20,
                fps=fps, alpha=dict(present=True, verifiedBy="pixelSample"),
                size=sum(e["size"] for e in entries), sequenceFiles=entries,
                sha256=sha("".join(e["sha256"] for e in entries).encode()))
    scene = dict(sceneId="card", sceneRevision=revision,
                 templateRef={"namespace": "test", "templateId": "caption", "version": "1.0.0", "digest": "a"*64},
                 timing=dict(basis="milliseconds", startMs=400, endMs=1200, fps=fps,
                             startFrame=10, endFrame=30, durationFrames=20),
                 outputProfile="transparent-png-sequence", includeTemplateAudio=False,
                 artifactRefs=[rel], placement=dict(layer=0, x=0, y=0, width=640, height=360),
                 safeInsets=dict(top=0, right=0, bottom=0, left=0))
    if origin is not None:
        scene["timing"] = dict(basis="frames", timelineOriginFrame=origin, snapshotRef="test",
                               fps=fps, startFrame=10+origin, endFrame=30+origin, durationFrames=20)
    body = dict(scenes=[scene], files=[file])
    digest = sha(json.dumps(body, sort_keys=origin is None, separators=(",", ":")).encode())
    body.update(schemaVersion=1, version=1, bundleId=f"bundle-{revision}", digest=digest)
    (root / "bundle.json").write_text(json.dumps(body), encoding="utf-8")
    return frames


def exercise(proc, work, real_bundle=None):
    def rpc(method, params):
        req = dict(jsonrpc="2.0", method=method, params=params)
        if not method.startswith("notifications/"):
            req["id"] = 1
        proc.stdin.write(json.dumps(req) + "\n")
        proc.stdin.flush()
        if "id" in req:
            response = json.loads(proc.stdout.readline())
            assert "result" in response, response
            return response["result"]

    def call(name, **args):
        res = rpc("tools/call", dict(name="montaduo_" + name, arguments=args))
        return json.loads(res["content"][0]["text"])

    def success(name, **args):
        res = call(name, **args)
        assert res.get("ok", True), (name, res)
        return res

    init = rpc("initialize", dict(protocolVersion="2025-06-18", capabilities={},
                                  clientInfo=dict(name="edit-agent", version="1")))
    assert "比格熊动态模板库" in init["instructions"] and "也可以不加" in init["instructions"]
    rpc("notifications/initialized", {})
    tools = {t["name"] for t in rpc("tools/list", {})["tools"]}
    for tool in ("connection_status", "capabilities"):
        info = success(tool)["motionTemplates"]
        assert info["optional"] and info["importTool"] in tools and set(info["editTools"]) <= tools
        assert "motion.library.list" in info["instructions"]
    guide = rpc("resources/read", {"uri": "montaduo://docs/connect"})["contents"][0]["text"]
    assert "montaduo_import_motion_card" in guide and "motion.bundle.export" in guide
    print("discovery OK", len(tools), flush=True)

    def dump():
        return json.dumps(success("dump_sequence", sequenceId="seq-1"), sort_keys=True)

    def apply(card):
        before = dump()
        success("preview_edit", batch=card["batch"])
        assert dump() == before and not card["timelineChanged"]
        receipt = success("commit_edit", batch=card["batch"])
        assert card["assetVersionId"] in dump()
        return receipt

    def verify_media(card, bundle_dir):
        detail = success("asset_detail", assetVersionId=card["assetVersionId"])
        assert detail["online"] and json.loads(detail["intent"]) == card["origin"]
        manifest = json.loads((bundle_dir / "bundle.json").read_text(encoding="utf-8"))
        video = manifest["files"][0]
        frames = video["frameCount"]
        assert detail["probe"]["frames"] == frames, detail["probe"]
        n = frames // 2
        image = Image.open(bundle_dir / video["relativePath"] / f"frame_{n:06d}.png").convert("RGBA")
        raw = subprocess.check_output(["ffmpeg", "-loglevel", "error", "-i", detail["resolvedPath"],
                                      "-vf", f"select=eq(n\\,{n})", "-vframes", "1",
                                      "-pix_fmt", "rgba", "-f", "rawvideo", "-"])
        assert raw == image.tobytes(), "RGBA bytes changed"
        print("matching source RGBA", image.size, n, flush=True)

    if real_bundle:
        bundle = json.loads((real_bundle / "bundle.json").read_text(encoding="utf-8"))
        scene = bundle["scenes"][0]
        video = next(f for f in bundle["files"] if f["relativePath"] in scene["artifactRefs"])
        success("create_project", path=str(work / "real"), projectId="p", frameRate=video["fps"],
                width=video["width"], height=video["height"])
        width, height, fps = video["width"], video["height"], video["fps"]
        count = video["frameCount"]
        base = work / "real-base.mp4"
        rate = f'{fps["num"]}/{fps["den"]}'
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i",
                        f"color=blue:s={width}x{height}:r={rate}", "-frames:v", str(count + 20),
                        "-c:v", "libx264", "-preset", "ultrafast", str(base)], check=True)
        success("import_asset", assetVersionId="base", alias="base", mediaPath=str(base))
        tb = dict(num=fps["den"], den=fps["num"])
        op = dict(op="insertClip", trackId="V1", clipId="base", assetVersionId="base",
                  timeline=dict(begin=0, end=count + 20), sourceStart=dict(pts=0, timeBase=tb),
                  sourceEnd=dict(pts=count + 20, timeBase=tb))
        base_edit = success("commit_edit", batch=dict(projectId="p", sequenceId="seq-1",
                            requestId="base", expectedRevision=0, operations=[op]))
        card = success("import_motion_card", projectId="p", sequenceId="seq-1",
                       expectedRevision=base_edit["revision"], bundleDir=str(real_bundle),
                       sceneId=scene["sceneId"], startFrame=10)
        receipt = apply(card)
        verify_media(card, real_bundle)
        dest = work / "program.mp4"
        success("export_job", outputPath=str(dest), captions=False, overwrite=True)
        n = count // 2
        def pixels(index):
            return subprocess.check_output(["ffmpeg", "-loglevel", "error", "-i", str(dest),
                                            "-vf", f"select=eq(n\\,{index})", "-vframes", "1",
                                            "-pix_fmt", "rgb24", "-f", "rawvideo", "-"])
        pre, mid, post = (pixels(i) for i in (9, 10+n, count+10))
        assert len(pre) == len(mid) == len(post) == width*height*3
        source = Image.open(real_bundle / video["relativePath"] / f"frame_{n:06d}.png").convert("RGBA")
        blank = source.getchannel("A").tobytes()
        foreground = background = 0
        for i in range(0, width*height, 17):
            j = i * 3
            if blank[i] > 200 and sum(abs(a-b) for a, b in zip(mid[j:j+3], pre[j:j+3])) > 50:
                foreground += 1
            elif blank[i] == 0 and mid[j+2] > 200:
                background += 1
            assert pre[j+2] > 200 and post[j+2] > 200
        assert foreground and background, (foreground, background)
        print("Creator MP4 overlay", dest.stat().st_size, foreground, background, flush=True)
        success("undo", undoToken=receipt["undoToken"], requestId="undo-real")
        assert card["assetVersionId"] not in dump()
        print("Creator scene OK", scene["sceneId"], video["frameCount"], flush=True)
        return

    base = work / "base.mp4"
    subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "color=blue:s=640x360:r=25:d=2",
                    "-c:v", "libx264", "-preset", "ultrafast", str(base)], check=True)
    proj = work / "project"
    success("create_project", path=str(proj), projectId="p", fps=25, width=640, height=360)
    success("import_asset", assetVersionId="base", alias="base", mediaPath=str(base))
    tb = dict(num=1, den=25)
    op = dict(op="insertClip", trackId="V1", clipId="base", assetVersionId="base",
              timeline=dict(begin=0, end=50), sourceStart=dict(pts=0, timeBase=tb),
              sourceEnd=dict(pts=50, timeBase=tb))
    base_edit = success("commit_edit", batch=dict(projectId="p", sequenceId="seq-1",
                        requestId="base", expectedRevision=0, operations=[op]))
    assert "motion-" not in dump()
    print("plain cut OK", flush=True)
    bundle = work / "图卡"
    args = dict(projectId="p", sequenceId="seq-1", expectedRevision=base_edit["revision"],
                bundleDir=str(bundle), sceneId="card")

    def reject(code, **override):
        before = dump()
        result = call("import_motion_card", **(args | override))
        assert not result["ok"] and result["code"] == code, result
        assert dump() == before

    reject("motion_revision_changed", expectedRevision=0)
    reject("motion_project_changed", projectId="other")
    fixture(bundle, color=None)
    reject("motion_invisible_card")
    frames = fixture(bundle)
    (frames / "frame_000004.png").write_bytes(b"bad")
    reject("motion_frame_digest")
    fixture(bundle)
    reject("motion_scene_id", sceneId="../card")
    reject("motion_replace_missing", replaceClipId="")
    manifest_path = bundle / "bundle.json"
    manifest = json.loads(manifest_path.read_text())
    manifest["digest"] = "0" * 64
    manifest_path.write_text(json.dumps(manifest))
    reject("motion_manifest_digest")
    fixture(bundle, origin=107892)
    assert not list((proj / "motion-cards").glob("*.mov"))
    card = success("import_motion_card", **args)
    assert success("import_motion_card", **args) == card
    assert len(list((proj / "motion-cards").glob("*.mov"))) == 1
    receipt = apply(card)
    success("open_project", path=str(proj))
    verify_media(card, bundle)
    args["expectedRevision"] = receipt["revision"]
    reject("motion_overlapping_clip")
    for locked in [True, False]:
        lock = dict(op="setTrackLock", trackId=card["trackId"], locked=locked)
        args["expectedRevision"] = success("commit_edit", batch=dict(
            projectId="p", sequenceId="seq-1", requestId=f"lock-{locked}",
            expectedRevision=args["expectedRevision"], operations=[lock]))["revision"]
        if locked:
            reject("motion_track_unavailable", replaceClipId=card["clipId"])
    print("validated import, preview, commit OK", flush=True)

    def check_export(name, channel):
        dest = work / (name + ".mp4")
        success("export_job", outputPath=str(dest), captions=False, overwrite=True)
        raw = subprocess.check_output(["ffmpeg", "-loglevel", "error", "-i", str(dest),
                                       "-pix_fmt", "rgb24", "-f", "rawvideo", "-"])
        assert len(raw) == 50 * 640 * 360 * 3, len(raw)
        for n in [0, 9, 10, 20, 29, 30, 49]:
            for x, y in [(20, 20), (320, 180)]:
                offset = ((n*360 + y)*640 + x)*3
                expected = channel if x == 320 and 10 <= n < 30 else 2
                pixel = list(raw[offset:offset + 3])
                assert pixel[expected] > 200 and sum(pixel) - pixel[expected] < 60, (n, x, y, pixel)
        print(name, "composite OK", flush=True)

    check_export("red", 0)
    fixture(bundle, revision=2, color="lime")
    reject("motion_replace_mismatch", replaceClipId=card["clipId"], startFrame=11)
    updated = success("import_motion_card", replaceClipId=card["clipId"], **args)
    assert updated["assetVersionId"] != card["assetVersionId"]
    change = apply(updated)
    assert card["assetVersionId"] not in dump()
    check_export("green", 1)
    success("undo", undoToken=change["undoToken"], requestId="undo-change")
    assert card["assetVersionId"] in dump() and updated["assetVersionId"] not in dump()
    print("replace + undo OK", flush=True)
    fixture(bundle, origin=107892, rate=(30000, 1001))
    args["expectedRevision"] = success("project_status")["revision"]
    reject("motion_fps_mismatch")
    success("create_project", path=str(work / "ntsc"), projectId="q", fpsNum=30000, fpsDen=1001,
            width=640, height=360)
    args.update(projectId="q", expectedRevision=0)
    ntsc = success("import_motion_card", **args)
    assert ntsc["batch"]["operations"][-1]["timeline"] == {"begin": 10, "end": 30}
    token = apply(ntsc)["undoToken"]
    verify_media(ntsc, bundle)
    success("undo", undoToken=token, requestId="undo-ntsc")
    assert ntsc["assetVersionId"] not in dump()
    print("30000/1001 + origin OK", flush=True)


def main():
    exe = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="montaduo-motion-") as temp:
        with subprocess.Popen([str(exe)], cwd=exe.parent, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True, encoding="utf-8") as proc:
            try:
                exercise(proc, Path(temp), Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None)
            finally:
                proc.stdin.close()
                proc.wait(timeout=10)
        assert proc.returncode == 0


if __name__ == "__main__":
    main()
