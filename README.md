# Project Malum

Runs the Apple silicon build of macOS on ARM64 devices that are not from Apple. Supported today: Xiaomi Mi Book S 12.4
(Snapdragon 8cx Gen 2, SC8180X) with macOS 27.3.1 (26C91) from a USB stick, next to GooglebookOS. State, measurements
and open points: [docs/MIBOOKS.md](docs/MIBOOKS.md).

`./system-image configure` → `./system-image check` → `./system-image boot` writes `images/boot/MALUM.EFI`, which
belongs in the root of the stick's EFI partition. It runs on Linux and macOS; a fresh IPSW needs liblzfse on Linux.

## Layout

| Path | Contents |
|---|---|
| `system-image` | Profile wizard (`configure`), preflight (`check`), boot file and disk image (`boot`, `image`, `all`) |
| `malum-xlate/` | Kernelcache translation, EL1/EL2 code, packer, disk image; per device: [boards/](malum-xlate/boards/) |
| `malum-kext/` | Kernel drivers; what a new device needs is in its [README](malum-kext/README.md#adding-a-board) |
| `malum-metal/` | [Metal plug-in](malum-metal/README.md) that renders on the CPU |
| `prebuilt/` | The [built Metal plug-in](prebuilt/README.md), so a clone needs no Darwin LLVM/Mesa build |
| `downloads/`, `images/`, `logs/` | Your inputs (IPSW, keys), built images, logs. Their contents stay out of Git. |

Host checks: `bash scripts/check.sh` (no Apple files, no device, no sudo).

## Security

Experimental: the storage driver can write, and root SSH is enabled by default. See [SECURITY.md](SECURITY.md).

## Thanks

Thanks to cam396 for the original Project Malum ([MIT license](LICENSE)). Other third-party code and its licences:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
