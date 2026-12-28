"""The boot menu of the internal SSD (malum-xlate/efi/menu.c): keys, countdown, files it starts, picture."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which("clang"), "needs clang")
class TestBootMenu(unittest.TestCase):
    FLAGS = ()

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.exe = Path(cls.dir.name) / "menu"
        subprocess.run(["clang", "-std=gnu11", "-O1", "-g", "-fshort-wchar", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=undefined", *cls.FLAGS, "-I", ROOT / "malum-xlate", ROOT / "tests/boot_menu_driver.c", "-o", cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_menu(self, keys):
        self.picture = Path(self.dir.name) / "picture"
        return subprocess.run([self.exe, keys, self.picture], check=True, capture_output=True, text=True).stdout.split("\n")[:-1]

    MAC, LOGO, DEBUG, OTHER = "0 ms \\MALUM-EL2LAUNCH.EFI", "verbose 0, text 0", "verbose 1, text 7", "verbose 0, text 7"

    def test_starts_macos_by_itself(self):
        self.assertEqual(self.run_menu(""), ["8000 ms \\MALUM-EL2LAUNCH.EFI", self.LOGO])

    def test_keys(self):
        self.assertEqual(self.run_menu("e"), [self.MAC, self.LOGO])
        self.assertEqual(self.run_menu("3"), [self.MAC, self.DEBUG])
        self.assertEqual(self.run_menu("de"), [self.MAC, self.DEBUG])
        self.assertEqual(self.run_menu("4"), ["0 ms \\MALUM-EL2PREV.EFI", self.LOGO])
        self.assertEqual(self.run_menu("1"), ["0 ms \\A51\\a51-el2launch.efi", self.OTHER])
        self.assertEqual(self.run_menu("5"), ["reset 2"])
        self.assertEqual(self.run_menu("uue"), ["reset 0"])

    def test_a_key_stops_the_clock(self):
        self.assertEqual(self.run_menu("x"), ["waits"])

    def test_failed_start_comes_back(self):
        self.assertEqual(self.run_menu("f2"), [self.MAC, "waits"])
        self.assertEqual(self.run_menu("f21"), [self.MAC, "0 ms \\A51\\a51-el2launch.efi", self.OTHER])

    def test_picture_is_turned(self):
        """The chosen entry's bar runs along the panel's rows, in the columns of its line counted from the right."""
        self.run_menu("x")
        data = self.picture.read_bytes()
        pixel = lambda x, y: int.from_bytes(data[(x * 1600 + 1599 - y) * 4:][:4], "little")
        self.assertEqual(pixel(440, 6 * 104 + 5), 0x0A64D8)
        self.assertEqual(pixel(440, 5 * 104 + 5), 0x1C1C1E)
        self.assertEqual(pixel(100, 6 * 104 + 5), 0x1C1C1E)


class TestMacOnlyMenu(TestBootMenu):
    """The menu of a disk with macOS alone. The picture and a failed start are checked as above, with its own entries."""
    FLAGS = ("-DMALUM_MAC_ONLY",)
    TEST, OLD = "0 ms \\MALUM-EL2TEST.EFI", "0 ms \\MALUM-EL2OLD.EFI"

    def test_keys(self):
        for keys, want in (("e", [self.MAC, self.LOGO]), ("1", [self.MAC, self.LOGO]), ("2", [self.MAC, self.DEBUG]),
                           ("de", [self.MAC, self.DEBUG]), ("3", [self.TEST, self.LOGO]), ("4", [self.OLD, self.LOGO]),
                           ("5", ["reset 2"]), ("6", ["reset 0"])):
            with self.subTest(keys=keys):
                self.assertEqual(self.run_menu(keys), want)

    def test_failed_start_comes_back(self):
        self.assertEqual(self.run_menu("f1"), [self.MAC, "waits"])

    def test_picture_is_turned(self):
        self.run_menu("x")
        data = self.picture.read_bytes()
        self.assertEqual(int.from_bytes(data[(440 * 1600 + 1599 - 5 * 104 - 5) * 4:][:4], "little"), 0x0A64D8)

    def test_one_start_of_the_test_kernel(self):
        self.assertEqual(self.run_menu("o"), [self.TEST, self.LOGO])
        self.assertEqual(self.run_menu("or"), ["8000 ms \\MALUM-EL2LAUNCH.EFI", self.LOGO])  # the marker stays: not again and again
        self.assertEqual(self.run_menu("of"), [self.TEST, "8000 ms \\MALUM-EL2LAUNCH.EFI", self.LOGO])  # then macOS as usual

    def test_starts_macos_without_a_panel(self):
        self.assertEqual(self.run_menu("n"), [self.MAC, self.LOGO])


if __name__ == "__main__":
    unittest.main()
