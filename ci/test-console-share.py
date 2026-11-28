"""Test PS4 package downloads and controller IP matching over real HTTP sockets."""
import http.client
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    apps = folder / "app"
    data = b"example package bytes"
    for title in ("CUSA00001", "CUSA00002", "CUSA00003", "CUSA00004"):
        (apps / title).mkdir(parents=True)
    (apps / "CUSA00001/app.pkg").write_bytes(data)
    (apps / "CUSA00002/app.pkg").write_bytes(b"unlisted")
    (apps / "CUSA00003/app.pkg").symlink_to(apps / "CUSA00002/app.pkg")
    (apps / "CUSA00004").rmdir()
    (apps / "CUSA00004").symlink_to(apps / "CUSA00002", target_is_directory=True)
    patches = folder / "patch"
    dlc = folder / "addcont"
    (patches / "CUSA00001").mkdir(parents=True)
    (patches / "CUSA00001/patch.pkg").write_bytes(b"patch")
    (patches / "CUSA00001/patch2.pkg").symlink_to(patches / "CUSA00001/patch.pkg")
    (dlc / "CUSA00001/TEST-DLC").mkdir(parents=True)
    (dlc / "CUSA00001/TEST-DLC/ac.pkg").write_bytes(b"add-on")
    allowlist = folder / "list"
    allowlist.write_text("CUSA00001\r\nCUSA00003\nCUSA00004\n../../outside\n")
    controller_path = folder / "controller"

    with subprocess.Popen([sys.argv[1], apps, patches, dlc, allowlist, controller_path],
                          stdout=subprocess.PIPE, text=True) as process:
        try:
            port = int(process.stdout.readline())

            def request(method, path, headers=None):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    conn.request(method, path, headers=headers or {})
                    response = conn.getresponse()
                    return response.status, dict(response.getheaders()), response.read()
                finally:
                    conn.close()

            assert request("POST", "/api/install")[2] == b"installer route"
            status, _, index = request("GET", "/")
            assert status == 200 and b"/CUSA00001" in index
            for path in ("/CUSA00002", "/CUSA00003", "/CUSA00004", "/%2e%2e/token"):
                assert request("GET", path)[0] == 404
                assert path.encode() not in index
            status, headers, body = request("GET", "/CUSA00001")
            assert status == 200 and int(headers["Content-Length"]) == len(data) and body == data
            assert "CUSA00001.pkg" in headers["Content-Disposition"]
            etag = headers["ETag"]
            assert request("GET", "/api/packages")[2].decode().splitlines() == [
                "rpi-ps4-packages-v1", "CUSA00001\tbase\t/CUSA00001",
                "CUSA00001\tpatch\t/CUSA00001/patch/patch.pkg", "CUSA00001\tdlc\t/CUSA00001/dlc/TEST-DLC", "end"]
            assert request("GET", "/CUSA00001/patch/patch.pkg")[2] == b"patch"
            assert request("GET", "/CUSA00001/patch/patch2.pkg")[0] == 404
            assert request("GET", "/CUSA00001/dlc/TEST-DLC", {"Range": "bytes=4-"})[2] == b"on"
            assert request("GET", "/CUSA00001/dlc/%2e%2e")[0] == 404
            assert request("GET", "/CUSA00001", {"Range": "bytes=5-", "If-Range": '"old"'})[2] == data
            assert request("GET", "/CUSA00001", {"Range": "bytes=5-", "If-Range": etag})[2] == data[5:]
            assert request("HEAD", "/CUSA00001")[2] == b""
            status, headers, body = request("GET", "/CUSA00001", {"Range": "bytes=2-6"})
            assert status == 206 and headers["Content-Range"] == f"bytes 2-6/{len(data)}"
            assert body == data[2:7] and int(headers["Content-Length"]) == 5
            assert request("GET", "/CUSA00001", {"Range": "bytes=-3"})[2] == data[-3:]
            assert request("GET", "/CUSA00001", {"Range": "bytes=5-"})[2] == data[5:]
            assert request("GET", "/CUSA00001", {"Range": "bytes=200-"})[0] == 416
            assert request("POST", "/CUSA00001")[0] == 405
            assert request("POST", "/api/restart")[0] == 403
            controller_path.write_text("127.0.0.2\n")
            assert request("POST", "/api/shutdown", {"X-Forwarded-For": "127.0.0.2"})[0] == 403
            controller_path.write_text("127.0.0.1\nextra\n")
            assert request("POST", "/api/restart")[0] == 403
            controller_path.write_text("127.0.0.1\r\n")
            assert request("GET", "/api/restart")[0] == 405
            assert request("POST", "/api/shutdown", {"Origin": "http://other.example"})[0] == 403
            assert request("POST", "/api/shutdown", {"Sec-Fetch-Site": "cross-site"})[0] == 403
            assert request("POST", "/api/restart")[0] == 202
            assert request("POST", "/api/shutdown")[0] == 503
            allowlist.unlink()
            assert request("GET", "/CUSA00001")[0] == 404
            assert process.poll() is None
        finally:
            process.terminate()
            calls = process.communicate(timeout=5)[0].splitlines()
        assert calls == ["restart", "shutdown"], calls
print("PS4 package sharing and remote controller IP matching passed")
