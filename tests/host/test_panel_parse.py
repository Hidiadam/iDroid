# SPDX-License-Identifier: GPL-3.0-or-later
"""Check that panel.py reads its whole command line before it opens the panel link."""
import sys
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import panel  # noqa: E402


class ParseTest(unittest.TestCase):
    def test_each_command_becomes_the_action_it_names(self):
        self.assertEqual(panel.parse(["shot", "out.png"]), [("shot", "out.png")])
        self.assertEqual(panel.parse(["tap", "0.5", "0.25"]), [("tap", 0.5, 0.25)])
        self.assertEqual(panel.parse(["swipe", "0.5", "0.98", "0.5", "0.4"]),
                         [("swipe", 0.5, 0.98, 0.5, 0.4, 0.3)])
        self.assertEqual(panel.parse(["swipe", "0.5", "0.98", "0.5", "0.4", "0.2"]),
                         [("swipe", 0.5, 0.98, 0.5, 0.4, 0.2)])
        self.assertEqual(panel.parse(["wake"]), [("wake",)])
        self.assertEqual(panel.parse(["key", "power"]), [("key", "power")])
        self.assertEqual(panel.parse(["crown", "200"]), [("crown", 200.0)])
        self.assertEqual(panel.parse(["watch", "/tmp"]), [("watch", "/tmp", 10.0)])
        self.assertEqual(panel.parse(["watch", "/tmp", "3"]), [("watch", "/tmp", 3.0)])
        self.assertEqual(panel.parse(["rec", "save", "/tmp", "5"]), [("rec",), ("save", "/tmp", 5)])
        self.assertEqual(panel.parse(["sleep", "1.5"]), [("sleep", 1.5)])
        self.assertEqual(panel.parse(["tap", "0.1", "0.1", "shot", "a.png"]),
                         [("tap", 0.1, 0.1), ("shot", "a.png")])

    def test_a_position_off_the_panel_is_refused(self):
        for argv in (["tap", "2", "0.5"], ["tap", "-0.1", "0.5"],
                     ["swipe", "0", "0", "1.2", "1"], ["tap", "nan", "0.5"]):
            with self.subTest(argv=argv):
                with self.assertRaises(SystemExit) as caught:
                    panel.parse(list(argv))
                self.assertEqual(caught.exception.code, panel.__doc__)

    def test_a_duration_that_cannot_run_is_refused(self):
        for argv in (["swipe", "0", "0", "1", "1", "0"],
                     ["swipe", "0", "0", "1", "1", "-1"],
                     ["sleep", "-1"], ["sleep", "nan"],
                     ["watch", "/tmp", "1.2.3"], ["watch", "/nonexistent-idroid-dir", "1.2.3"]):
            with self.subTest(argv=argv):
                with self.assertRaises(SystemExit) as caught:
                    panel.parse(list(argv))
                self.assertEqual(caught.exception.code, panel.__doc__)

    def test_a_directory_the_command_writes_into_must_be_one(self):
        for argv in (["watch", "/nonexistent-idroid-dir"],
                     ["save", "/nonexistent-idroid-dir"],
                     ["rec", "save", "/nonexistent-idroid-dir", "5"]):
            with self.subTest(argv=argv):
                with self.assertRaises(SystemExit) as caught:
                    panel.parse(list(argv))
                self.assertIn("not a directory", str(caught.exception.code))

    def test_a_command_line_that_cannot_run_never_opens_the_link(self):
        for argv in (["tap"], ["tap", "0.5"], ["tap", "x", "0.5"], ["tap", "2", "0.5"],
                     ["swipe", "0", "0", "1"], ["swipe", "0", "0", "1", "1", "abc"],
                     ["swipe", "0", "0", "1", "1", "0"], ["key", "nope"], ["key"],
                     ["crown"], ["watch"], ["watch", "/nonexistent-idroid-dir"],
                     ["save"], ["save", "/tmp", "0"], ["sleep"], ["sleep", "x"],
                     ["watch", "/tmp", "1.2.3"],
                     ["sleep", "-1"], ["nonsense"]):
            with self.subTest(argv=argv), patch.object(panel.socket, "create_connection") as connect:
                with self.assertRaises(SystemExit) as caught:
                    panel.main(list(argv))
                code = caught.exception.code
                self.assertTrue(code == panel.__doc__ or str(code).endswith(": not a directory"), code)
                connect.assert_not_called()

    def test_a_good_command_line_still_reaches_the_panel(self):
        sent = []

        class Sock:
            def setsockopt(self, *args):
                pass

            def sendall(self, data):
                sent.append(data)

            def shutdown(self, how):
                pass

            def close(self):
                pass

        with patch.object(panel.socket, "create_connection", return_value=Sock()), \
             patch.object(panel, "Frames") as frames, patch.object(panel.time, "sleep"):
            frames.return_value.cond = threading.Condition()
            panel.main(["tap", "0.5", "0.25"])
        self.assertEqual(len(sent), 2)


if __name__ == "__main__":
    unittest.main()
