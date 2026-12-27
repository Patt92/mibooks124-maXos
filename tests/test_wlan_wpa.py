"""malum-wlan/MalumWpa.pm against published vectors."""
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which("perl"), "needs perl")
class TestWpa(unittest.TestCase):
    def perl(self, code: str) -> str:
        run = subprocess.run(["perl", "-I", ROOT / "malum-wlan", "-MMalumWpa=pmk,ptk,unwrap,key_message,parse_key_message,mic_ok", "-we", code],
                             capture_output=True, text=True, check=False)
        self.assertEqual(run.stderr, "")
        return run.stdout

    def test_master_key(self) -> None:  # IEEE 802.11-2020, J.4.2
        self.assertEqual(self.perl('print unpack "H*", pmk("password", "IEEE")'), "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")
        self.assertEqual(self.perl('print unpack "H*", pmk("ThisIsAPassword", "ThisIsASSID")'),
                         "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af")
        self.assertEqual(self.perl('print unpack "H*", pmk("0F" x 32, "x")'), "0f" * 32)
        self.assertEqual(self.perl('print defined eval { pmk("short", "x") } ? 1 : 0'), "0")

    def test_unwrap(self) -> None:  # RFC 3394, 4.1
        code = ('my $r = unwrap(pack("H*", "000102030405060708090a0b0c0d0e0f"), pack("H*", "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5%s"));'
                ' print defined $r ? unpack("H*", $r) : "no"')
        self.assertEqual(self.perl(code.replace("%s", "")), "00112233445566778899aabbccddeeff")
        self.assertEqual(self.perl(code.replace("%s", "").replace("cfe5", "cfe4")), "no")
        self.assertEqual(self.perl(code.replace("%s", "00")), "no")

    def test_messages(self) -> None:
        self.assertEqual(self.perl('my $m = key_message(0x10a, "\\0" x 7 . "\\5", "n" x 32, "data", "k" x 16); my $k = parse_key_message($m . "pad");'
                                   ' print join ",", length $m, $k->{info}, unpack("H*", $k->{replay}), $k->{data}, mic_ok($k, "k" x 16) ? 1 : 0,'
                                   ' mic_ok($k, "x" x 16) ? 1 : 0, defined parse_key_message(substr $m, 0, 102) ? 1 : 0'),
                         "103,266,0000000000000005,data,1,0,0")


if __name__ == "__main__":
    unittest.main()
