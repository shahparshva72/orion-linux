"""Run python3 app/src/test/media_test.py with native oriongtk on a desktop.

Fedora's WebKitGTK only recommends the GStreamer demuxers, decoders and audio
sinks. Without them, a page with a video element hangs instead of reporting an
error. The RPM requires them, so an installed browser must play WebM.
"""

import threading
import unittest
from http.server import BaseHTTPRequestHandler
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from native_browser import NativeBrowserTest


CLIP = (Path(__file__).parent / "media" / "tiny.webm").read_bytes()
PAGE = b"""<!doctype html><title>Media</title><video muted></video><script>
const video = document.querySelector('video');
const report = result => fetch('/report?result=' + encodeURIComponent(result));
video.addEventListener('timeupdate', () => {
    if (video.currentTime > 0.2) report('playing ' + video.videoWidth + 'x' + video.videoHeight);
}, {once: false});
video.addEventListener('error', () => report('error ' + video.error.code));
report('webm ' + video.canPlayType('video/webm; codecs="vp8, opus"'));
video.src = '/tiny.webm';
video.play().catch(error => report('rejected ' + error.name));
</script>"""


class MediaServer(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        url = urlsplit(self.path)
        if url.path == "/report":
            self.server.results.append(parse_qs(url.query)["result"][0])
            self.server.changed.set()
            self.send_response(204)
            self.end_headers()
            return
        body, kind = {"/": (PAGE, "text/html"), "/tiny.webm": (CLIP, "video/webm")}.get(
            url.path, (None, None))
        if body is None:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class MediaTest(NativeBrowserTest):
    def test_webm_plays(self):
        server = self.start_server(MediaServer)
        server.results, server.changed = [], threading.Event()
        browser = self.launch(["oriongtk", self.origin + "/"])
        self.wait_until(lambda: any(r.startswith("playing") for r in server.results)
                        or any(r.startswith(("error", "rejected")) for r in server.results),
                        f"video did not play or fail: {server.results}")
        self.assertIsNone(browser.poll())
        self.assertIn("webm probably", server.results)
        self.assertIn("playing 64x48", server.results)


if __name__ == "__main__":
    unittest.main()
