"""Measure Manduo library cold and warm startup, paging and concurrent editor windows."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import wave

from test_agent_review import McpClient


def materialize(root: Path):
    for i in range(120):
        # Two folders share names. Every recording has a distinct first sample.
        file = root / f"set-{i // 60}" / f"{i % 60:02d}.wav"
        file.parent.mkdir(exist_ok=True)
        with wave.open(str(file), "wb") as stream:
            stream.setparams((1, 2, 16000, 0, "NONE", ""))
            stream.writeframes(i.to_bytes(2, "little") + bytes(16000 * 2 * 90 - 2))
        yield file


def measure(runtime: Path, dest: Path, files):
    dest.mkdir()
    env = dict(os.environ, MANDUO_TEST_ROOT=str(dest), MANDUO_SKIN_CACHE=str(dest / "skin.json"),
               QT_QPA_PLATFORM="offscreen", SDL_AUDIODRIVER="dummy")
    project = dest / "library"
    app = runtime / "manduo-app.exe"
    report = {"sha256": hashlib.sha256(app.read_bytes()).hexdigest(), "count": len(files), "seconds": 90 * len(files)}
    client = McpClient(runtime / "manduo-mcp.exe", env=env)
    try:
        assert client.call("manduo_create_project", {"path": str(project), "name": "Library", "projectId": "library"})["ok"]
        for i, file in enumerate(files):
            token = ("雨夜", "对白", "closeup", "女主", "转场留白", "warm")[i % 6]
            row = client.call("manduo_import_asset", {"assetVersionId": f"audio-{i}", "alias": token + str(i),
                              "mediaPath": str(file), "keywords": token, "probeLocal": True, "isCurrent": True})
            assert row["ok"] and row["online"], row
            if i == 90:
                old = client.call("manduo_list_assets", {"limit": 12})["nextCursor"]
        stale = client.call("manduo_list_assets", {"limit": 12, "cursor": old})
        assert not stale["ok"] and stale["code"] == "stale_cursor", stale
        ids, timings = set(), []
        cursor = None
        for _ in range(10):
            start = time.perf_counter()
            page = client.call("manduo_list_assets", {"limit": 12, **({"cursor": cursor} if cursor else {})})
            timings.append(round((time.perf_counter() - start) * 1000, 3))
            assert page["ok"] and len(page["items"]) == 12, page
            ids.update(x["assetVersionId"] for x in page["items"])
            cursor = page["nextCursor"]
        assert not cursor and len(ids) == len(files)
        report.update(pageMs=timings, distinct=len(ids), staleCursor=stale["code"])
    finally:
        client.close()
    for mode in ("cold", "warm"):
        out = dest / mode
        result = subprocess.run([app, "--self-test-library", "--self-test-layout", out, project],
                                cwd=runtime, env=env, capture_output=True, timeout=90)
        (dest / f"{mode}.log").write_bytes(result.stdout + result.stderr)
        assert result.returncode == 0 and b"qml-warning:" not in result.stderr, (mode, result.returncode)
        report[mode] = json.loads((out / "summary.json").read_bytes())
    (dest / "library.json").write_text(json.dumps(report, indent=2))
    print(dest.name, report, flush=True)



def twin_windows(runtime: Path, dest: Path):
    """Hold two native Qt windows open while independent clients race the same revision."""
    from concurrent.futures import ThreadPoolExecutor
    import uuid
    import pywintypes
    import win32con
    import win32event
    import win32gui
    import win32process
    import win32service

    project = dest / "library"
    desk_id = "ManduoLibrary" + uuid.uuid4().hex
    desktop = win32service.CreateDesktop(desk_id, 0, win32con.GENERIC_ALL, None)
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + desk_id
    app = runtime / "manduo-app.exe"
    handles, windows = {}, {}
    result = {}
    try:
        for i in (1, 2):
            settings = dest / f"window-{i}"
            settings.mkdir(exist_ok=True)
            env = dict(os.environ, QT_QPA_PLATFORM="windows", QT_QUICK_BACKEND="software", SDL_AUDIODRIVER="dummy",
                       APPDATA=str(settings), LOCALAPPDATA=str(settings), MANDUO_SKIN_CACHE=str(settings / "skin.json"),
                       MANDUO_TEST_ROOT=str(settings))
            proc, _, pid, _ = win32process.CreateProcess(
                str(app), subprocess.list2cmdline([str(app), "--open", str(project)]), None, None, False,
                win32con.CREATE_NO_WINDOW | win32con.CREATE_UNICODE_ENVIRONMENT, env, str(runtime), startup)
            handles[pid] = proc
            deadline = time.monotonic() + 30
            while pid not in windows and time.monotonic() < deadline:
                try:
                    visible = desktop.EnumDesktopWindows()
                except pywintypes.error as err:
                    if err.winerror != 0:
                        raise
                    visible = []  # Fresh desktops can be empty until the first Qt window appears.
                for hwnd in visible:
                    if not win32gui.IsWindowVisible(hwnd) or win32process.GetWindowThreadProcessId(hwnd)[1] != pid:
                        continue
                    l, t, r, b = win32gui.GetWindowRect(hwnd)
                    if r - l >= 800 and b - t >= 400:
                        windows[pid] = hwnd
                time.sleep(.1)
            assert pid in windows, (pid, win32process.GetExitCodeProcess(proc))
        assert len(windows) == len(set(windows.values())) == 2
        result["windows"] = [{"pid": pid, "hwnd": int(hwnd), "rect": win32gui.GetWindowRect(hwnd)}
                             for pid, hwnd in windows.items()]

        def write(i):
            batch = dest / f"writer-{i}.json"
            batch.write_text(json.dumps({"requestId": f"writer-{i}", "projectId": "library", "sequenceId": "seq-1",
                                         "expectedRevision": 0, "operations": [{"op": "setMarker", "frame": i,
                                                                                "name": f"writer-{i}"}]}))
            proc = subprocess.run([runtime / "manduo-cli.exe", "commit", project, batch],
                                  cwd=runtime, capture_output=True, timeout=30)
            return json.loads(proc.stdout)

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(write, (1, 2)))
        assert sum(bool(row["ok"]) for row in results) == 1, results
        assert next(row for row in results if not row["ok"])["conflictCode"] == "revision_conflict", results
        result["writers"] = results
        assert all(win32gui.IsWindowVisible(hwnd) for hwnd in windows.values())
    finally:
        for hwnd in windows.values():
            if win32gui.IsWindow(hwnd):
                win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
        for pid, proc in handles.items():
            if win32event.WaitForSingleObject(proc, 15000) != win32con.WAIT_OBJECT_0:
                win32process.TerminateProcess(proc, 1)
            result[str(pid)] = win32process.GetExitCodeProcess(proc)
        (dest / "windows.json").write_text(json.dumps(result, indent=2))
        del desktop
    assert all(result[str(pid)] == 0 for pid in handles), result
    print("PASS concurrent editor windows", result, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows", action="store_true")
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("evidence", type=Path)
    args = parser.parse_args()
    args.evidence.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="library-", dir=args.evidence.resolve()))
    print(root, flush=True)
    files = list(materialize(root))
    for key in ("baseline", "candidate"):
        measure(getattr(args, key).resolve(), root / key, files)
    if args.windows:
        twin_windows(args.candidate.resolve(), root / "candidate")


if __name__ == "__main__":
    main()
