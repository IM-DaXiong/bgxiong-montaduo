"""Exercise the actual native editor and its local stdio MCP, with isolated test settings."""
import hashlib
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_reference_breakdown import McpClient, make_color_concat_mp4


def wait_for(task, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = task()
        if result:
            return result
        time.sleep(.08)
    raise AssertionError("Timed out waiting for the editor. Check editor.log.")


def main(app, mcp, out):
    out.mkdir(exist_ok=True, parents=True)
    root = Path(tempfile.mkdtemp(prefix="manduo-agent-", dir=out))
    os.environ.update(MANDUO_TEST_ROOT=str(root), QT_LOGGING_TO_CONSOLE="1")
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ.setdefault("QT_QUICK_BACKEND", "software")
    source = root / "海岸素材"
    source.mkdir()
    nested = source / "子目录"
    nested.mkdir()
    for i, color in enumerate(["red", "yellow", "purple", "blue", "green", "cyan"]):
        make_color_concat_mp4((source if i % 2 else nested) / f"镜头{i}.mp4",
                               [(color, 1.2), ("white", .8)], fps=25)
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
                    "anoisesrc=duration=2:amplitude=0.03:sample_rate=48000", str(source / "wave.wav")], check=True)
    (source / "说明.txt").write_text("skip me", encoding="utf-8")
    originals = {f: hashlib.sha256(f.read_bytes()).digest() for f in source.rglob("*") if f.is_file()}
    print("evidence", root, flush=True)
    with (root / "editor.log").open("wb") as log:
        editor = subprocess.Popen([str(app)], cwd=app.parent, stdout=log, stderr=subprocess.STDOUT)
        client = None
        try:
            client = McpClient(str(mcp))
            names = {e["name"] for e in client._rpc("tools/list", {})["tools"]}
            assert {"manduo_list_workspaces", "manduo_import_directory"} <= names
            call = client.call

            def current():
                assert editor.poll() is None, editor.returncode
                return next((w for w in call("manduo_list_workspaces", {})["workspaces"]
                             if w["pid"] == editor.pid), None)

            def flow_ended(phase, total, offset=0):
                assert editor.poll() is None, editor.returncode
                lines = (root / "editor.log").read_bytes()[offset:].decode("utf-8", errors="replace").splitlines()
                target = f"{total} / {total}"
                for index, line in enumerate(lines):
                    if line.startswith(f"[flow] {phase} ") and target in line:
                        return any(rest.strip() == "[flow]" for rest in lines[index + 1:])
                return False

            window = wait_for(current)
            args = {"workspaceId": window["workspaceId"], "directory": str(source)}
            for wrong in [{"workspaceId": "../wrong"}, {"directory": "relative"},
                          {"directory": str(source / "missing")}]:
                response = call("manduo_import_directory", {**args, **wrong})
                assert response["ok"] is False, response
            assert current()["projectId"] == window["projectId"]
            imported = call("manduo_import_directory", args)
            assert imported["ok"] and imported["projectId"] and imported["pid"] == editor.pid, imported
            assert imported["projectId"] == call("manduo_project_status", {})["projectId"]
            hits = call("manduo_search", {"text": "", "scope": "all"})["hits"]
            assert len(hits) == 7, hits
            audio = next(hit for hit in hits if hit["alias"] == "wave")
            hits.remove(audio)
            print("PASS directory, nested clips, wrong target and automatic session binding", flush=True)
            wait_for(lambda: flow_ended("pool", 7))
            assert (root / "pool.png").stat().st_size > 1000
            items = [{"assetVersionId": hit["assetVersionId"], "includeAudio": False} for hit in hits]
            report = call("manduo_shot_analysis_start", {"requestId": "workspace-shot", "items": items})
            assert report["ok"] and report["shotCount"] >= 6 and not report["missingCount"], report
            assert call("manduo_shot_analysis_read", {"analysisRef": report["analysisRef"]})["ok"]
            wait_for(lambda: not current()["analyzing"])
            wait_for(lambda: (root / "analysis.png").is_file())
            print("PASS analysis", report["shotCount"], flush=True)
            sid = imported["sequences"][0]
            batch = {"projectId": imported["projectId"], "requestId": "workspace-cuts", "sequenceId": sid,
                     "expectedRevision": imported["revision"], "operations": []}
            for i, hit in enumerate(hits):
                batch["operations"].append({
                    "op": "insertClip", "trackId": "V1", "clipId": f"clip-{i}",
                    "assetVersionId": hit["assetVersionId"], "timeline": {"begin": 20*i, "end": 20*(i+1)},
                    "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                    "sourceEnd": {"pts": 20, "timeBase": {"num": 1, "den": 25}},
                })
            batch["operations"].append({
                "op": "insertClip", "trackId": "A1", "clipId": "wave",
                "assetVersionId": audio["assetVersionId"], "timeline": {"begin": 0, "end": 30},
                "sourceStart": {"pts": 0, "timeBase": {"num": 1, "den": 25}},
                "sourceEnd": {"pts": 30, "timeBase": {"num": 1, "den": 25}},
            })
            batch["operations"].append({"op": "setCaptions", "cues": [
                {"begin": 0, "end": 40, "text": "海岸"}, {"begin": 40, "end": 120, "text": "晚霞"}]})
            preview = call("manduo_preview_edit", {"batch": batch})
            assert preview["ok"] and current()["revision"] == imported["revision"], preview
            committed = call("manduo_commit_edit", {"previewRef": preview["previewRef"]})
            assert committed["ok"] and committed["revision"] > imported["revision"], committed
            wait_for(lambda: current()["displayedRevision"] == committed["revision"])
            sequence = call("manduo_dump_sequence", {"sequenceId": sid, "summaryOnly": True})["sequence"]
            assert sum(t["clipCount"] for t in sequence["videoTracks"]) == 6, sequence
            assert sum(t["clipCount"] for t in sequence["audioTracks"]) == 1, sequence
            assert sequence["captionCount"] == 2 and sequence["endFrame"] == 120, sequence
            wait_for(lambda: flow_ended("cut", 9))
            assert (root / "cut.png").stat().st_size > 1000
            print("PASS preview, commit, editor revision, 6 clips, 1 sound and 2 captions", flush=True)
            offset = (root / "editor.log").stat().st_size
            extras = [{"assetVersionId": f"mcp-{n}", "mediaPath": str(source / "镜头1.mp4"), "alias": f"mcp-{n}"}
                      for n in range(3)]
            assert call("manduo_import_asset", extras[0])["ok"]
            wait_for(lambda: flow_ended("pool", 1, offset))
            offset = (root / "editor.log").stat().st_size
            assert call("manduo_import_assets", {"items": extras[1:]})["ok"]
            wait_for(lambda: flow_ended("pool", 2, offset))
            assert len(call("manduo_search", {"text": "", "scope": "current"})["hits"]) == 10
            print("PASS standalone MCP single and batch import animations", flush=True)
            offset = (root / "editor.log").stat().st_size
            second = call("manduo_import_directory", args)
            assert second["ok"] and second["path"] != imported["path"], second
            wait_for(lambda: flow_ended("pool", 7, offset))
            assert Path(imported["path"], "project.manduo").is_file()
            assert all(hashlib.sha256(f.read_bytes()).digest() == h for f, h in originals.items())
            assert not current()["analyzing"]
            print("PASS new version and original media hashes", flush=True)
        finally:
            if client:
                client.close()
            if editor.poll() is None:
                editor.terminate()
            editor.wait(timeout=10)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
