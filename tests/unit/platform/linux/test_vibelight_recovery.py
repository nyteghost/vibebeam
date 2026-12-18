# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.machinery
import importlib.util
import pathlib
import subprocess
import unittest
from unittest.mock import patch, MagicMock

SOURCE = pathlib.Path(__file__).resolve().parents[4] / "packaging/linux/vibelight-recover"
loader = importlib.machinery.SourceFileLoader("recovery", str(SOURCE))
spec = importlib.util.spec_from_loader(loader.name, loader)
r = importlib.util.module_from_spec(spec)
loader.exec_module(r)


class RecoveryTests(unittest.TestCase):
    def test_status_states_and_unknown(self):
        for load, state, expected in [
            ("loaded", "active", 0), ("loaded", "inactive", 10),
            ("loaded", "failed", 10), ("loaded", "deactivating", 11),
            ("masked", "inactive", 12), ("not-found", "inactive", 12),
            ("loaded", "unexpected", 12),
        ]:
            with self.subTest(load=load, state=state), patch.object(r.subprocess, "run") as run:
                run.return_value.stdout = f"LoadState={load}\nActiveState={state}\n"
                self.assertEqual(r.unit_state(r.CONTROLLER), expected)
                self.assertEqual(run.call_args.args[0][-1], r.CONTROLLER)
                self.assertEqual(run.call_args.kwargs["timeout"], 4)

    def test_status_precedence(self):
        for states, expected in [((0, 0), 0), ((0, 10), 10),
                                 ((10, 11), 11), ((12, 11), 12)]:
            with patch.object(r, "unit_state", side_effect=states):
                self.assertEqual(r.status(), expected)

    def test_read_only_and_rejected_commands(self):
        with patch.object(r.os, "geteuid", return_value=1000), \
             patch.object(r, "status", return_value=10), \
             patch.object(r.subprocess, "run") as run:
            self.assertEqual(r.dispatch([], "vibelight-status"), 10)
            for command in ["", "vibelight-recover; id", "systemctl restart sshd",
                            "vibelight-recover extra", "vibelight-status\n"]:
                self.assertEqual(r.dispatch([], command), 126)
            self.assertEqual(r.dispatch(["--restart"], ""), 126)
            run.assert_not_called()

    def test_sudo_is_fixed(self):
        with patch.object(r.os, "geteuid", return_value=1000), \
             patch.object(r.subprocess, "run") as run:
            run.return_value.returncode = 0
            self.assertEqual(r.dispatch([], "vibelight-recover"), 0)
            self.assertEqual(run.call_args.args[0],
                ["/usr/bin/sudo", "-n", "--", r.HELPER, "--restart"])
            self.assertEqual(run.call_args.kwargs["timeout"], 75)

    def test_restart_guards_and_exact_target(self):
        info = MagicMock(st_mode=0o100600, st_uid=0, st_nlink=1)
        with patch.object(r.os, "geteuid", return_value=0), \
             patch.object(r.os, "open", return_value=7), \
             patch.object(r.os, "fstat", return_value=info), \
             patch.object(r.os, "close"), patch.object(r.fcntl, "flock"), \
             patch.object(r, "status") as status, patch.object(r.subprocess, "run") as run:
            for value in (11, 12):
                status.return_value = value
                self.assertEqual(r.restart_controller(), value)
            run.assert_not_called()
            status.return_value = 10
            run.return_value.returncode = 0
            self.assertEqual(r.restart_controller(), 0)
            self.assertEqual(run.call_args.args[0],
                ["/usr/bin/systemctl", "restart", r.CONTROLLER])
            run.side_effect = subprocess.TimeoutExpired("systemctl", 65)
            self.assertEqual(r.restart_controller(), 12)
            self.assertEqual(run.call_count, 2)

    def test_lock_contention_and_unsafe_file(self):
        info = MagicMock(st_mode=0o100600, st_uid=0, st_nlink=1)
        with patch.object(r.os, "geteuid", return_value=0), \
             patch.object(r.os, "open", return_value=7), \
             patch.object(r.os, "fstat", return_value=info), \
             patch.object(r.os, "close"), \
             patch.object(r.fcntl, "flock", side_effect=BlockingIOError), \
             patch.object(r.subprocess, "run") as run:
            self.assertEqual(r.restart_controller(), 11)
            info.st_uid = 1000
            self.assertEqual(r.restart_controller(), 12)
            run.assert_not_called()

    def test_root_without_exact_argument_rejected(self):
        with patch.object(r.os, "geteuid", return_value=0), \
             patch.object(r.subprocess, "run") as run:
            self.assertEqual(r.dispatch([], "vibelight-recover"), 126)
            self.assertEqual(r.dispatch(["--restart", "sshd"], ""), 126)
            run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
