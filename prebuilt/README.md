# Prebuilt ROCK 3A Metal plug-in

`rock3a-metal/MalumRock3aMetal.bundle` is the Metal plug-in that runs on the board. It contains the
CPU shader back end (mfcpu) and the Mali-G52 render path (mfmali). A fresh clone can use it directly,
because building it needs a Darwin LLVM and Mesa build
(see [docs/ROCK3A.md](../docs/ROCK3A.md#cpu-shader-back-end-mfcpu)). `./rock3a-image` takes it when
there is no local build in `build/rock3a-metal/`. It installs either only if its `SOURCE.txt` matches the
checked-out sources ([scripts/metal_source.py](../scripts/metal_source.py)), and the host test
`test_prebuilt_bundle_is_built_from_these_sources` fails until this directory is rebuilt after a change to
them. It adds the CDHashes from
`rock3a-metal/CDHASHES.txt` to the BOOT trust cache and installs the bundle into
`/Library/GPUBundles`.

| | |
|---|---|
| Build | 2026-12-25, `python3 scripts/build-rock3a-metal-bundle.py --mali-cache DIR` on Linux from `3b5df69`; byte-identical to the board's mali77 build of 2026-12-24 |
| Executable SHA-256 | `3cdf8b6198121987558d84f87de764962a5f61077084c5066276e9eaa6845669` |
| CDHashes | arm64 `23354092f65fc1c24322032684904c7e3ce26fc0`, arm64e `175bc38f4714e5c1fa5b6b3e6f71804390869172` |
| Verified | mali77 ran on the ROCK 3A with macOS 27.3.1 from 2026-12-24 (BOOT `ae5cbb60`): login window, sessions with System Settings, Safari and Photos on the Mali-G52 |
| Change from mali45 | knob file read at most once a second, iconservicesagent on one Metal thread, pipeline cache keyed by the compiler, plus the Mali fixes of mali46 to mali77 (docs/ROCK3A.md) |

The bundle's two kinds of files:

- `Contents/MacOS/MalumRock3aMetal`: built from this repository's sources and statically linked Mesa and
  LLVM. No Apple code is linked in.
- `Contents/Resources/mali-cache/<key>.bin`: five precompiled Mali-G52 programs, among them QuartzCore's
  `fixed_vert_lph_gen` / `fixed_frag_lph_cpf` (render targets RGBA16Float and BGRA8). They are machine code
  that this project's host tool (`malum-metal/rock3a/mali/mali_pipe_survey.c`) compiled from the shader
  bitcode in macOS 27.3's (26C62) `QuartzCore.framework/.../default.metallib`, with the constants
  WindowServer uses; the shaders themselves are Apple's. They are in Git by the maintainer's decision of
  2026-12-22, because the Bifrost compiler needs 20 s and 520 MB for one of them and froze the board. A
  program is used only if its key (the shader's NIR, the compile inputs) matches; on any other macOS build
  it is ignored and that shader runs on the CPU. Deleting the directory has the same effect and nothing
  else. Whether the keys match on 27.3.1 is not checked. How they are made:
  [docs/ROCK3A.md](../docs/ROCK3A.md) ("Shader cache for QuartzCore's uber shader").

The bundle's resources are not sealed: the signature is the linker's ad-hoc CodeDirectory over the
executable, and trust comes from the boot trust cache. The cache files therefore do not change the CDHashes. Do not re-sign it with `codesign`. Re-signing changes the CDHashes, and
WindowServer then refuses the bundle.

It statically links parts of Mesa (MIT) and LLVM (Apache-2.0 WITH LLVM-exception): see
[licenses/mesa.txt](../licenses/mesa.txt), [licenses/mesa-runtime.txt](../licenses/mesa-runtime.txt) and
[licenses/llvm.txt](../licenses/llvm.txt).

To update it after a new board-verified build:

```bash
python3 scripts/build-rock3a-metal-bundle.py --out build/rock3a-metal/MalumRock3aMetal.bundle --mali-cache DIR
git rm -r prebuilt/rock3a-metal/MalumRock3aMetal.bundle
cp -a build/rock3a-metal/MalumRock3aMetal.bundle build/rock3a-metal/CDHASHES.txt prebuilt/rock3a-metal/
```
