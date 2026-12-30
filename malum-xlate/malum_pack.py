#!/usr/bin/env python3
"""Pack a translated macOS vma2 kernelcache with malum_el2, DeviceTree, TrustCache and boot_args for one board (boards/).

The result is a directory of segments that build_efi.py puts into malum.efi, which copies each one to its physical address.
"""
import argparse, hashlib, json, os, struct, subprocess, uuid
from pathlib import Path

import boards
from appledt import DeviceTree, Property
from boards import common
import hw_identity
import kernel_builds as kb
from nvram import NVRAMBootSpec, empty_bank

SRC = Path(__file__).resolve().parent
WORK = Path(os.environ.get("MALUM_WORK_DIR", "build/work"))
DT_IN = Path(os.environ.get("MALUM_DOWNLOADS_DIR", "build/downloads")) / "DeviceTree.vma2macosap.bin"
KC_IMG = WORK / "vma2_arm64_e.img"
VIRT_BASE = 0xFFFFFE0006F04000  # of PHYS_BASE; the kernelcache starts at kernel_builds.VIRT_BASE


def align64(x): return (x + 63) & ~63


def set_timebase(dt: DeviceTree, hz: int, count: int) -> None:
    # EL2 checks CNTFRQ on each core.
    cpus = [f"/device-tree/cpus/cpu{i}" for i in range(count)]
    if not all(cpu in dt.nodes for cpu in cpus):
        raise ValueError("Missing CPU node in the vma2 DeviceTree")
    dt.set_u32("/device-tree", "clock-frequency", hz)
    for cpu in cpus:
        dt.put_u64(cpu, "timebase-frequency", hz)
        dt.put_u64(cpu, "fixed-frequency", hz)


def _tc_tlv(b: bytes, o: int):
    """One DER TLV; returns (tag, content_start, content_end) with bounds checked."""
    if o + 2 > len(b):
        raise ValueError("truncated TrustCache TLV")
    tag = b[o]; o += 1
    length = b[o]; o += 1
    if length & 0x80:
        nb = length & 0x7f
        if nb == 0 or o + nb > len(b):
            raise ValueError("invalid TrustCache TLV length")
        length = int.from_bytes(b[o:o + nb], "big")
        o += nb
    if o + length > len(b):
        raise ValueError("TrustCache TLV exceeds its container")
    return tag, o, o + length


def _tc_seq(b: bytes) -> list:
    pos, out = 0, []
    while pos < len(b):
        tag, vs, ve = _tc_tlv(b, pos)
        out.append((tag, b[vs:ve]))
        pos = ve
    return out


def _tc_payload(elems: list) -> bytes:
    for tag, value in elems:
        if tag == 0x04:
            return value
    raise ValueError("IM4P carries no TrustCache payload")


def unwrap_trustcache(raw: bytes) -> bytes:
    """Raw trust cache, or the payload of an IM4P/IMG4-wrapped one (as in IPSWs)."""
    if len(raw) >= 4 and struct.unpack_from("<I", raw, 0)[0] in (1, 2):
        return raw
    if raw[:1] != b"\x30":
        return raw
    _, pos, end = _tc_tlv(raw, 0)
    elems = _tc_seq(raw[pos:end])
    if not elems:
        raise ValueError("empty TrustCache container")
    if elems[0][1] == b"IM4P":
        return _tc_payload(elems)
    if elems[0][1] == b"IMG4":
        for tag, value in elems:
            if tag != 0x30:
                continue
            inner = _tc_seq(value)
            if inner and inner[0][1] == b"IM4P":
                return _tc_payload(inner)
        raise ValueError("IMG4 carries no IM4P")
    raise ValueError("unexpected TrustCache container")


def macho_cdhashes(bin_path: Path) -> list:
    b = bin_path.read_bytes()
    magic = struct.unpack_from("<I", b, 0)[0]
    slices = []
    if magic in (0xBEBAFECA, 0xCAFEBABE):  # FAT_MAGIC (big-endian on disk)
        nfat = struct.unpack_from(">I", b, 4)[0]
        for i in range(nfat):
            _cpu, _sub, soff, ssz, _al = struct.unpack_from(">IIIII", b, 8 + i * 20)
            slices.append(b[soff : soff + ssz])
    elif magic == 0xFEEDFACF:
        slices.append(b)
    else:
        raise AssertionError(f"Not 64-bit LE or Fat Mach-O: {bin_path} (magic={magic:#x})")

    hashes = []
    for sb in slices:
        assert struct.unpack_from("<I", sb, 0)[0] == 0xFEEDFACF, f"Slice not 64-bit LE Mach-O: {bin_path}"
        ncmds = struct.unpack_from("<I", sb, 16)[0]
        off = 32
        cs_off = cs_sz = 0
        for _ in range(ncmds):
            cmd, cmdsz = struct.unpack_from("<II", sb, off)
            if cmd == 0x1D:  # LC_CODE_SIGNATURE
                cs_off, cs_sz = struct.unpack_from("<II", sb, off + 8)
                break
            off += cmdsz
        assert cs_off and cs_sz, f"No LC_CODE_SIGNATURE in {bin_path}"
        sb_magic, sb_len, sb_cnt = struct.unpack_from(">III", sb, cs_off)
        assert sb_magic == 0xFADE0CC0, f"Not CSMAGIC_EMBEDDED_SIGNATURE in {bin_path}"
        found = False
        for i in range(sb_cnt):
            btype, boff = struct.unpack_from(">II", sb, cs_off + 12 + i * 8)
            cd_pos = cs_off + boff
            cd_magic, cd_len = struct.unpack_from(">II", sb, cd_pos)
            if cd_magic == 0xFADE0C02:  # CSMAGIC_CODEDIRECTORY
                hashes.append(hashlib.sha256(sb[cd_pos : cd_pos + cd_len]).digest()[:20])
                found = True
                break
        if not found:
            raise RuntimeError(f"No CodeDirectory found in {bin_path}")
    return hashes


def merge_trustcaches(args) -> bytes:
    mods = [unwrap_trustcache(Path(p.strip()).read_bytes()) for p in args.trustcaches.split(",") if p.strip()]
    # Merge all TrustCache v2 entry tables into ONE sorted Module 0 so XNU loads 100%
    # of entries (XNU skips external module indices >= 2 as engineering trustcaches).
    versions = [struct.unpack_from("<I", m, 0)[0] if len(m) >= 24 else None for m in mods]
    print(f"[PACK] TrustCache module versions: {versions}")
    if all(v in (1, 2) for v in versions):
        by_hash = {}
        base_uuid = mods[0][4:20]
        for m, ver in zip(mods, versions):
            cnt = struct.unpack_from("<I", m, 20)[0]
            esz = 24 if ver == 2 else 22  # v1 entry: cdhash[20], hash_type, flags
            assert len(m) == 24 + cnt * esz, f"Unexpected TCv{ver} size {len(m)} for {cnt} entries"
            for i in range(cnt):
                ent = m[24 + i * esz : 24 + (i + 1) * esz]
                cdhash = ent[:20]
                if cdhash not in by_hash:
                    # Clear constraint_category (byte 22) so unsealed Macintosh HD binaries
                    # never hit AMFI Launch Constraint Violations while keeping platform trust.
                    by_hash[cdhash] = ent[:22] + b"\x00\x00"
        if args.extra_bins:
            for bp in [Path(x.strip()) for x in args.extra_bins.split(",") if x.strip()]:
                for cdh in macho_cdhashes(bp):
                    # TrustCache v2 entry: 20B cdhash + hash_type(2=SHA256) + flags(0) + constraint(0) + pad(0)
                    by_hash[cdh] = cdh + bytes([2, 0, 0, 0])
                    print(f"[PACK] Added TrustCache CDHash for {bp.name}: {cdh.hex()}")
        if args.extra_cdhashes:
            for hx in [x.strip() for x in args.extra_cdhashes.split(",") if x.strip()]:
                cdh = bytes.fromhex(hx)
                assert len(cdh) == 20, f"Invalid 20-byte CDHash hex: {hx}"
                by_hash[cdh] = cdh + bytes([2, 0, 0, 0])
                print(f"[PACK] Added raw TrustCache CDHash: {cdh.hex()}")
        sorted_entries = [by_hash[k] for k in sorted(by_hash.keys())]
        merged = struct.pack("<I", 2) + base_uuid + struct.pack("<I", len(sorted_entries)) + b"".join(sorted_entries)
        tc_blob = struct.pack("<II", 1, 8) + merged
        print(f"[PACK] Merged {len(mods)} TrustCache files -> 1 module ({len(sorted_entries):,} entries, {len(tc_blob):,} B)")
    else:
        hdr_sz = 4 + 4 * len(mods)
        offs = []
        body = bytearray()
        for m in mods:
            while (hdr_sz + len(body)) % 16 != 0:
                body.append(0)
            offs.append(hdr_sz + len(body))
            body.extend(m)
        tc_blob = struct.pack(f"<I{len(mods)}I", len(mods), *offs) + bytes(body)
        print(f"[PACK] Packed {len(mods)} TrustCache modules ({len(tc_blob):,} B)")
    return tc_blob


def add_display_nodes(dt) -> None:
    """Only with the IOMobileFramebuffer services (malum-kext/display/framebuffer.cpp): the framework's getDisplayListNumber() counts these nodes by their
    device_type. WindowServer waits for that many services while it starts and leaves out the ones beyond, so there must be one node for each:
    the panel and the connector for an external display."""
    for name, kind in (("disp0", "display-subsystem"), ("dispext0", "ext-display-subsystem")):
        path = f"/device-tree/arm-io/{name}"
        dt.nodes[path] = {
            "name": Property("name", name.encode() + b"\x00"),
            "device_type": Property("device_type", kind.encode() + b"\x00"),
            "compatible": Property("compatible", b"malum,display\x00"),
        }
        dt.children.setdefault("/device-tree/arm-io", []).append(path)
        dt.children[path] = []


def root_match_partition(guid: str) -> bytes:
    """/chosen root-matching for one GPT partition, as boot_device.cpp installs it from root=PARTUUID=."""
    return (f"<dict><key>IOProviderClass</key><string>IOMedia</string><key>IOPropertyMatch</key><dict><key>UUID</key>"
            f"<string>{str(uuid.UUID(guid)).upper()}</string></dict></dict>").encode() + b"\0"


def write_segments(out: Path, top: int, segments) -> None:
    """Parts for malum.efi (build_efi.py --kernel), which copies each one to its physical address."""
    out.mkdir(parents=True, exist_ok=True)
    manifest = []
    for name, pa, data, limit in segments:
        if not data or pa + align64(len(data)) > limit:
            raise ValueError(f"{name} at {pa:#x} is empty or passes {limit:#x}")
        (out / f"{name}.bin").write_bytes(bytes(data).ljust(align64(len(data)), b"\0"))
        manifest.append({"name": name, "pa": pa})
    (out / "segments.json").write_text(json.dumps({"top": top, "segments": manifest}, indent=1) + "\n")


def build_el2(b, build) -> bytes:
    """malum_el2 for this board. The kernel decides the entry and the SMP hand-off addresses it uses."""
    elf, flat = WORK / "malum_el2.elf", WORK / "malum_el2.bin"
    subprocess.run([
        "aarch64-linux-gnu-gcc", "-ffreestanding", "-nostdlib", "-Os", "-Wall", "-Wextra", "-Werror",
        *boards.c_flags(b), "-mgeneral-regs-only", "-mstrict-align", *build.el2_defines(), "-static", "-fno-pie",
        "-Wl,--build-id=none", f"-Wl,-T,{SRC / 'malum_el2.ld'}", f"-Wl,--defsym=MALUM_EL2_BASE={b.EL2_PA:#x}",
        str(SRC / "malum_el2.S"), str(SRC / "malum_el2.c"), "-o", str(elf)], check=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(elf), str(flat)], check=True)
    entry = struct.unpack_from("<Q", elf.read_bytes(), 24)[0]
    if entry != b.EL2_PA:
        raise SystemExit(f"EL2 stub linked at {entry:#x}, malum.efi copies it to {b.EL2_PA:#x}")
    return flat.read_bytes()


def build_parser():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", choices=boards.NAMES, default="mibooks", help="board description in malum-xlate/boards/")
    ap.add_argument("--out", type=Path, default=None, help="output directory (default: WORK/<board>)")
    ap.add_argument("--cpus", type=int, default=None, help="cores for XNU (default: all the board has for it)")
    ap.add_argument("--trustcaches", required=True, help="Comma-separated raw/IM4P TrustCache files, merged into one module")
    ap.add_argument("--extra-bins", default="", help="Comma-separated ad-hoc signed Mach-O files whose CDHashes are trusted too")
    ap.add_argument("--extra-cdhashes", default="", help="Comma-separated CDHashes (40 hex digits) to trust too")
    ap.add_argument("--root-partuuid", default="", help="GPT GUID of the APFS partition to boot")
    ap.add_argument("--extra-args", default=None, help="Extra XNU boot-args (default: the board's BOOT_ARGS)")
    hw_identity.add_arguments(ap)
    return ap


def main():
    args = build_parser().parse_args()
    b = boards.load(args.board)
    out = args.out or WORK / b.NAME
    extra_args = b.BOOT_ARGS if args.extra_args is None else args.extra_args
    cpus = b.XNU_CORES if args.cpus is None else args.cpus
    if not 1 <= cpus <= b.XNU_CORES:
        raise SystemExit(f"--board {b.NAME} has {b.XNU_CORES} cores for XNU")
    memory = b.RAM_END - b.PHYS_BASE

    kc_blob = KC_IMG.read_bytes()
    build = kb.detect(kc_blob)
    if kb.macho_entry(kc_blob) != build.entry:
        raise SystemExit(f"{KC_IMG}: LC_UNIXTHREAD entry {kb.macho_entry(kc_blob):#x} != kernel_builds {build.entry:#x}")
    el2_blob = build_el2(b, build)
    print(f"[PACK] malum_el2 for macOS {build.version} ({build.build}), kernel entry {build.entry:#x}: {len(el2_blob)} bytes")

    dt = DeviceTree(DT_IN.read_bytes())
    for line in dt.resolve_placeholders():
        print(f"[PACK] DT placeholder {line}")
    tc_blob = merge_trustcaches(args)
    if len(tc_blob) > b.KC_PA - b.TC_PA:
        raise SystemExit(f"TrustCache too large: {len(tc_blob)}")
    top_kd = (b.BOOT_ARGS_PA + 0x10000 + 0x3FFFFF) & ~0x3FFFFF

    set_timebase(dt, b.TIMEBASE_HZ, b.CPU_COUNT)
    dt.set("/device-tree", "platform-name", b"vma2macos\x00")
    dt.put_u64("/device-tree/chosen", "dram-base", b.PHYS_BASE)
    dt.put_u64("/device-tree/chosen", "dram-size", memory)
    dt.put("/device-tree/chosen", "random-seed", os.urandom(256))
    dt.put("/device-tree/chosen", "protected-data-access", bytes(4))
    dt.put("/device-tree/chosen", "sepfw-load-at-boot", bytes(4))
    # No Apple SEP and no iBoot System Container (iSC) here. IOKit reads a 4-byte property of zeros as present, so has-xart has to
    # go for apfs_boot_util (mount-phase-1) to skip the xART volume.
    dt.nodes.get("/device-tree/defaults", {}).pop("has-xart", None)
    dt.nodes.get("/device-tree/defaults", {}).pop("force-sep-nonce", None)
    dt.nodes.get("/device-tree/filesystems-props", {}).pop("isc_size", None)
    nv_spec = NVRAMBootSpec(format="chrp-v2", bank_size=0x4000, bank_count=1, common_end=0x2000)
    dt.put("/device-tree/chosen", "nvram-proxy-data", empty_bank(nv_spec))
    dt.put("/device-tree/chosen", "nvram-bank-size", struct.pack("<I", 0x4000))
    dt.put("/device-tree/chosen", "nvram-bank-count", struct.pack("<I", 1))
    dt.put("/device-tree/chosen", "nvram-current-bank", struct.pack("<I", 0))
    dt.put("/device-tree/chosen", "nvram-total-size", struct.pack("<I", 0x4000))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", b.PHYS_BASE, memory))
    dt.put("/device-tree/chosen/memory-map", "TrustCache", struct.pack("<QQ", b.TC_PA, len(tc_blob)))
    dt.put("/device-tree/chosen/memory-map", "Framebuffer", struct.pack("<QQ", b.FB_PA, b.FB_RESERVE))
    if args.root_partuuid:
        dt.put("/device-tree/chosen", "root-matching", root_match_partition(args.root_partuuid))
    common.patch_devicetree(dt, b)
    if b.DISPLAY_ARG in extra_args.split():
        add_display_nodes(dt)
    dt.put("/device-tree/chosen", "firmware-fdt", bytes(16))  # boot_device.cpp: no firmware FDT
    for line in hw_identity.apply(dt, args):
        print(f"[PACK] DT identity {line}")
    dt_blob = dt.serialize_indexed()[0]

    ba = bytearray(0x1000)
    struct.pack_into("<HH", ba, 0, 2, 2)
    struct.pack_into("<QQQQ", ba, 8, VIRT_BASE, b.PHYS_BASE, memory, top_kd)
    struct.pack_into("<6Q", ba, 40, b.FB_PA, 0, b.FB_STRIDE, b.FB_WIDTH, b.FB_HEIGHT, 32)  # 0: text console
    struct.pack_into("<Q", ba, 0x60, VIRT_BASE + (b.DT_PA - b.PHYS_BASE))
    struct.pack_into("<I", ba, 0x68, len(dt_blob))
    # Without DB_NMI (0x4) in debug= arm64 XNU leaves panicDebugging off, so a panic ends in PSCI SYSTEM_RESET, where EL2
    # shows the panic log first, instead of waiting for a debugger nobody can attach (osfmk/kern/debug.c).
    cmdline = " ".join(["debug=0x14a", "-v", "keepsyms=1", "-vm_compressor_wk_sw", f"cpus={cpus}", extra_args.strip()]).strip().encode()
    # boot_args.CommandLine is char[BOOT_LINE_LENGTH=1024] at 0x6c; 0x470 onward are later fields.
    if len(cmdline) > 1023:
        raise SystemExit(f"boot-args are {len(cmdline)} bytes; XNU's CommandLine holds at most 1023 + NUL")
    ba[0x6C:0x6C + len(cmdline)] = cmdline
    struct.pack_into("<Q", ba, 0x478, memory)

    write_segments(out, top_kd, (
        ("el2", b.EL2_PA, el2_blob, b.EL2_PA + b.EL2_MAX_SIZE), ("trustcache", b.TC_PA, tc_blob, b.KC_PA),
        ("kernel", b.KC_PA, kc_blob, b.DT_PA), ("devicetree", b.DT_PA, dt_blob, b.BOOT_ARGS_PA),
        ("boot_args", b.BOOT_ARGS_PA, bytes(ba), b.PANIC_PA)))
    print(f"[PACK] boot-args: {cmdline.decode()}")
    print(f"[PACK] wrote {out}; next: build_efi.py --board {b.NAME} --kernel {out}")


if __name__ == "__main__":
    main()
