"""Host tests of the video decoder: the messages between VideoToolbox and the video program, the decoder's power, memory and start,
its message queues, and what files say about their video."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class TestVideo(unittest.TestCase):
    def run_driver(self, source: str) -> None:
        c = source.endswith(".c")
        compiler = shutil.which("clang" if c else "clang++") or shutil.which("gcc" if c else "g++")
        if not compiler:
            self.skipTest("no host compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "driver"
            subprocess.run([compiler, "-std=gnu11" if c else "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=undefined", "-I", str(ROOT / "malum-kext"), "-I", str(ROOT / "malum-video"),
                            str(ROOT / "tests" / source), "-o", str(exe)], check=True)
            done = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_messages(self) -> None:
        self.run_driver("video_message_driver.cpp")

    def test_decoder_start(self) -> None:
        self.run_driver("venus_driver.cpp")

    def test_queues_and_bitstreams(self) -> None:
        self.run_driver("venus_queue_driver.c")


if __name__ == "__main__":
    unittest.main()
