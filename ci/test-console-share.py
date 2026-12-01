"""Test PS4 package downloads and remote power routes over real HTTP sockets."""
import http.client
from pathlib import Path
import socket
import struct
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

    with subprocess.Popen([sys.argv[1], apps, patches, dlc, allowlist],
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
            for path in ("/api/restart", "/api/shutdown"):
                status, headers, _ = request("GET", path)
                assert status == 405 and headers["Allow"] == "POST"
            assert request("POST", "/api/restart")[::2] == (202, b'{"status":"success"}')
            assert request("POST", "/api/shutdown", {"Origin": "http://other.example",
                           "Sec-Fetch-Site": "cross-site"})[::2] == (503, b'{"status":"fail","error_code":-7}')
            allowlist.write_text("")
            assert request("GET", "/CUSA00001")[0] == 404
            assert request("GET", "/api/packages")[2] == b"rpi-ps4-packages-v1\nend\n"
            allowlist.unlink()
            status, _, body = request("GET", "/api/packages")
            assert status == 200
            assert set(body.decode().splitlines()[1:-1]) == {
                "CUSA00001\tbase\t/CUSA00001", "CUSA00002\tbase\t/CUSA00002",
                "CUSA00001\tpatch\t/CUSA00001/patch/patch.pkg", "CUSA00001\tdlc\t/CUSA00001/dlc/TEST-DLC",
            }
            assert request("GET", "/CUSA00002", {"Range": "bytes=0-1"})[2] == b"un"
            assert b"/CUSA00002" in request("GET", "/")[2]
            assert request("HEAD", "/api/packages")[::2] == (200, b"")
            for path in ("/CUSA00003", "/CUSA00004", "/CUSA00001/patch/patch2.pkg"):
                assert request("GET", path)[0] == 404

            # Keep the package larger than the socket buffers so cancellation
            # happens while the server is still sending it.
            package_size = 16 * 1024 * 1024
            with (apps / "CUSA00001/app.pkg").open("r+b") as package:
                package.truncate(package_size)
            for _ in range(40):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    conn.connect()
                    conn.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                         struct.pack("ii", 1, 0))
                    conn.request("GET", "/CUSA00001")
                    with conn.getresponse() as response:
                        assert response.status == 200 and response.read(8) == data[:8]
                finally:
                    conn.close()
            assert b"/CUSA00001" in request("GET", "/")[2]
            status, headers, body = request("GET", "/CUSA00001", {"Range": "bytes=8-20"})
            assert status == 206 and headers["Content-Range"] == f"bytes 8-20/{package_size}"
            assert body == data[8:21]

            apps.rename(folder / "unavailable")
            assert request("GET", "/api/packages")[0] == 503
            assert process.poll() is None
        finally:
            process.terminate()
            calls = process.communicate(timeout=5)[0].splitlines()
        assert calls == ["restart", "shutdown"], calls
print("PS4 package sharing and remote power routes passed")
