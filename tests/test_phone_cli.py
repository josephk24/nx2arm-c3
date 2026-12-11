"""The staged-tree sweep: a sibling staging dir is removed only when its owner is dead -
two overlapping builds must not kill each other's live tree (2A.5)."""
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from porter import phone_cli  # noqa: E402


class CleanStagedTreeTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        self.mine = self.tmp / 'nx2a-cfgbuild-mine'
        self.mine.mkdir()

    def sweep(self):
        with mock.patch.dict(os.environ, {'NX2A_STAGED_TREE': str(self.mine)}, clear=False):
            phone_cli._clean_staged_tree()

    def tree(self, name, owner=None, age=0):
        d = self.tmp / name
        d.mkdir()
        if owner is not None:
            (d / '.owner').write_text(str(owner))
        if age:
            old = time.time() - age
            os.utime(d, (old, old))
        return d

    def test_a_live_sibling_survives(self):
        live = self.tree('nx2a-cfgbuild-live', owner=os.getpid())   # our own pid: definitely alive
        self.sweep()
        self.assertTrue(live.is_dir())

    def test_a_dead_owners_tree_is_swept(self):
        # a pid that cannot be alive: fork+exit gives a real dead pid, but max-pid is simpler and safe
        dead = self.tree('nx2a-cfgbuild-dead', owner=2 ** 22 + 12345)
        if phone_cli._pid_alive(2 ** 22 + 12345):
            self.skipTest('the improbable pid is alive on this machine')
        self.sweep()
        self.assertFalse(dead.exists())

    def test_a_markerless_tree_is_swept_only_when_old(self):
        fresh = self.tree('nx2a-cfgbuild-fresh')
        old = self.tree('nx2a-cfgbuild-old', age=3 * 3600)
        self.sweep()
        self.assertTrue(fresh.is_dir())    # fresh, no marker: left for the next sweep
        self.assertFalse(old.exists())     # ancient, no marker: a killed run's leftover

    def test_our_own_tree_is_never_swept(self):
        self.sweep()
        self.assertTrue(self.mine.is_dir())


if __name__ == '__main__':
    unittest.main()
