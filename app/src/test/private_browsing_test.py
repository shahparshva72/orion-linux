"""Run with python3 app/src/test/private_browsing_test.py in a desktop session.

Requires an installed native oriongtk, dbus-daemon and gdbus. The test uses
its own session bus and home directory so an existing browser can stay open.
"""

import os
import queue
import sqlite3
import subprocess
import tempfile
import threading
import time
import unittest
import xml.etree.ElementTree as ET
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class StoragePage(BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.submissions.append((self.path, body, self.headers["User-Agent"]))
        self.send_response(303)
        self.send_header("Location", "/private/receipt")
        self.end_headers()

    def do_GET(self):
        if self.path.startswith("/observed/") or self.path == "/favicon.ico":
            self.send_response(204)
            self.end_headers()
            if self.path != "/favicon.ico":
                self.server.observations.put(self.path.removeprefix("/observed/"))
            return

        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if self.path == "/private/block":
            self.wfile.write(b"""<!doctype html><script>
                const child = window.open("/observed/unexpected", "child");
                const timer = setInterval(() => {
                    if (!child || child.closed) {
                        clearInterval(timer);
                        fetch("/observed/blocked");
                    }
                }, 25);
            </script>""")
            return

        if self.path == "/private/form":
            self.wfile.write(b"""<!doctype html>
                <form method="post" target="child" action="/private/submit">
                    <input name="choice" value="orion test">
                </form>
                <script>document.forms[0].submit()</script>""")
            return

        self.wfile.write(b"""<!doctype html><script>
            const [, mode, step] = location.pathname.split("/");
            const oldStorage = localStorage.getItem("marker") || "empty";
            const oldCookie = document.cookie || "empty";
            if (step === "write") {
                localStorage.setItem("marker", mode);
                document.cookie = "marker=" + mode + "; path=/";
            }
            fetch("/observed" + location.pathname + "/" + oldStorage + "/" + oldCookie);
        </script>""")


class PrivateBrowsingTest(unittest.TestCase):
    def setUp(self):
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        self.env = dict(os.environ, HOME=home.name, GSETTINGS_BACKEND="memory")
        self.env.setdefault("XAUTHORITY", str(Path.home() / ".Xauthority"))
        for name in ("XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"):
            self.env.pop(name, None)
        self.database = Path(home.name) / ".local/share/oriongtk/profiles.db"

        bus = self.launch(["dbus-daemon", "--session", "--nofork", "--print-address=1"],
                          stdout=subprocess.PIPE, text=True)
        with bus.stdout:
            self.env["DBUS_SESSION_BUS_ADDRESS"] = bus.stdout.readline().strip()
        self.assertTrue(self.env["DBUS_SESSION_BUS_ADDRESS"])

        server = ThreadingHTTPServer(("127.0.0.1", 0), StoragePage)
        self.addCleanup(server.server_close)
        self.observations = server.observations = queue.Queue()
        self.submissions = server.submissions = []
        self.origin = f"http://127.0.0.1:{server.server_port}"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.shutdown)

    def launch(self, command, **options):
        process = subprocess.Popen(command, env=self.env, **options)
        self.addCleanup(process.wait, timeout=10)
        self.addCleanup(process.terminate)
        return process

    def gdbus(self, command, path="", *args):
        return subprocess.check_output([
            "gdbus", command, "--session", "--dest", "com.kagi.Orion.native",
            "--object-path", "/com/kagi/Orion/native/window" + path, *args,
        ], text=True, env=self.env, timeout=10)

    def activate(self, window, action, uri=None):
        params = f"[<'{uri}'>]" if uri else "[]"
        self.gdbus("call", "/" + window, "--method", "org.gtk.Actions.Activate",
                   action, params, "{}")

    def windows(self):
        tree = ET.fromstring(self.gdbus("introspect", "", "--xml"))
        return {node.attrib["name"] for node in tree.findall("node")}

    def expect_storage(self, path, value):
        cookie = "marker=" + value if value != "empty" else "empty"
        try:
            actual = self.observations.get(timeout=45)
        except queue.Empty:
            self.fail(f"No storage report for {path}")
        self.assertEqual(actual, f"{path}/{value}/{cookie}")

    def open_private(self, step, expected):
        before = self.windows()
        path = "private/" + step
        self.activate(self.regular, "open-uri-in-new-private-window", self.origin + "/" + path)
        self.expect_storage(path, expected)
        window, = self.windows() - before
        return window

    def close_private(self, window):
        self.activate(window, "close-current-window")
        deadline = time.monotonic() + 10
        while window in self.windows():
            if time.monotonic() > deadline:
                self.fail(f"Private window {window} did not close")
            time.sleep(0.05)

    def test_last_private_window_ends_session(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()

        first = self.open_private("write", "empty")
        second = self.open_private("shared", "private")
        self.close_private(first)
        self.close_private(second)
        fresh = self.open_private("fresh", "empty")
        self.close_private(fresh)

        self.activate(self.regular, "open-uri-in-current-tab", self.origin + "/regular/read")
        self.expect_storage("regular/read", "regular")
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)

        with closing(sqlite3.connect(self.database.as_uri() + "?mode=ro", uri=True)) as db:
            history = [row[0] for row in db.execute("SELECT address FROM history_entries")]
            self.assertIn(self.origin + "/regular/write", history)
            self.assertFalse(any("/private/" in url for url in history), history)
            self.assertIsNone(db.execute("SELECT id FROM windows WHERE is_private").fetchone())

    def test_blocked_popup_name_can_be_reused_for_post_with_user_agent_override(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()

        # Block popups and choose Firefox for this origin in the disposable profile.
        site = "settings::website::specific::" + self.origin.removeprefix("http://")
        with closing(sqlite3.connect(self.database)) as db:
            db.executemany("""
                INSERT OR REPLACE INTO settings(profile_id, key, value, type)
                SELECT id, ?, ?, 'integer' FROM profiles WHERE is_default
            """, [(site + "::popup_windows_default_setting", "2"), (site + "::user_agent", "4")])
            db.commit()

        opener = self.open_private("write", "empty")
        self.activate(opener, "open-uri-in-current-tab", self.origin + "/private/block")
        try:
            self.assertEqual(self.observations.get(timeout=15), "blocked")
        except queue.Empty:
            self.fail("The blocked popup kept its named window open")
        self.assertEqual(self.windows(), {self.regular, opener})

        # Retry from the same opener using the previously blocked target name.
        with closing(sqlite3.connect(self.database)) as db:
            db.execute("UPDATE settings SET value='1' WHERE key=?",
                       (site + "::popup_windows_default_setting",))
            db.commit()
        self.activate(opener, "open-uri-in-current-tab", self.origin + "/private/form")
        self.expect_storage("private/receipt", "private")
        popup, = self.windows() - {self.regular, opener}
        self.close_private(opener)
        self.close_private(popup)
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assertEqual(len(self.submissions), 1)
        path, body, user_agent = self.submissions[0]
        self.assertEqual(path, "/private/submit")
        self.assertEqual(body, b"choice=orion+test")
        self.assertIn("Firefox/", user_agent)


if __name__ == "__main__":
    unittest.main()
