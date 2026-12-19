"""Run with python3 app/src/test/private_browsing_test.py in a desktop session.

Requires an installed native oriongtk, dbus-daemon and gdbus. The test uses
its own session bus and home directory so an existing browser can stay open.
"""

import queue
import sqlite3
import unittest
from contextlib import closing
from http.server import BaseHTTPRequestHandler

from native_browser import NativeBrowserTest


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
                const child = window.open("/private/reopened", "child");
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
            document.title = mode + " session marker";
            const oldStorage = localStorage.getItem("marker") || "empty";
            const oldCookie = document.cookie || "empty";
            if (step === "write") {
                localStorage.setItem("marker", mode);
                document.cookie = "marker=" + mode + "; path=/";
            }
            addEventListener("pageshow", () => {
                fetch("/observed" + location.pathname + "/" + oldStorage + "/" + oldCookie);
            });
        </script>""")


class PrivateBrowsingTest(NativeBrowserTest):
    def setUp(self):
        super().setUp()
        server = self.start_server(StoragePage)
        self.observations = server.observations = queue.Queue()
        self.submissions = server.submissions = []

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
        self.wait_until(lambda: window not in self.windows(), f"Private window {window} did not close")

    def new_selected_private_tab(self, window):
        self.activate(window, "new-tab")
        with closing(sqlite3.connect(self.database)) as db:
            def selected_tab():
                return db.execute("""
                    SELECT selected_tab_id FROM windows WHERE is_private AND num_tabs = 2
                    AND selected_tab_id = (SELECT MAX(id) FROM tabs)
                """).fetchone()

            self.wait_until(selected_tab, "New private tab was not selected")
            return selected_tab()[0]

    def test_private_navigation_and_undo(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        private = self.open_private("write", "empty")
        self.new_selected_private_tab(private)
        self.activate(private, "open-uri-in-current-tab", self.origin + "/private/first")
        self.expect_storage("private/first", "private")
        self.activate(private, "open-uri-in-current-tab", self.origin + "/private/second")
        self.expect_storage("private/second", "private")
        self.activate(private, "back")
        self.expect_storage("private/first", "private")
        self.activate(private, "forward")
        self.expect_storage("private/second", "private")

        # The persistent tab rows expose only layout and selection.
        with closing(sqlite3.connect(self.database)) as db:
            def tabs():
                return db.execute("""
                    SELECT t.id, t.id = w.selected_tab_id, t.uri FROM tabs t
                    JOIN windows w ON t.window_id = w.id WHERE w.is_private
                    ORDER BY t.seq_num
                """).fetchall()

            self.wait_until(lambda: len(tabs()) == 2 and tabs()[1][1], "Second tab was not selected")
            self.assertEqual([uri for _, _, uri in tabs()], ["orion://newtab/"] * 2)
            self.activate(private, "close-current-tab")
            self.wait_until(lambda: len(tabs()) == 1, "Private tab did not close")
            self.assert_profile_excludes(self.origin + "/private/", "private session marker")
            self.activate(private, "undo-tab-close")
            self.wait_until(lambda: len(tabs()) == 2, "Undo did not restore the private tab")
            if not tabs()[1][1]:
                self.activate(private, "show-next-tab")
            self.expect_storage("private/second", "private")
            self.activate(private, "back")
            self.expect_storage("private/first", "private")
        self.close_private(private)
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

    def test_tab_group_switch_keeps_private_and_regular_sessions_separate(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        private = self.open_private("write", "empty")
        with closing(sqlite3.connect(self.database)) as db:
            regular_id, = db.execute("SELECT id FROM windows WHERE NOT is_private AND has_ui_window").fetchone()
            self.activate(private, "go-to-next-tab-group")
            self.activate(private, "open-window", regular_id)
            self.activate(private, "new-tab")

            def tab_counts():
                return db.execute("SELECT is_private, num_tabs FROM windows WHERE has_ui_window ORDER BY is_private").fetchall()

            self.wait_until(lambda: sum(n for _, n in tab_counts()) == 3, "New tab did not open")
            self.assertEqual(tab_counts(), [(0, 1), (1, 2)])
        self.activate(private, "open-uri-in-current-tab", self.origin + "/private/read")
        self.expect_storage("private/read", "private")
        self.close_private(private)
        self.activate(self.regular, "open-uri-in-current-tab", self.origin + "/regular/read")
        self.expect_storage("regular/read", "regular")
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

    def test_new_and_duplicate_windows_keep_private_mode(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        private = self.open_private("write", "empty")
        with closing(sqlite3.connect(self.database)) as db:
            private_id, = db.execute("SELECT id FROM windows WHERE is_private").fetchone()
        for action in ("new-window", "new-focus-window", "duplicate-window"):
            with self.subTest(action=action):
                self.activate(private, action, private_id if action == "duplicate-window" else None)
                self.wait_until(lambda: len(self.windows()) == 3, f"{action} did not open a window")
                other, = self.windows() - {self.regular, private}
                if action == "duplicate-window":
                    self.expect_storage("private/write", "private")
                self.activate(other, "open-uri-in-current-tab", self.origin + "/private/read")
                self.expect_storage("private/read", "private")
                self.close_private(other)
        self.close_private(private)
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

    def test_new_window_for_private_tab_and_blocked_popup(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        self.set_setting("websites::popup_windows_default_setting_for_all_websites", "2")
        private = self.open_private("write", "empty")
        tab_id = self.new_selected_private_tab(private)
        self.activate(private, "move-tab-to-new-window", tab_id)
        self.wait_until(lambda: len(self.windows()) == 3, "Private tab did not detach")
        moved, = self.windows() - {self.regular, private}
        self.activate(moved, "open-uri-in-current-tab", self.origin + "/private/detached")
        self.expect_storage("private/detached", "private")
        self.close_private(private)

        self.activate(moved, "open-uri-in-new-window", self.origin + "/private/link")
        self.expect_storage("private/link", "private")
        linked, = self.windows() - {self.regular, moved}
        self.close_private(linked)

        self.activate(moved, "open-uri-in-current-tab", self.origin + "/private/block")
        self.assertEqual(self.observations.get(timeout=15), "blocked")
        self.activate(moved, "show-blocked-popups")
        self.expect_storage("private/reopened", "private")
        popup, = self.windows() - {self.regular, moved}
        self.close_private(moved)
        self.close_private(popup)
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

    def test_restore_private_window_on_start_page(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        self.set_setting("general::app_opens_with", "3")  # All windows from last session
        self.set_setting("general::show_warning_before_quitting", "false", "boolean")
        private = self.open_private("write", "empty")
        self.activate(private, "open-uri-in-new-tab", self.origin + "/private/second")
        self.expect_storage("private/second", "private")
        self.activate(self.regular, "quit-orion")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

        browser = self.launch(["oriongtk"])
        # Local storage persists across processes. The cookie is session-only.
        self.assertEqual(self.observations.get(timeout=45), "regular/write/regular/empty")
        self.wait_until(lambda: len(self.windows()) == 2, "Expected both windows to reopen")
        with closing(sqlite3.connect(self.database)) as db:
            rows = db.execute("""
                SELECT t.uri, length(t.session_state), t.id = w.selected_tab_id FROM tabs t
                JOIN windows w ON t.window_id = w.id WHERE w.is_private
            """).fetchall()
            self.assertEqual(len(rows), 1)
            uri, size, selected = rows[0]
            self.assertEqual(uri, "orion://newtab/")
            self.assertFalse(size)
            self.assertTrue(selected)
        self.activate(next(iter(self.windows())), "quit-orion")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assertTrue(self.observations.empty(), "Relaunch revisited a private page")
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

    def test_last_private_window_ends_session(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()

        first = self.open_private("write", "empty")
        second = self.open_private("shared", "private")
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")
        self.close_private(first)
        self.close_private(second)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")
        fresh = self.open_private("fresh", "empty")
        self.close_private(fresh)

        self.activate(self.regular, "open-uri-in-current-tab", self.origin + "/regular/read")
        self.expect_storage("regular/read", "regular")
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

        with closing(sqlite3.connect(self.database.as_uri() + "?mode=ro", uri=True)) as db:
            history = [row[0] for row in db.execute("SELECT address FROM history_entries")]
            self.assertIn(self.origin + "/regular/write", history)
            self.assertFalse(any("/private/" in url for url in history), history)
            self.assertIsNone(db.execute("SELECT id FROM windows WHERE is_private").fetchone())

    def test_private_profile_reopens_while_regular_profile_stays_open(self):
        browser = self.launch(["oriongtk", self.origin + "/regular/write"])
        self.expect_storage("regular/write", "empty")
        self.regular, = self.windows()
        with closing(sqlite3.connect(self.database)) as db:
            profile = db.execute("""
                INSERT INTO profiles(name,icon_name,keyboard_shortcut,seq_num,is_test)
                VALUES('Second','window-flat-symbolic','',2,0)
            """).lastrowid
            db.executemany("INSERT INTO settings(profile_id, key, value, type) VALUES(?, ?, ?, ?)", [
                (profile, "settings::general::app_opens_with", "2", "integer"),
                (profile, "settings::general::show_warning_before_quitting", "false", "boolean"),
            ])
            db.commit()

        def open_profile():
            self.activate(self.regular, "change-profile", profile)
            self.wait_until(lambda: len(self.windows()) == 2, "Second profile did not open")
            window, = self.windows() - {self.regular}
            return window

        private = open_profile()
        self.activate(private, "open-uri-in-current-tab", self.origin + "/private/write")
        self.expect_storage("private/write", "empty")
        with closing(sqlite3.connect(self.database)) as db:
            db.execute("UPDATE settings SET value='3' WHERE profile_id=? AND key='settings::general::app_opens_with'",
                       (profile,))
            db.commit()
        self.activate(private, "quit-orion")
        self.wait_until(lambda: self.windows() == {self.regular}, "Second profile did not close")
        fresh = open_profile()
        self.activate(fresh, "open-uri-in-current-tab", self.origin + "/private/fresh")
        self.expect_storage("private/fresh", "empty")
        self.close_private(fresh)
        self.activate(self.regular, "open-uri-in-current-tab", self.origin + "/regular/read")
        self.expect_storage("regular/read", "regular")
        self.activate(self.regular, "close-current-window")
        self.assertEqual(browser.wait(timeout=45), 0)
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")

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
        self.assert_profile_excludes(self.origin + "/private/", "private session marker")


if __name__ == "__main__":
    unittest.main()
