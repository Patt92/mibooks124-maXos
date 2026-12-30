# Prebuilt Metal plug-in

`metal/MalumMetal.bundle` is the plug-in from [malum-metal/](../malum-metal/README.md), so that a fresh clone needs no
Darwin build of LLVM and Mesa. `./system-image` uses it when there is no local build in `build/metal/`. It accepts either only if
its `SOURCE.txt` matches the checked-out sources ([metal_source.py](../scripts/metal_source.py)); the test
`test_prebuilt_bundle_is_built_from_these_sources` fails until this directory is rebuilt after a change.

| | |
|---|---|
| Build | `scripts/build-metal-bundle.py` on Linux |
| Executable SHA-256 | `613943cae137734232754ee7e1e3503eccd6ee3079aa335582989ed88a8fc402` |
| CDHashes | arm64 `69e54b97a636b1ab32eebac5404e8d07d8464ce0`, arm64e `04e5cb4121489c4310cb9182ffdd298072bd17d2` |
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
([source](../malum-touch/aim.m)) and
`malum-videod` ([source](../malum-video/README.md)), built with
`python3 scripts/build-tablet-tools.py`. `SOURCES.txt` holds the SHA-256 of the sources; a test fails when they have changed since.
