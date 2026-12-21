import json
import os
import sys
import threading
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

HOST_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "host")
sys.path.insert(0, HOST_DIR)

JPEG = b"\xff\xd8fakejpeg\xff\xd9"


class FakeStackChan:
    """HTTP stand-in for the firmware. /play fetches the URL, like the real device."""

    def __init__(self):
        self.calls = []
        self.played = None
        self.play_headers = None
        self.replies = {}      # path -> (status, body) override
        dev = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                u = urllib.parse.urlparse(self.path)
                params = dict(urllib.parse.parse_qsl(u.query, keep_blank_values=True))
                dev.calls.append((u.path, params))
                status, ctype, body = 200, "application/json", b'{"ok":true}'
                if u.path == "/play":
                    with urllib.request.urlopen(params["url"], timeout=5) as r:
                        dev.play_headers = r.headers
                        dev.played = r.read()
                    body = b'{"ok":true,"first_audio_ms":80,"secs":1.0}'
                elif u.path == "/camera":
                    ctype, body = "image/jpeg", JPEG
                elif u.path == "/status":
                    body = json.dumps({"battery_v": 4.0, "yaw": -300, "pitch": 200}).encode()
                if u.path in dev.replies:
                    status, body = dev.replies[u.path]
                self.send_response(status)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *a):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.host = f"127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def paths(self):
        return [p for p, _ in self.calls]

    def params(self, path, nth=0):
        return [q for p, q in self.calls if p == path][nth]


@pytest.fixture
def device():
    dev = FakeStackChan()
    yield dev
    dev.server.shutdown()
    dev.server.server_close()
