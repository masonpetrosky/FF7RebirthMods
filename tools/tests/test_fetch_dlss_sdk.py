"""Exercise fetch_dlss_sdk.ps1 with a local server and the cached SDK. Run after fetching with -BuildOnly."""

import subprocess
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.parse import unquote

HERE = Path(__file__).resolve().parents[1]
SDK = HERE.parent / "third_party" / "dlss"


class DownloadTest(unittest.TestCase):
    def test_cache(self):
        # Serve only the headers, static library and licence. Never fetch a missing fixture from the network.
        inputs = [SDK / "LICENSE.txt", SDK / "lib/nvsdk_ngx_s.lib", *(SDK / "include").glob("nvsdk_*.h")]
        content = {path.relative_to(SDK).as_posix(): path.read_bytes() for path in inputs}
        version = (SDK / "VERSION").read_text(encoding="utf-8-sig").strip()
        calls: list[str] = []
        last = ""
        failure = "once"

        class LocalSdk(BaseHTTPRequestHandler):
            def log_message(self, format: str, *args) -> None:
                pass

            def do_GET(self):
                name = unquote(self.path).removeprefix(f"/{version}/").replace("lib/Windows_x86_64/x64/", "lib/")
                calls.append(name)
                if name not in content:
                    self.send_error(404)
                    return
                if (failure == "once" and len(calls) == 1) or (failure == "always" and name == last):
                    self.send_error(503)
                    return
                data = b"<html>error</html>" if failure == "bad" and name == last else content[name]
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        with tempfile.TemporaryDirectory() as temp, HTTPServer(("127.0.0.1", 0), LocalSdk) as server:
            # Keep the actual Invoke-WebRequest retry behaviour and change only the server in a temporary copy.
            url = "https://raw.githubusercontent.com/NVIDIA/DLSS"
            script = (HERE / "fetch_dlss_sdk.ps1").read_text(encoding="utf-8")
            self.assertEqual(script.count(url), 1)
            test = Path(temp) / "fetch.ps1"
            test.write_text(script.replace(url, f"http://127.0.0.1:{server.server_port}"), encoding="utf-8")
            cache = Path(temp) / "SDK cache"

            def run(ok=True):
                calls.clear()
                result = subprocess.run(
                    [
                        "pwsh",
                        "-NoProfile",
                        "-NonInteractive",
                        "-File",
                        str(test),
                        "-Destination",
                        str(cache),
                        "-BuildOnly",
                    ],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    timeout=35,
                )
                self.assertEqual(result.returncode == 0, ok, result.stdout.decode(errors="replace"))

            def snapshot():
                return {p.relative_to(cache).as_posix(): p.read_bytes() for p in cache.rglob("*") if p.is_file()}

            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                run()
                self.assertEqual(calls[0], calls[1])
                self.assertEqual(len(calls), len(set(calls)) + 1)
                self.assertIn("lib/nvsdk_ngx_s.lib", calls)
                self.assertIn("include/nvsdk_ngx.h", calls)
                self.assertIn("LICENSE.txt", calls)
                first, last = calls[0], calls[-1]
                self.assertFalse((cache / "doc").exists())
                self.assertEqual((cache / "VERSION").read_text().strip(), version)
                original = snapshot()
                run()
                self.assertEqual(calls, [])

                (cache / first).write_bytes(b"stale")
                (cache / last).write_bytes(b"old")
                (cache / "VERSION").write_bytes(b"previous")
                before = snapshot()
                for fault, attempts in (("bad", 1), ("always", 3)):
                    failure = fault
                    run(ok=False)
                    self.assertEqual(calls, [first] + [last] * attempts)
                    self.assertEqual(snapshot(), before)

                failure = ""
                run()
                self.assertEqual(calls, [first, last])
                self.assertEqual(snapshot(), original)
            finally:
                server.shutdown()


if __name__ == "__main__":
    unittest.main()
