"""Explicit offline integration fixture, separate from the real Any2Text host.
Run only with an existing local faster-whisper-small snapshot. No model downloads.
Arguments: CLI MODEL_DIR TEST_PROJECT ASSET_ID START_SECONDS DURATION_SECONDS.
"""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys


def stamp(value):
    millis = round(value * 1000)
    minutes, ms = divmod(millis, 60000)
    return f"{minutes//60:02d}:{minutes%60:02d}:{ms//1000:02d},{ms%1000:03d}"


def recognize(model_dir, language):
    os.environ.update(HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1", HF_HUB_DISABLE_TELEMETRY="1")
    from faster_whisper import WhisperModel
    wav = Path(os.environ["ANY2TEXT_INPUT_ROOT"]) / "clip.wav"
    srt = Path(os.environ["ANY2TEXT_OUTPUT_ROOT"]) / "clip.wav.srt"
    engine = WhisperModel(str(model_dir), device="cpu", compute_type="int8",
                          local_files_only=True, cpu_threads=4)
    segments, _ = engine.transcribe(str(wav), language=language, beam_size=1, vad_filter=True,
                                    condition_on_previous_text=False, word_timestamps=True)
    with srt.open("x", encoding="utf8") as out:
        for i, segment in enumerate(segments, 1):
            out.write(f"{i}\n{stamp(segment.start)} --> {stamp(segment.end)}\n{segment.text.strip()}\n\n")
    return dict(status="saved", output=str(srt))


def serve(model_dir):
    assert (model_dir/"model.bin").is_file()
    with ThreadPoolExecutor(max_workers=1) as pool:
        pending = None
        for line in sys.stdin:
            request = json.loads(line)
            if "id" not in request:
                continue
            if request["method"] == "initialize":
                result = dict(capabilities={"tools": {}})
            else:
                params = request["params"]
                if params["name"] == "any2text_start":
                    assert pending is None
                    args = params["arguments"]
                    assert args["modelId"] == "fixture-faster-whisper-small"
                    pending = pool.submit(recognize, model_dir, args["language"])
                else:
                    assert params["name"] == "any2text_status" and params["arguments"]["batchId"] == "local"
                done = pending.done()
                data = dict(batchId="local", running=not done, files=[pending.result()] if done else [],
                            modelId="fixture-faster-whisper-small", modelName="Test", modelSelection="explicit", timing="segmentTimed", total=1)
                result = dict(isError=False, content=[dict(type="text", text=json.dumps(data))])
            print(json.dumps(dict(jsonrpc="2.0", id=request["id"], result=result)), flush=True)


def verify(cli, model, scratch, asset, start, duration):
    start, duration = float(start), float(duration)
    args = dict(assetVersionId=asset, startSec=start, durationSec=duration, language="zh", saveToAnalysis=True,
                asrCommand=sys.executable, asrArgs=[str(Path(__file__).resolve()), "--serve", str(Path(model).resolve())],
                modelId="fixture-faster-whisper-small")
    cmd = [cli, "call", "manduo_transcribe_source", scratch, "-"]
    proc = subprocess.run(cmd, input=json.dumps(args), capture_output=True, encoding="utf8", timeout=340)
    result = json.loads(proc.stdout)
    assert result["ok"] and result["savedToAnalysis"] and result["tempCleaned"], result.get("code")
    assert result["modelId"] == args["modelId"]
    persisted = json.loads(subprocess.check_output([cli, "list-analysis", scratch, asset, "speech_transcript"],
                                                    encoding="utf8"))["rows"]
    row = next(item for item in persisted if item["analysisId"] == result["analysisId"])
    segments = result["segments"]
    assert row["payload"]["segments"] == segments and row["payload"]["transcript"] == result["transcript"]
    assert segments and all(start <= s["beginSec"] < s["endSec"] <= start+duration+.001 for s in segments)
    print("PASS offline CPU", asset, len(segments), "segments", len(result["transcript"]),
          "chars", segments[0]["beginSec"], segments[-1]["endSec"], "saved and reopened", flush=True)


if __name__ == "__main__":
    if sys.argv[1] == "--serve":
        serve(Path(sys.argv[2]))
    else:
        verify(*sys.argv[1:])
