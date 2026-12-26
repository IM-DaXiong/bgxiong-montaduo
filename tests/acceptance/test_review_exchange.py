"""Drive real Windows folder selection on a private desktop. Use a 10 s 30 fps A/V fixture."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import uuid
import xml.etree.ElementTree as ET

import pywintypes
import win32con
import win32event
import win32gui
import win32process
import win32service


def pick(dialog, folder):
    edits = []

    def visit(control, _):
        if win32gui.GetClassName(control) == "Edit" and win32gui.IsWindowVisible(control):
            edits.append(control)
        return True

    win32gui.EnumChildWindows(dialog, visit, None)
    if not edits:
        return False
    # The folder-name field is below the navigation and search boxes.
    edit = max(edits, key=lambda hwnd: win32gui.GetWindowRect(hwnd)[1])
    ok = win32gui.GetDlgItem(dialog, win32con.IDOK)
    if not ok:
        return False
    win32gui.SendMessage(edit, win32con.WM_SETTEXT, 0, str(folder))
    if win32gui.SendMessage(edit, win32con.WM_GETTEXTLENGTH, 0, 0) != len(str(folder)):
        raise RuntimeError("Picker rejected the test destination")
    win32gui.PostMessage(ok, win32con.BM_CLICK, 0, 0)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("movie", type=Path)
    parser.add_argument("evidence", type=Path)
    args = parser.parse_args()
    runtime = args.runtime.resolve()
    app = runtime / "manduo-app.exe"
    movie = args.movie.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="review-", dir=args.evidence.resolve()))
    print(root, flush=True)
    exports = root / "exports"
    exports.mkdir()
    env = dict(os.environ, QT_QPA_PLATFORM="windows", QT_QUICK_BACKEND="software", SDL_AUDIODRIVER="dummy",
               TEMP=str(root), TMP=str(root), APPDATA=str(root), LOCALAPPDATA=str(root),
               MANDUO_TEST_ROOT=str(root), MANDUO_SKIN_CACHE=str(root / "skin.json"))
    desktop_id = "ManduoReview" + uuid.uuid4().hex
    desktop = win32service.CreateDesktop(desktop_id, 0, win32con.GENERIC_ALL, None)
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + desktop_id
    argv = [app, "--self-test-review-exchange", "--select-exchange-folder", "--self-test-gestures",
            "--self-test-panels", "--self-test-layout", root / "panels", movie]
    process, _, pid, _ = win32process.CreateProcess(
        str(app), subprocess.list2cmdline(list(map(str, argv))), None, None, False,
        win32con.CREATE_NO_WINDOW | win32con.CREATE_UNICODE_ENVIRONMENT, env, str(runtime), startup)
    deadline = time.monotonic() + 90
    picked = set()
    try:
        while win32event.WaitForSingleObject(process, 100) != win32con.WAIT_OBJECT_0:
            if time.monotonic() >= deadline:
                raise TimeoutError("Waiting for review or export")
            # The process tears down its last HWND as it exits after the third export.
            if len(picked) == 3:
                continue
            try:
                windows = desktop.EnumDesktopWindows()
            except pywintypes.error as error:
                if error.winerror != 0 and win32event.WaitForSingleObject(process, 250) != win32con.WAIT_OBJECT_0:
                    raise
                continue
            for dialog in windows:
                if int(dialog) in picked or not win32gui.IsWindowVisible(dialog):
                    continue
                if win32process.GetWindowThreadProcessId(dialog)[1] != pid:
                    continue
                if win32gui.GetWindowText(dialog) != "选择时间线交接包的上级目录":
                    continue
                if pick(dialog, exports):
                    picked.add(int(dialog))
                    print("Selected export folder", len(picked), flush=True)
        code = win32process.GetExitCodeProcess(process)
        assert code == 0 and len(picked) == 3, (code, len(picked))
    finally:
        if win32event.WaitForSingleObject(process, 250) != win32con.WAIT_OBJECT_0:
            try:
                win32process.TerminateProcess(process, 1)
            except pywintypes.error:
                if win32event.WaitForSingleObject(process, 250) != win32con.WAIT_OBJECT_0:
                    raise
        del desktop

    evidence = {}
    for manifest in exports.glob("*/manifest.json"):
        data = json.loads(manifest.read_bytes())
        timeline = manifest.parent / data["timeline"]["file"]
        payload = timeline.read_bytes()
        assert hashlib.sha256(payload).hexdigest() == data["timeline"]["sha256"]
        assert sum(row["clipCount"] for row in data["tracks"]) == 2
        if data["format"] == "otio":
            assert json.loads(payload)["OTIO_SCHEMA"].startswith("Timeline.")
        else:
            assert ET.fromstring(payload).tag == data["format"]
        source = next(iter(data["sources"].values()))
        assert source["sha256"] == hashlib.sha256(movie.read_bytes()).hexdigest()
        evidence[data["format"]] = str(timeline)
    assert set(evidence) == {"otio", "fcpxml", "xmeml"}, evidence
    (root / "evidence.json").write_text(json.dumps(evidence, indent=2))
    print("PASS native project history, step revert, undo, redo, three previews and three exports")


if __name__ == "__main__":
    main()
