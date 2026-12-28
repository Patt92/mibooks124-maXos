#!/usr/bin/env python3
"""Build Malum for the Xiaomi Mi Book S 12.4 (SC8180X) from one JSON config.

  configure   interactively create or edit a local profile
  check       inspect profile, IPSW identity, tools and space without starting a build
  boot    build images/boot/MALUM.EFI (translated kernel with malum_el2 and the drivers) — Linux or macOS
  image   build images/<out> from images/boot — macOS with sudo (APFS needs macOS)
  stick      put macOS next to GooglebookOS in one image: dual boot
  bootchain  make an image with macOS alone, with its own boot menu
  all     boot, image and stick

The IPSW is a user-supplied file; nothing from Apple is in the repository.
Config: config/system-image.json (copy config/system-image.example.json). The password is read
from MALUM_PASSWORD or asked for; a password in the file requires the file to be 0600.
See docs/MIBOOKS.md.
"""
from __future__ import annotations

import argparse
import getpass
import hashlib
import importlib.util
import os
import plistlib
import shutil
import subprocess as sp
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
XLATE = ROOT / "malum-xlate"
KEXT = ROOT / "malum-kext"
BOOT = ROOT / "images/boot"
WORK = ROOT / "build/system-image"
ROOTFS = ROOT / "build/macos27-rootfs"
# Metal bundle to install and trust: the local build (scripts/build-metal-bundle.py,
# `python3 scripts/build-metal-bundle.py --out build/metal/MalumMetal.bundle`), else
# prebuilt/, the committed build (see prebuilt/README.md), so a fresh clone needs no Darwin LLVM/Mesa build.
# Either must have been built from the checked-out sources (metal_source.py).
BUNDLES = ("build/metal/MalumMetal.bundle",
           "prebuilt/metal/MalumMetal.bundle")

sys.path.insert(0, str(XLATE))
import boards  # noqa: E402
import bootchain  # noqa: E402
import build_efi  # noqa: E402
import extract_ipsw  # noqa: E402
import kernel_builds as kb  # noqa: E402
import macos_account  # noqa: E402
import mibooks_stick  # noqa: E402
sys.path.insert(0, str(ROOT / "scripts"))
import system_config as profiles  # noqa: E402
import metal_source  # noqa: E402
from system_config import CONFIG, ConfigError, SUPPORTED, defaults, load_config, path_of  # noqa: E402,F401

BOARD = boards.load("mibooks")


SSD_WRITE_ARG = "malum_nvme=2"


def boot_args(cfg: dict) -> str:
    """XNU arguments for this image. Without graphics.display the text console keeps the panel."""
    touch = [f"malum_touch_{name}={cfg['touch'][f'{name}_percent']}" for name in ("scroll", "momentum") if cfg["touch"][f"{name}_percent"] != 100]
    args = " ".join([BOARD.BOOT_ARGS, *([BOARD.DISPLAY_ARG] if cfg["graphics"]["display"] else []), *touch,
                     *([SSD_WRITE_ARG] if cfg["storage"]["write_ssd"] else []),
                     *os.environ.get("MALUM_EXTRA_BOOT_ARGS", "").split()])  # for experiments, e.g. malum_gpu_port=1
    return " ".join(dict.fromkeys(args.split()))


def metal_bundle() -> Path | None:
    """The first bundle of BUNDLES that exists. One built from other sources stops the build instead of
    being installed or skipped for the next one."""
    want = None
    for value in BUNDLES:
        bundle = ROOT / value
        if not (bundle / "Contents/MacOS/MalumMetal").is_file():
            continue
        want = want or metal_source.fingerprint(ROOT)
        have = metal_source.recorded(bundle)
        if have != want:
            raise SystemExit(
                f"{value} was built from {'other sources' if have else 'an unrecorded source state'} "
                f"({(have or 'no SOURCE.txt')[:12]}, checkout {want[:12]}). Rebuild it with "
                f"`python3 scripts/build-metal-bundle.py --out <new>/MalumMetal.bundle` "
                f"and move it to {Path(value).parent}, or remove {Path(value).parent}.")
        return bundle
    return None


def run(cmd: list, env: dict | None = None, sudo: bool = False) -> None:
    line = " ".join(str(c) for c in cmd)
    print(f"+ {line}", flush=True)
    sp.run([*(["sudo"] if sudo else []), *(str(c) for c in cmd)], env=env, check=True)


def toolchain_env() -> dict:
    spec = importlib.util.spec_from_file_location("toolchain", ROOT / "scripts/toolchain.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return {**os.environ, **module.prepare()}


def extraction_is_current(work: Path, downloads: Path, rootfs: Path, build: str, trustcaches: list[str]) -> bool:
    """Whether the IPSW data extracted earlier belongs to `build`: the kernelcache in the work directory is
    that build's (kernel_builds.detect; 26C62 and 26C91 differ only in their LC_UUID), the DeviceTree is
    there and so is every TrustCache the IPSW names. A work directory left by another release is not
    reused: its kernel and TrustCaches under a newer system left that system's binaries untrusted
    (`not in trust cache` for the dyld shared cache on the board, 2026-12-22)."""
    raw = work / "vma2_raw.img"
    if not raw.is_file() or not (downloads / "DeviceTree.vma2macosap.bin").is_file():
        return False
    try:
        found = kb.detect(raw.read_bytes()).build
    except ValueError:
        return False
    return found == build and bool(trustcaches) and all((rootfs / name).is_file() for name in trustcaches)


def build_boot(cfg: dict) -> None:
    if not cfg["root_partuuid"]:
        raise SystemExit("root_partuuid is empty: the GPT GUID of the macOS APFS partition (docs/MIBOOKS.md)")
    BOOT.mkdir(parents=True, exist_ok=True)
    work = WORK / "work"
    work.mkdir(parents=True, exist_ok=True)
    ROOTFS.mkdir(parents=True, exist_ok=True)
    env = toolchain_env()
    ipsw = path_of(cfg["ipsw"])
    build = SUPPORTED[cfg["os"]]
    env.update(MALUM_WORK_DIR=str(work), MALUM_DOWNLOADS_DIR=str(WORK / "downloads"),
               MALUM_ROOTFS_DIR=str(ROOTFS), MALUM_IPSW=str(ipsw), MALUM_BUILD=build)
    names = extract_ipsw.trustcache_names(ipsw)
    if extraction_is_current(work, WORK / "downloads", ROOTFS, build, names):
        print(f"reusing the extracted IPSW data of {build} in {work} and {WORK / 'downloads'}", flush=True)
    else:
        run([sys.executable, XLATE / "extract_ipsw.py", ipsw], env)
        if not extraction_is_current(work, WORK / "downloads", ROOTFS, build, names):
            raise SystemExit(f"{ipsw.name}: the extracted kernelcache or TrustCaches are not those of {build}")
    run([sys.executable, "-I", XLATE / "malum_xlate.py"], env)
    run([sys.executable, "-I", XLATE / "inject_el1_shim.py", "--board", BOARD.NAME, "--work-dir", work], env)
    run([sys.executable, KEXT / "build_malum_kext.py", "--board", BOARD.NAME,
         "--kc-ref", work / "vma2_arm64.img", "--kc-in", work / "vma2_arm64_e.img",
         "--kc-out", work / "vma2_arm64_e.img", "--build-dir", work / "kext"], env)
    # only this IPSW's: the directory may hold the TrustCaches of other releases built here
    trustcaches = ",".join(str(ROOTFS / name) for name in names)
    packed = work / BOARD.NAME
    pack = [sys.executable, XLATE / "malum_pack.py", "--board", BOARD.NAME, "--trustcaches", trustcaches,
            "--out", packed, "--root-partuuid", cfg["root_partuuid"], "--extra-args", boot_args(cfg)]
    bundle = metal_bundle()
    shown = (bundle.relative_to(ROOT) if bundle.is_relative_to(ROOT) else bundle) if bundle else "none (no Metal)"
    print(f"Metal bundle: {shown}", flush=True)
    if bundle:
        pack += ["--extra-bins", bundle / "Contents/MacOS/MalumMetal"]  # WindowServer needs a trusted CDHash
    if cfg["extra_cdhashes"]:
        pack += ["--extra-cdhashes", cfg["extra_cdhashes"]]
    for key, value in cfg["hardware"].items():
        if value:
            pack += [f"--{key.replace('_', '-')}", value]
    run(pack, env)
    logo = work / "bootlogo.bin"
    run([sys.executable, XLATE / "bootlogo.py", "--ipsw", ipsw, "--build", build, "--out", logo], env)
    run([sys.executable, XLATE / "build_efi.py", "--board", BOARD.NAME, "--out", WORK / "efi", "--kernel", packed, "--logo", logo], env)
    data = (WORK / "efi/malum.efi").read_bytes()
    (BOOT / "MALUM.EFI").write_bytes(data)
    (BOOT / "INFO.TXT").write_text(
        f"Project Malum, {BOARD.PRODUCT_NAME} ({BOARD.SOC_NAME}), macOS {cfg['os']} ({build})\n"
        f"boot-args: {boot_args(cfg)}\nroot partition: {cfg['root_partuuid']}\n")
    digest = hashlib.sha256(data).hexdigest()
    (BOOT / "SHA256SUMS").write_text(f"{digest}  MALUM.EFI\n")
    print(f"{BOOT / 'MALUM.EFI'}: {digest}")


def account_record(cfg: dict, work: Path) -> tuple[Path, Path | None]:
    """Write the uid-501 account record (0600) and, for auto_login, /etc/kcpassword."""
    secret = os.environ.get("MALUM_PASSWORD") or cfg["account"]["password"]
    if not secret:
        secret = getpass.getpass(f"password for {cfg['account']['name']}: ")
        if secret != getpass.getpass("repeat: "):
            raise SystemExit("the passwords differ")
    rec = macos_account.record(cfg["account"]["name"], secret, realname=cfg["account"]["full_name"])
    path = work / "account.plist"
    if path.exists():
        path.unlink()
    path.parent.mkdir(parents=True, exist_ok=True)
    macos_account.write_private(path, plistlib.dumps(rec, fmt=plistlib.FMT_BINARY))
    kc = None
    if cfg["account"]["auto_login"]:
        kc = work / "kcpassword"
        kc.write_bytes(macos_account.kcpassword(secret))
        kc.chmod(0o600)
    return path, kc


def build_image(cfg: dict) -> None:
    if sys.platform != "darwin":
        raise SystemExit("the APFS image needs macOS with /usr/bin/aea; build boot files here, "
                         "then run `image` on the Mac (or write BOOT another way)")
    ipsw = path_of(cfg["ipsw"])
    run([sys.executable, XLATE / "extract_os_images.py", "--ipsw", ipsw, "--out", ROOTFS])
    out = path_of(cfg["out"])
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [sys.executable, XLATE / "build_nvme_image.py", "--board", BOARD.NAME, "--rootfs-dir", ROOTFS,
           "--boot-dir", BOOT, "--out", out, "--size", cfg["size"],
           "--build", SUPPORTED[cfg["os"]]]
    # Only the existing --account path creates a user and marks Setup Assistant complete.
    if cfg["skip_setup"]:
        record, kcpassword = account_record(cfg, WORK / "image")
        # the login wallpaper as a ready PNG: decoding the HEIC on the board comes too late
        cmd += ["--account", record, "--login-wallpaper"]
        if kcpassword:
            cmd += ["--kcpassword", kcpassword]
    if cfg["hostname"]:
        cmd += ["--hostname", cfg["hostname"]]
    for key in ("wifi_address", "bluetooth_address"):
        if cfg["network"][key]:
            cmd += [f"--{key.replace('_', '-')}", cfg["network"][key]]
    if cfg["timezone"]:
        cmd += ["--timezone", cfg["timezone"]]
    if cfg["language"]:
        cmd += ["--language", cfg["language"]]
    if not cfg["power"]["sleep"]:
        cmd.append("--no-sleep")
    if not cfg["power"]["screensaver"]:
        cmd.append("--no-screensaver")
    if cfg["services"]["disabled"]:
        cmd += ["--disable-services", ",".join(cfg["services"]["disabled"])]
    if cfg["services"]["feature_flags_off"]:
        cmd += ["--feature-flags-off", ",".join(cfg["services"]["feature_flags_off"])]
    if cfg["ssh"]["enabled"]:
        key = path_of(cfg["ssh"]["authorized_keys"])
        cmd += ["--root-ssh-key" if cfg["ssh"]["root"] else "--user-ssh-key", key]
    if (bundle := metal_bundle()):
        cmd += ["--metal-bundle", bundle]
    run(cmd, sudo=True)
    print(f"\nmacOS: {out}\nNot for dd yet: ./system-image bootchain makes a disk image with macOS "
          "alone, ./system-image stick one with GooglebookOS and macOS.")


def stick_path(cfg: dict) -> Path:
    out = path_of(cfg["out"])
    return out.with_name(out.stem + "-stick.img")


def build_stick(cfg: dict) -> None:
    base, macos, efi = path_of(cfg["googlebookos"]), path_of(cfg["out"]), BOOT / "MALUM.EFI"
    for path, hint in ((base, "the GooglebookOS image (profile: googlebookos)"), (macos, "run ./system-image image on a Mac"),
                       (efi, "run ./system-image boot")):
        if not path.is_file():
            raise SystemExit(f"{path} is missing: {hint}")
    if not shutil.which("mcopy"):
        raise SystemExit("mtools is missing (Mac: brew install mtools)")
    out = stick_path(cfg)
    try:
        mibooks_stick.create_image(base, macos, efi, cfg["root_partuuid"], out)
    except (mibooks_stick.StickError, ValueError, OSError, sp.CalledProcessError) as error:
        raise SystemExit(f"STOP: {error}") from None
    print(f"\nStick image, ready for dd: {out} ({out.stat().st_size / 1e9:.1f} GB)")


def build_bootchain(cfg: dict) -> None:
    macos, efi = path_of(cfg["out"]), BOOT / "MALUM.EFI"
    out = macos.with_name(macos.stem + "-macos.img")
    for path, hint in ((macos, "run ./system-image image on a Mac"), (efi, "run ./system-image boot")):
        if not path.is_file():
            raise SystemExit(f"{path} is missing: {hint}")
    if not shutil.which("mformat"):
        raise SystemExit("mtools is missing (Mac: brew install mtools)")
    try:
        chain = bootchain.load()
        menu = build_efi.build_menu(WORK / "efi", mac_only=True, env=toolchain_env())
        bootchain.create_image(chain, menu, macos, efi, cfg["root_partuuid"], out)
    except (mibooks_stick.StickError, ValueError, OSError, sp.CalledProcessError) as error:
        raise SystemExit(f"STOP: {error}") from None
    print(f"\nmacOS image, ready for dd: {out} ({out.stat().st_size / 1e9:.1f} GB)")
    if SSD_WRITE_ARG.encode() not in efi.read_bytes():
        print("For a USB drive only: this kernel cannot write to the internal SSD. For the SSD set storage.write_ssd in the\n"
              "profile and run ./system-image boot again.")


def main() -> int:
    ap = argparse.ArgumentParser(prog="system-image", description="Mi Book S 12.4 · Profil, Vorprüfung und Build")
    ap.add_argument("--config", type=Path, default=CONFIG, help="lokales JSON-Profil")
    commands = ap.add_subparsers(dest="command", required=True)
    commands.add_parser("configure", help="Profil im Terminal bearbeiten")
    commands.add_parser("check", help="Profil, Werkzeuge und Platz prüfen (kein Build)")
    commands.add_parser("boot", help="images/boot/MALUM.EFI bauen")
    commands.add_parser("image", help="macOS-Image bauen (nur Mac)")
    commands.add_parser("stick", help="fertiges Stick-Image bauen: GooglebookOS und macOS")
    commands.add_parser("bootchain", help="fertiges Image nur mit macOS und eigenem Boot-Menü bauen")
    commands.add_parser("all", help="boot, image und stick nacheinander (nur Mac)")
    args = ap.parse_args()
    try:
        if args.command == "configure":
            profiles.configure(args.config)
            return 0
        cfg = load_config(args.config)
        if args.command == "check":
            return profiles.check(cfg, metal_bundle(), BOOT)
    except (ValueError, OSError, sp.SubprocessError) as error:
        print(f"system-image: {error}", file=sys.stderr)
        return 2
    except (EOFError, KeyboardInterrupt):
        print("Abgebrochen.", file=sys.stderr)
        return 130
    if args.command == "boot":
        build_boot(cfg)
    elif args.command == "image":
        build_image(cfg)
    elif args.command == "stick":
        build_stick(cfg)
    elif args.command == "bootchain":
        build_bootchain(cfg)
    else:
        build_boot(cfg)
        build_image(cfg)
        build_stick(cfg)
    return 0


if __name__ == "__main__":
    sys.exit(main())
