"""Hygiene tests: kext boot-arg documentation sync and malum_pack.py CLI parsing."""

import importlib.util
import re
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
KEXT_DIR = REPO_ROOT / "malum-kext"
PACK_PATH = REPO_ROOT / "malum-xlate" / "malum_pack.py"


def _load_malum_pack():
    if str(PACK_PATH.parent) not in sys.path:
        sys.path.insert(0, str(PACK_PATH.parent))
    spec = importlib.util.spec_from_file_location("malum_pack_cli", PACK_PATH)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestBootArgDocs(unittest.TestCase):
    def test_every_boot_arg_appears_in_kext_readme_table(self):
        pat = re.compile(r'kpi_PE_parse_boot_argn\s*\(\s*"([^"]+)"')
        used_keys = set()
        for src in sorted(KEXT_DIR.rglob("*.[ch]pp")):
            used_keys.update(pat.findall(src.read_text(encoding="utf-8")))
        self.assertTrue(used_keys, "expected at least one kpi_PE_parse_boot_argn call")

        readme = (KEXT_DIR / "README.md").read_text(encoding="utf-8")
        table_keys = set(re.findall(r"^\|\s*`([a-zA-Z0-9_]+)`\s*\|", readme, flags=re.MULTILINE))
        missing = sorted(used_keys - table_keys)
        self.assertEqual(missing, [], f"Boot-args missing from malum-kext/README.md table: {missing}")


class TestMalumPackCli(unittest.TestCase):
    def test_defaults(self):
        mod = _load_malum_pack()
        args = mod.build_parser().parse_args(["--trustcaches", "a.trustcache"])
        self.assertIsNone(args.cpus)  # all cores the board has for XNU
        self.assertIsNone(args.extra_args)  # the board's BOOT_ARGS
        self.assertIn(args.board, mod.boards.NAMES)

    def test_boards_are_complete(self):
        mod = _load_malum_pack()
        for name in mod.boards.NAMES:
            b = mod.boards.load(name)
            with self.subTest(board=name):
                self.assertEqual(b.NAME, name)
                self.assertEqual(len(b.CPU_ORDER), b.CPU_COUNT)
                self.assertLessEqual(b.XNU_CORES, b.CPU_COUNT)
                self.assertTrue(b.BOOT_ARGS and b.DISPLAY_ARG and b.SHIM_FLAGS)
        with self.assertRaisesRegex(ValueError, "unknown board"):
            mod.boards.load("nope")


if __name__ == "__main__":
    unittest.main()
