"""No generation. Optionally verify an existing Creator task owned by this host."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(cli):
    with tempfile.TemporaryDirectory(prefix="speech-") as folder:
        path = Path(folder) / "project"
        def run(command, *args, data=None, bound=True, success=True):
            env = dict(os.environ)
            if not bound:
                env.pop("BGXIONG_CREATOR_CLI", None)
                env.pop("BGXIONG_CREATOR_DATA_ROOT", None)
            p = subprocess.run([cli, command, path, *args, *(["-"] if data is not None else [])],
                               text=True, encoding="utf8", input=json.dumps(data), env=env,
                               capture_output=True, timeout=90)
            r = json.loads(p.stdout)
            assert r["ok"] == success and (p.returncode == 0) == success, (r.get("code"), p.returncode)
            return r
        run("create", "speech", "Voice", "25", "1", "640", "360")
        for args, code in [
            (dict(action="models"), "speech_host_unbound"),
            (dict(action="other"), "invalid_speech_action"),
            (dict(action="generate", params=dict(kind="video")), "artifact_only"),
            (dict(action="generate", params=dict(kind="tts", input=dict(target=dict(kind="artifact")))),
             "speech_grant_required"),
        ]:
            assert run("speech", data=args, bound=False, success=False)["code"] == code
        assert run("status")["revision"] == 0
        print("PASS unbound host, denied non-TTS and missing grant; no changes")
        task_id = os.getenv("MANDUO_TEST_TTS_TASK_ID")
        if not task_id:
            return
        task = run("speech", data=dict(action="status", params=dict(taskId=task_id)))["data"]
        source = task["audioResult"]
        assert task["status"] == "succeeded" and source["taskId"] == task_id
        request = dict(taskId=task_id, sha256=source["sha256"], begin=0, trackId="A1",
                       expectedRevision=0, requestId="voice-cut")
        run("speech", data=dict(request, action="audition", sha256="0"*64), success=False)
        heard = run("speech", data=dict(request, action="audition"))
        wav = Path(heard["outputPath"])
        assert wav.stat().st_size == source["bytes"]
        assert hashlib.sha256(wav.read_bytes()).hexdigest() == source["sha256"]
        preview = run("speech", data=dict(request, action="preview"))
        assert preview["end"] > 0 and run("status")["revision"] == 0
        request.update(action="commit", previewRef=preview["previewRef"])
        run("speech", data=dict(request, begin=2), success=False)
        placed = run("speech", data=request)
        assert placed["revision"] == 1 and run("speech", data=request)["receiptId"] == placed["receiptId"]
        undo = run("undo", placed["undoToken"], "voice-undo")
        assert run("redo", undo["undoToken"], "voice-redo")["revision"] == 3
        track = run("dump-sequence")["sequence"]["audioTracks"][0]
        assert len(track["clips"]) == 1 and track["clips"][0]["assetVersionId"] == placed["assetVersionId"]
        print("PASS authorized Creator task, digest, audition, preview, commit, replay, undo and redo",
              source["bytes"], "bytes", preview["end"], "frames")


if __name__ == "__main__":
    main(sys.argv[1])
