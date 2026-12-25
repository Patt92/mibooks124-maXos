"""Which sources a MalumRock3aMetal.bundle was built from.

build-rock3a-metal-bundle.py writes the fingerprint of its inputs into SOURCE.txt next to the bundle's
CDHASHES.txt; ./rock3a-image installs a bundle only if that matches the checked-out sources. Without it the
image took whatever bundle lay in build/rock3a-metal, and on 2026-12-25 a fresh image shipped the
mali45 plug-in (2026-12-22) under sources that build mali77.
"""
import hashlib
from pathlib import Path

# Everything the bundle and the archives it links (libmfcpu, libmfmali, libmalum_nir, LLVM) come from
# inside the repository; Mesa and LLVM themselves are pinned by the two build scripts.
INPUTS = ('malum-metal', 'malum-air2v3d/runtime', 'scripts/build-rock3a-metal-bundle.py',
          'scripts/build-rock3a-mfcpu.py', 'scripts/build-rock3a-mali-darwin.py',
          'scripts/build-rock3a-mesa.py', 'scripts/build-rock3a-llvm-darwin.py')
RECORD = 'SOURCE.txt'


def _files(root: Path):
    for name in INPUTS:
        path = root / name
        if path.is_file():
            yield path
        elif path.is_dir():
            yield from (p for p in path.rglob('*')
                        if p.is_file() and '__pycache__' not in p.parts and p.suffix != '.pyc')
        else:
            raise FileNotFoundError(path)


def fingerprint(root: Path) -> str:
    """SHA-256 over the relative path and content of every input file, in path order."""
    h = hashlib.sha256()
    for path in sorted(_files(root), key=lambda p: p.relative_to(root).as_posix()):
        h.update(path.relative_to(root).as_posix().encode() + b'\0')
        h.update(hashlib.sha256(path.read_bytes()).digest())
    return h.hexdigest()


def recorded(bundle: Path) -> str | None:
    """The fingerprint the bundle was built from, None for a bundle built before SOURCE.txt existed."""
    record = bundle.parent / RECORD
    return record.read_text().strip() if record.is_file() else None
