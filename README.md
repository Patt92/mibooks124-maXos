# MiBookS-MaXos

MiBookS-MaXos brings Project Malum to the Xiaomi Mi Book S 12.4 (Snapdragon 8cx Gen 2, SC8180X).
Malum builds a raw disk image for running macOS on non-Apple ARM64 hardware. The image contains
the EFI boot chain, a patched XNU kernel with board drivers, the macOS APFS container and iSC.

**[Build and flash the image](INSTALL.md)** · [Build settings](INSTALL.md#build-profile) · [Hardware support](docs/MIBOOKS.md)

The default profile targets macOS 27.3.1 (26C91). Run `./system-image configure`, review the local
profile, then run `./system-image check` and `./system-image all` on an Apple silicon Mac.
Write **`images/mibooks-stick.img`** to the whole target disk. The intermediate `images/mibooks.img`
lacks the board's launcher.

The current Mi Book S builder imports the boot chain from an A51 disk image and retains its other
partitions. A standalone layout without those partitions is still pending. The port has booted on
hardware. A fresh build through all three stages still needs an end-to-end boot test.

## Layout

| Path | Contents |
|---|---|
| `system-image` | Profile wizard (`configure`), preflight (`check`), boot file, macOS image, stick image (`boot`, `image`, `stick`, `all`) |
| `malum-xlate/` | Kernelcache translation, EL1/EL2 code, packer, disk image; per device: [boards/](malum-xlate/boards/) |
| `malum-kext/` | Kernel drivers; what a new device needs is in its [README](malum-kext/README.md#adding-a-board) |
| `malum-metal/` | [Metal plug-in](malum-metal/README.md) that renders on the CPU |
| `prebuilt/` | The [built Metal plug-in](prebuilt/README.md), so a clone needs no Darwin LLVM/Mesa build |
| `downloads/`, `images/`, `logs/` | Your inputs (IPSW, keys), built images, logs. Their contents stay out of Git. |

Host checks: `bash scripts/check.sh` (no Apple files, no device, no sudo).

## Security

Experimental: the storage driver can write, and root SSH is enabled by default. See [SECURITY.md](SECURITY.md).

## Thanks

Thanks to cam396 for the original Project Malum ([MIT license](LICENSE)) and to CerteKim for
[GooglebookOS for the Xiaomi Book S 12.4](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4).

Other third-party code and its licences:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
