"""PIXOS_BOARD=cheetah root tweaks (tools/sweet-root-tweaks.py) and the cheetah build wrapper.

Every cheetah tweak acts only with PIXOS_BOARD=cheetah: with it unset or bluejay, the whole tweak run (apply) leaves the same tree
byte for byte, and an unknown board stops the run before the first edit.
"""
import contextlib, importlib.util, io, os, plistlib, shutil, subprocess, sys, tempfile, unittest

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import test_sweet_root_tweaks as tsr  # noqa: E402  (signed Mach-O fixture; a module, so its tests are not collected twice)

ENV_NAMES = ('PIXOS_BOARD', 'PIXOS_CHEETAH_BT', 'PIXOS_SWEETGL_DYLIB')
LAUNCHD = 'System/Library/xpc/launchd.plist'


def load():
    spec = importlib.util.spec_from_file_location('tw', os.path.join(TOOLS, 'sweet-root-tweaks.py'))
    tw = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tw)
    return tw


@contextlib.contextmanager
def environ(**values):
    saved = {k: os.environ.pop(k, None) for k in ENV_NAMES}
    os.environ.update({k: v for k, v in values.items() if v is not None})
    out, old = io.StringIO(), sys.stdout
    sys.stdout = out
    try:
        yield out
    finally:
        sys.stdout = old
        for k in ENV_NAMES:
            os.environ.pop(k, None)
            if saved[k] is not None:
                os.environ[k] = saved[k]


def put(path, data):
    with open(path, 'wb' if isinstance(data, bytes) else 'w') as f:
        f.write(data)


def get(path):
    with open(path, 'rb') as f:
        return f.read()


def root(t):
    os.makedirs(t + '/System/Library/xpc')
    jobs = {'/a/bt': {'Label': 'com.apple.bluetoothd'}, '/a/cc': {'Label': 'com.apple.CommCenter'},
            '/a/bb': {'Label': 'com.apple.backboardd'}, '/a/k': {'Label': 'com.apple.keep'}}
    with open(t + '/' + LAUNCHD, 'wb') as f:
        f.write(plistlib.dumps({'LaunchDaemons': jobs}, fmt=plistlib.FMT_BINARY))
    return t


def jobs(t):
    with open(t + '/' + LAUNCHD, 'rb') as f:
        return plistlib.load(f)['LaunchDaemons']


class Board(unittest.TestCase):
    def setUp(self):
        self.tw = load()
        self.chown, os.chown = os.chown, lambda *a: None      # the tweaks give root/mobile owners; a test runs as a user

    def tearDown(self):
        os.chown = self.chown

    def test_board_names(self):
        for val, want in ((None, 'bluejay'), ('', 'bluejay'), ('bluejay', 'bluejay'), ('cheetah', 'cheetah')):
            with environ(PIXOS_BOARD=val):
                self.assertEqual(self.tw.board(), want, val)
        with environ(PIXOS_BOARD='sweet'), self.assertRaises(SystemExit) as cm:
            self.tw.board()
        self.assertIn("unknown board", str(cm.exception))

    def test_unknown_board_stops_before_any_edit(self):
        with tempfile.TemporaryDirectory() as t:
            raw = get(root(t) + '/' + LAUNCHD)
            with environ(PIXOS_BOARD='cheetha'), self.assertRaises(SystemExit):
                self.tw.apply(self.tw.Live(t))
            self.assertEqual(get(t + '/' + LAUNCHD), raw)
            self.assertEqual(sorted(os.listdir(t)), ['System'])

    def test_bluetoothd(self):
        # dropped on cheetah only, and kept there with PIXOS_CHEETAH_BT=1; the shared drops happen on both boards
        for board, bt, kept in ((None, None, True), ('bluejay', None, True), ('bluejay', '1', True),
                                ('cheetah', None, False), ('cheetah', '1', True), ('cheetah', '0', False)):
            with tempfile.TemporaryDirectory() as t, environ(PIXOS_BOARD=board, PIXOS_CHEETAH_BT=bt):
                self.tw.tweak_launchd(self.tw.Live(root(t)))
                labels = {j['Label'] for j in jobs(t).values()}
                self.assertEqual('com.apple.bluetoothd' in labels, kept, (board, bt))
                self.assertNotIn('com.apple.CommCenter', labels)
                self.assertIn('com.apple.keep', labels)

    def test_device_name(self):
        for board, name in ((None, 'Pixel 6a'), ('bluejay', 'Pixel 6a'), ('cheetah', 'Pixel 7 Pro')):
            with tempfile.TemporaryDirectory() as t, environ(PIXOS_BOARD=board):
                self.tw.tweak_device_name(self.tw.Live(t))
                with open(t + '/private/var/preferences/SystemConfiguration/preferences.plist', 'rb') as f:
                    sysd = plistlib.load(f)['System']['System']
                self.assertEqual((sysd['ComputerName'], sysd['HostName']), (name, name.replace(' ', '-')))

    def test_migration_pref(self):
        pref = 'private/var/mobile/Library/Preferences/com.apple.migration.plist'
        for board in (None, 'bluejay'):
            with tempfile.TemporaryDirectory() as t, environ(PIXOS_BOARD=board):
                self.tw.tweak_cheetah_migration(self.tw.Live(t))
                self.assertEqual(os.listdir(t), [], board)
        with tempfile.TemporaryDirectory() as t, environ(PIXOS_BOARD='cheetah'):
            os.makedirs(os.path.dirname(t + '/' + pref))
            with open(t + '/' + pref, 'wb') as f:
                f.write(plistlib.dumps({'Other': 1}, fmt=plistlib.FMT_BINARY))
            self.tw.tweak_cheetah_migration(self.tw.Live(t))
            with open(t + '/' + pref, 'rb') as f:
                pl = plistlib.load(f)
            self.assertEqual(pl, {'Other': 1, 'LastSystemVersion': '20H392',
                                  'DMUserDataDisposition': {'SyntheticDidUpgrade': False, 'buildVersion': '20H392'}})
            self.assertEqual(os.stat(t + '/' + pref).st_mode & 0o777, 0o600)

    def test_sweetgl(self):
        macho = tsr.WifidProbeTweak._macho(self, tsr.WifidProbeTweak.ENTS)
        with tempfile.TemporaryDirectory() as t:
            dylib = t + '/lib.dylib'
            put(dylib, macho)
            # unset: no change on either board
            for board in (None, 'cheetah'):
                r = root(t + '/u' + str(board))
                raw = get(r + '/' + LAUNCHD)
                with environ(PIXOS_BOARD=board) as out:
                    self.tw.tweak_sweetgl(self.tw.Live(r))
                self.assertIn('unset', out.getvalue())
                self.assertEqual(get(r + '/' + LAUNCHD), raw)
                self.assertFalse(os.path.exists(r + '/usr/lib/libsweetgl.dylib'))
            # set on a non-cheetah board: refused, nothing written
            for board in (None, 'bluejay'):
                r = root(t + '/b' + str(board))
                raw = get(r + '/' + LAUNCHD)
                with environ(PIXOS_BOARD=board, PIXOS_SWEETGL_DYLIB=dylib), self.assertRaises(SystemExit):
                    self.tw.tweak_sweetgl(self.tw.Live(r))
                self.assertEqual(get(r + '/' + LAUNCHD), raw)
                self.assertFalse(os.path.exists(r + '/usr/lib'))
            # cheetah: installed 0755, backboardd carries the injection, the other jobs are unchanged
            r = root(t + '/c')
            before = jobs(r)
            with environ(PIXOS_BOARD='cheetah', PIXOS_SWEETGL_DYLIB=dylib):
                self.tw.tweak_sweetgl(self.tw.Live(r))
            self.assertEqual(get(r + '/usr/lib/libsweetgl.dylib'), macho)
            self.assertEqual(os.stat(r + '/usr/lib/libsweetgl.dylib').st_mode & 0o777, 0o755)
            after = jobs(r)
            self.assertEqual(after['/a/bb']['EnvironmentVariables'],
                             {'DYLD_INSERT_LIBRARIES': '/usr/lib/libsweetgl.dylib', 'CA_FORCE_TIMER': '1'})
            self.assertEqual({k: v for k, v in after.items() if k != '/a/bb'}, {k: v for k, v in before.items() if k != '/a/bb'})
        # refusals on cheetah: unsigned or not a Mach-O, no backboardd job; nothing written
        bad = (('unsigned', tsr.WifidProbeTweak._macho(self, signed=False), True, 'no code signature'),
               ('notmacho', b'junk' * 16, True, 'not an arm64 Mach-O'),
               ('nobackboardd', macho, False, 'found 0'))
        for name, blob, with_bb, why in bad:
            with tempfile.TemporaryDirectory() as t:
                r = root(t + '/r')
                if not with_bb:
                    pl = {'LaunchDaemons': {k: v for k, v in jobs(r).items() if k != '/a/bb'}}
                    put(r + '/' + LAUNCHD, plistlib.dumps(pl, fmt=plistlib.FMT_BINARY))
                raw = get(r + '/' + LAUNCHD)
                put(t + '/lib', blob)
                with environ(PIXOS_BOARD='cheetah', PIXOS_SWEETGL_DYLIB=t + '/lib'), self.assertRaises(RuntimeError, msg=name) as cm:
                    self.tw.tweak_sweetgl(self.tw.Live(r))
                self.assertIn(why, str(cm.exception), name)
                self.assertEqual(get(r + '/' + LAUNCHD), raw, name)
                self.assertFalse(os.path.exists(r + '/usr/lib/libsweetgl.dylib'), name)


LIST = ("cd %s && find . -printf '%%m %%U %%G %%y %%p -> %%l\\n' | sort; "
        "find . -type f -exec sha256sum {} + | sort -k2")


@unittest.skipUnless(shutil.which('fakeroot'), 'fakeroot not installed')
class BluejayUnchanged(unittest.TestCase):
    """The whole tweak run on the synthetic tree of tools/rootless/selftest.py: PIXOS_BOARD unset and PIXOS_BOARD=bluejay leave the same
    tree (with the cheetah-only variables set too, which a bluejay root ignores); PIXOS_BOARD=cheetah leaves a different one."""

    def test_same_tree(self):
        with tempfile.TemporaryDirectory() as t:
            env = {k: v for k, v in os.environ.items() if k not in ENV_NAMES}
            run = lambda cmd, *fk, **extra: subprocess.run(['fakeroot', *fk, '--', 'sh', '-ec', 'umask 022; ' + cmd], check=True,
                                                           env=dict(env, **extra), stdout=subprocess.DEVNULL)
            run(f'python3 -I {TOOLS}/rootless/selftest.py tree {t}/T', '-s', t + '/s0')
            src = t + '/T/os/root'
            trees = []
            for i, extra in enumerate(({}, {'PIXOS_BOARD': 'bluejay', 'PIXOS_CHEETAH_BT': '1'}, {'PIXOS_BOARD': 'cheetah'})):
                run(f'cp -a {src} {t}/R{i} && python3 {TOOLS}/sweet-root-tweaks.py {t}/R{i}', '-i', t + '/s0', '-s', f'{t}/s{i + 1}',
                    **extra)
                trees.append(subprocess.run(['fakeroot', '-i', f'{t}/s{i + 1}', '--', 'sh', '-c', LIST % f'{t}/R{i}'],
                                            check=True, capture_output=True, text=True).stdout.replace(f'{t}/R{i}', 'R'))
            self.assertGreater(trees[0].count('\n'), 50)
            self.maxDiff = None
            self.assertEqual(trees[0], trees[1])
            self.assertNotEqual(trees[0], trees[2])


class Wrapper(unittest.TestCase):
    """tools/build-cheetah-standard-root.sh: sets the cheetah variables and runs the rootless build; refuses missing inputs before it."""

    def test_wrapper(self):
        script = os.path.join(TOOLS, 'build-cheetah-standard-root.sh')
        with tempfile.TemporaryDirectory() as t:
            os.makedirs(t + '/tools/mesa-csf')
            os.makedirs(t + '/ipsw')
            shutil.copy(script, t + '/tools/')
            fake = t + '/tools/build-ios-root-rootless.sh'
            with open(fake, 'w') as f:
                f.write('#!/bin/sh\necho "args=$*"; env | grep "^PIXOS_" | sort\n')
            os.chmod(fake, 0o755)
            put(t + '/bt', 'bt')
            env = {k: v for k, v in os.environ.items() if not k.startswith('PIXOS_')}
            env.update(PIXELIOS_ARTIFACTS=t + '/none', PIXOS_BLUETOOL_BIN=t + '/bt')
            r = subprocess.run([t + '/tools/build-cheetah-standard-root.sh', t + '/o.img', t + '/ipsw'], env=env,
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn('missing ' + t + '/tools/mesa-csf/libsweetgl.dylib', r.stdout)
            self.assertNotIn('args=', r.stdout)
            put(t + '/tools/mesa-csf/libsweetgl.dylib', 'gl')
            r = subprocess.run([t + '/tools/build-cheetah-standard-root.sh', t + '/o.img', t + '/ipsw'], env=env,
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn(f'args={t}/ipsw {t}/o.img', r.stdout)
            for line in ('PIXOS_BOARD=cheetah', 'PIXOS_CHEETAH_BT=1', 'PIXOS_BLUETOOL_BIN=' + t + '/bt',
                         'PIXOS_SWEETGL_DYLIB=' + t + '/tools/mesa-csf/libsweetgl.dylib'):
                self.assertIn(line + '\n', r.stdout)
            self.assertTrue(r.stdout.rstrip().endswith('RESULT: PASS cheetah-standard-root ' + t + '/o.img'))

    def test_build_script_checks_the_board_limit(self):
        with open(os.path.join(TOOLS, 'build-ios-root-rootless.sh')) as f:
            text = f.read()
        self.assertIn('tools/check-ios-root.py "$vol" --board "${PIXOS_BOARD:-bluejay}"', text)
        with open(os.path.join(TOOLS, 'userdata-limits.json')) as f:
            import json
            self.assertEqual(json.load(f), {'bluejay': 112914, 'cheetah': 112550})


if __name__ == '__main__':
    unittest.main()
