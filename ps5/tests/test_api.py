"""Exercise the PS5 routes over HTTP, substituting only the installer and console entry point."""
import concurrent.futures
import http.client
import json
import os
from pathlib import Path
import subprocess
import tempfile
from urllib.parse import urlencode

root = Path(__file__).resolve().parents[1]
shared = root.parent / "RPI"

with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / "server"
    subprocess.run([
        os.environ.get("CC", "clang"), "-std=gnu11", "-D_DEFAULT_SOURCE", "-pthread",
        "-fsanitize=address,undefined", "-g", "-I", str(shared), "-I", str(root),
        "-I", str(root / "compat"), str(root / "tests/server.c"), str(root / "api.c"), str(root / "appinst.c"),
        str(shared / "sandbird.c"), str(shared / "tiny-json.c"), "-o", str(binary)
    ], check=True)
    with subprocess.Popen([binary], stdout=subprocess.PIPE, text=True) as process:
        try:
            port = int(process.stdout.readline())

            def call(path, payload=None, method="POST"):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    data = json.dumps(payload) if payload is not None else None
                    if method == "GET" and data:
                        path += "?" + urlencode({"data": data})
                        data = None
                    conn.request(method, "/api/" + path, data, {"Content-Type": "application/json"})
                    response = conn.getresponse()
                    return response.status, json.loads(response.read())
                finally:
                    conn.close()

            url = "http://192.0.2.12/asset%20one.pkg"
            direct = {"type": "direct", "packages": [url]}
            assert call("install", {"type": "direct", "packages": []})[0] == 400
            assert call("install", {**direct, "packages": [url, url]})[0] == 400
            assert call("install", {**direct, "packages": ["file:///tmp/file"]})[0] == 400
            assert call("install", method="OPTIONS")[0] == 200
            code, response = call("install", direct)
            assert code == 200 and response["status"] == "success"
            task = {"task_id": response["task_id"]}
            assert call("get_task_progress", task)[1]["state"] == "registered"
            assert call("start_task", task)[1]["error_code"] == 4294967289
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as clients:
                results = list(clients.map(lambda _: call("start_task", task), range(8)))
            assert all(result == (200, {"status": "success"}) for result in results)
            assert call("unregister_task", task)[0] == 409
            code, response = call("install", direct, "GET")
            assert code == 200
            pending = {"task_id": response["task_id"]}
            assert call("unregister_task", pending) == (200, {"status": "success"})
            assert call("start_task", pending)[0] == 404
            assert call("get_task_progress", pending)[0] == 404
            assert call("get_task_progress", task)[1]["error_code"] == 4294967287
            code, progress = call("get_task_progress", task, "GET")
            assert code == 200 and progress == {
                "status": "success", "state": "downloading", "progress_available": True,
                "error": 0, "length_total": 9000000000, "transferred_total": 5000000000,
                "rest_sec_total": 40, "promote_progress": 8, "local_copy_percent": 30
            }
            assert process.poll() is None
        finally:
            process.terminate()
            submitted = process.communicate(timeout=5)[0].splitlines()
        assert submitted == [url, url], submitted
print("PS5 HTTP registration, installer error, retry, concurrent start, progress and unregister passed")
