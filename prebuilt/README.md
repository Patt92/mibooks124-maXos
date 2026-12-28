# Prebuilt Metal plug-in

`metal/MalumMetal.bundle` is the plug-in from [malum-metal/](../malum-metal/README.md), so that a fresh clone needs no
Darwin build of LLVM and Mesa. `./system-image` uses it when there is no local build in `build/metal/`. It accepts either only if
its `SOURCE.txt` matches the checked-out sources ([metal_source.py](../scripts/metal_source.py)); the test
`test_prebuilt_bundle_is_built_from_these_sources` fails until this directory is rebuilt after a change.

| | |
|---|---|
| Build | 2026-12-28, `scripts/build-metal-bundle.py` on Linux |
| Executable SHA-256 | `2c79681a54039cad15547654d0aa139b8ee2be85d3cd94919159bfc2254b9219` |
| CDHashes | arm64 `0c3e3f48c7db527ab66ab77050e25f77a313ea3b`, arm64e `a45acb609b1a6f34b84ba70c63984a76de93237e` |
| Run on a device | Mi Book S 12.4, 2026-12-28: WindowServer uses this file |

It contains no Apple code. Parts of Mesa (MIT) and LLVM (Apache-2.0 WITH LLVM-exception) are linked in; their notices are in the bundle.
The signature is ad hoc and does not cover the resources; trust comes from the CDHashes in the boot trust cache. Do not sign it again
with `codesign`: that changes the CDHashes, and WindowServer then refuses the bundle.

To update it, after a run on the device:

```bash
python3 scripts/build-metal-bundle.py --out build/metal/MalumMetal.bundle
rm -r prebuilt/metal && cp -a build/metal prebuilt/metal
```
