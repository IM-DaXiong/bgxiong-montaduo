"""Pass manduo-cli. The test ASR server exercises terminal Any2Text receipts, without a host."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import wave


def serve(case):
    for line in sys.stdin:
        request = json.loads(line)
        if "id" not in request:
            continue
        if request["method"] == "initialize":
            result = dict(capabilities={"tools": {}})
        else:
            i = Path(os.environ["ANY2TEXT_INPUT_ROOT"])
            o = Path(os.environ["ANY2TEXT_OUTPUT_ROOT"])
            item = o/"clip.wav.srt"
            assert (i/"clip.wav").is_file() and o.is_dir() and i.parent == o.parent
            params = request["params"]
            if params["name"] == "any2text_start":
                assert params["arguments"].get("modelId") == (None if case.startswith("default") else "installed")
                data = dict(batchId="test", running=True, total=1, files=[], modelId="installed")
            else:
                assert params["name"] == "any2text_status" and params["arguments"]["batchId"] == "test"
                if case != "missing":
                    end = {"overrun":670, "edge":500}.get(case, 220)
                    item.write_text(f"1\n00:00:00,010 --> 00:00:00,{end:03d}\n样本\n\n", encoding="utf8")
                output = o/"different.srt" if case == "mismatch" else item
                row = dict(status="saved", output=str(output))
                if case == "failed":
                    row = dict(status="failed", error="未识别到语音")
                if case == "skipped":
                    row["status"] = "skipped"
                data = dict(batchId="test", running=False, files=[row], modelId="installed")
            data.update(modelName="Test", modelSelection="default" if case.startswith("default") else "explicit",
                        timing="segmentTimed")
            if case == "default2":
                data["modelId"] = "other"
            if case == "wrong" or (case == "changed" and not data["running"]):
                data["modelId"] = "wrong"
            if case == "default_missing":
                del data["modelId"]
            result = dict(isError=False, content=[dict(type="text", text=json.dumps(data))])
        print(json.dumps(dict(jsonrpc="2.0", id=request["id"], result=result)), flush=True)


def test(cli):
    with tempfile.TemporaryDirectory(prefix="语音-") as folder:
        root = Path(folder)
        project, wav = root / "project", root / "input.wav"
        with wave.open(str(wav), "wb") as audio:
            audio.setparams((1, 2, 16000, 0, "NONE", ""))
            audio.writeframes(bytes(32000))
        subprocess.run([cli, "create", project, "test"], check=True, capture_output=True)
        subprocess.run([cli, "import-asset", project, "a", "A", wav], check=True, capture_output=True)
        for case, code in [("failed", "empty_transcript"), ("missing", "asr_no_output"),
                           ("skipped", "asr_file_failed"), ("mismatch", "asr_output_mismatch"),
                           ("overrun", "asr_range_error"), ("edge", ""), ("saved", ""),
                           ("changed", "asr_disconnected"), ("wrong", "asr_model_mismatch"),
                           ("default_missing", "asr_protocol_error"), ("default", ""), ("default2", "")]:
            args = dict(assetVersionId="a", modelId="installed", language="zh", startSec=.4, durationSec=.5,
                        asrCommand=sys.executable, asrArgs=[str(Path(__file__).resolve()), "--serve", case])
            if case.startswith("default"):
                del args["modelId"]
            result = subprocess.run([cli, "call", "manduo_transcribe_source", project, "-"],
                                    input=json.dumps(args), capture_output=True, encoding="utf8", timeout=30,
                                    env=dict(os.environ, ANY2TEXT_INPUT_ROOT="bad", ANY2TEXT_OUTPUT_ROOT="bad"))
            data = json.loads(result.stdout)
            assert data["tempCleaned"], data
            assert not list((project/"cache").glob("speech-stage-*"))
            if code:
                assert not data["ok"] and data["code"] == code, data
            else:
                assert data["ok"] and data["savedToAnalysis"]
                assert data["modelSelection"] == ("default" if case.startswith("default") else "explicit")
                assert data["modelId"] == ("other" if case == "default2" else "installed")
                if case == "saved":
                    saved = data["analysisId"]
                if case == "default":
                    assert data["analysisId"] == saved and data["reusedAnalysis"]
                if case == "default2":
                    assert data["analysisId"] != saved
                assert round(data["segments"][0]["beginSec"], 2) == .41
            print("PASS", case)


if __name__ == "__main__":
    if sys.argv[1] == "--serve":
        serve(sys.argv[2])
    else:
        test(Path(sys.argv[1]).resolve())
