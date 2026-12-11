"""The staged re-exec guard: a process started with NX2A_STAGED_TREE must never re-exec again
(the 2026-12-01 on-device loop: the cleanup popped the guard variable, every round re-exec'd,
one staged tree leaked per round)."""
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from porter.phone_cli import _clean_staged_tree  # noqa: E402


class StagedTreeGuardTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)

    def test_the_cleanup_keeps_the_guard_variable(self):
        staged = self.tmp / 'nx2a-cfgbuild-current'
        staged.mkdir()
        with mock.patch.dict(os.environ, {'NX2A_STAGED_TREE': str(staged)}, clear=False):
            _clean_staged_tree()
            # the guard cmd_port reads must still be there, or the next cmd_port re-execs again
            self.assertEqual(os.environ.get('NX2A_STAGED_TREE'), str(staged))
        # the staged tree itself is registered for cleanup at exit (atexit), not removed now
        self.assertTrue(staged.is_dir())

    def test_stale_staging_dirs_are_swept_but_the_current_one_stays(self):
        current = self.tmp / 'nx2a-cfgbuild-current'
        stale_a = self.tmp / 'nx2a-cfgbuild-stale-a'
        stale_b = self.tmp / 'nx2a-cfgbuild-stale-b'
        other = self.tmp / 'unrelated'
        for d in (current, stale_a, stale_b, other):
            d.mkdir()
        # 2A.5: 只扫死树的遗留——无标记且古旧的（被杀的运行）扫掉；活树与新鲜树留下
        old = time.time() - 3 * 3600
        for d in (stale_a, stale_b):
            os.utime(d, (old, old))
        with mock.patch.dict(os.environ, {'NX2A_STAGED_TREE': str(current)}, clear=False):
            _clean_staged_tree()
        self.assertTrue(current.is_dir())
        self.assertFalse(stale_a.exists())
        self.assertFalse(stale_b.exists())
        self.assertTrue(other.is_dir())

    def test_no_staged_tree_no_sweep(self):
        d = self.tmp / 'nx2a-cfgbuild-x'
        d.mkdir()
        env = {k: v for k, v in os.environ.items() if k != 'NX2A_STAGED_TREE'}
        with mock.patch.dict(os.environ, env, clear=True):
            _clean_staged_tree()
        self.assertTrue(d.is_dir())


if __name__ == '__main__':
    unittest.main()
