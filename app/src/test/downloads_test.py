"""Run python3 app/src/test/downloads_test.py with native oriongtk on a desktop.

The browser uses a disposable home directory, session bus and local HTTP server.
"""

import gzip
import sqlite3
import threading
import time
import unittest
from contextlib import closing
from http.server import BaseHTTPRequestHandler

from native_browser import NativeBrowserTest


DOWNLOADING, FINISHED, FAILED, CANCELLED, CANCELLING = 0, 1, 3, 4, 5
BODY = b"Orion download\n" * 8192


class AttachmentServer(BaseHTTPRequestHandler):
    def do_POST(self):
        self.server.forms.append(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/form-export":
            self.server.requests.append(self.path)
            self.send_response(303)
            self.send_header("Location", "/export")
            self.end_headers()
            return
        self.attachment()

    def do_GET(self):
        if self.path in ("/download-link", "/download-redirect"):
            target = "/offline" if self.path == "/download-link" else "/redirect"
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            self.wfile.write(f"""<!doctype html><a href="{target}" download>Download</a>
                <script>document.querySelector('a').click()</script>""".encode())
            return
        if self.path == "/redirect":
            self.server.requests.append(self.path)
            self.send_response(302)
            self.send_header("Location", "/expired" if self.server.requests.count(self.path) == 1 else "/fresh")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if self.path == "/offline" and not self.server.finish.is_set():
            self.server.requests.append(self.path)
            return  # Close before sending any HTTP headers.
        if self.path in ("/", "/form", "/form-redirect", "/after-form"):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            if self.path in ("/form", "/form-redirect"):
                target = "/export" if self.path == "/form" else "/form-export"
                self.wfile.write(f"""<!doctype html>
                    <form method="post" action="{target}"><input name="format" value="plain text"></form>
                    <script>document.forms[0].submit()</script>""".encode())
                return
            self.wfile.write(b"<title>Ready</title>")
            self.server.ready.set()
            return
        if self.path == "/favicon.ico":
            self.send_response(204)
            self.end_headers()
            return

        self.attachment()

    def attachment(self):
        self.server.requests.append(self.path)
        attempt = self.server.requests.count(self.path)
        if self.path == "/slow" and attempt == 2 and self.server.hold_retry:
            self.server.retry_started.set()
            if not self.server.finish.wait(45):
                return
        if self.path in ("/once", "/expired") and attempt > 1:
            self.send_error(410)
            return

        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        name = "private-export.txt" if self.path.startswith("/private") else "notes.txt"
        self.send_header("Content-Disposition", f'attachment; filename="{name}"')
        self.send_header("Cache-Control", "no-store")
        data = BODY
        if self.path == "/compressed":
            data = gzip.compress(data)
            self.send_header("Content-Encoding", "gzip")
        if self.path != "/unknown":
            self.send_header("Content-Length", str(len(data)))
        self.end_headers()

        if self.path == "/short":
            self.wfile.write(data[:128])
            return
        if self.path in ("/slow", "/expired", "/export") and attempt == 1:
            self.wfile.write(data[:32768])
            if not self.server.finish.wait(45):
                return
            data = data[32768:]
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass  # The test can stop the transfer or kill Orion.


class DownloadsTest(NativeBrowserTest):
    def setUp(self):
        super().setUp()
        self.files = self.home / "Downloads"
        self.files.mkdir()
        (self.home / ".config").mkdir()
        (self.home / ".config/user-dirs.dirs").write_text('XDG_DOWNLOAD_DIR="$HOME/Downloads"\n')
        self.server = self.start_server(AttachmentServer)
        self.server.requests = []
        self.server.forms = []
        self.server.finish = threading.Event()
        self.server.hold_retry = False
        self.server.retry_started = threading.Event()
        self.server.ready = threading.Event()
        self.addCleanup(self.server.finish.set)
        self.start_browser()
        self.set_setting("general::file_download_location", "1")
        self.set_setting("general::remove_download_items_mode", "4")
        self.set_setting("general::show_warning_before_quitting", "false", "boolean")
        self.set_setting("websites::downloads_default_setting_for_all_websites", "3")

    def start_browser(self):
        self.server.ready.clear()
        self.browser = self.launch(["oriongtk", self.origin + "/"])
        self.assertTrue(self.server.ready.wait(45), "Orion did not load the test page")
        self.window, = self.windows()

    def quit_browser(self):
        self.activate(self.window, "quit-orion")
        self.assertEqual(self.browser.wait(timeout=45), 0)

    def wait_for_download(self, path, state):
        deadline = time.monotonic() + 15
        with closing(sqlite3.connect(self.database)) as db:
            db.row_factory = sqlite3.Row
            while True:
                rows = db.execute("SELECT * FROM downloads WHERE origin_uri = ?",
                                  (self.origin + path,)).fetchall()
                if not rows and state is None:
                    return
                if rows:
                    row, = rows
                    if row["operation_state"] == state and (state != DOWNLOADING or row["current_size"]):
                        return row
                if time.monotonic() >= deadline:
                    self.fail(f"Expected {path} state {state}, got {[dict(row) for row in rows]}")
                time.sleep(0.05)

    def download(self, path, state=FINISHED):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + path)
        return self.wait_for_download(path, state)

    def check_file(self, row):
        self.assertEqual(row["current_size"], len(BODY))
        self.assertEqual(row["total_size"], len(BODY))
        self.assertEqual(row["path"], str(self.files))
        self.assertTrue(row["file_identity"])
        self.assertEqual((self.files / row["name"]).read_bytes(), BODY)

    def test_original_response_and_sizes(self):
        paths = ["/once", "/unknown", "/compressed"]
        for path in paths:
            self.check_file(self.download(path))
        self.download("/short", FAILED)
        self.assertEqual(self.server.requests, paths + ["/short"])
        self.assertEqual(len(list(self.files.iterdir())), len(paths))

    def test_conflict_during_transfer(self):
        partial = self.files / "notes.txt.wkdownload"
        partial.write_bytes(b"earlier partial file")
        row = self.download("/slow", DOWNLOADING)
        # A stale Remove action must not delete an active transfer's record.
        self.activate(self.window, "remove-download-item", row["id"])
        original = self.files / "notes.txt"
        original.write_bytes(b"saved while downloading")
        self.server.finish.set()
        self.check_file(self.wait_for_download("/slow", FINISHED))
        self.assertEqual(original.read_bytes(), b"saved while downloading")
        self.assertEqual(partial.read_bytes(), b"earlier partial file")

    def test_exhausted_download_names(self):
        # All the usual suffixes are taken and the link only works once.
        names = ["notes.txt"] + [f"notes({i}).txt" for i in range(1, 99)]
        for name in names:
            (self.files / name).write_bytes(b"keep")
        row = self.download("/once")
        self.check_file(row)
        self.assertFalse(row["name"].startswith("."))
        self.assertEqual(self.server.requests, ["/once"])
        for name in names:
            self.assertEqual((self.files / name).read_bytes(), b"keep")

    def test_parallel_downloads(self):
        paths = [f"/file-{i}" for i in range(4)]
        for path in paths:
            self.activate(self.window, "open-uri-in-new-tab", self.origin + path)
        for path in paths:
            self.check_file(self.wait_for_download(path, FINISHED))
        self.assertEqual(len(list(self.files.iterdir())), len(paths))
        self.assertCountEqual(self.server.requests, paths)

    def test_correct_invalid_directory(self):
        self.set_setting("general::file_download_location", "3")
        self.set_setting("general::file_download_custom_path", str(self.home / "missing"), "text")
        download_id = self.download("/file", FAILED)["id"]
        self.assertEqual(list(self.files.iterdir()), [])
        self.set_setting("general::file_download_location", "1")
        self.activate(self.window, "resume-download", download_id)
        result = self.wait_for_download("/file", FINISHED)
        self.assertEqual(result["id"], download_id)
        self.check_file(result)

    def test_remove_only_successful_downloads(self):
        self.set_setting("general::remove_download_items_mode", "3")
        self.download("/slow", DOWNLOADING)
        self.server.finish.set()
        self.wait_for_download("/slow", None)
        self.assertEqual((self.files / "notes.txt").read_bytes(), BODY)
        self.download("/short", FAILED)
        self.assertEqual(list(self.files.iterdir()), [self.files / "notes.txt"])

    def test_one_day_cleanup_during_transfer(self):
        self.set_setting("general::remove_download_items_mode", "1")
        self.download("/old")
        self.quit_browser()
        # Age both rows as soon as Orion starts the second transfer. The first
        # cleanup timer can fire before a separate page loads and reports progress.
        with closing(sqlite3.connect(self.database)) as db:
            db.execute("""
                CREATE TRIGGER age_downloads AFTER INSERT ON downloads
                BEGIN UPDATE downloads SET timestamp = 1; END
            """)
        self.browser = self.launch(["oriongtk", self.origin + "/slow"])
        self.wait_for_download("/slow", DOWNLOADING)
        self.wait_for_download("/old", None)
        self.assertEqual(self.wait_for_download("/slow", DOWNLOADING)["timestamp"], 1)
        self.server.finish.set()
        self.check_file(self.wait_for_download("/slow", FINISHED))

    def test_form_download(self):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + "/form")
        self.wait_for_download("/export", DOWNLOADING)
        self.server.finish.set()
        self.check_file(self.wait_for_download("/export", FINISHED))
        self.assertEqual(self.server.requests, ["/export"])
        self.assertEqual(self.server.forms, [b"format=plain+text"])

    def test_stopped_form_cannot_restart_as_get(self):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + "/form")
        row = self.wait_for_download("/export", DOWNLOADING)
        self.assertFalse(row["is_get"])
        self.activate(self.window, "stop-download", row["id"])
        self.wait_for_download("/export", CANCELLED)
        self.activate(self.window, "resume-download", row["id"])
        # Let Orion process the action and shut down before checking the server.
        self.server.finish.set()
        self.server.ready.clear()
        self.activate(self.window, "open-uri-in-current-tab", self.origin + "/after-form")
        self.assertTrue(self.server.ready.wait(15))
        self.quit_browser()
        self.assertEqual(self.server.requests, ["/export"])
        self.assertEqual(self.server.forms, [b"format=plain+text"])
        self.wait_for_download("/export", CANCELLED)
        self.assertEqual(list(self.files.iterdir()), [])

    def test_stop_then_expired_restart(self):
        download_id = self.download("/expired", DOWNLOADING)["id"]
        self.activate(self.window, "stop-download", download_id)
        self.wait_for_download("/expired", CANCELLED)
        self.activate(self.window, "resume-download", download_id)
        self.assertEqual(self.wait_for_download("/expired", FAILED)["id"], download_id)
        self.assertEqual(self.server.requests, ["/expired", "/expired"])
        self.assertEqual(list(self.files.iterdir()), [])

    def test_restart_before_first_response(self):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + "/download-link")
        failed = self.wait_for_download("/offline", FAILED)
        self.assertIn("/offline", self.server.requests)
        self.assertTrue(failed["is_get"])
        self.assertEqual(list(self.files.iterdir()), [])
        self.server.finish.set()
        self.activate(self.window, "resume-download", failed["id"])
        result = self.wait_for_download("/offline", FINISHED)
        self.assertEqual(result["id"], failed["id"])
        self.assertEqual(result["name"], "notes.txt")
        self.check_file(result)

    def check_redirect_restart(self, start):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + start)
        row = self.wait_for_download("/redirect", DOWNLOADING)
        self.activate(self.window, "stop-download", row["id"])
        self.wait_for_download("/redirect", CANCELLED)
        self.activate(self.window, "resume-download", row["id"])
        self.check_file(self.wait_for_download("/redirect", FINISHED))
        self.assertEqual(self.server.requests, ["/redirect", "/expired", "/redirect", "/fresh"])

    def test_restart_redirected_download_link(self):
        self.check_redirect_restart("/download-redirect")

    def test_restart_redirected_navigation(self):
        self.check_redirect_restart("/redirect")

    def test_redirected_form_keeps_post_origin(self):
        self.activate(self.window, "open-uri-in-current-tab", self.origin + "/form-redirect")
        row = self.wait_for_download("/form-export", DOWNLOADING)
        self.assertFalse(row["is_get"])
        self.server.finish.set()
        self.check_file(self.wait_for_download("/form-export", FINISHED))
        self.assertEqual(self.server.requests, ["/form-export", "/export"])
        self.assertEqual(self.server.forms, [b"format=plain+text"])

    def test_restart_interrupted_download(self):
        self.server.hold_retry = True
        download_id = self.download("/slow", DOWNLOADING)["id"]
        self.browser.kill()
        self.browser.wait(timeout=10)
        self.start_browser()
        self.wait_for_download("/slow", FAILED)
        original = self.files / "notes.txt"
        original.write_bytes(b"keep me")
        self.activate(self.window, "resume-download", download_id)
        self.activate(self.window, "resume-download", download_id)
        self.assertTrue(self.server.retry_started.wait(15))
        with closing(sqlite3.connect(self.database)) as db:
            row = db.execute("SELECT operation_state, current_size, total_size FROM downloads WHERE id = ?",
                             (download_id,)).fetchone()
            self.assertEqual(row, (DOWNLOADING, 0, 0))
        self.server.finish.set()
        result = self.wait_for_download("/slow", FINISHED)
        self.assertEqual(result["id"], download_id)
        self.check_file(result)
        self.assertEqual(self.server.requests, ["/slow", "/slow"])
        self.assertEqual(original.read_bytes(), b"keep me")
        self.assertCountEqual(self.files.iterdir(), [original, self.files / result["name"]])

    def test_quit_during_download(self):
        download_id = self.download("/slow", DOWNLOADING)["id"]
        self.quit_browser()
        self.start_browser()
        self.wait_for_download("/slow", FAILED)
        self.activate(self.window, "resume-download", download_id)
        self.check_file(self.wait_for_download("/slow", FINISHED))
        self.assertEqual(list(self.files.iterdir()), [self.files / "notes.txt"])

    def test_private_downloads_end_with_last_private_window(self):
        def check_private_metadata():
            self.assert_profile_excludes(saved.name, self.origin + "/private", self.origin + "/slow")

        regular = self.download("/regular")
        self.server.ready.clear()
        self.activate(self.window, "open-uri-in-new-private-window", self.origin + "/")
        self.assertTrue(self.server.ready.wait(45))
        private, = self.windows() - {self.window}
        self.activate(private, "remove-download-item", regular["id"])
        self.activate(private, "open-uri-in-current-tab", self.origin + "/private")
        saved = self.files / "private-export.txt"
        self.wait_until(saved.exists, "Private download was not saved")
        self.wait_for_download("/private", None)
        check_private_metadata()

        self.activate(private, "open-uri-in-current-tab", self.origin + "/slow")
        self.wait_until(lambda: any(self.files.glob("*.wkdownload")), "Private transfer did not start")
        self.wait_for_download("/slow", None)
        self.activate(private, "close-current-window")
        self.wait_until(lambda: private not in self.windows() and not any(self.files.glob("*.wkdownload")),
                        "Closing the last private window left a transfer running")
        check_private_metadata()
        self.server.finish.set()
        self.quit_browser()
        check_private_metadata()
        self.check_file(self.wait_for_download("/regular", FINISHED))
        self.assertEqual(saved.read_bytes(), BODY)
        self.assertCountEqual(self.files.iterdir(), [saved, self.files / regular["name"]])
        self.assertEqual(self.server.requests, ["/regular", "/private", "/slow"])
        with closing(sqlite3.connect(self.database)) as db:
            self.assertEqual(db.execute("SELECT id FROM downloads").fetchall(), [(regular["id"],)])

    def test_download_as_first_private_navigation(self):
        saved = self.files / "private-export.txt"
        uri = self.origin + "/private-direct"
        self.activate(self.window, "open-uri-in-new-private-window", uri)
        self.wait_until(saved.exists, "Direct private download was not saved")
        self.assert_profile_excludes(saved.name, uri)
        self.quit_browser()
        self.assert_profile_excludes(saved.name, uri)
        self.assertEqual(self.server.requests, ["/private-direct"])
        self.assertEqual(saved.read_bytes(), BODY)

    def test_upgrade_without_request_or_file_metadata(self):
        finished = self.download("/first")
        stopping = self.download("/second")
        self.quit_browser()
        # Roll this disposable profile back to the previous downloads schema.
        migration = "0088.3e78c2d1-6c2b-473e-a3cd-6b20a4c126d0"
        with closing(sqlite3.connect(self.database)) as db:
            down, = db.execute("SELECT down FROM migrations WHERE id = ?", (migration,)).fetchone()
            db.executescript(down)
            columns = {row[1] for row in db.execute("PRAGMA table_info(downloads)")}
            self.assertTrue(columns.isdisjoint({"file_identity", "is_get"}))
            db.execute("DELETE FROM migrations WHERE id = ?", (migration,))
            db.execute("UPDATE downloads SET operation_state = ? WHERE id = ?", (CANCELLING, stopping["id"]))
            db.commit()
        self.start_browser()
        self.assertFalse(self.wait_for_download("/first", FINISHED)["file_identity"])
        self.assertFalse(self.wait_for_download("/second", CANCELLED)["is_get"])
        self.activate(self.window, "resume-download", stopping["id"])
        self.check_file(self.download("/third"))
        self.assertEqual(self.server.requests, ["/first", "/second", "/third"])
        self.assertEqual((self.files / finished["name"]).read_bytes(), BODY)
        with closing(sqlite3.connect(self.database)) as db:
            self.assertEqual(db.execute("PRAGMA integrity_check").fetchone(), ("ok",))


if __name__ == "__main__":
    unittest.main()
