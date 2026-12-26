"""Native mixed-canvas contract and database regressions, always on temporary projects."""
import argparse, copy, json, sqlite3, subprocess, tempfile, wave
from pathlib import Path
from contextlib import closing
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser()
    for option in ("app", "cli", "mcp", "evidence"):
        parser.add_argument("--" + option, type=Path, required=True)
    args = parser.parse_args()
    args.evidence.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as folder:
        base = Path(folder)
        project = base / "project"
        project.mkdir()
        manifest = base / "snapshot.json"

        def run(command, *params, ok=True):
            result = subprocess.run([args.cli, command, project, *params], capture_output=True,
                                    text=True, encoding="utf8", timeout=45)
            assert (result.returncode == 0) == ok, (command, result.returncode, result.stdout, result.stderr)
            return json.loads(result.stdout) if ok else None

        def load(data, ok=True):
            manifest.write_text(json.dumps(data, ensure_ascii=False), encoding="utf8")
            return run("import-canvas", manifest, ok=ok)

        def query(sql):
            with closing(sqlite3.connect(project / "project.manduo")) as db:
                return db.execute(sql).fetchall()

        sample = json.loads((ROOT / "tests/fixtures/canvas/mixed-canvas-v2.json").read_text(encoding="utf8"))
        audio = base / "独立音频.wav"
        with wave.open(str(audio), "wb") as wav:
            wav.setparams((1, 2, 48000, 0, "NONE", ""))
            import math, struct
            wav.writeframes(b"".join(struct.pack("<h",int(5000*math.sin(i*math.pi/48))) for i in range(120000)))
        image = base / "透明图片.png"
        Image.new("RGBA", (1024, 768), (235, 35, 0, 128)).save(image)
        for row, path in zip(sample["versions"], (ROOT / "prototype/media/lake.mp4", audio, image)):
            row["mediaPath"] = str(path)
        run("create", sample["projectId"], "Mixed", "24", "1")  # source points below use 1/24 s
        before = run("dump-sequence")
        assert load(sample)["imported"] == 3
        load(sample)
        assert query("SELECT kind,has_audio FROM asset_media_info ORDER BY kind") == [
            ("audio", 1), ("image", 0), ("video", 1)]
        assert query("SELECT duration_ticks,time_base_den,width FROM asset_version WHERE source_node_id='node-audio'") == [(120000,48000,None)]
        assert query("SELECT duration_ticks,time_base_den FROM asset_version WHERE source_node_id='node-image'") == [(None,None)]
        renamed = copy.deepcopy(sample)
        for row in renamed["versions"]:
            row["alias"] = "雨夜 · " + row["mediaKind"]
        load(renamed)
        load(renamed)
        assert dict(query("SELECT node_id,title FROM canvas_title")) == {
            v["sourceNodeId"]:v["alias"] for v in renamed["versions"]}
        assert run("dump-sequence")==before
        load(sample)
        saved = query("SELECT * FROM asset_version ORDER BY 1")
        for change in ("duplicate", "missing", "type", "scope", "remote", "unknown", "current"):
            bad = copy.deepcopy(sample)
            v = bad["versions"][0]
            if change == "duplicate": v["assetVersionId"] = bad["unavailable"][0]["assetVersionId"]
            if change == "missing": del bad["schemaVersion"]
            if change == "type": v["mediaKind"] = "audio"
            if change == "scope": v["episodeId"] = "other"
            if change == "remote": v["mediaPath"] = "https://invalid.example/media"
            if change == "unknown": bad["schemaVersion"] = 3
            if change == "current": v["sourceNodeId"] = "node-image"
            load(bad, False)
            assert query("SELECT * FROM asset_version ORDER BY 1") == saved
        old_hash = query("SELECT sha256 FROM media_object ORDER BY 1")
        Image.new("RGB", (1024, 768), "blue").save(image)
        assert load(sample)["imported"] == 2
        assert old_hash == query("SELECT sha256 FROM media_object ORDER BY 1")
        assert before == run("dump-sequence")
        Image.new("RGBA", (1024,768),(235,35,0,128)).save(image)
        def insert(index, track, frames):
            return dict(op="insertClip",trackId=track,clipId="clip-"+track,
                        assetVersionId=sample["versions"][index]["assetVersionId"],
                        timeline=dict(begin=0,end=frames),sourceStart=dict(pts=0,timeBase=dict(num=1,den=24)),
                        sourceEnd=dict(pts=frames,timeBase=dict(num=1,den=24)))
        for index, ops in enumerate([[insert(1,"V1",60)], [insert(2,"A1",72)], [insert(1,"A1",61)],
                                     [insert(2,"V1",72),insert(1,"A1",60)]]):
            batch = dict(projectId=sample["projectId"],sequenceId="seq-1",expectedRevision=0,
                         requestId="batch-"+str(index),operations=ops)
            manifest.write_text(json.dumps(batch),encoding="utf8")
            for action in ["preview","commit"]:
                proc=subprocess.run([args.cli,action,project,manifest],capture_output=True,text=True,timeout=20,encoding="utf8")
                assert json.loads(proc.stdout)["ok"]==(index==3),proc.stdout
            if index<3: assert run("dump-sequence")==before
        seq=run("dump-sequence")["sequence"]
        snapshot=dict(sequence=seq,media={v["assetVersionId"]:dict(path=v["mediaPath"],kind=v["mediaKind"],hasAudio=v["hasAudio"]) for v in sample["versions"]})
        manifest.write_text(json.dumps(snapshot),encoding="utf8")
        import shutil; shutil.copytree(base,args.evidence/"exportcase",dirs_exist_ok=True); out=args.evidence.resolve()/"mixed.mp4"
        result=subprocess.run([args.cli,"export-snapshot",manifest,out],capture_output=True,timeout=90)
        assert result.returncode==0,(result.stdout,result.stderr[-700:])
        print(result.stdout,result.stderr[-1400:])
        print("mixed canvas: typed import, replay, invalid packets, immutable IDs and unchanged sequence passed")

        # Simulate a v4 project created before the two supplemental name tables.
        # Its ambiguous alias must survive the first sync and all later replays.
        with closing(sqlite3.connect(project / "project.manduo")) as db:
            db.executescript("""
                DROP TABLE canvas_title;
                DROP TABLE canvas_import_alias;
                UPDATE source_node SET host_project_id=NULL;
                UPDATE asset_version SET alias='本地配音' WHERE source_node_id='node-audio';
            """)
        before_names = run("dump-sequence")
        assert query("SELECT count(*) FROM canvas_title") == [(0,)]
        assert query("SELECT count(*) FROM canvas_import_alias") == [(0,)]

        def titles():
            return dict(query("SELECT node_id,title FROM canvas_title"))

        for _ in range(2):
            replay = load(renamed)
            assert replay["added"] == 0 and replay["unchanged"] == 3, replay
            assert titles() == {v["sourceNodeId"]: v["alias"] for v in renamed["versions"]}
            assert query("SELECT alias FROM asset_version WHERE source_node_id='node-audio'") == [("本地配音",)]
        assert query("SELECT DISTINCT host_project_id FROM source_node") == [(sample["projectId"],)]
        assert old_hash == query("SELECT sha256 FROM media_object ORDER BY 1")

        # Two visually identical labels still belong to distinct nodes. A stale
        # historical label must not win regardless of row order or a version switch.
        history = copy.deepcopy(renamed)
        video, sound, still = history["versions"]
        video["alias"] = still["alias"] = "同名节点"
        archived = dict(sound, assetVersionId="audio-archive", isCurrent=False, alias="历史旧名")
        history["versions"].append(archived)
        assert load(history)["added"] == 1
        history["versions"].reverse()
        assert load(history)["added"] == 0
        assert titles() == {"node-video": "同名节点", "node-image": "同名节点", "node-audio": sound["alias"]}
        archived.update(isCurrent=True, alias="新主版本")
        sound["isCurrent"] = False
        load(history)
        assert query("""SELECT a.is_current, n.title, a.alias FROM asset_version a
                        JOIN canvas_title n ON n.node_id=a.source_node_id
                        WHERE n.node_id='node-audio' ORDER BY a.is_current""") == [
            (0, "新主版本", "本地配音"), (1, "新主版本", "历史旧名")]
        current = query("SELECT asset_version_id,is_current FROM asset_version ORDER BY 1")
        prior = titles()
        for bad_scope in (dict(projectId="0"*64), dict(canvasId="another"), dict(episodeId="another"),
                          dict(canvasKind="free", episodeId=None)):
            load(dict(sample, **bad_scope), False)
            assert titles() == prior
            assert query("SELECT asset_version_id,is_current FROM asset_version ORDER BY 1") == current
        for page in (dict(partial=True), dict(nextPageToken="next"), dict(page=1)):
            load(dict(sample, **page))
            assert titles() == prior
            assert query("SELECT asset_version_id,is_current FROM asset_version ORDER BY 1") == current
        blocked = copy.deepcopy(history)
        missing = blocked["versions"].pop(0)
        assert missing["assetVersionId"] == "audio-archive"
        blocked["unavailable"].append(dict(missing, reason="media_file_missing"))
        load(blocked)
        assert titles() == prior
        assert query("SELECT asset_version_id,is_current FROM asset_version ORDER BY 1") == current
        blanks = copy.deepcopy(history)
        for row in blanks["versions"]:
            row["alias"] = "  \t "
        load(blanks)
        assert titles() == {"node-video": "视频", "node-image": "图片", "node-audio": "音频"}
        assert query("SELECT alias FROM asset_version WHERE source_node_id='node-audio' AND is_current=0") == [("本地配音",)]

        free = dict(copy.deepcopy(renamed), canvasKind="free", canvasId="canvas-free", episodeId=None)
        for row in free["versions"]:
            row.update(sourceNodeId="free-"+row["sourceNodeId"], assetVersionId="free-"+row["assetVersionId"])
        assert load(free)["added"] == 3
        for row in free["versions"]:
            row["alias"] = "自由画布同名"
        assert load(free)["added"] == 0
        assert len(titles()) == 6
        assert all(titles()[row["sourceNodeId"]] == row["alias"] for row in free["versions"])
        assert titles()["node-audio"] == "音频"
        assert run("dump-sequence") == before_names
        print("canvas titles: legacy v4, both scopes, local alias, history, blanks, partial and unavailable passed")


if __name__ == "__main__":
    main()
