"""Test the offline Any2Text contract with a synthetic file, no transcription service."""
import json, os, pathlib, subprocess, sys, wave
if __name__ == "__main__" and len(sys.argv)>1:
    result=subprocess.run([sys.argv[1],"--self-test-asr",sys.executable,str(pathlib.Path(__file__).resolve()),
                           str(pathlib.Path(sys.argv[2]).resolve())],capture_output=True,timeout=70)
    assert result.returncode==0,(result.returncode,result.stdout,result.stderr[-400:])
    print(result.stdout.decode())
elif __name__ == "__main__":
    src=pathlib.Path(os.environ["ANY2TEXT_INPUT_ROOT"])
    dst=pathlib.Path(os.environ["ANY2TEXT_OUTPUT_ROOT"])
    assert src!=dst and [p.name for p in src.iterdir()]==["clip.wav"]
    with wave.open(str(src/"clip.wav")) as data:
        assert (data.getnchannels(),data.getframerate(),data.getnframes())==(1,16000,32000)
    for line in sys.stdin.buffer:
        req=json.loads(line)
        if "id" not in req: continue
        if req["method"]=="initialize": result={"capabilities":{"tools":{}}}
        else:
            params=req["params"]
            if params["name"]=="any2text_start":
                assert params["arguments"]=={"inputDir":".","outputDir":".","language":"en"}
                status=dict(batchId="local",total=1,running=True)
            else:
                assert params["name"]=="any2text_status" and params["arguments"]["batchId"]=="local"
                (dst/"clip.wav.srt").write_text("1\n00:00:00,500 --> 00:00:01,500\nTest line\n",encoding="utf8")
                status=dict(batchId="local",total=1,running=False,files=[{"status":"saved"}])
            status.update(modelId="fixture",modelName="Test",modelSelection="default",timing="unitTimed")
            result=dict(isError=False,content=[dict(type="text",text=json.dumps(status))])
        print(json.dumps(dict(jsonrpc="2.0",id=req["id"],result=result)),flush=True)
