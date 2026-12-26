"""Compensating edits must preserve unrelated human edits and ordinary undo."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main(cli):
    with tempfile.TemporaryDirectory(prefix="review-") as temp:
        root = Path(temp) / "project"
        def call(name, *args, data=None, ok=True):
            p = subprocess.run([cli, name, root, *args, *([] if data is None else ["-"])],
                               text=True, encoding="utf-8", capture_output=True,
                               input=json.dumps(data) if data is not None else None, timeout=90)
            out = json.loads(p.stdout)
            assert out["ok"] == ok, (name, out, p.stderr)
            return out

        def commit(rev, rid, *ops, **extra):
            return call("commit", data=dict(projectId="review", sequenceId="seq-1", requestId=rid,
                                             expectedRevision=rev, operations=ops, **extra))
        def insert(cid, pos):
            def src(n):
                return dict(pts=n, timeBase=dict(num=1, den=25))
            return dict(op="insertClip", clipId=cid, trackId="V1", assetVersionId="av",
                        timeline=dict(begin=pos, end=pos+25), sourceStart=src(0), sourceEnd=src(25))
        def clips():
            return [c["clipId"] for c in call("dump-sequence")["sequence"]["videoTracks"][0]["clips"]]

        call("create", "review", "Review", "25", "1")
        media = Path(temp) / "local.bin"
        media.write_bytes(b"test-media")
        call("import-asset", "av", "sample", media)
        commit(0, "auto", insert("first", 0), insert("second", 25), reason="cut by sentence")
        commit(1, "human", insert("manual", 50))
        history = call("edit-history", data={"limit": 2, "offset": 1})
        assert [r["step"] for r in history["items"]] == [1, 0], history
        assert history["items"][1]["reason"] == "cut by sentence"
        r = dict(mode="preview", targetRequestId="auto", step=0, requestId="restore", expectedRevision=2)
        proof = call("revert-edit", data=r)["previewRef"]
        assert clips() == ["first", "second", "manual"]
        r.update(mode="commit", previewRef=proof)
        call("revert-edit", data=dict(r, step=1), ok=False)
        done = call("revert-edit", data=r)
        assert call("revert-edit", data=r)["receiptId"] == done["receiptId"]
        assert clips() == ["second", "manual"]
        undo = call("undo", done["undoToken"], "undo")
        assert clips() == ["first", "second", "manual"]
        call("redo", undo["undoToken"], "redo")
        assert clips() == ["second", "manual"]
        commit(5, "delete", dict(op="deleteClip", clipId="second"))
        row = call("edit-history", data={})["items"][0]
        assert row["changes"][0]["before"]["begin"] == 25
        restore = dict(mode="preview", targetRequestId="delete", requestId="restore2", expectedRevision=6)
        media.write_bytes(b"bad!-media")
        assert "source_changed" in call("revert-edit", data=restore, ok=False)["message"]
        media.write_bytes(b"test-media")
        preview = call("revert-edit", data=restore)
        commit(6, "fill", insert("occupied", 25))
        call("revert-edit", data=dict(restore, mode="commit", previewRef=preview["previewRef"]), ok=False)
        conflict = call("revert-edit", data=dict(restore, expectedRevision=7), ok=False)
        assert conflict["code"] == "revert_conflict", conflict
        assert call("status")["revision"] == 7 and clips() == ["occupied", "manual"]
        call("revert-edit", data=dict(restore, expectedRevision=7, targetRequestId="legacy"), ok=False)
        def tool(name, **args):
            proc = subprocess.run([cli, "call", "manduo_"+name, root, "-"], text=True, encoding="utf8",
                                  input=json.dumps(args), capture_output=True, timeout=90)
            body = json.loads(proc.stdout)
            assert body["ok"], body
            return body

        run_id = tool("run_start", sequenceId="seq-1", skillId="demo", skillVersion="1.0",
                      skillDigest="sha256:local")["run"]["runId"]
        commit(7, "agent-start", insert("new", 75), runId=run_id)
        commit(8, "agent-next", dict(op="moveClip", clipId="new", toTrackId="V1", toBegin=100), runId=run_id)
        tool("run_finish", runId=run_id)
        commit(9, "manual-later", insert("kept", 150))
        entire = dict(mode="preview", targetRunId=run_id, requestId="complete", expectedRevision=10)
        planned = call("revert-edit", data=entire)
        assert len(planned["changes"]) == 1, planned
        copy = Path(temp)/"副本"
        call("save-as", copy)
        entire.update(mode="commit", previewRef=planned["previewRef"])
        proc = subprocess.run([cli, "revert-edit", copy, "-"], input=json.dumps(entire),
                              text=True, encoding="utf8", capture_output=True, timeout=90)
        assert json.loads(proc.stdout)["code"] == "preview_mismatch"
        assert call("revert-edit", data=entire)["revision"] == 11
        assert clips() == ["occupied", "manual", "kept"]
        print("PASS run compensation, copy binding, edit detail, pagination, exact step, preview binding, replay, undo/redo, stale and occupied")


if __name__ == "__main__":
    main(sys.argv[1])
