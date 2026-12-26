"""Pass manduo-cli, bgxiong-any2text and text-models.schema.json. Isolated loopback fixture, no inference."""
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread


def main(cli, exe, schema):
    def entry(name, default):
        return dict(id=name, name=name, languages=["zh"], timings=["segmentTimed"], isDefault=default,
                    canPrepare=True, installed=True, ready=not default, inferenceReady=not default, issues=[])

    models = [entry("warm", False), entry("cold", True)]
    calls = []

    class Bridge(BaseHTTPRequestHandler):
        def reply(self, value):
            calls.append(self.path)
            data = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_POST(self):
            if self.path != "/v1/any2text/session":
                calls.append("unexpected media request")
                return self.send_error(400)
            self.reply(dict(sessionToken="fixture", endpointInstance="local"))

        def do_GET(self):
            assert self.path == "/v1/any2text/capabilities"
            self.reply(dict(protocolMin=1, protocolMax=1, schemaSha256=hashlib.sha256(schema.read_bytes()).hexdigest(),
                            providerId="bigbear", endpointInstance="local", serviceId="test", models=models,
                            textModels=[], operations=["transcribe"], inputMode="localStream",
                            maxInputBytes=1000000, maxDurationMs=60000, pause=False, resume=False))

        def log_message(self, *_):
            pass

    with TemporaryDirectory(prefix="模型目录-") as folder, ThreadingHTTPServer(("127.0.0.1", 0), Bridge) as server:
        root = Path(folder)
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            (root/"registry.json").write_text(json.dumps(dict(baseUrl="http://127.0.0.1:%s/v1/" % server.server_port,
                instanceId="local", installToken="fixture", transportFeatures=["any2textV1"])))
            env = dict(os.environ, BGXIONG_BRIDGE_REGISTRY_DIR=folder, MANDUO_ANY2TEXT=str(exe),
                       ANY2TEXT_INPUT_ROOT=folder, ANY2TEXT_OUTPUT_ROOT=folder)
            def catalog():
                data = subprocess.run([cli, "call", "manduo_asr_models", "-", "-"], input=b"{}",
                                      env=env, capture_output=True, timeout=12)
                return json.loads(data.stdout)

            assert catalog() == dict(ok=True, models=models)
            models.reverse()
            assert catalog() == dict(ok=True, models=models)
            (root/"test.wav").write_bytes(bytes(128))

            def start(**choice):
                request = dict(id=1, jsonrpc="2.0", method="tools/call", params=dict(name="any2text_start",
                    arguments=dict(inputDir=".", outputDir=".", **choice)))
                with subprocess.Popen([exe, "--mcp"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
                    stdout, _ = proc.communicate((json.dumps(request)+"\n").encode(), timeout=12)
                result = json.loads(stdout)["result"]
                text = result["content"][0]["text"]
                return text if result["isError"] else json.loads(text)

            # The fixture denies all input, so only assert the immediate selection receipt here.
            default = start()
            assert default["modelId"] == "cold" and default["modelSelection"] == "default", default
            manual = start(modelId="warm")
            assert manual["modelId"] == "warm" and manual["modelSelection"] == "explicit", manual
            calls.clear()
            models[0]["canPrepare"] = False
            assert "暂不可用" in start()
            models[0]["isDefault"] = False
            assert "未设置" in start()
            del models[0]["isDefault"]
            assert not catalog()["ok"]
            assert calls == ["/v1/any2text/session", "/v1/any2text/capabilities"] * 3, calls
            print("PASS catalog, cold default, explicit, blocked, absent, malformed")
        finally:
            server.shutdown()


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
