# Prebuilt Metal plug-in

`metal/MalumMetal.bundle` is the plug-in from [malum-metal/](../malum-metal/README.md), so that a fresh clone needs no
Darwin build of LLVM and Mesa. `./system-image` uses it when there is no local build in `build/metal/`. It accepts either only if
its `SOURCE.txt` matches the checked-out sources ([metal_source.py](../scripts/metal_source.py)); the test
`test_prebuilt_bundle_is_built_from_these_sources` fails until this directory is rebuilt after a change.

| | |
|---|---|
| Build | `scripts/build-metal-bundle.py` on Linux |
| Executable SHA-256 | `c4014be19ff79c22975da73ec0c34159cbb730e94c4f7e4387d3ec131a190e68` |
| CDHashes | arm64 `2e8b0022d57be06a51352914b5f0f1de205e4237`, arm64e `579c6f7b764961a677d728ceb502479d6118dbf9` |
| Run on a device | Mi Book S 12.4: WindowServer uses this file |

It contains no Apple code. Parts of Mesa (MIT) and LLVM (Apache-2.0 WITH LLVM-exception) are linked in; their notices are in the bundle.
The signature is ad hoc and does not cover the resources; trust comes from the CDHashes in the boot trust cache. Do not sign it again
with `codesign`: that changes the CDHashes, and WindowServer then refuses the bundle.

To update it, after a run on the device:

```bash
python3 scripts/build-metal-bundle.py --out build/metal/MalumMetal.bundle
rm -r prebuilt/metal && cp -a build/metal prebuilt/metal
```

## Programs for the tablet

`bin/` has `malum-bluetool` ([source](../malum-bluetooth/malum-bluetool.c)), `malum-camerad` ([source](../malum-camera/README.md)), `malum-touch-aim`
([source](../malum-touch/aim.m)),
`malum-videod` and `malum-wallpaper` ([source](../malum-video/README.md)), built with
`python3 scripts/build-tablet-tools.py`. `SOURCES.txt` holds the SHA-256 of the sources; a test fails when they have changed since.
