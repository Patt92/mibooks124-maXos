# Minimal SIP (`csr_active_config`) Audit & Bisect Plan

Project Malum currently boots macOS 27.2.1 (`26B131`) with `csr_active_config = 0x1ff7` (all 13 standard XNU SIP flags enabled except `CSR_ALLOW_KERNEL_DEBUGGER`). This document records where Malum sets the CSR value, analyzes each bit statically.

## 1. Where Malum Sets `csr_active_config`

Malum does **not** set `csr-active-config` via the Apple DeviceTree (`/chosen/asmb/lp-sip0` is absent in Malum's DeviceTree), XNU `boot-args`, or CHRP NVRAM (`malum-xlate/nvram.py` emits an empty bank).

Instead, `csr_active_config` is patched directly into the translated `vma2` (`26B131`) kernelcache in **`malum-xlate/inject_el1_shim.py`** via `patch_csr_config()` (called from `one_time_patches()` on fresh injection, and optionally on `--reinject` when `--csr-config` is supplied):

| Site | Kernelcache VA (`26B131`) | Original | Patched | Purpose |
|---|---|---|---|---|
| `csr_active_config` global (26B131; 26C62: `0xFFFFFE0007956858`) | `0xFFFFFE000794A3F8` (`CSR_ACTIVE_CONFIG_VA`) | `0x00000000` | `<csr_config>` (default `0x1FF7`) | Sets the active `csr_config_t` bitmask read by `csr_check()` |
| `csr_bootstrap` zero-store | `0xFFFFFE000A84A814` (`CSR_BOOTSTRAP_ZERO_VA`) | `0xB903FA9F` (`str wzr, [x20, #0x3f8]`) | `0xD503201F` (`nop`) | Prevents `csr_bootstrap` from clearing `csr_active_config` when `/chosen/asmb/lp-sip0` is absent (PR #12) |

Related APFS root-authentication patches live immediately after `patch_csr_config()` in `one_time_patches()` (`malum-xlate/inject_el1_shim.py`):
- `0xFFFFFE0009BCC3EC`: `_is_root_hash_authentication_required` -> `mov w0, #0; ret`
- `0xFFFFFE0009BD431C`: `_apfs_vfsop_mount` sealed-snapshot lookup branch -> `nop`

Note: Older documentation (`README.md`) previously referred to `0x1fff`; PR #12 changed the value to `0x1ff7` because bit 3 (`CSR_ALLOW_KERNEL_DEBUGGER = 0x8`) causes `debug=0x14e` in `boot-args` to hang boot.

## 2. XNU `CSR_ALLOW_*` Bit-by-Bit Analysis (`0x1ff7`)

| Bit | Mask | XNU Constant (`bsd/sys/csr.h`) | Role | Static Analysis for Malum | Tested |
|---:|---|---|---|---|---|
| 0 | `0x0001` | `CSR_ALLOW_UNTRUSTED_KEXTS` | Allow loading unsigned/untrusted kexts | Malum links its kext directly into the kernelcache; no runtime `kextload` | Not tested |
| 1 | `0x0002` | `CSR_ALLOW_UNRESTRICTED_FS` | Unrestricted writes to SIP-protected paths & system `launchctl` | Likely **required** for `/Library/GPUBundles/MalumMetal.bundle` trust (`Metal.framework` `_rootless_check_trusted_class`) and `malum-quiet.sh` / `malum-time-mdns.sh` (`launchctl kickstart` fails with `rc=150` when SIP blocks it) | Not tested |
| 2 | `0x0004` | `CSR_ALLOW_TASK_FOR_PID` | Allow `task_for_pid()` on protected processes | Not needed for normal desktop boot | Not tested |
| 3 | `0x0008` | `CSR_ALLOW_KERNEL_DEBUGGER` | Enable kernel debugger | **Forbidden** (already cleared in `0x1ff7`; causes `debug=0x14e` boot hang) | Confirmed OFF (PR #12) |
| 4 | `0x0010` | `CSR_ALLOW_APPLE_INTERNAL` | Allow Apple internal features | Not expected to be needed | Not tested |
| 5 | `0x0020` | `CSR_ALLOW_UNRESTRICTED_DTRACE` | Allow unrestricted DTrace | Not needed for normal boot | Not tested |
| 6 | `0x0040` | `CSR_ALLOW_UNRESTRICTED_NVRAM` | Allow unrestricted NVRAM writes | Malum uses an in-memory CHRP NVRAM bank; test whether `nvram`/keystore touch protected vars | Not tested |
| 7 | `0x0080` | `CSR_ALLOW_DEVICE_CONFIGURATION` | Allow MDM/DEP device configuration | Not needed | Not tested |
| 8 | `0x0100` | `CSR_ALLOW_ANY_RECOVERY_OS` | Allow booting any RecoveryOS | Not needed | Not tested |
| 9 | `0x0200` | `CSR_ALLOW_UNAPPROVED_KEXTS` | Allow unapproved third-party kexts | Malum kext is prelinked into kernelcache | Not tested |
| 10 | `0x0400` | `CSR_ALLOW_EXECUTABLE_POLICY_OVERRIDE` | Override executable policy | `MalumMetal` and helper tools are in TrustCache; verify on the device | Not tested |
| 11 | `0x0800` | `CSR_ALLOW_UNAUTHENTICATED_ROOT` | Boot from unauthenticated/unsealed APFS root | Likely **required** alongside the APFS patches for unsealed `Macintosh HD` root mounting | Not tested |
| 12 | `0x1000` | `CSR_ALLOW_RESEARCH_GUESTS` | Allow research guests | Not expected to be needed on real hardware | Not tested |

**Initial minimal candidate (`--csr-config minimal`):** `0x0802` (`CSR_ALLOW_UNRESTRICTED_FS | CSR_ALLOW_UNAUTHENTICATED_ROOT`). The default remains `0x1ff7` (`baseline`) until a test on the device proves a smaller mask.

## 3. Host-Side Tooling (`inject_el1_shim.py --csr-config`)

`malum-xlate/inject_el1_shim.py` accepts `--csr-config` on both fresh injection and `--reinject`:

```bash
# Fresh inject with the current baseline (0x1ff7)
python3 malum-xlate/inject_el1_shim.py

# Fast bisect on an already-injected kernelcache using a per-run copy
python3 malum-xlate/inject_el1_shim.py --reinject \
    --kc-in build/work/vma2_arm64_e.img \
    --kc-out build/work/vma2_arm64_e.csr_0x802.img \
    --csr-config minimal

# Explicit hex mask or comma-separated flag names
python3 malum-xlate/inject_el1_shim.py --reinject \
    --kc-in build/work/vma2_arm64_e.img \
    --kc-out build/work/vma2_arm64_e.csr_0x0.img \
    --csr-config strict

python3 malum-xlate/inject_el1_shim.py --reinject \
    --kc-in build/work/vma2_arm64_e.img \
    --kc-out build/work/vma2_arm64_e.csr_custom.img \
    --csr-config unrestricted_fs,unauthenticated_root
```

`CSR_ALLOW_KERNEL_DEBUGGER` (`0x8`) is rejected by default to prevent accidental boot hangs; pass `--allow-kernel-debugger` only if deliberately testing kernel debugging.
