"""tools/rootless/fsck-settle.sh: the repair passes of tools/build-ios-root-rootless.sh, run against a fake fsck.hfsplus (no image, no root).

The fake rewrites the volume on its first CHANGES repair passes (-y) and answers the read-only check (-n) with a chosen exit code and
text, so each case states how many passes ran and whether the build may go on.
"""
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SETTLE = ROOT / "tools" / "rootless" / "fsck-settle.sh"
BUILD = ROOT / "tools" / "build-ios-root-rootless.sh"

# The read-only answer of Ubuntu 26.04's hfsprogs for a clean journaled volume (reproduced on the build host 2026-12-11:
# mkfs.hfsplus -s -J, then fsck.hfsplus -f -n; exit code 8).
UBUNTU_FALSE_POSITIVE = """** x.img (NO WRITE)
   Executing fsck_hfs (version 540.1-Linux).
** Checking Journaled HFS Plus volume.
** Checking volume information.
   Volume header needs minor repair
(1, 0)
** The volume iOSRoot was found corrupt and needs to be repaired.
"""
CLEAN = "** The volume iOSRoot appears to be OK.\n"

FAKE = r"""#!/bin/bash
# fake fsck.hfsplus: -f -y VOL rewrites VOL on its first $FAKE_CHANGES calls; -f -n VOL prints $FAKE_N_OUT, exits $FAKE_N_RC
vol=${@: -1}
if [[ $2 == -y ]]; then
	n=$(( $(cat "$FAKE_DIR/passes" 2>/dev/null || echo 0) + 1 ))
	echo "$n" > "$FAKE_DIR/passes"
	(( n <= FAKE_CHANGES )) && printf 'pass %d\n' "$n" >> "$vol"
	echo "** The volume iOSRoot was repaired successfully."
	exit 0
fi
cat "$FAKE_N_OUT"
exit "$FAKE_N_RC"
"""


class FsckSettle(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = pathlib.Path(self.tmp.name)
        self.fake = self.d / "fsck.hfsplus"
        self.fake.write_text(FAKE)
        self.fake.chmod(0o755)
        self.vol = self.d / "vol.img"
        self.vol.write_bytes(b"\0" * 4096)

    def run_settle(self, changes, n_rc, n_out):
        (self.d / "n_out").write_text(n_out)
        env = dict(os.environ, FSCK_HFSPLUS=str(self.fake), FAKE_DIR=str(self.d), FAKE_CHANGES=str(changes),
                   FAKE_N_OUT=str(self.d / "n_out"), FAKE_N_RC=str(n_rc))
        # the caller's shell options (build-ios-root-rootless.sh runs with set -euo pipefail)
        r = subprocess.run(["bash", "-c", 'set -euo pipefail; . "$1"; fsck_settle "$2"', "_", str(SETTLE), str(self.vol)],
                           env=env, capture_output=True, text=True, timeout=60)
        passes = int((self.d / "passes").read_text()) if (self.d / "passes").exists() else 0
        return r.returncode, passes, r.stdout + r.stderr

    def test_clean_volume_one_pass(self):
        rc, passes, _ = self.run_settle(0, 0, CLEAN)
        self.assertEqual((rc, passes), (0, 1))

    def test_one_repair_then_settled(self):
        rc, passes, _ = self.run_settle(1, 0, CLEAN)
        self.assertEqual((rc, passes), (0, 2))

    def test_false_positive_accepted_when_settled(self):
        rc, passes, out = self.run_settle(2, 8, UBUNTU_FALSE_POSITIVE)
        self.assertEqual((rc, passes), (0, 3))
        self.assertIn("read-only false positive", out)

    def test_false_positive_refused_when_repairs_never_settled(self):
        # the fault in the reference branch: after 3 passes that all rewrote the volume, "the last pass changed nothing" was still true
        rc, passes, out = self.run_settle(3, 8, UBUNTU_FALSE_POSITIVE)
        self.assertEqual((rc, passes), (1, 3))
        self.assertIn("each still rewrote the volume", out)
        self.assertIn("do NOT flash", out)

    def test_other_complaint_refused(self):
        rc, _, out = self.run_settle(0, 8, UBUNTU_FALSE_POSITIVE + "   Invalid leaf record count\n")
        self.assertEqual(rc, 1)
        self.assertIn("is not clean", out)

    def test_other_damage_without_the_header_lines_refused(self):
        rc, _, _ = self.run_settle(0, 8, "** Checking catalog file.\n   Invalid node structure\n")
        self.assertEqual(rc, 1)

    def test_half_of_the_false_positive_refused(self):
        rc, _, _ = self.run_settle(0, 8, UBUNTU_FALSE_POSITIVE.replace("(1, 0)\n", "(2, 0)\n"))
        self.assertEqual(rc, 1)

    def test_build_script_uses_it(self):
        src = BUILD.read_text()
        self.assertIn(". tools/rootless/fsck-settle.sh", src)
        self.assertIn('fsck_settle "$vol" || return 1', src)
        self.assertNotIn("fsck.hfsplus -f -n", src)


if __name__ == "__main__":
    unittest.main()
