"""Board descriptions. A board is boards/<name>.py plus boards/<name>.h; everything else in malum-xlate is shared.

boards/<name>.py defines (boards/mibooks.py is the example):
  NAME, PRODUCT_NAME, SOC_NAME, DRAM_TYPE, CPU_FLAGS (compiler), SHIM_FLAGS (interrupt controller of the EL1 shim)
  CPU_ORDER (XNU core -> hardware core), CPU_COUNT, XNU_CORES, CPU_MAX_HZ, TIMEBASE_HZ
  RAM_BASE, RAM_END, HOLE_START, HOLE_END (0, 0 without a hole), the areas of boards/common.py layout(), the framebuffer FB_*
  GICD_PA, GICR_PA with sizes, ARM_IO_BASE, ARM_IO_SIZE (window that covers all registers and stand-ins)
  BOOT_ARGS (selects the kext suite), DISPLAY_ARG (starts the display service)
boards/<name>.h repeats core numbers and addresses for C; tests/test_mibooks.py shows how to keep both in sync.
"""
from __future__ import annotations

import importlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
NAMES = tuple(sorted(p.stem for p in HERE.glob("*.py") if p.with_suffix(".h").is_file()))


def load(name: str):
    if name not in NAMES:
        raise ValueError(f"unknown board {name}; known: {', '.join(NAMES)}")
    return importlib.import_module(f"boards.{name}")


def c_flags(board) -> list[str]:
    return [*board.CPU_FLAGS, f'-DBOARD_HEADER="boards/{board.NAME}.h"', f"-I{HERE.parent}"]
