"""Run python3 app/src/test/media_test.py with native oriongtk on a desktop.

Fedora's WebKitGTK only recommends the GStreamer demuxers, decoders, parsers and audio
sinks. Without them, a page with a video element hangs instead of reporting an
error. The RPM requires them, so an installed browser must play WebM.
"""

import unittest
from http.server import BaseHTTPRequestHandler
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from native_browser import NativeBrowserTest


MEDIA = Path(__file__).parent / "media"
CLIP = (MEDIA / "tiny.webm").read_bytes()
STREAM = (MEDIA / "tiny-opus.webm").read_bytes()
PAGE = b"""<!doctype html><title>Media</title><video muted></video><script type="module">
const video = document.querySelector('video');
const report = result => fetch('/report?result=' + encodeURIComponent(result));
video.addEventListener('timeupdate', () => {
    if (video.currentTime > 0.2) report('playing ' + video.videoWidth + 'x' + video.videoHeight);
}, {once: false});
video.addEventListener('error', () => report('error ' + video.error.code));
await report('webm ' + video.canPlayType('video/webm; codecs="vp8, opus"'));
video.src = '/tiny.webm';
video.play().catch(error => report('rejected ' + error.name));
</script>"""
# Streaming sites feed video through Media Source Extensions and pick a
# format from isTypeSupported(). Its Opus and AAC parsers are only recommended.
MSE_PAGE = b"""<!doctype html><title>Stream</title><video muted></video><script type="module">
const video = document.querySelector('video');
const report = result => fetch('/report?result=' + encodeURIComponent(result));
if (!window.MediaSource) {
    await report('error MediaSource unavailable');
    throw new Error('MediaSource unavailable');
}
for (const type of ['audio/webm; codecs="opus"', 'audio/mp4; codecs="mp4a.40.2"'])
    await report(type + ' ' + MediaSource.isTypeSupported(type));
video.addEventListener('timeupdate', () => {
    if (video.currentTime > 0.2) report('playing ' + video.videoWidth + 'x' + video.videoHeight);
});
video.addEventListener('error', () => report('error ' + video.error.code));
const source = new MediaSource();
source.addEventListener('sourceopen', async () => {
    try {
        const buffer = source.addSourceBuffer('video/webm; codecs="vp8, opus"');
        buffer.addEventListener('updateend', () => source.endOfStream(), {once: true});
        buffer.appendBuffer(await (await fetch('/tiny-opus.webm')).arrayBuffer());
    } catch (error) {
        report('rejected ' + error.name);
    }
});
video.src = URL.createObjectURL(source);
video.play().catch(error => report('rejected ' + error.name));
</script>"""


class MediaServer(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        url = urlsplit(self.path)
        if url.path == "/report":
            self.server.results.append(parse_qs(url.query)["result"][0])
            self.send_response(204)
            self.end_headers()
            return
        body, kind = {
            "/": (PAGE, "text/html"),
            "/mse": (MSE_PAGE, "text/html"),
            "/tiny.webm": (CLIP, "video/webm"),
            "/tiny-opus.webm": (STREAM, "video/webm"),
        }.get(url.path, (None, None))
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
    def play(self, path):
        server = self.start_server(MediaServer)
        server.results = []
        browser = self.launch(["oriongtk", self.origin + path])
        self.wait_until(lambda: any(r.startswith("playing") for r in server.results)
                        or any(r.startswith(("error", "rejected")) for r in server.results),
                        f"video did not play or fail: {server.results}")
        self.assertIsNone(browser.poll())
        return server.results

    def test_webm_plays(self):
        results = self.play("/")
        self.assertIn("webm probably", results)
        self.assertIn("playing 64x48", results)

    def test_media_source_stream_plays(self):
        results = self.play("/mse")
        self.assertIn('audio/webm; codecs="opus" true', results)
        self.assertIn('audio/mp4; codecs="mp4a.40.2" true', results)
        self.assertIn("playing 64x48", results)


if __name__ == "__main__":
    unittest.main()
