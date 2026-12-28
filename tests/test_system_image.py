#!/usr/bin/env python3
"""Host tests for scripts/system-image.py: config validation, boot arguments and profiles."""
from __future__ import annotations

import importlib.util
import json
import os
import plistlib
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("system_image", ROOT / "scripts/system-image.py")
image = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(image)


def fake_ipsw(path: Path, version: str = "27.3.1", build: str = "26C91") -> Path:
    manifest = plistlib.dumps({"ProductVersion": version, "ProductBuildVersion": build})
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("BuildManifest.plist", manifest)
    return path


class TestConfig(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.ipsw = fake_ipsw(self.dir / "UniversalMac.ipsw")
        self.cfg = {**image.defaults(), "ipsw": str(self.ipsw),
                    "account": {**image.defaults()["account"], "name": "malum"},
                    "ssh": {**image.defaults()["ssh"], "enabled": False, "root": False}}

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def write(self, mode: int = 0o600, **changes) -> Path:
        cfg = json.loads(json.dumps(self.cfg))
        for key, value in changes.items():
            cfg[key] = value
        path = self.dir / "system-image.json"
        path.write_text(json.dumps(cfg))
        path.chmod(mode)
        return path

    def test_unknown_key_is_rejected(self) -> None:
        path = self.write()
        data = json.loads(path.read_text())
        data["grafics"] = {}
        path.write_text(json.dumps(data))
        with self.assertRaisesRegex(image.ConfigError, "grafics"):
            image.load_config(path)

    def test_example_defaults_are_valid_apart_from_inputs(self) -> None:
        defaults = image.defaults()
        self.assertFalse(defaults["account"]["auto_login"])
        # the fresh-setup template: 27.3.1, account user/User with the documented first-boot password, root SSH
        # with the committed keys, graphical desktop with Metal
        self.assertEqual((defaults["os"], defaults["account"]["name"], defaults["account"]["full_name"],
                          defaults["account"]["password"]), ("27.3.1", "user", "User", "Test"))
        self.assertTrue(defaults["ssh"]["enabled"] and defaults["ssh"]["root"])
        self.assertEqual(defaults["ssh"]["authorized_keys"], "downloads/authorized_keys")
        self.assertEqual(defaults["graphics"], {"display": True, "metal": True})
        image.profiles.validate_settings(defaults)

    @unittest.skipUnless(Path("/usr/bin/ssh-keygen").is_file(), "needs OpenSSH")
    def test_committed_keys_are_public_keys(self) -> None:
        image.profiles.public_key(ROOT / image.defaults()["ssh"]["authorized_keys"])

    def test_default_password_needs_no_private_file(self) -> None:
        image.load_config(self.write(0o644))

    def test_accepts_the_pinned_ipsw(self) -> None:
        image.load_config(self.write())

    def test_rejects_an_ipsw_of_the_other_build(self) -> None:
        other = fake_ipsw(self.dir / "UniversalMac_27.2.1.ipsw", "27.2.1", "26B131")
        with self.assertRaises(image.ConfigError) as raised:
            image.load_config(self.write(ipsw=str(other)))
        self.assertIn("27.2.1", str(raised.exception))
        self.assertIn("27.3", str(raised.exception))

    def test_rejects_an_unsupported_os_choice(self) -> None:
        with self.assertRaises(image.ConfigError) as raised:
            image.load_config(self.write(os="27.4"))
        self.assertIn("nicht portiert", str(raised.exception))

    def test_accepts_the_27_2_1_build(self) -> None:
        ipsw = fake_ipsw(self.dir / "UniversalMac_27.2.1.ipsw", "27.2.1", "26B131")
        cfg = image.load_config(self.write(os="27.2.1", ipsw=str(ipsw)))
        self.assertEqual(cfg["os"], "27.2.1")

    def test_password_in_a_world_readable_file_is_refused(self) -> None:
        account = {**self.cfg["account"], "password": "secret"}
        with self.assertRaisesRegex(image.ConfigError, "chmod 600"):
            image.load_config(self.write(0o644, account=account))

    def test_password_in_a_private_file_is_accepted(self) -> None:
        account = {**self.cfg["account"], "password": "secret"}
        image.load_config(self.write(0o600, account=account))

    def test_setup_controls_account_arguments(self) -> None:
        for skip in (False, True):
            cfg = image.load_config(self.write(skip_setup=skip, out=str(self.dir / 'test.img'),
                                               account={'auto_login': skip}))
            record, kc = self.dir / 'account.plist', self.dir / 'kcpassword'
            with self.subTest(skip=skip), patch.object(sys, 'platform', 'darwin'), \
                    patch.object(image, 'run') as run, patch.object(image, 'metal_bundle', return_value=None), \
                    patch.object(image, 'account_record', return_value=(record, kc)) as create, \
                    patch('builtins.print'):
                image.build_image(cfg)
                cmd = run.call_args.args[0]
                self.assertIn(image.XLATE / 'build_nvme_image.py', cmd)
                if skip:
                    create.assert_called_once()
                    self.assertEqual(cmd[cmd.index('--account') + 1], record)
                    self.assertEqual(cmd[cmd.index('--kcpassword') + 1], kc)
                    self.assertIn('--login-wallpaper', cmd)
                else:
                    create.assert_not_called()
                    self.assertNotIn('--account', cmd)
                    self.assertNotIn('--kcpassword', cmd)
                    self.assertNotIn('--user-ssh-key', cmd)
                    self.assertNotIn('--login-wallpaper', cmd)  # the account's UUID is not known yet

    def test_autostart_reaches_the_image_builder(self) -> None:
        cfg = image.load_config(self.write(out=str(self.dir / 'test.img'), graphics={'display': True}))
        bundle = self.dir / 'B.bundle'
        with patch.object(sys, 'platform', 'darwin'), patch.object(image, 'run') as run, \
                patch.object(image, 'metal_bundle', return_value=bundle), \
                patch.object(image, 'account_record', return_value=(self.dir / 'a', None)), patch('builtins.print'):
            image.build_image(cfg)
        cmd = run.call_args.args[0]
        self.assertEqual(cmd[cmd.index('--metal-bundle') + 1], bundle)

    def test_language_reaches_the_image_builder(self) -> None:
        for language, expected in (("de-DE", ["--language", "de-DE"]), ("", [])):
            cfg = image.load_config(self.write(out=str(self.dir / 'test.img'), language=language))
            with self.subTest(language=language), patch.object(sys, 'platform', 'darwin'), \
                    patch.object(image, 'run') as run, patch.object(image, 'metal_bundle', return_value=None), \
                    patch.object(image, 'account_record', return_value=(self.dir / 'a', None)), patch('builtins.print'):
                image.build_image(cfg)
                cmd = run.call_args.args[0]
                self.assertEqual(cmd[cmd.index('--language'):cmd.index('--language') + 2] if expected else
                                 [a for a in cmd if a == '--language'], expected)

    def test_sleep_and_disabled_services_reach_the_image_builder(self) -> None:
        cases = (({}, True, 24, True),
                 ({"power": {"sleep": True, "screensaver": True}, "services": {"disabled": []}}, False, 0, False),
                 ({"services": {"disabled": ["com.apple.homed", "com.apple.remindd"]}}, True, 2, True))
        for override, no_sleep, count, no_saver in cases:
            cfg = image.load_config(self.write(out=str(self.dir / 'test.img'), **override))
            with self.subTest(override=override), patch.object(sys, 'platform', 'darwin'), \
                    patch.object(image, 'run') as run, patch.object(image, 'metal_bundle', return_value=None), \
                    patch.object(image, 'account_record', return_value=(self.dir / 'a', None)), patch('builtins.print'):
                image.build_image(cfg)
                cmd = run.call_args.args[0]
                self.assertEqual('--no-sleep' in cmd, no_sleep)
                self.assertEqual('--no-screensaver' in cmd, no_saver)  # power.screensaver, off by default
                labels = cmd[cmd.index('--disable-services') + 1].split(',') if '--disable-services' in cmd else []
                self.assertEqual(labels, cfg["services"]["disabled"])
                self.assertEqual(len(labels), count)
                self.assertNotIn('--feature-flags-off', cmd)
        cfg = image.load_config(self.write(out=str(self.dir / 'test.img'), services={"feature_flags_off": ["A/B", "C/D"]}))
        with patch.object(sys, 'platform', 'darwin'), patch.object(image, 'run') as run, \
                patch.object(image, 'metal_bundle', return_value=None), \
                patch.object(image, 'account_record', return_value=(self.dir / 'a', None)), patch('builtins.print'):
            image.build_image(cfg)
        cmd = run.call_args.args[0]
        self.assertEqual(cmd[cmd.index('--feature-flags-off') + 1], 'A/B,C/D')

    def test_default_language_is_german(self) -> None:
        self.assertEqual(image.defaults()["language"], "de-DE")

    def test_invalid_account_name(self) -> None:
        with self.assertRaises(image.ConfigError):
            image.load_config(self.write(account={**self.cfg["account"], "name": "root"}))

    def test_root_partition_and_cdhashes_are_checked(self) -> None:
        image.load_config(self.write(root_partuuid="4612CA3D-CF70-4A07-B60A-AC178844E85E", extra_cdhashes="0a" * 20))
        for change in ({"root_partuuid": "disk0s6"}, {"extra_cdhashes": "0a" * 19}):
            with self.subTest(change=change), self.assertRaises(image.ConfigError):
                image.load_config(self.write(**change))

    def test_boot_needs_the_root_partition(self) -> None:
        with patch.object(image, "run") as run, self.assertRaisesRegex(SystemExit, "root_partuuid"):
            image.build_boot(image.load_config(self.write()))
        run.assert_not_called()

    def test_ssh_needs_a_public_key(self) -> None:
        with self.assertRaisesRegex(image.ConfigError, "SSH ist an, aber"):
            image.load_config(self.write(ssh={"enabled": True, "authorized_keys": str(self.dir / "nokey"),
                                             "root": False}))


class TestBootArgs(unittest.TestCase):
    def test_display_follows_the_profile(self) -> None:
        cfg = image.defaults()
        self.assertEqual(image.boot_args(cfg), f"{image.BOARD.BOOT_ARGS} mibooks_gui=1")
        cfg["graphics"]["display"] = False
        self.assertEqual(image.boot_args(cfg), image.BOARD.BOOT_ARGS)
        cfg["touch"] = {"scroll_percent": 80, "momentum_percent": 0}
        self.assertEqual(image.boot_args(cfg), f"{image.BOARD.BOOT_ARGS} malum_touch_scroll=80 malum_touch_momentum=0")
        cfg["storage"]["write_ssd"] = True
        self.assertTrue(image.boot_args(cfg).endswith(" malum_nvme=2"))

    def test_extracted_ipsw_data_is_reused_only_for_its_own_release(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        work, downloads, rootfs = (Path(tmp.name) / name for name in ("work", "downloads", "rootfs"))
        for d in (work, downloads, rootfs):
            d.mkdir()
        names = ["141-1.dmg.trustcache", "141-2.dmg.aea.trustcache"]
        current = lambda build: image.extraction_is_current(work, downloads, rootfs, build, names)  # noqa: E731
        self.assertFalse(current("26C91"))  # nothing extracted
        (work / "vma2_raw.img").write_bytes(b"kernel")
        (downloads / "DeviceTree.vma2macosap.bin").write_bytes(b"dt")
        for name in names:
            (rootfs / name).write_bytes(b"tc")
        (rootfs / "141-9.dmg.trustcache").write_bytes(b"another release")
        with patch.object(image.kb, "detect", return_value=image.kb.BUILDS["26C62"]):
            self.assertTrue(current("26C62"))
            self.assertFalse(current("26C91"))  # 27.3's kernel left in the work directory
        with patch.object(image.kb, "detect", return_value=image.kb.BUILDS["26C91"]):
            self.assertTrue(current("26C91"))
            (rootfs / names[1]).unlink()
            self.assertFalse(current("26C91"))  # one of this release's TrustCaches is missing
            (rootfs / names[1]).write_bytes(b"tc")
            self.assertFalse(image.extraction_is_current(work, downloads, rootfs, "26C91", []))
        with patch.object(image.kb, "detect", side_effect=ValueError("unknown kernelcache")):
            self.assertFalse(current("26C91"))
        source = Path(image.__file__).read_text().split("def build_boot")[1].split("def account_record")[0]
        self.assertNotIn('glob("*.trustcache")', source)  # only the TrustCaches the IPSW names are packed


class TestMacBuild(unittest.TestCase):
    def test_sudo_is_one_argument(self) -> None:
        with patch.object(image.sp, "run") as run:
            image.run(["echo", "x"], sudo=True)
        self.assertEqual(run.call_args.args[0], ["sudo", "echo", "x"])

    def test_prebuilt_bundle_is_committed_and_matches_its_cdhashes(self) -> None:
        bundle = ROOT / "prebuilt/metal/MalumMetal.bundle"
        self.assertIn(str(bundle.relative_to(ROOT)), image.BUNDLES)
        self.assertEqual(image.BUNDLES[-1], str(bundle.relative_to(ROOT)))  # local builds win
        binary = (bundle / "Contents/MacOS/MalumMetal").read_bytes()
        self.assertEqual(binary[:4], bytes.fromhex("cafebabe"))  # arm64 + arm64e
        hashes = (bundle.parent / "CDHASHES.txt").read_text().split()
        self.assertEqual(hashes[0::2], ["arm64", "arm64e"])
        for cdhash in hashes[1::2]:
            self.assertRegex(cdhash, r"^[0-9a-f]{40}$")
        # besides the executable only the precompiled Mali programs (malum-metal/plugin/mali/mfmali_cache.h)
        files = sorted(str(p.relative_to(bundle)) for p in bundle.rglob("*") if p.is_file())
        cache = [f for f in files if f.startswith("Contents/Resources/mali-cache/")]
        self.assertEqual(sorted(set(files) - set(cache)), ["Contents/Info.plist", "Contents/MacOS/MalumMetal",
                                                          "Contents/Resources/THIRD_PARTY_NOTICES.txt"])
        for name in cache:
            self.assertRegex(Path(name).name, r"^[0-9a-f]{64}\.bin$")
            self.assertEqual((bundle / name).read_bytes()[:8], b"MFMC0001")

    def test_prebuilt_bundle_is_built_from_these_sources(self) -> None:
        # Fails after any change to the Metal sources until prebuilt/ is rebuilt.
        bundle = ROOT / "prebuilt/metal/MalumMetal.bundle"
        self.assertEqual(image.metal_source.recorded(bundle), image.metal_source.fingerprint(ROOT))

    def test_stale_bundle_stops_the_build(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name in image.metal_source.INPUTS:
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).mkdir() if "." not in Path(name).name else (root / name).write_text(name)
            (root / "malum-metal/a.c").write_text("int a;")
            local, prebuilt = (root / b for b in image.BUNDLES)
            for b in (local, prebuilt):
                (b / "Contents/MacOS").mkdir(parents=True)
                (b / "Contents/MacOS/MalumMetal").write_bytes(b"x")
            current = image.metal_source.fingerprint(root)
            (prebuilt.parent / "SOURCE.txt").write_text(current + "\n")
            with patch.object(image, "ROOT", root):
                with self.assertRaisesRegex(SystemExit, "unrecorded source state"):
                    image.metal_bundle()  # an old local build without SOURCE.txt is not skipped
                (local.parent / "SOURCE.txt").write_text(current + "\n")
                self.assertEqual(image.metal_bundle(), local)
                (root / "malum-metal/a.c").write_text("int b;")
                with self.assertRaisesRegex(SystemExit, "other sources"):
                    image.metal_bundle()
                for f in local.rglob("*"):
                    if f.is_file():
                        f.unlink()
                (prebuilt.parent / "SOURCE.txt").write_text(image.metal_source.fingerprint(root) + "\n")
                self.assertEqual(image.metal_bundle(), prebuilt)

    def test_split_homebrew_lld_is_found(self) -> None:
        spec = importlib.util.spec_from_file_location("tc", ROOT / "scripts/toolchain.py")
        tc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tc)
        with tempfile.TemporaryDirectory() as tmp:
            llvm, lld = Path(tmp, "llvm/bin"), Path(tmp, "lld/bin")
            for directory, names in ((llvm, ("clang", "llvm-objcopy", "llvm-nm", "llvm-ar")), (lld, ("ld.lld",))):
                directory.mkdir(parents=True)
                for name in names:
                    (directory / name).write_text("#!/bin/sh\n")
                    (directory / name).chmod(0o755)
            with patch.object(tc, "BREW", (str(llvm),)), patch.object(tc, "BREW_LLD", (str(lld),)), \
                    patch.object(tc.shutil, "which", return_value=None):
                self.assertEqual(tc.llvm_bin(), llvm)
                self.assertEqual(tc.lld_bin(llvm), lld)
                with patch.object(tc, "BIN", Path(tmp, "wrappers")):
                    path = tc.prepare()["PATH"].split(":")
                self.assertEqual(path[:3], [str(Path(tmp, "wrappers")), str(llvm), str(lld)])


if __name__ == "__main__":
    unittest.main()
