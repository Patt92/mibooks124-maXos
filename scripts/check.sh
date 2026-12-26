#!/usr/bin/env bash
# Unified local & CI verification entrypoint for Project Malum.
# Runs entirely on a Linux host without proprietary Apple binaries.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

# Explicit dependency preflight contract
REQUIRED_TOOLS=(
    python3
    clang++
    ld.lld
    llvm-objcopy
    llvm-nm
    aarch64-linux-gnu-gcc
    aarch64-linux-gnu-objcopy
    aarch64-linux-gnu-readelf
)
MISSING_TOOLS=()
for tool in "${REQUIRED_TOOLS[@]}"; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        MISSING_TOOLS+=("$tool")
    fi
done
if [ "${#MISSING_TOOLS[@]}" -gt 0 ]; then
    echo "ERROR: missing required toolchain binaries: ${MISSING_TOOLS[*]}" >&2
    exit 1
fi

TMP_WORK="$(mktemp -d "${TMPDIR:-/tmp}/malum-check.XXXXXX")"
trap 'rm -rf "$TMP_WORK"' EXIT

echo "=== [1/7] Repository hygiene, secret, binary & portability audit ==="
python3 scripts/audit_repo.py

echo "=== [2/7] Git whitespace & conflict marker check (working tree + commit range) ==="
if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    git diff --check
    DIFF_BASE="${MALUM_DIFF_BASE:-}"
    if [ -n "$DIFF_BASE" ] && ! git cat-file -e "${DIFF_BASE}^{commit}" 2>/dev/null; then
        DIFF_BASE=""
    fi
    if [ -z "$DIFF_BASE" ] && git rev-parse --verify origin/main >/dev/null 2>&1; then
        DIFF_BASE="$(git merge-base origin/main HEAD || true)"
    fi
    if [ -n "$DIFF_BASE" ] && [ "$DIFF_BASE" != "$(git rev-parse HEAD)" ]; then
        echo "[DIFF] Checking committed range ${DIFF_BASE:0:10}..HEAD"
        git diff --check "${DIFF_BASE}..HEAD"
    fi
else
    echo "[SKIP] Not inside a git worktree"
fi

echo "=== [3/7] Python static lint (ruff) ==="
if command -v ruff >/dev/null 2>&1; then
    ruff check malum-kext malum-xlate malum-metal scripts tests
elif [ -n "${CI:-}" ]; then
    echo "ERROR: ruff is required in CI" >&2
    exit 1
else
    echo "[SKIP] ruff not installed locally"
fi

echo "=== [4/7] C/C++/ObjC formatting check on changed lines (clang-format) ==="
if command -v clang-format >/dev/null 2>&1 && git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    DIFF_BASE="${MALUM_DIFF_BASE:-}"
    if [ -n "$DIFF_BASE" ] && ! git cat-file -e "${DIFF_BASE}^{commit}" 2>/dev/null; then
        DIFF_BASE=""
    fi
    if [ -z "$DIFF_BASE" ] && git rev-parse --verify origin/main >/dev/null 2>&1; then
        DIFF_BASE="$(git merge-base origin/main HEAD || true)"
    fi
    if [ -n "$DIFF_BASE" ]; then
        python3 - "$DIFF_BASE" <<'PY'
import re, subprocess, sys
from pathlib import Path

base = sys.argv[1]
diff = subprocess.check_output(
    ["git", "diff", "-U0", "--diff-filter=ACMR", base, "--", "*.c", "*.cc", "*.cpp", "*.h", "*.hpp", "*.m", "*.mm"],
    text=True,
)
cur_file = None
ranges: dict[str, list[str]] = {}
for line in diff.splitlines():
    if line.startswith("+++ b/"):
        f = line[6:]
        if re.match(r"^(malum-kext|malum-xlate|malum-metal)/", f) and not re.search(
            r"(v3d_packet_v71_pack|v3d71_shaders_gen)\.h$", f
        ):
            cur_file = f
        else:
            cur_file = None
    elif cur_file and line.startswith("@@ "):
        m = re.search(r"\+(\d+)(?:,(\d+))?", line)
        if m:
            start = int(m.group(1))
            count = int(m.group(2)) if m.group(2) is not None else 1
            if count > 0:
                ranges.setdefault(cur_file, []).append(f"{start}:{start + count - 1}")

if not ranges:
    print("[FMT] No changed active C/C++/ObjC lines in range")
    sys.exit(0)

failed = False
for f, rlist in sorted(ranges.items()):
    if not Path(f).is_file():
        continue
    cmd = ["clang-format", "--dry-run", "--Werror", "--style=file"]
    for r in rlist:
        cmd.append(f"--lines={r}")
    cmd.append(f)
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
        failed = True
    else:
        print(f"[FMT] PASS {f} ({', '.join(rlist)})")

if failed:
    sys.exit(1)
PY
    fi
elif [ -n "${CI:-}" ]; then
    echo "ERROR: clang-format is required in CI" >&2
    exit 1
else
    echo "[SKIP] clang-format or git unavailable"
fi

echo "=== [5/7] Deterministic Python unit & mutation tests ==="
python3 -m unittest discover -s tests -v

echo "=== [6/7] Freestanding AArch64 EL2 micro-hypervisor build (-Werror, zero RWX) ==="
for board in $(cd malum-xlate && python3 -c 'import boards; print(*boards.NAMES)'); do
    python3 malum-xlate/build_efi.py --board "$board" --out "$TMP_WORK/efi-$board"
    if aarch64-linux-gnu-readelf -lW "$TMP_WORK/efi-$board/malum_el2.elf" | grep -E 'LOAD.*RWE'; then
        echo "ERROR: EL2 $board ELF contains an RWX LOAD segment!" >&2
        exit 1
    fi
done

echo "=== [7/7] Freestanding C++20 malum-kext cross-compile (-Werror, synthetic KPI) ==="
for board in mibooks; do
    python3 malum-kext/build_malum_kext.py \
        --board "$board" \
        --compile-only \
        --synthetic-kpi \
        --build-dir "$TMP_WORK/kext-$board"
    if [ -e "$TMP_WORK/kext-$board/malum_kext_ro.bin" ] || [ -e "$TMP_WORK/kext-$board/malum_kext_rx.bin" ] || [ -e "$TMP_WORK/kext-$board/malum_kext_rw.bin" ] || [ -e "$TMP_WORK/kext-$board/malum_kext.elf" ]; then
        echo "ERROR: synthetic KPI build emitted deployable binary artifact!" >&2
        exit 1
    fi
done

echo "=== Project Malum verification PASSED ==="
