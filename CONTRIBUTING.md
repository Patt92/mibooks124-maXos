# Contributing

Everyone, people and automated agents alike, follows [`AGENTS.md`](AGENTS.md).

## What's active

| Path | What it is | How it's checked |
|---|---|---|
| `malum-kext/` | Kernel drivers, C++20 | Freestanding AArch64 C++20 `-Werror` compile, then a boot test on the device |
| `malum-xlate/` | EL2 stub, EL1 translation, image packing | AArch64 `-Werror` EL2 build and the opcode translation unit tests |
| `malum-metal/` | Metal plug-in with CPU shader back end | Bundle build, raster and shader tests on the host, then the login window on the device |

## Checks

Run this from a clean checkout before you open a PR:

```bash
./scripts/check.sh
```

It needs `python3`, `clang++`, `ld.lld`, `llvm-objcopy`, `llvm-nm`, `aarch64-linux-gnu-gcc`,
`aarch64-linux-gnu-objcopy` and `aarch64-linux-gnu-readelf`, and stops if any are missing. `ruff` and
`clang-format` are skipped locally when they aren't installed, but CI requires them.

What it runs, in order:

1. `scripts/audit_repo.py`, which rejects Apple binaries, secrets and private workstation/scratch paths.
2. `git diff --check` on the working tree and on the committed range since `MALUM_DIFF_BASE` (or the merge base
   with `origin/main`), for whitespace errors and conflict markers.
3. `ruff check` over the Python.
4. `clang-format` on changed C/C++/ObjC lines.
5. Python syntax and host unit tests (`python3 -m unittest discover -s tests -v`). These cover `malum-xlate`
   opcode translation, `malum-kext` KPI generation and build portability.
6. The EL2 stub cross-compile (`aarch64-linux-gnu-gcc -Os -Wall -Wextra -Werror`), checking that the binary
   fits the stage-0 slot and has no RWX segments.
7. A freestanding C++20 cross-compile of `malum-kext` against synthetic KPI stubs, so every driver has to build
   without Apple inputs: `clang++ --target=aarch64-none-elf -std=c++20 -Wall -Wextra -Werror`.

## Environment variables

Build scripts default to paths inside the repo. Nothing should hardcode a workstation directory. Override with:

- `MALUM_WORK_DIR`: working directory for intermediate boot/kernel images (default `./build/work`)
- `MALUM_KC_REF`: your reference kernelcache, used when injecting `malum-kext`
- `MALUM_TFTP_DIR`: optional netboot TFTP output directory
- `MALUM_DIFF_BASE`: base commit for the diff checks in `scripts/check.sh`

## Legal

- Never commit Apple binaries, kernelcaches, IPSWs, `.metallib` archives, private SDKs, keys or personal paths.
- Keep upstream attribution and licenses in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Pull requests

Follow section 7 of [`AGENTS.md`](AGENTS.md), and say honestly what you actually
tested on (host, emulator, CI or a real device).
