"""Validate a host snapshot against a packaged native workbench and its real project."""
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import uuid
from contextlib import closing
from pathlib import Path


def main():
    app = Path(sys.argv[1]).resolve(strict=True)
    repo = Path(__file__).resolve().parents[2]
    source = repo / "prototype/media/lake.mp4"
    with tempfile.TemporaryDirectory(prefix="montaduo-host-") as tmp:
        scratch = Path(tmp)
        # QStandardPaths may use the Windows profile's known folder instead of the child environment.
        appdata = Path(os.environ["LOCALAPPDATA"])
        for key in ("segment", "free"):
            project_id = uuid.uuid4().hex + uuid.uuid4().hex
            path = scratch / f"{key}.json"
            current_id, history_id = hashlib.sha256(b"current").hexdigest(), hashlib.sha256(b"history").hexdigest()
            snapshot = dict(schemaVersion=1, projectId=project_id, canvasKind=key, canvasId="qa-canvas",
                            episodeId="qa-episode" if key == "segment" else None,
                            versions=[
                                dict(assetVersionId=current_id, sourceNodeId="qa-node", alias="当前镜头",
                                     shotIndex=1, isCurrent=True, mediaPath=str(source), prompt="current video"),
                                dict(assetVersionId=history_id, sourceNodeId="qa-node", alias="镜头历史",
                                     shotIndex=1, isCurrent=False, mediaPath=str(source), prompt="history video"),
                            ])
            path.write_text(json.dumps(snapshot, ensure_ascii=False), encoding="utf-8")
            process = subprocess.Popen([str(app), "--canvas-snapshot", str(path)], cwd=app.parent,
                                       env=dict(os.environ, MONTADUO_SKIN_CACHE=str(scratch / "skin.json")),
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            project = appdata / "BGXiong/MontaDuo/projects" / project_id
            try:
                db_path = project / "project.montaduo"
                for _ in range(120):
                    if db_path.exists():
                        with closing(sqlite3.connect(db_path.as_uri() + "?mode=ro", uri=True)) as db:
                            try:
                                rows = db.execute(
                                    "SELECT a.asset_version_id, a.is_current, m.original_path "
                                    "FROM asset_version a JOIN media_object m USING (media_object_id) "
                                    "ORDER BY a.is_current DESC"
                                ).fetchall()
                            except sqlite3.OperationalError:
                                rows = []
                        if len(rows) == 2:
                            break
                    assert process.poll() is None, f"MontaDuo exited early: {process.returncode}"
                    time.sleep(0.25)
                else:
                    raise AssertionError("MontaDuo did not import both versions into an independent project")
                assert [(row[0], row[1]) for row in rows] == [(current_id, 1), (history_id, 0)]
                for _, _, media in rows:
                    file = Path(media)
                    assert file.parent == project / "host-originals"
                    assert hashlib.sha256(file.read_bytes()).digest() == hashlib.sha256(source.read_bytes()).digest()
                print(f"{key}: current and history versions retained in independent project")
            finally:
                process.terminate()
                process.wait(timeout=15)
                if project.exists() and project.resolve().is_relative_to((appdata / "BGXiong/MontaDuo/projects").resolve()):
                    shutil.rmtree(project)


if __name__ == "__main__":
    main()
