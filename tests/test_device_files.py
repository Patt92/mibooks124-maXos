"""What every image gets for the tablet's hardware (malum-xlate/device_files.py), and the files of other makers it comes from."""
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "malum-xlate"))
import build_nvme_image as image  # noqa: E402
import device_files  # noqa: E402


class TestThirdParty(unittest.TestCase):
    def test_files_and_manifests_agree(self):
        for folder, files in (("bootchain", "files"), ("firmware", ".")):
            base = ROOT / "third_party" / folder
            listed = {f["path"]: (f["bytes"], f["sha256"]) for f in json.loads((base / "manifest.json").read_text())["files"]}
            found = {p.relative_to(base / files).as_posix(): (p.stat().st_size, hashlib.sha256(p.read_bytes()).hexdigest())
                     for p in (base / files).rglob("*") if p.is_file() and p.name != "manifest.json"}
            with self.subTest(folder=folder):
                self.assertEqual(found, listed)

    def test_built_programs_are_those_of_the_sources(self):
        spec = importlib.util.spec_from_file_location("tools", ROOT / "scripts/build-tablet-tools.py")
        tools = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tools)
        self.assertEqual((ROOT / "prebuilt/bin/SOURCES.txt").read_text(), tools.record(), "run scripts/build-tablet-tools.py")


class TestDeviceFiles(unittest.TestCase):
    def test_every_program_a_job_starts_is_installed(self):
        files = device_files.files()
        for name, (content, _) in files.items():
            if name.endswith(".plist"):
                for path in re.findall(r"/usr/local/malum/[\w.-]+", " ".join(plistlib.loads(content)["ProgramArguments"])):
                    with self.subTest(job=name, path=path):
                        self.assertTrue(any(f == path[1:] or f.startswith(path[1:] + "/") for f in files))
        for path in ("bluetooth-firmware/crbtfw21.tlv", "gpu-firmware/a680_gmu.bin", "gpu-firmware/a680_sqe.fw", "wlan-firmware/wlanmdsp.mbn",
                     "video-firmware/qcvss8180.mbn"):
            self.assertIn("usr/local/malum/" + path, files)

    def test_addresses(self):
        own = lambda files: [files[f"usr/local/malum/{n}-address"][0].decode() for n in ("wlan", "bluetooth")]  # noqa: E731
        self.assertEqual(own(device_files.files("02:AA:00:00:00:01", "02:aa:00:00:00:02")), ["02:aa:00:00:00:01\n", "02:aa:00:00:00:02\n"])
        self.assertEqual(len({a for _ in range(4) for a in own(device_files.files())}), 8)
        for _ in range(200):
            self.assertEqual(int(device_files.check_address(device_files.new_address())[:2], 16) & 3, 2)
        for bad in ("01:00:00:00:00:01", "00:00:00:00:00:00", "02:aa:00:00:01", "02-aa-00-00-00-01", "02:aa:00:00:00:01; rm"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                device_files.check_address(bad)

    def test_installed_on_the_data_volume(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(os, "chown"):
            data = Path(tmp)
            overrides = data / "private/var/db/com.apple.xpc.launchd/disabled.plist"
            overrides.parent.mkdir(parents=True)
            overrides.write_bytes(plistlib.dumps({"com.apple.ftpd": True}))
            image.install_device_files(data, "", "")
            self.assertEqual(plistlib.loads(overrides.read_bytes()), {"com.apple.ftpd": True, "com.apple.BlueTool": True})
            self.assertEqual((data / "usr/local/malum/malum-wland.pl").stat().st_mode & 0o777, 0o755)
            self.assertTrue((data / "Library/LaunchDaemons/local.malum.modemd.plist").is_file())


if __name__ == "__main__":
    unittest.main()
