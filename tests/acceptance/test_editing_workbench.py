"""Native Qt mouse/key acceptance. Requires pywin32 and source_fixtures.py output.

python tests/acceptance/test_editing_workbench.py R E --fixtures build/r1-fixtures4 --stress
R contains the deployed application. E must be a new directory.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import uuid
import wave

import win32con
import win32event
import win32process
import win32service


def reference(path):
    # Identical sample peaks, two RMS levels and a silent last second.
    def sample(i):
        if i >= 144000:
            return 0
        if i % 1000 == 0:
            return 32000
        return int((1000 if i // 48000 == 1 else 28000) * math.sin(i * math.pi / 48))

    with wave.open(str(path), "wb") as out:
        out.setparams((1, 2, 48000, 0, "NONE", ""))
        out.writeframes(b"".join(struct.pack("<h", sample(i)) for i in range(192000)))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--fixtures", type=Path, required=True)
    parser.add_argument("--stress", action="store_true")
    args = parser.parse_args()
    runtime = args.runtime.resolve()
    app = runtime / "montaduo-app.exe"
    movie = args.fixtures.resolve() / "30.mov"
    root = args.evidence.resolve()
    root.mkdir(parents=True)
    audio = root / "peaks.wav"
    reference(audio)
    info = {"sha256": {}, "exitCodes": {}, "renderer": "software", "audioDevice": "dummy"}
    for file in (app, movie, audio):
        with file.open("rb") as stream:
            info["sha256"][file.name] = hashlib.file_digest(stream, "sha256").hexdigest()

    desktop_id = "MontaEdit" + uuid.uuid4().hex
    desktop = win32service.CreateDesktop(desktop_id, 0, win32con.GENERIC_ALL, None)
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "winsta0\\" + desktop_id

    def run(name, *flags):
        output = root / name
        output.mkdir()
        for folder in ("roaming", "local"):
            (output / folder).mkdir()
        env = dict(os.environ, QT_QPA_PLATFORM="windows", QT_QUICK_BACKEND="software",
                   TEMP=str(output), TMP=str(output), APPDATA=str(output / "roaming"),
                   LOCALAPPDATA=str(output / "local"), SDL_AUDIODRIVER="dummy",
                   MONTADUO_REPO=str(Path(__file__).resolve().parents[2]),
                   MLT_REPOSITORY=str(runtime / "lib/mlt"), QT_PLUGIN_PATH=str(runtime),
                   QML_IMPORT_PATH=str(runtime / "qml"))
        argv = [app, *flags, "--self-test-gestures", "--self-test-panels",
                "--self-test-layout", output / "panels", movie]
        handle, _, pid, _ = win32process.CreateProcess(
            str(app), subprocess.list2cmdline(list(map(str, argv))), None, None, False,
            win32con.CREATE_NO_WINDOW | win32con.CREATE_UNICODE_ENVIRONMENT, env, str(runtime), startup)
        if win32event.WaitForSingleObject(handle, 180000) != win32con.WAIT_OBJECT_0:
            raise TimeoutError((name, pid))
        code = win32process.GetExitCodeProcess(handle)
        info["exitCodes"][name] = code
        (root / "results.json").write_text(json.dumps(info, indent=2), encoding="utf8")
        print(name, code, flush=True)
        if code:
            raise RuntimeError((name, code))
        if "--verify-drop" in flags:
            result = subprocess.check_output(["ffprobe", "-v", "error", "-of", "json", "-show_entries",
                "stream=codec_type,nb_frames,duration", output / "panels/range.mp4"])
            streams = {s["codec_type"]: s for s in json.loads(result)["streams"]}
            assert int(streams["video"]["nb_frames"]) == 288 and "audio" in streams, streams
            (output / "export.json").write_bytes(result)
        if "--measure-drag" in flags:
            stats = json.loads((output / "panels/audio-drag.json").read_text(encoding="utf8"))
            print({key: stats[key] for key in ("first", "move", "release", "commit")}, flush=True)
            assert stats["commit"][0] == 30 and stats["move"][0] == 150

    try:
        for key in ("ripple-keys", "close", "close-export"):
            run(key, "--self-test-" + key)
        for total in ([3, 1, 100, 1000] if args.stress else [3]):
            flags = ["--many-clips", total] if total > 3 else ["--single-clip" if total == 1 else "--verify-drop"]
            run("audio-" + str(total), *flags, "--measure-drag", "--self-test-source-drop", audio)
    finally:
        del desktop  # PyHDESK closes its own handle.


if __name__ == "__main__":
    main()
