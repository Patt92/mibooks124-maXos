"""A small DeviceTree with the nodes of the stock vma2 one that board code edits."""
from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "malum-xlate"))
from appledt import DeviceTree, Property  # noqa: E402


def _node(props: dict[str, bytes], children: list[bytes] = ()) -> bytes:
    out = struct.pack("<2I", len(props), len(children))
    for name, value in props.items():
        out += name.encode().ljust(32, b"\0") + struct.pack("<I", len(value))
        out += value + b"\0" * ((-len(value)) % 4)
    return out + b"".join(children)


def stock_like_dt() -> DeviceTree:
    """Synthetic tree with the node shapes of the stock vma2 DeviceTree that the board edits touch
    (values follow DeviceTree.vma2macosap of 26B131)."""
    s = lambda v: v.encode() + b"\0"  # noqa: E731
    cpus = [_node({"name": s(f"cpu{i}"), "reg": struct.pack("<I", i), "state": s("waiting")}) for i in range(8)]
    arm_io_children = [
        _node({"name": s("uart0"), "compatible": s("arm,pl011"), "reg": struct.pack("<QQ", 0x10010000, 0x10000)}),
        _node({"name": s("gic"), "compatible": b"gic,vmapple1\0ARM,gicv3\0",
               "reg": struct.pack("<6Q", 0, 0x10000, 0x10000, 0x400000, 0xFFF0000, 0x10000)}),
        _node({"name": s("pl031-rtc"), "compatible": s("ARM,pl031"), "reg": struct.pack("<QQ", 0x10050000, 0x1000)}),
        *[_node({"name": s(n)}) for n in ("aes", "avp-ctrr", "avp-sealed-registers", "avp-rtc", "pvpanic",
                                          "pcie", "pl061-buttons", "iosurface-mapper", "gfx",
                                          "cpu-debug-interface")],
    ]
    root = _node({"name": s("device-tree")}, [
        _node({"name": s("chosen")}),
        _node({"name": s("pram"), "device_type": s("pram"), "reg": bytes(16)}),
        _node({"name": s("cpus")}, cpus),
        _node({"name": s("arm-io"), "ranges": struct.pack("<3Q", 0, 0x10000000, 0x70000000)}, arm_io_children),
        _node({"name": s("defaults"), "serial-device": struct.pack("<I", 8)}),
        _node({"name": s("product"), "product-name": s("VirtualMac2,1"), "product-description": s("x")}),
        _node({"name": s("port-virtual-1")}),
    ])
    return DeviceTree(root)
