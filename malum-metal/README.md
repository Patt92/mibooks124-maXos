# malum-metal

`MalumMetal.bundle`, the Metal device macOS loads for the `MalumAccelerator` service
([malum-kext/display/](../malum-kext/display/)). It runs shaders and draws on the CPU and is the same for every device.

| Path | Contents |
|---|---|
| `plugin/cpu/` | Principal class (`CpuDevice.m`), buffers in host memory, the shader back end `mfcpu` |
| `plugin/mali/` | Optional render path for a Mali-G52. It needs a `MalumMali` kernel service, which no driver here publishes; without it everything runs on the CPU. |
| `air/` | Apple's shader bitcode (AIR) to Mesa NIR |
| `MalumV3DMetal.m` and the headers around it | Metal objects, encoders and the CPU compositor. The file also holds calls for a V3D GPU, which stay unused. |
| `mesa/` | Patches and compatibility headers for the Mesa build; `mesa/turnip/`: Turnip on the kernel driver of the Adreno 680 |
| `plugin/adreno/` | Render passes on the Adreno 680 through Turnip ([MIBOOKS.md](../docs/MIBOOKS.md#gpu-adreno-680)) |
| `tools/metallib.py` | Lists and extracts shaders from a `.metallib` |

## Building on Linux

Needs clang, LLD and LLVM 23, glslang, flex and bison, and a macOS SDK in `build/MacOSX.sdk`. The first four steps are needed once:

```bash
python3 scripts/build-mesa.py --target host
python3 scripts/build-mesa.py --target darwin --sdk build/MacOSX.sdk
python3 scripts/build-llvm-darwin.py --sdk build/MacOSX.sdk
python3 -m venv build/pytools && build/pytools/bin/pip install meson ninja mako pyyaml packaging
python3 scripts/build-metal-bundle.py --out build/metal/MalumMetal.bundle
```

`./system-image` installs a bundle only if it was built from the checked-out sources (`SOURCE.txt`,
[metal_source.py](../scripts/metal_source.py)) and adds its CDHashes to the boot trust cache.

## On the device

The bundle belongs in `/Library/GPUBundles`. WindowServer uses it only if `/private/var/db/malum-ws-metal` exists.
Kernel and bundle must match: the kernel names the bundle and its class
([metal_device.hpp](../malum-kext/display/metal_device.hpp)). Log: `/private/tmp/malum-cpu.log`.

Tests: `tests/test_metal_raster.py`, `tests/test_metal_bundle.py` and `tests/test_mfcpu.py` on Linux;
`tests/metal.sh <bundle executable>` on a Mac; `tests/metal/mfcpu_probe.m` on the device.
