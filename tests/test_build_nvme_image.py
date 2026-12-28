#!/usr/bin/env python3
"""Tests for build_nvme_image.provision_data (the headless Data-volume setup)."""
from __future__ import annotations

import ipaddress
import os
import plistlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "malum-xlate"))

import build_nvme_image as bni  # noqa: E402

KEY = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAITestKey jeff@macmini"


class TestValidateNtpServer(unittest.TestCase):
    def test_valid_servers(self) -> None:
        for host in ("time.apple.com", "pool.ntp.org", "0.us.pool.ntp.org", "192.168.1.1"):
            self.assertTrue(bni.validate_ntp_server(host), host)

    def test_invalid_servers(self) -> None:
        for host in ("", "-bad.host", "bad.host-", ".leading", "trailing.", "a..b", "time.apple.com;id", "a b"):
            self.assertFalse(bni.validate_ntp_server(host), host)


class TestProvisionDataHost(unittest.TestCase):
    """Non-root unit tests for provision_data (mocking os.chown so they run in Linux CI)."""

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data = Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def disabled(self) -> dict:
        return plistlib.loads((self.data / "private/var/db/com.apple.xpc.launchd/disabled.plist").read_bytes())

    def test_ntp_server_configures_timed_and_netsetup(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, "malum", "America/Chicago", "time.apple.com")
        self.assertEqual(
            self.disabled(),
            {**bni.DISABLED_SERVICES, **dict.fromkeys(bni.IDLE_DAEMONS, True), "com.apple.timed": False},
        )
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(
            netsetup["ProgramArguments"],
            [
                "/bin/sh",
                "-c",
                "/usr/sbin/networksetup -detectnewhardware; /usr/sbin/scutil --get HostName >/dev/null 2>&1 || { :; /usr/sbin/scutil --set ComputerName malum; "
                "/usr/sbin/scutil --set LocalHostName malum; /usr/sbin/scutil --set HostName malum; }; "
                "/usr/sbin/systemsetup -settimezone America/Chicago; "
                "/usr/sbin/systemsetup -setnetworktimeserver time.apple.com; "
                "/usr/sbin/systemsetup -setusingnetworktime on",
            ],
        )

    def test_language_sets_global_preferences(self) -> None:
        prefs_path = self.data / "Library/Preferences/.GlobalPreferences.plist"
        for language, locale in (("de-DE", "de_DE"), ("zh-Hans-CN", "zh-Hans_CN"), ("en", "en")):
            with self.subTest(language=language), mock.patch("os.chown"):
                bni.set_language(self.data, language)
                prefs = plistlib.loads(prefs_path.read_bytes())
                self.assertEqual((prefs["AppleLanguages"], prefs["AppleLocale"]), ([language], locale))
                self.assertEqual(prefs_path.stat().st_mode & 0o777, 0o644)
        prefs_path.write_bytes(plistlib.dumps({"AppleMeasurementUnits": "Centimeters"}))
        with mock.patch("os.chown"):
            bni.set_language(self.data, "de-DE")
        self.assertEqual(plistlib.loads(prefs_path.read_bytes())["AppleMeasurementUnits"], "Centimeters")
        for bad in ("de_DE", "german", "de-DE; true"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                bni.set_language(self.data, bad)

    def test_no_ntp_omits_timed_override_and_ntp_commands(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None)
        self.assertNotIn("com.apple.timed", self.disabled())
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(netsetup["ProgramArguments"], ["/bin/sh", "-c", "/usr/sbin/networksetup -detectnewhardware"])

    def test_graphics_keeps_window_server_and_sshd_without_root_key(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None, enable_sshd=True, graphics=True)
        disabled = self.disabled()
        self.assertNotIn("com.apple.WindowServer", disabled)
        self.assertNotIn("com.apple.DumpPanic", disabled)
        self.assertFalse(disabled["com.openssh.sshd"])
        self.assertTrue(disabled["com.apple.mobileactivationd"])
        self.assertFalse((self.data / "private/var/root/.ssh").exists())
        self.assertEqual((self.data / "private/etc/ssh/sshd_config.d/000-malum.conf").read_text(), "UsePAM no\n")


class TestBootCommand(unittest.TestCase):
    GUID = "1b4e28ba-2fa1-11d2-883f-0016d3cca427"

    def test_renders_the_repository_template(self) -> None:
        line = bni.boot_command(bni.CMDLINE_TEMPLATE.read_text(), self.GUID)
        self.assertEqual(line, f"root=PARTUUID={self.GUID.upper()}\n")

    def test_rejects_bad_templates_and_guids(self) -> None:
        for template in ("root=/dev/disk0s2", "a root=PARTUUID={root_uuid}\nb", "root=PARTUUID={root_uuid} root=x",
                         "root=PARTUUID={root_uuid} {root_uuid}"):
            with self.assertRaises(ValueError, msg=template):
                bni.boot_command(template, self.GUID)
        with self.assertRaises(ValueError):
            bni.boot_command("root=PARTUUID={root_uuid}", "not-a-guid")

    def test_parser_defaults_keep_the_old_cli(self) -> None:
        args = bni.build_parser().parse_args([])
        self.assertEqual((args.size, args.out, args.boot_dir, args.account), ("48g", Path("build/work/malum-nvme.img"),
                                                                              None, None))
        self.assertFalse(args.no_xart_role)
        self.assertFalse(args.require_group)


@unittest.skipUnless(os.geteuid() == 0, "chowns to root")
class TestProvisionData(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data = Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def disabled(self, name: str = "disabled.plist") -> dict:
        return plistlib.loads((self.data / "private/var/db/com.apple.xpc.launchd" / name).read_bytes())

    def test_ssh_and_static_ip(self) -> None:
        bni.provision_data(self.data, KEY, ipaddress.IPv4Interface("10.0.2.250/24"), "malum", "America/Chicago")
        self.assertEqual(self.disabled(), {"com.apple.WindowServer": True, "com.apple.DumpPanic": True,
                                           **dict.fromkeys(bni.IDLE_DAEMONS, True), "com.openssh.sshd": False})
        self.assertEqual(self.disabled("disabled.501.plist"), dict.fromkeys(bni.IDLE_AGENTS, True))
        # No SEP, so these can't work here: mobileactivationd aborts on launch, intelligenceplatformd is jetsammed
        self.assertTrue(self.disabled()["com.apple.mobileactivationd"])
        self.assertTrue(self.disabled("disabled.501.plist")["com.apple.intelligenceplatformd"])
        # xcode-select --install needs the daemon; it must not update macOS by itself
        self.assertNotIn("com.apple.softwareupdated", self.disabled())
        updates = plistlib.loads((self.data / f"Library/LaunchDaemons/{bni.NO_UPDATES}.plist").read_bytes())
        self.assertTrue(updates["RunAtLoad"])
        for key in ("AutomaticDownload", "AutomaticallyInstallMacOSUpdates", "ConfigDataInstall", "CriticalUpdateInstall"):
            self.assertIn(f"com.apple.SoftwareUpdate {key} -bool false", updates["ProgramArguments"][2])
        keys = self.data / "private/var/root/.ssh/authorized_keys"
        self.assertEqual(keys.read_text(), KEY + "\n")
        self.assertEqual(keys.stat().st_mode & 0o777, 0o600)
        self.assertEqual(keys.parent.stat().st_mode & 0o777, 0o700)
        self.assertEqual((self.data / "private/etc/ssh/sshd_config.d/000-malum.conf").read_text(), "UsePAM no\n")
        daemon = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.en0.plist").read_bytes())
        self.assertEqual(daemon["ProgramArguments"],
                         ["/sbin/ifconfig", "en0", "inet", "10.0.2.250", "netmask", "255.255.255.0", "alias"])
        self.assertTrue(daemon["RunAtLoad"])
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(netsetup["ProgramArguments"], ["/bin/sh", "-c",
                         "/usr/sbin/networksetup -detectnewhardware; /usr/sbin/scutil --get HostName >/dev/null 2>&1 || { :; /usr/sbin/scutil --set ComputerName malum; "
                         "/usr/sbin/scutil --set LocalHostName malum; /usr/sbin/scutil --set HostName malum; }; "
                         "/usr/sbin/systemsetup -settimezone America/Chicago"])

    def test_keeps_existing_overrides_and_skips_optional_parts(self) -> None:
        path = self.data / "private/var/db/com.apple.xpc.launchd/disabled.plist"
        path.parent.mkdir(parents=True)
        path.write_bytes(plistlib.dumps({"com.apple.ftpd": True}))
        bni.provision_data(self.data, None, None)
        self.assertEqual(self.disabled(), {"com.apple.ftpd": True, "com.apple.WindowServer": True,
                                           "com.apple.DumpPanic": True, **dict.fromkeys(bni.IDLE_DAEMONS, True)})
        self.assertFalse((self.data / "private/var/root/.ssh").exists())
        self.assertEqual(sorted(f.name for f in (self.data / "Library/LaunchDaemons").iterdir()),
                         ["local.malum.netsetup.plist", f"{bni.NO_UPDATES}.plist"])




class TestFipsStub(unittest.TestCase):
    """The image builder keeps the documented cc_fips_test replacement (malum-xlate/README.md)."""

    ROOT = Path(__file__).resolve().parent.parent

    def test_stub_is_installed_and_original_kept(self) -> None:
        source = (self.ROOT / "malum-xlate" / "build_nvme_image.py").read_text()
        self.assertIn('fips = sys_mnt / "usr/libexec/cc_fips_test"', source)
        self.assertIn('run("mv", str(fips), f"{fips}.orig")', source)
        self.assertIn('run("cp", str(sys_mnt / "usr/bin/true"), str(fips))', source)
        # 27.3 force-enables mobileactivationd, which crashes without a SEP.
        self.assertIn('activation = sys_mnt / "usr/libexec/mobileactivationd"', source)
        self.assertIn('run("cp", str(sys_mnt / "usr/bin/true"), str(activation))', source)
        self.assertIn("com.apple.mobileactivationd", source)  # still disabled for 26B131
        readme = (self.ROOT / "malum-xlate" / "README.md").read_text()
        self.assertIn("replaces `/usr/libexec/cc_fips_test` with `/usr/bin/true`", readme)


class TestServicesAndSleep(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data, self.system = Path(self.tmp.name, "data"), Path(self.tmp.name, "system")
        for kind, name, label in (("LaunchAgents", "com.apple.homed", "com.apple.homed"),
                                  ("LaunchAgents", "com.apple.icloud.findmy", "com.apple.findmy.findmylocateagent"),
                                  ("LaunchDaemons", "com.apple.modelmanagerd", "com.apple.modelmanagerd"),
                                  ("LaunchAgents", "com.apple.rapportd", "com.apple.rapportd"),
                                  ("LaunchDaemons", "com.apple.rapportd", "com.apple.rapportd")):
            path = self.system / "System/Library" / kind / f"{name}.plist"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(plistlib.dumps({"Label": label}, fmt=plistlib.FMT_BINARY))
        (self.system / "System/Library/LaunchAgents/broken.plist").write_bytes(b"not a plist")

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def overrides(self, name: str) -> dict:
        return plistlib.loads((self.data / "private/var/db/com.apple.xpc.launchd" / name).read_bytes())

    def test_labels_go_to_the_domain_that_ships_them(self) -> None:
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.provision_data(self.data, None, None, ntp_server=None, graphics=True)
            before = self.overrides("disabled.plist"), self.overrides("disabled.501.plist")
            missing = bni.disable_services(self.data, self.system, [
                "com.apple.homed", "com.apple.findmy.findmylocateagent", "com.apple.modelmanagerd",
                "com.apple.rapportd", "com.apple.not.in.this.release"])
        self.assertEqual(missing, ["com.apple.not.in.this.release"])
        # the label counts, not the file name; what provision_data disabled stays
        self.assertEqual(self.overrides("disabled.501.plist"), {
            **before[1], "com.apple.homed": True, "com.apple.findmy.findmylocateagent": True,
            "com.apple.rapportd": True})
        self.assertEqual(self.overrides("disabled.plist"),
                         {**before[0], "com.apple.modelmanagerd": True, "com.apple.rapportd": True})

    def test_plist_expat_rejects_is_read_through_plutil_or_reported(self) -> None:
        # 26C91 ships a LaunchAgents plist whose XML declaration expat rejects ("not well-formed: line 1,
        # column 14"); launchd and plutil read it. The build must not stop there.
        odd = self.system / "System/Library/LaunchAgents/com.apple.odd.plist"
        odd.write_bytes(b'<?xml version=1.0?><plist><dict><key>Label</key><string>com.apple.odd</string></dict></plist>')
        good = plistlib.dumps({"Label": "com.apple.odd"})
        agents = self.system / "System/Library/LaunchAgents"
        with mock.patch.object(bni, "PLUTIL", self.system / "no-plutil"), mock.patch("builtins.print") as out:
            self.assertNotIn("com.apple.odd", bni.launchd_labels(agents))
        self.assertTrue(any("skipping unreadable com.apple.odd.plist" in str(c) for c in out.call_args_list))
        plutil = self.system / "plutil"
        plutil.write_bytes(b"")
        done = subprocess.CompletedProcess([], 0, stdout=good, stderr=b"")
        with mock.patch.object(bni, "PLUTIL", plutil), mock.patch.object(bni.subprocess, "run", return_value=done), \
                mock.patch("builtins.print"):
            self.assertIn("com.apple.odd", bni.launchd_labels(agents))

    def test_feature_flags_are_switched_off_per_domain(self) -> None:
        domain = self.data / "Library/Preferences/FeatureFlags/Domain"
        domain.mkdir(parents=True)
        (domain / "BluetoothFeatures.plist").write_bytes(plistlib.dumps(
            {"Other": {"Enabled": True}, "SmartRoutingMacOS": {"Enabled": True, "Note": 1}}))
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.disable_feature_flags(self.data, ["BluetoothFeatures/SmartRoutingMacOS", "MediaExperience/Some_Flag",
                                                  "BluetoothFeatures/Second"])
        self.assertEqual(plistlib.loads((domain / "BluetoothFeatures.plist").read_bytes()), {
            "Other": {"Enabled": True}, "SmartRoutingMacOS": {"Enabled": False, "Note": 1},
            "Second": {"Enabled": False}})
        self.assertEqual(plistlib.loads((domain / "MediaExperience.plist").read_bytes()),
                         {"Some_Flag": {"Enabled": False}})
        self.assertEqual(domain.stat().st_mode & 0o777, 0o755)
        for bad in ("NoSlash", "A/../B", "A/B/C", "/Flag", "Domain/"):
            with self.subTest(bad=bad), mock.patch("os.chown"), self.assertRaises(SystemExit):
                bni.disable_feature_flags(self.data, [bad])

    def test_no_sleep_keeps_other_power_settings(self) -> None:
        path = self.data / "Library/Preferences/com.apple.PowerManagement.plist"
        path.parent.mkdir(parents=True)
        path.write_bytes(plistlib.dumps({"AC Power": {"Display Sleep Timer": 10, "System Sleep Timer": 1,
                                                      "TCPKeepAlivePref": 1}}))
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.disable_sleep(self.data)
        self.assertEqual(plistlib.loads(path.read_bytes()), {"AC Power": {
            "TCPKeepAlivePref": 1, "Display Sleep Timer": 0, "System Sleep Timer": 0, "Disk Sleep Timer": 0,
            "DarkWakeBackgroundTasks": 0}, "Battery Power": bni.NO_SLEEP, "SystemPowerSettings": {"SleepDisabled": True}})

    def test_no_sleep_without_an_existing_file(self) -> None:
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.disable_sleep(self.data)
        prefs = plistlib.loads((self.data / "Library/Preferences/com.apple.PowerManagement.plist").read_bytes())
        self.assertEqual(prefs, {"AC Power": bni.NO_SLEEP, "Battery Power": bni.NO_SLEEP, "SystemPowerSettings": {"SleepDisabled": True}})

    def test_no_screensaver_agent(self) -> None:
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.disable_screensaver(self.data)
        agent = plistlib.loads((self.data / f"Library/LaunchAgents/{bni.NO_SCREENSAVER}.plist").read_bytes())
        self.assertTrue(agent["RunAtLoad"])
        self.assertEqual(agent["ProgramArguments"], ["/usr/bin/defaults", "-currentHost", "write",
                                                     "com.apple.screensaver", "idleTime", "-int", "0"])
        self.assertTrue(bni.build_parser().parse_args(["--no-screensaver"]).no_screensaver)
        self.assertFalse(bni.build_parser().parse_args([]).no_screensaver)

    def test_audiomxd_follows_the_owner_of_the_console(self) -> None:
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.audiomxd_with_user(self.data)
        daemon = plistlib.loads((self.data / f"Library/LaunchDaemons/{bni.AUDIOMXD}.plist").read_bytes())
        self.assertTrue(daemon["RunAtLoad"] and daemon["KeepAlive"])
        tools, log, owner = (Path(self.tmp.name, n) for n in ("tools", "log", "owner"))
        tools.mkdir()
        for name, body in (("stat", f'cat "{owner}"'), ("launchctl", f'echo "$1" >> "{log}"; [ "$1" != print ]'),
                           ("notifyutil", f'read -r uid; echo "$uid" > "{owner}"; echo changed')):
            (tools / name).write_text(f"#!/bin/sh\n{body}\n")
            (tools / name).chmod(0o755)
        shell, flag, script = daemon["ProgramArguments"]
        for path in ("/usr/bin/stat", "/bin/launchctl", "/usr/bin/notifyutil"):
            script = script.replace(path, str(tools / Path(path).name))
        for before, after, wanted in (("0", "501", ["print", "enable", "bootstrap", "disable"]), ("501", "0", ["disable", "bootout"])):
            owner.write_text(before)
            log.unlink(missing_ok=True)
            subprocess.run([shell, flag, script.replace("sleep 2", ":")], input=f"{after}\n", text=True, check=True)
            self.assertEqual(log.read_text().split()[-len(wanted):], wanted)

    def test_settings_index_agent_waits_for_the_first_pass(self) -> None:
        with mock.patch("os.chown"), mock.patch("builtins.print"):
            bni.keep_settings_index(self.data)
        agent = plistlib.loads((self.data / f"Library/LaunchAgents/{bni.SETTINGS_INDEX}.plist").read_bytes())
        self.assertTrue(agent["RunAtLoad"])
        written = Path(self.tmp.name, "written")
        defaults = Path(self.tmp.name, "defaults")
        defaults.write_text('#!/bin/sh\ncase "$*" in\n*" read "*done) echo "$DONE" ;;\n*" read "*osVersion) echo 27-3-1 ;;\n'
                            f'*) echo "$*" > "{written}" ;;\nesac\n')
        defaults.chmod(0o755)
        shell, flag, script = agent["ProgramArguments"]
        script = script.replace("/usr/bin/defaults", str(defaults))
        subprocess.run([shell, flag, script], env={"DONE": ""})
        self.assertFalse(written.exists())
        subprocess.run([shell, flag, script], env={"DONE": "1"}, check=True)
        self.assertEqual(written.read_text(), "-currentHost write com.apple.systemsettings.extensions LastIndexed "
                                              "-dict com.apple.systempreferences 27-3-1\n")

    def test_login_wallpaper_goes_under_the_account_uuid(self) -> None:
        guid = "2B493C47-23D2-46EC-9165-B0D78851BFA5"
        account = Path(self.tmp.name, "account.plist")
        account.write_bytes(plistlib.dumps({"name": ["user"], "uid": ["501"], "generateduid": [guid]}))
        heic = self.system / "System/Library/Wallpapers/.default/DefaultAerial.heic"
        heic.parent.mkdir(parents=True)
        heic.write_bytes(b"heic")
        link = self.system / "System/Library/CoreServices/DefaultDesktop.heic"
        link.parent.mkdir(parents=True)
        link.symlink_to("/System/Library/Wallpapers/.default/DefaultAerial.heic")  # absolute, as macOS ships it

        def sips(*cmd: str) -> str:
            self.assertEqual(cmd[:5], ("sips", "-s", "format", "png", str(heic)))
            Path(cmd[cmd.index("--out") + 1]).write_bytes(b"png")
            return ""

        with mock.patch("os.chown"), mock.patch("builtins.print"), mock.patch.object(bni, "run", side_effect=sips):
            bni.install_login_wallpaper(self.data, self.system, account)
        picture = self.data / "private/var/db/Wallpapers" / guid / "Wallpaper.png"
        self.assertEqual(picture.read_bytes(), b"png")
        self.assertEqual(picture.stat().st_mode & 0o777, 0o644)
        self.assertEqual(picture.parent.stat().st_mode & 0o777, 0o755)

    def test_login_wallpaper_without_a_default_picture_stops(self) -> None:
        account = Path(self.tmp.name, "account.plist")
        account.write_bytes(plistlib.dumps({"name": ["user"], "uid": ["501"],
                                            "generateduid": ["2B493C47-23D2-46EC-9165-B0D78851BFA5"]}))
        with self.assertRaises(SystemExit):
            bni.install_login_wallpaper(self.data, self.system, account)

    def test_arguments(self) -> None:
        self.assertTrue(bni.build_parser().parse_args(["--login-wallpaper"]).login_wallpaper)
        args = bni.build_parser().parse_args([])
        self.assertEqual((args.disable_services, args.no_sleep), ("", False))
        args = bni.build_parser().parse_args(["--disable-services", "a.b,c.d", "--no-sleep"])
        self.assertEqual((args.disable_services, args.no_sleep), ("a.b,c.d", True))
        self.assertEqual(bni.build_parser().parse_args([]).feature_flags_off, "")
        self.assertEqual(bni.build_parser().parse_args(["--feature-flags-off", "A/B"]).feature_flags_off, "A/B")


class TestInstallBundle(unittest.TestCase):
    def test_bundle_turns_on_windowserver_metal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp, "MalumMetal.bundle")
            (bundle / "Contents/MacOS").mkdir(parents=True)
            (bundle / "Contents/MacOS/MalumMetal").write_bytes(b"\xca\xfe\xba\xbe")
            data = Path(tmp, "data")

            def fake_run(*cmd):
                if cmd[0] == "ditto":
                    import shutil
                    shutil.copytree(cmd[1], cmd[2])

            with mock.patch.object(bni, "run", side_effect=fake_run), mock.patch.object(bni.os, "chown"), \
                    mock.patch("builtins.print"):
                bni.install_bundle(bundle, data)
            self.assertTrue((data / bni.WS_METAL_OPT_IN).is_file())
        src = (Path(__file__).resolve().parents[1] / "malum-metal/plugin/cpu/CpuDevice.m").read_text()
        self.assertIn('"/' + bni.WS_METAL_OPT_IN + '"', src)


if __name__ == "__main__":
    unittest.main()
