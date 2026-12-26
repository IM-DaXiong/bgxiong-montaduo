"""Acceptance tests for P2 episode context, layered asset metadata, editor notes, pagination, digest, v5->v6 migration, and CLI/MCP parity."""
import argparse
import hashlib
import json
import os
import pathlib
import sqlite3
import subprocess
import sys
import tempfile
from contextlib import closing


def canonical_json(obj) -> str:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"), sort_keys=True)


def compute_metadata_digest(snapshot: dict) -> str:
    versions = []
    for v in snapshot.get("versions", []):
        vid = v.get("assetVersionId") or v.get("id") or ""
        entry = {
            "assetVersionId": vid,
            "draft": v.get("draft", None),
            "generationRecord": v.get("generationRecord", None),
            "intentContext": v.get("intentContext", None),
            "playOrder": v.get("playOrder", None),
            "stage": v.get("stage", None),
        }
        versions.append(entry)
    versions.sort(key=lambda x: x["assetVersionId"].encode("utf-8"))
    payload = {
        "contextSchemaVersion": snapshot.get("contextSchemaVersion", 1),
        "episodeContext": snapshot.get("episodeContext", None),
        "versions": versions,
    }
    return hashlib.sha256(canonical_json(payload).encode("utf-8")).hexdigest()


def make_env(exe: pathlib.Path) -> dict:
    env = dict(os.environ)
    env["PATH"] = str(exe.parent) + os.pathsep + env.get("PATH", "")
    env["MLT_REPOSITORY"] = str(exe.parent / "lib" / "mlt")
    env["QT_PLUGIN_PATH"] = str(exe.parent)
    return env


def run_cli(cli: pathlib.Path, *args, expect_ok=True):
    res = subprocess.run(
        [str(cli), *map(str, args)],
        env=make_env(cli),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
    )
    if expect_ok:
        assert res.returncode == 0, f"CLI failed ({res.returncode}): {args}\nSTDOUT: {res.stdout}\nSTDERR: {res.stderr}"
    else:
        assert res.returncode != 0, f"CLI unexpectedly succeeded: {args}\nSTDOUT: {res.stdout}"
    line = res.stdout.strip().splitlines()[-1] if res.stdout.strip() else "{}"
    return json.loads(line)


class McpClient:
    def __init__(self, mcp: pathlib.Path):
        self.proc = subprocess.Popen(
            [str(mcp)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=make_env(mcp),
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        self._id = 0
        self.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test-ep-meta", "version": "1.0"}})

    def request(self, method: str, params=None):
        self._id += 1
        req = {"jsonrpc": "2.0", "id": self._id, "method": method}
        if params is not None:
            req["params"] = params
        assert self.proc.stdin and self.proc.stdout
        self.proc.stdin.write(json.dumps(req, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                stderr = self.proc.stderr.read() if self.proc.stderr else ""
                raise RuntimeError(f"MCP EOF waiting for {method}. stderr={stderr}")
            line = line.strip()
            if not line:
                continue
            msg = json.loads(line)
            if msg.get("id") == self._id:
                return msg

    def call(self, name: str, arguments: dict):
        resp = self.request("tools/call", {"name": name, "arguments": arguments})
        assert "result" in resp, f"MCP error for {name}: {resp}"
        content = resp["result"]["content"][0]["text"]
        return json.loads(content)

    def close(self):
        try:
            if self.proc.stdin:
                self.proc.stdin.close()
            self.proc.wait(timeout=10)
        except Exception:
            self.proc.kill()


def verify_digest_vectors(repo_root: pathlib.Path):
    vec_path = repo_root / "tests" / "fixtures" / "canvas" / "metadata-digest-vectors.json"
    data = json.loads(vec_path.read_text(encoding="utf-8"))
    for v in data["vectors"]:
        got_canon = canonical_json(v["payload"])
        assert got_canon == v["canonicalJson"], f"Vector {v['name']} canonical mismatch"
        got_sha = hashlib.sha256(got_canon.encode("utf-8")).hexdigest()
        assert got_sha == v["sha256"], f"Vector {v['name']} sha mismatch: {got_sha} != {v['sha256']}"
    print(f"PASS digest vectors ({len(data['vectors'])} vectors)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", type=pathlib.Path, required=False)
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--mcp", type=pathlib.Path, required=True)
    parser.add_argument("--v5-cli", type=pathlib.Path, required=False)
    parser.add_argument("--out", type=pathlib.Path, required=False)
    args = parser.parse_args()

    cli = args.cli.resolve(strict=True)
    mcp_exe = args.mcp.resolve(strict=True)
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    verify_digest_vectors(repo_root)

    with tempfile.TemporaryDirectory(prefix="manduo-ep-meta-") as tmp:
        base = pathlib.Path(tmp)
        proj = base / "proj-ep1"
        media_dir = base / "src-media"
        media_dir.mkdir()
        clip1 = media_dir / "shot1_v1.mp4"
        clip2 = media_dir / "shot1_v2.mp4"
        ffmpeg = "ffmpeg"
        for candidate in [
            pathlib.Path(r"D:\00Dev\bgxiong-manduo\build\windows-msvc-x64-release\ffmpeg.exe"),
            pathlib.Path(r"E:\manduo-third-party\vcpkg-ffmpeg-9.0.2-install\x64-windows\tools\ffmpeg\ffmpeg.exe"),
        ]:
            if candidate.exists():
                ffmpeg = str(candidate)
                break
        for out_mp4, color in ((clip1, "blue"), (clip2, "red")):
            subprocess.run(
                [ffmpeg, "-y", "-f", "lavfi", "-i", f"color=c={color}:s=320x240:r=24:d=1",
                 "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=1",
                 "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", "-ar", "48000",
                 "-shortest", str(out_mp4)],
                check=True, capture_output=True, timeout=30
            )

        # 1. MCP tools/list & default 25 fps check (V7a, V9)
        mcp = McpClient(mcp_exe)
        try:
            tools_resp = mcp.request("tools/list")
            tools = {t["name"]: t for t in tools_resp["result"]["tools"]}
            for required in (
                "manduo_get_episode_context",
                "manduo_set_asset_intent",
                "manduo_asset_detail",
                "manduo_import_canvas",
                "manduo_list_assets",
                "manduo_search",
            ):
                assert required in tools, f"Missing tool {required} in tools/list"
            assert tools["manduo_get_episode_context"]["annotations"]["readOnlyHint"] is True
            assert tools["manduo_asset_detail"]["annotations"]["readOnlyHint"] is True
            assert tools["manduo_set_asset_intent"]["annotations"]["readOnlyHint"] is False
            assert "contextSchemaVersion" in tools["manduo_import_canvas"]["inputSchema"]["properties"]
            assert "includeAnalysis" in tools["manduo_asset_detail"]["inputSchema"]["properties"]
            print(f"PASS tools/list ({len(tools)} tools verified)")

            created = mcp.call("manduo_create_project", {"path": str(proj), "projectId": "p-ep1", "name": "寻迹渔阳第一集"})
            assert created["ok"] is True
            seq = mcp.call("manduo_dump_sequence", {"sequenceId": "seq-1", "summaryOnly": True})
            assert seq["sequence"]["frameRate"] == {"num": 25, "den": 1}, f"Expected 25/1 default fps, got {seq['sequence']['frameRate']}"
            print("PASS default 25/1 fps on MCP create")

            # 2. Build >256 KiB Chinese script with quotes, newlines, 4-byte emoji/CJK
            paragraph = "【场次一·渔阳渡口】晨雾未散，渡船靠岸。\"那是父亲的笔迹。\" 🚣‍♂️ 𠀀\n旁白：风声掠过芦苇荡，旧信纸微微发黄。\n"
            long_script = "".join(f"第{i:04d}段：{paragraph}" for i in range(1, 2200))
            assert len(long_script.encode("utf-8")) > 262144, f"Script too short: {len(long_script.encode('utf-8'))}"
            script_sha = hashlib.sha256(long_script.encode("utf-8")).hexdigest()

            snapshot = {
                "schemaVersion": 2,
                "contextSchemaVersion": 1,
                "projectId": "a" * 64,
                "canvasKind": "segment",
                "canvasId": "canvas-ep-1",
                "episodeId": "ep-1",
                "name": "寻迹渔阳·第一集",
                "partial": True, "unavailable": [],
                "episodeContext": {
                    "storyId": "story-yuyang",
                    "storyName": "寻迹渔阳",
                    "storyDescription": "历史悬疑短剧",
                    "episodeId": "ep-1",
                    "episodeTitle": "第一集：渡口旧信",
                    "episodeOrder": 1,
                    "episodeSummary": None,
                    "episodeScript": long_script,
                    "scriptSourceDigest": script_sha,
                    "scenes": [
                        {"sceneId": "sc-1", "order": 1, "title": "渔阳渡口", "location": "码头", "summary": "渡船靠岸"},
                        {"sceneId": "sc-2", "order": 2, "title": "岸边老屋", "location": "老屋", "summary": "拆读旧信"},
                    ],
                    "characters": [
                        {"id": "ch-1", "name": "沈青", "notes": "主角"},
                        {"id": "ch-2", "name": "船夫", "notes": "配角"},
                    ],
                    "dialogue": [
                        {"trackId": "dlg-1", "sceneId": "sc-1", "speaker": "沈青", "text": "那是父亲的笔迹。", "order": 1, "isNarration": False},
                    ],
                    "episodeSlots": [
                        {"playOrder": 1, "sourceNodeId": "node-1", "title": "渡船靠岸", "stage": "completed", "assetVersionId": "av-s1-v2", "sourceVersionId": "sv-2", "mediaStatus": "available", "missingReason": None, "sceneId": "sc-1", "dialogueText": "那是父亲的笔迹。"},
                        {"playOrder": 2, "sourceNodeId": "node-2", "title": "岸上的信（缺片）", "stage": "idle", "assetVersionId": None, "sourceVersionId": None, "mediaStatus": "missing", "missingReason": "missing_media", "sceneId": "sc-2", "dialogueText": "信封上沾着雨渍。"},
                    ],
                },
                "versions": [
                    {
                        "assetVersionId": "av-s1-v1",
                        "sourceNodeId": "node-1",
                        "alias": "渡船靠岸-旧版v1",
                        "isCurrent": False,
                        "mediaPath": str(clip1),
                        "mediaKind": "video",
                        "durationPts": 24,
                        "timeBase": {"num": 1, "den": 24},
                        "width": 320,
                        "height": 240,
                        "hasAudio": True,
                        "audioSampleRate": 48000,
                        "audioChannels": 2,
                        "playOrder": 1,
                        "stage": "completed",
                        "intentContext": {
                            "scene": "场1-渡口",
                            "shot": "镜1",
                            "synopsis": "旧版远景渡船靠岸",
                            "role": "沈青",
                            "mood": "冷峻",
                            "dialogueNotes": "那是父亲的笔迹。",
                        },
                        "generationRecord": {
                            "taskId": "task-v1",
                            "provider": "kling",
                            "model": "kling-v2",
                            "prompt": "历史版本V1提示词：冷色调晨雾渡口远景，慢推镜头" + "A" * 120,
                            "negativePrompt": "现代建筑，模糊",
                            "promptChannels": [{"channel": "motion", "positive": "慢推", "negative": "抖动"}],
                            "evidenceSource": "verified_task",
                            "createdAt": "2026-12-25T01:00:00Z",
                        },
                        "draft": None,
                    },
                    {
                        "assetVersionId": "av-s1-v2",
                        "sourceNodeId": "node-1",
                        "alias": "渡船靠岸-新版v2",
                        "isCurrent": True,
                        "mediaPath": str(clip2),
                        "mediaKind": "video",
                        "durationPts": 24,
                        "timeBase": {"num": 1, "den": 24},
                        "width": 320,
                        "height": 240,
                        "hasAudio": True,
                        "audioSampleRate": 48000,
                        "audioChannels": 2,
                        "playOrder": 1,
                        "stage": "completed",
                        "intentContext": {
                            "scene": "场1-渡口",
                            "shot": "镜1",
                            "synopsis": "新版特写渡船靠岸",
                            "role": "沈青",
                            "mood": "悬疑",
                        },
                        "generationRecord": {
                            "taskId": "task-v2",
                            "provider": "kling",
                            "model": "kling-v2",
                            "prompt": "当前版本V2提示词：中近景渡船靠岸，人物神色凝重",
                            "evidenceSource": "verified_task",
                            "createdAt": "2026-12-25T02:00:00Z",
                        },
                        "draft": {"prompt": "未提交的草稿新词：增加雨滴特写", "source": "current_node"},
                    },
                ],
            }
            snapshot["metadataDigest"] = compute_metadata_digest(snapshot)

            # Frozen project media is a partial, non-refreshing import. It
            # must never read a stale external hint or enable live refresh.
            bound = json.loads(json.dumps(snapshot))
            isolated = base / "bound"
            agent = McpClient(mcp_exe)
            try:
                assert agent.call("manduo_create_project", {"path": str(isolated), "projectId": bound["projectId"], "name": "整集"})["ok"]
                (isolated / "media").mkdir(exist_ok=True)
                for i, row in enumerate(bound["versions"]):
                    rel = f"media/{i}.mp4"
                    (isolated / rel).write_bytes(pathlib.Path(row["mediaPath"]).read_bytes())
                    row.update(relativeMediaPath=rel, mediaPath=str(base / "offline.mp4"))
                upload = dict(snapshot=bound, bindProjectMedia=True, contextSchemaVersion=1)
                assert not agent.call("manduo_import_canvas", dict(upload, refreshCurrent=True))["ok"]
                version = bound.pop("schemaVersion")
                assert not agent.call("manduo_import_canvas", upload)["ok"]
                bound["schemaVersion"] = version
                first = bound["versions"][0]
                for bad in ("../outside.mp4", str(isolated / "media/0.mp4"), "media/missing.mp4"):
                    first["relativeMediaPath"] = bad
                    assert not agent.call("manduo_import_canvas", upload)["ok"]
                first["relativeMediaPath"] = "media/0.mp4"
                ok = agent.call("manduo_import_canvas", upload)
                assert ok["ok"] and ok["boundProjectMedia"] and ok["imported"] == len(bound["versions"]), ok
                print("PASS partial project binding and scoped media")
            finally:
                agent.close()

            # Reject unsupported contextSchemaVersion
            bad_ver = mcp.call("manduo_import_canvas", {"snapshot": snapshot, "contextSchemaVersion": 99})
            assert bad_ver["ok"] is False and bad_ver["code"] == "unsupported_context_schema_version"
            print("PASS reject unsupported contextSchemaVersion=99")

            # Import valid snapshot
            imp = mcp.call("manduo_import_canvas", {"snapshot": snapshot, "contextSchemaVersion": 1, "refreshCurrent": False})
            assert imp["ok"] is True, imp
            assert imp.get("contextSchemaVersion") == 1, imp
            assert imp.get("metadataDigest") == snapshot["metadataDigest"], imp
            ctx_id = imp["contextId"]
            assert ctx_id, imp
            assert set(imp["acceptedVersionIds"]) == {"av-s1-v1", "av-s1-v2"}, imp
            print(f"PASS import_canvas with contextSchemaVersion=1 (contextId={ctx_id})")

            # 3. Episode context list & summary & paginated >256KiB script (V5)
            ctx_list = mcp.call("manduo_get_episode_context", {"contextId": "-", "section": "list"})
            assert ctx_list["ok"] is True and len(ctx_list["items"]) == 1
            summary = mcp.call("manduo_get_episode_context", {"contextId": ctx_id, "section": "summary"})
            assert summary["ok"] is True and summary["summary"]["scriptSourceDigest"] == script_sha
            assert summary["summary"]["episodeSummary"] is None

            chunks = []
            cursor = None
            pages = 0
            while True:
                req = {"contextId": ctx_id, "section": "script", "limit": 16384}
                if cursor:
                    req["cursor"] = cursor
                page = mcp.call("manduo_get_episode_context", req)
                assert page["ok"] is True, page
                chunks.append(page["text"])
                pages += 1
                cursor = page["nextCursor"]
                if not cursor:
                    break
            reconstructed = "".join(chunks)
            assert reconstructed == long_script, f"Script mismatch: len {len(reconstructed)} vs {len(long_script)}"
            assert pages > 10, f"Expected >10 pages, got {pages}"
            print(f"PASS paginated >256KiB UTF-8 script ({pages} pages, exact byte-for-byte match)")

            # Invalid cursor rejected
            bad_cur = mcp.call("manduo_get_episode_context", {"contextId": ctx_id, "section": "script", "cursor": "bad-cursor"})
            assert bad_cur["ok"] is False and bad_cur["error"]["code"] == "invalid_cursor"

            # Slots include missing shot with dialogue
            slots = mcp.call("manduo_get_episode_context", {"contextId": ctx_id, "section": "slots"})
            assert slots["ok"] is True and len(slots["items"]) == 2
            assert slots["items"][1]["assetVersionId"] is None and slots["items"][1]["missingReason"] == "missing_media"
            assert slots["items"][1]["dialogueText"] == "信封上沾着雨渍。"
            print("PASS slots & missing shot readable")

            # 4. Asset detail isolation between historical v1 and current v2 (V2)
            d1 = mcp.call("manduo_asset_detail", {"assetVersionId": "av-s1-v1"})
            d2 = mcp.call("manduo_asset_detail", {"assetVersionId": "av-s1-v2"})
            assert d1["ok"] and d2["ok"]
            assert d1["generationRecord"]["prompt"].startswith("历史版本V1提示词")
            assert d1["draft"] is None
            assert d2["generationRecord"]["prompt"].startswith("当前版本V2提示词")
            assert d2["draft"]["prompt"].startswith("未提交的草稿新词")
            assert "analysis" not in d1
            d1_with_a = mcp.call("manduo_asset_detail", {"assetVersionId": "av-s1-v1", "includeAnalysis": True})
            assert "analysis" in d1_with_a
            print("PASS asset_detail layered isolation (v1 vs v2, includeAnalysis opt-in)")

            # 5. list_assets compact summary & <=80 codepoint preview (V5)
            listed = mcp.call("manduo_list_assets", {"limit": 10})
            assert listed["ok"] is True and len(listed["items"]) == 2
            listed_bytes = len(json.dumps(listed, ensure_ascii=False).encode("utf-8"))
            assert listed_bytes < 16384, f"list_assets bloated: {listed_bytes} bytes"
            by_id = {x["assetVersionId"]: x for x in listed["items"]}
            assert by_id["av-s1-v1"]["hasPrompt"] is True
            assert len(by_id["av-s1-v1"]["promptPreview"]) <= 80
            assert by_id["av-s1-v1"]["hasDialogue"] is True
            print(f"PASS list_assets compact ({listed_bytes} bytes, promptPreview={len(by_id['av-s1-v1']['promptPreview'])} chars)")

            # 6. Editor notes optimistic revision, idempotency, conflict, reimport preservation, clear (V3)
            w1 = mcp.call("manduo_set_asset_intent", {"assetVersionId": "av-s1-v1", "expectedRevision": 0, "editorNotes": "保留前半段船桨声"})
            assert w1["ok"] is True and w1["changed"] is True and w1["revision"] == 1, w1
            w1_noop = mcp.call("manduo_set_asset_intent", {"assetVersionId": "av-s1-v1", "expectedRevision": 1, "editorNotes": "保留前半段船桨声"})
            assert w1_noop["ok"] is True and w1_noop["changed"] is False and w1_noop["revision"] == 1, w1_noop
            w1_conflict = mcp.call("manduo_set_asset_intent", {"assetVersionId": "av-s1-v1", "expectedRevision": 0, "editorNotes": "冲突覆盖"})
            assert w1_conflict["ok"] is False and w1_conflict["conflict"] is True and w1_conflict["revision"] == 1, w1_conflict

            # Reimport same snapshot must NOT overwrite editor notes!
            imp2 = mcp.call("manduo_import_canvas", {"snapshot": snapshot, "contextSchemaVersion": 1, "refreshCurrent": False})
            assert imp2["ok"] is True
            d1_after = mcp.call("manduo_asset_detail", {"assetVersionId": "av-s1-v1"})
            assert d1_after["editor"]["editorNotes"] == "保留前半段船桨声" and d1_after["editor"]["revision"] == 1

            # Clear editor notes
            w2 = mcp.call("manduo_set_asset_intent", {"assetVersionId": "av-s1-v1", "expectedRevision": 1, "editorNotes": ""})
            assert w2["ok"] is True and w2["changed"] is True and w2["revision"] == 2
            print("PASS set_asset_intent (write, noop, conflict, reimport-safe, clear)")

            # 7. CLI parity on the SAME project (P2)
            cli_list = run_cli(cli, "episode-context", proj, "-", "list")
            assert cli_list["ok"] is True and cli_list["items"][0]["contextId"] == ctx_id
            cli_summary = run_cli(cli, "episode-context", proj, ctx_id, "summary")
            assert cli_summary["summary"]["scriptSourceDigest"] == script_sha
            cli_d2 = run_cli(cli, "asset-detail", proj, "av-s1-v2")
            assert cli_d2["ok"] is True and cli_d2["draft"]["prompt"].startswith("未提交的草稿新词")
            cli_set = run_cli(cli, "set-asset-intent", proj, "av-s1-v2", "0", "CLI写入备注")
            assert cli_set["ok"] is True and cli_set["revision"] == 1
            print("PASS CLI/MCP parity on same project")

            # 8. save-as preserves context & detail (V6)
            saved_dir = base / "proj-saved-as"
            sa = mcp.call("manduo_save_as", {"path": str(saved_dir)})
            assert sa["ok"] is True
            sa_sum = run_cli(cli, "episode-context", saved_dir, ctx_id, "summary")
            assert sa_sum["summary"]["scriptSourceDigest"] == script_sha
            print("PASS save-as preserves episode context")

        finally:
            mcp.close()

        # 9. Optional v5 -> v6 migration check (V6)
        if args.v5_cli and args.v5_cli.exists():
            v5_dir = base / "v5-proj"
            run_cli(args.v5_cli, "create", v5_dir, "v5-id", "v5-name")
            # Only the isolated, closed test database crosses the product rename.
            current_file = v5_dir / "project.manduo"
            old_file = current_file if current_file.is_file() else v5_dir / "project.montaduo"
            assert old_file.is_file() and not old_file.with_name(old_file.name + "-wal").exists()
            if old_file != current_file:
                old_file.rename(current_file)
            with closing(sqlite3.connect(v5_dir / "project.manduo")) as db:
                old_v = db.execute("select schema_version from project").fetchone()[0]
                assert old_v == 5, f"Expected v5 from v5-cli, got {old_v}"
            run_cli(cli, "open", v5_dir)
            with closing(sqlite3.connect(v5_dir / "project.manduo")) as db:
                v_proj = db.execute("select schema_version from project").fetchone()[0]
                v_tab = db.execute("select version from schema_version").fetchone()[0]
                assert v_proj == 6 and v_tab == 6, (v_proj, v_tab)
            if old_file != current_file:
                assert not current_file.with_name(current_file.name + "-wal").exists()
                current_file.rename(old_file)
            rejection = subprocess.run([args.v5_cli, "open", v5_dir], env=make_env(args.v5_cli),
                                       capture_output=True, timeout=60)
            assert rejection.returncode and b"unsupported schema_version 6" in rejection.stdout + rejection.stderr
            print(f"PASS v{old_v} -> v6 migration & old CLI rejection")

    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        (args.out / "summary.json").write_text(json.dumps({"ok": True, "suite": "test_episode_metadata"}, indent=2), encoding="utf-8")
    print("PASS test_episode_metadata")


if __name__ == "__main__":
    main()
