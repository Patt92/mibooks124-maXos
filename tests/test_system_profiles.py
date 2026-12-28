"""Exercise the local CLI without a build, mounted disk, SSH connection or real credentials."""
from __future__ import annotations

import base64
import contextlib
import io
import json
import os
import plistlib
import runpy
import stat
import subprocess as sp
import sys
import tempfile
import unittest
import zipfile
from argparse import Namespace
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'malum-xlate')]
import system_config as config  # noqa: E402


class LocalTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.path = self.folder / 'example.json'
        self.env = patch.dict(os.environ, {'MALUM_PASSWORD': ''})
        self.env.start()
        self.addCleanup(self.env.stop)

    def cli(self, *args, answers=''):
        return sp.run([ROOT / 'system-image', '--config', self.path, *args], input=answers,
                      cwd=self.folder, capture_output=True, text=True, timeout=15)


class ProfileTests(LocalTest):
    def test_dialog_save_cancel_and_decline_overwrite(self):
        self.assertNotEqual(self.cli('configure', answers='\n').returncode, 0)
        self.assertFalse(self.path.exists())
        result = self.cli('configure', answers='\n' * 30)
        self.assertEqual(result.returncode, 0, result.stderr)
        original = self.path.read_bytes()
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o600)
        self.assertEqual(json.loads(original)['account']['password'], config.default_password())
        result = self.cli('configure', answers='new.ipsw\n' + '\n' * 30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.path.read_bytes(), original)

    def test_new_profile_gets_its_own_identity_and_keeps_it(self):
        self.assertEqual([config.defaults()['hardware'][k] for k in ('serial_number', 'mlb_serial_number', 'ecid')], ['', '', ''])
        seen = set()
        for _ in range(2):
            self.path.unlink(missing_ok=True)
            self.assertEqual(self.cli('configure', answers='\n' * 30).returncode, 0)
            hw = config.read_profile(self.path)['hardware']
            self.assertRegex(hw['serial_number'], r'^Z[A-Z0-9]{9}$')
            self.assertTrue(hw['mlb_serial_number'].startswith(hw['serial_number']) and len(hw['mlb_serial_number']) == 17)
            seen.add((hw['serial_number'], config.hw_identity.platform_uuid(config.hw_identity.parse_ecid(hw['ecid']))))
        self.assertEqual(len({s for s, _ in seen}), 2)
        self.assertEqual(len({u for _, u in seen}), 2)
        self.assertEqual(self.cli('configure', answers='\n' * 16 + 'j\n' * 5).returncode, 0)  # saved again
        self.assertEqual(config.read_profile(self.path)['hardware'], hw)
        cfg = config.defaults()  # an old profile without them is left alone, or an installed macOS would change its UUID
        self.path.write_text(json.dumps(cfg))
        self.assertEqual(self.cli('configure', answers='\n' * 16 + 'j\n' * 5).returncode, 0)
        self.assertEqual(config.read_profile(self.path)['hardware'], cfg['hardware'])

    def test_dialog_switches_independent(self):
        # ipsw, out, size, host, zone, language, skip, name, full name, auto-login, ssh, display, metal, SSD, sleep, screen saver, save
        answers = ['', '', '', '', '', 'en-US', 'j', 'lab', 'Lab', 'n', 'n', 'n', 'n', 'j', 'j', 'j', 'j']
        result = self.cli('configure', answers='\n'.join(answers) + '\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        cfg = config.read_profile(self.path)
        self.assertFalse(cfg['ssh']['enabled'])
        self.assertEqual(cfg['graphics'], {'display': False, 'metal': False})
        self.assertEqual((cfg['account']['name'], cfg['account']['full_name']), ('lab', 'Lab'))
        self.assertEqual(cfg['language'], 'en-US')
        self.assertTrue(cfg['storage']['write_ssd'])
        self.assertTrue(cfg['power']['sleep'] and cfg['power']['screensaver'])
        self.assertEqual(len(cfg['services']['disabled']), 22)  # edited in the file, not asked

    def test_setup_dialog_drops_auto_login_without_promoting_user_ssh(self):
        self.path.write_text('{"account":{"auto_login":true},"ssh":{"enabled":true}}')
        self.assertTrue(config.read_profile(self.path)['skip_setup'])  # legacy profile
        # skip_setup no, then no root SSH; the rest keeps the defaults; save
        result = self.cli('configure', answers='\n' * 6 + 'n\n' + 'n\n' + '\n' * 5 + 'j\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        cfg = config.read_profile(self.path)
        self.assertFalse(cfg['skip_setup'])
        self.assertFalse(cfg['account']['auto_login'] or cfg['ssh']['enabled'] or cfg['ssh']['root'])
        self.assertNotIn('Lokales Administratorkonto', result.stdout)
        self.assertIn('kein vorab angelegtes Konto', result.stdout)

    def test_disabled_service_labels(self):
        self.assertFalse(config.defaults()['power']['sleep'] or config.defaults()['power']['screensaver'])
        for labels in ([], ['com.apple.homed'], ['com.apple.contacts.donation-agent', 'com.apple.parsec-fbf']):
            with self.subTest(labels=labels):
                config.validate_settings(config.merge(config.defaults(), {'services': {'disabled': labels}}))
        for labels in (['com.apple.homed'] * 2, ['a b'], ['x;reboot'], [''], [7], ['-x'],
                       [f'com.example.s{i}' for i in range(257)]):
            with self.subTest(labels=labels), self.assertRaises(config.ConfigError):
                config.validate_settings(config.merge(config.defaults(), {'services': {'disabled': labels}}))
        with self.assertRaises(config.ConfigError):
            config.merge(config.defaults(), {'services': {'disabled': 'com.apple.homed'}})
        self.assertEqual(config.defaults()['services']['feature_flags_off'], [])  # audiomxd needs SmartRoutingMacOS
        for flags in ([], ['A/B'], ['MediaExperience/Some_Flag', 'BluetoothFeatures/SmartRoutingMacOS']):
            with self.subTest(flags=flags):
                config.validate_settings(config.merge(config.defaults(), {'services': {'feature_flags_off': flags}}))
        for flags in (['A/B', 'A/B'], ['NoSlash'], ['A/B/C'], ['A/..'], ['A b/C'], [3], [''],
                      [f'D/F{i}' for i in range(65)]):
            with self.subTest(flags=flags), self.assertRaises(config.ConfigError):
                config.validate_settings(config.merge(config.defaults(), {'services': {'feature_flags_off': flags}}))
        with self.assertRaises(config.ConfigError):
            config.merge(config.defaults(), {'power': {'sleep': 0}})

    def test_language_tags(self):
        for tag in ('de-DE', 'en-US', 'en', 'zh-Hans-CN', 'es-419', ''):
            with self.subTest(tag=tag):
                config.validate_settings(config.merge(config.defaults(), {'language': tag}))
        for tag in ('de_DE', 'German', 'de-de', 'DE', 'de-DE; rm'):
            with self.subTest(tag=tag), self.assertRaises(config.ConfigError):
                config.validate_settings(config.merge(config.defaults(), {'language': tag}))

    def test_setup_rejects_conflicting_account_options(self):
        for options in ({'account': {'auto_login': True}}, {'account': {'password': 'fixture'}},
                        {'ssh': {'enabled': True, 'root': False}}):
            with self.subTest(options=options), self.assertRaises(config.ConfigError):
                config.validate_settings(config.merge(config.defaults(), {'skip_setup': False, **options}))
        with self.assertRaises(config.ConfigError):
            config.merge(config.defaults(), {'skip_setup': 'false'})

    def test_no_password_echo_or_silent_loss(self):
        cfg = config.defaults()
        cfg['account']['password'] = 'fixture-not-a-credential'
        self.path.write_text(json.dumps(cfg))
        self.path.chmod(0o600)
        result = self.cli('configure', answers='\n' * 30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(cfg['account']['password'], result.stdout + result.stderr)
        self.assertEqual(config.read_profile(self.path), cfg)

    def test_bad_config_types_and_duplicate_keys(self):
        for raw in ('[]', '{"skip_setup":1}', '{"graphics":{"display":"false"}}',
                    '{"ssh":{"root":"false"}}', '{"skip_setup":true,"skip_setup":false}', '{"account":null}'):
            with self.subTest(raw=raw), self.assertRaises(config.ConfigError):
                self.path.write_text(raw)
                config.read_profile(self.path)
        for changes in ({'size': '0g'}, {'size': '23g'}, {'out': '/dev/disk1'}, {'out': 'images/boot/a.img'},
                        {'ssh': {'enabled': False, 'root': True}},
                        {'graphics': {'metal': False}},
                        {'touch': {'scroll_percent': 24}}, {'touch': {'momentum_percent': 301}},
                        {'account': {'full_name': ''}}):
            with self.subTest(changes=changes), self.assertRaises(config.ConfigError):
                config.validate_settings(config.merge(config.defaults(), changes))

    def test_preflight_has_no_build_side_effect(self):
        ipsw = self.folder / 'test.ipsw'
        with zipfile.ZipFile(ipsw, 'w') as archive:
            archive.writestr('BuildManifest.plist', plistlib.dumps({'ProductVersion': '27.3.1',
                                                                    'ProductBuildVersion': '26C91'}))
        cfg = config.defaults()
        cfg.update(ipsw=str(ipsw), out=str(self.folder / 'out/test.img'),
                   root_partuuid='4612CA3D-CF70-4A07-B60A-AC178844E85E')
        config.save_profile(self.path, cfg)
        profile = config.load_config(self.path)
        boot = self.folder / 'boot'
        boot.mkdir()
        (boot / 'MALUM.EFI').touch()
        tc = {'GNU': ['cc'], 'prepare': lambda: self.fail('generated wrappers')}
        with patch.object(config.runpy, 'run_path', return_value=tc), patch.object(config.shutil, 'which', return_value='ok'), \
                patch.object(config.shutil, 'disk_usage', return_value=Namespace(free=200 << 30)), \
                patch.object(config.sys, 'platform', 'linux'), patch('ctypes.util.find_library', return_value='liblzfse'), \
                patch.dict(os.environ, {'MALUM_LZFSE_SO': ''}), contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(config.check(profile, None, boot), 0)
            self.assertFalse((self.folder / 'out').exists())
            (boot / 'boot.scr').touch()  # another board's files
            self.assertNotEqual(config.check(profile, None, boot), 0)
            (boot / 'boot.scr').unlink()
            self.assertNotEqual(config.check({**profile, 'root_partuuid': ''}, None, boot), 0)

    @unittest.skipUnless(Path('/usr/bin/ssh-keygen').is_file(), 'needs OpenSSH')
    def test_public_keys_only(self):
        pub = b'ssh-ed25519 ' + base64.b64encode(b'\0\0\0\x0bssh-ed25519\0\0\0\x20' + bytes(range(32))) + b' test\n'
        restricted = b'from="192.168.0.0/16,10.0.0.0/8",restrict,pty ' + pub
        for good in (pub, pub * 2, restricted + b'# comment\n' + pub):
            self.path.write_bytes(good)
            config.public_key(self.path)
        for bad in (b'ssh-ed25519 invalid', b'not a public key', b'', b'-----BEGIN OPENSSH ' + b'PRIVATE' + b' KEY-----\n',
                    pub.replace(b' test', b'\0'), b'restrict\n'):
            self.path.write_bytes(bad)
            with self.assertRaises(config.ConfigError):
                config.public_key(self.path)


if __name__ == '__main__':
    unittest.main()
