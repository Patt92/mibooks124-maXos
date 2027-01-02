"""What the Mi Book S needs on macOS' Data volume besides the kernel: programs, firmware and launchd jobs for Wi-Fi, Bluetooth, GPU, video, camera and touch.

build_nvme_image.py puts them into every image, so a new image is set up like the tablet the drivers were made on.
"""
from __future__ import annotations

import plistlib
import re
import secrets
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOME = "usr/local/malum"
# Built from this repository (scripts/build-tablet-tools.py).
BUILT = ("prebuilt/bin/malum-bluetool", "prebuilt/bin/malum-camerad", "prebuilt/bin/malum-touch-aim", "prebuilt/bin/malum-videod",
         "prebuilt/bin/malum-wallpaper")
PROGRAMS = ("malum-wlan/malum-modemd.pl", "malum-wlan/malum-wland.pl", "malum-bluetooth/malum-bluetooth.pl", *BUILT)
MODULES = ("malum-wlan/MalumStation.pm", "malum-wlan/MalumWpa.pm")
FIRMWARE = ("wlan", "bluetooth", "gpu", "video")
DAEMONS = ("malum-wlan/local.malum.modemd.plist", "malum-wlan/local.malum.wland.plist",
           "malum-bluetooth/local.malum.bluetool.plist", "malum-bluetooth/local.malum.bluetooth.plist", "malum-camera/local.malum.camerad.plist",
           "malum-video/local.malum.videod.plist")
AGENTS = ("malum-touch/local.malum.touch.plist", "malum-video/local.malum.wallpaper.plist")
DISABLED = ("com.apple.BlueTool",)  # malum-bluetool takes its place


def job(label: str, script: str) -> bytes:
    return plistlib.dumps({"Label": label, "RunAtLoad": True, "ProgramArguments": ["/bin/sh", "-c", script]})


OWN_JOBS = {
    # launchd of 27.3.1 starts DumpPanic in spite of its override, and it crashes again and again without Apple's panic store.
    "local.malum.dumppanic-off": "for i in 1 2 3 4 5 6; do /bin/launchctl bootout system/com.apple.DumpPanic 2>/dev/null; /bin/sleep 10; done; exit 0",
    # The kernel's messages of the start, before later ones push them out.
    "local.malum.bootlog": "/usr/sbin/sysctl kern.msgbuf=1048576; /sbin/dmesg > /private/var/log/malum-boot.log; "
                           "/bin/sleep 30; /sbin/dmesg > /private/var/log/malum-boot-30.log",
    # The kernel gives /dev/malum-touch to user 501. malum-touch-aim needs it for whoever is logged in, so it goes to the owner of the console;
    # twice, because loginwindow may hand the console over after the notification.
    "local.malum.touch-owner": 'own() { /usr/sbin/chown "$(/usr/bin/stat -f %u /dev/console)" /dev/malum-touch; }; '
                               "{ echo start; exec /usr/bin/notifyutil -w com.apple.coregraphics.GUIConsoleSessionChanged "
                               "-w com.apple.system.loginwindow.desktopUp; } | while read -r event; do own; /bin/sleep 2; own; done",
}


def check_address(text: str) -> str:
    """A device address as 02:11:22:33:44:55, not one for groups."""
    if not re.fullmatch(r"[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}", text) or int(text[:2], 16) & 1 or not int(text.replace(":", ""), 16):
        raise ValueError(f"{text!r} is not a device address such as 02:11:22:33:44:55")
    return text.lower()


def new_address() -> str:
    """A random address from the range for locally given ones."""
    return ":".join(f"{b:02x}" for b in (secrets.randbits(6) << 2 | 2, *secrets.token_bytes(5)))


def files(wifi_address: str = "", bluetooth_address: str = "") -> dict[str, tuple[bytes, int]]:
    """Path on the Data volume -> content and mode. Without an address the image gets one of its own."""
    out = {}
    for names, mode in ((PROGRAMS, 0o755), (MODULES, 0o644)):
        out.update({f"{HOME}/{Path(name).name}": ((ROOT / name).read_bytes(), mode) for name in names})
    for kind in FIRMWARE:
        found = sorted((ROOT / "third_party/firmware" / kind).iterdir())
        if not found:
            raise FileNotFoundError(f"third_party/firmware/{kind} is empty")
        out.update({f"{HOME}/{kind}-firmware/{path.name}": (path.read_bytes(), 0o644) for path in found})
    for name, address in (("wlan-address", wifi_address), ("bluetooth-address", bluetooth_address)):
        out[f"{HOME}/{name}"] = ((check_address(address or new_address()) + "\n").encode(), 0o644)
    for names, folder in ((DAEMONS, "LaunchDaemons"), (AGENTS, "LaunchAgents")):
        out.update({f"Library/{folder}/{Path(name).name}": ((ROOT / name).read_bytes(), 0o644) for name in names})
    out.update({f"Library/LaunchDaemons/{label}.plist": (job(label, script), 0o644) for label, script in OWN_JOBS.items()})
    return out
