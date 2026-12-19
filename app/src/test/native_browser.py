"""Isolate an installed native Orion on a temporary session bus and profile."""

import os
import sqlite3
import subprocess
import tempfile
import threading
import time
import unittest
import xml.etree.ElementTree as ET
from contextlib import closing
from http.server import ThreadingHTTPServer
from pathlib import Path


class NativeBrowserTest(unittest.TestCase):
    def setUp(self):
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        self.env = dict(os.environ, HOME=home.name, GSETTINGS_BACKEND="memory")
        self.env.setdefault("XAUTHORITY", str(Path.home() / ".Xauthority"))
        for name in ("XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"):
            self.env.pop(name, None)
        self.home = Path(home.name)
        self.database = self.home / ".local/share/oriongtk/profiles.db"

        bus = self.launch(["dbus-daemon", "--session", "--nofork", "--print-address=1"],
                          stdout=subprocess.PIPE, text=True)
        with bus.stdout:
            self.env["DBUS_SESSION_BUS_ADDRESS"] = bus.stdout.readline().strip()
        self.assertTrue(self.env["DBUS_SESSION_BUS_ADDRESS"])

    def start_server(self, handler):
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.addCleanup(server.server_close)
        self.origin = f"http://127.0.0.1:{server.server_port}"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.shutdown)
        return server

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

    def activate(self, window, action, value=None):
        if isinstance(value, int):
            params = f"[<int64 {value}>]"
        else:
            params = f"[<'{value}'>]" if value else "[]"
        self.gdbus("call", "/" + window, "--method", "org.gtk.Actions.Activate",
                   action, params, "{}")

    def windows(self):
        tree = ET.fromstring(self.gdbus("introspect", "", "--xml"))
        return {node.attrib["name"] for node in tree.findall("node")}

    def set_setting(self, key, value, kind="integer"):
        with closing(sqlite3.connect(self.database)) as db:
            db.execute("""
                INSERT OR REPLACE INTO settings(profile_id, key, value, type)
                SELECT id, ?, ?, ? FROM profiles WHERE is_default=1
            """, ("settings::" + key, value, kind))
            db.commit()

    def wait_until(self, condition, message):
        deadline = time.monotonic() + 15
        while not condition():
            if time.monotonic() >= deadline:
                self.fail(message)
            time.sleep(0.05)

    def assert_profile_excludes(self, *markers):
        # A transient write can leave page data in the WAL after deleting a row.
        self.assertTrue(self.database.is_file())
        for path in self.database.parent.glob(self.database.name + "*"):
            data = path.read_bytes()
            for marker in markers:
                self.assertEqual(data.find(marker.encode()), -1, (path.name, marker))
