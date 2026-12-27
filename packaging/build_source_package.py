# Script to package a clean, GitHub-ready source archive of WristDesk.
# Excludes internal audit/planning/changelog docs, build outputs, QA previews,
# and bloated third-party caches/samples/PDBs/non-Windows binaries.
from __future__ import annotations

import hashlib
import pathlib
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "out" / "release"
VERSION = "1.4.0"
ARCHIVE_NAME = f"WristDesk-{VERSION}-source.zip"
TOP_DIR = f"WristDesk-{VERSION}"

INCLUDE_ROOT_FILES = [
    ".gitignore",
    "CMakeLists.txt",
    "CMakePresets.json",
    "LICENSE",
    "README.md",
    "deps.lock.json",
]

INCLUDE_DIRS_FULL = [
    "app",
    "cmake",
    "packaging",
    "src",
    "tests",
    "tools",
]

# Assets: include runtime/source assets, exclude old AI atlas and QA PNGs.
EXCLUDE_ASSET_SOURCE_EXTS = {".png", ".jpg", ".jpeg"}

# Minimal Windows x64 third_party build dependencies (~8.5 MB uncompressed).
MINIMAL_THIRD_PARTY = [
    "third_party/openvr/LICENSE",
    "third_party/openvr/headers",
    "third_party/openvr/lib/win64",
    "third_party/openvr/bin/win64/openvr_api.dll",
    "third_party/openvr/bin/win64/openvr_api.dll.sig",
    "third_party/nlohmann_json",
    "third_party/librime/LICENSE",
    "third_party/librime/dist/include",
    "third_party/librime/dist/lib/rime.lib",
    "third_party/librime/dist/lib/rime.dll",
    "third_party/pinyin_simp",
    "third_party/sherpa_onnx/include/sherpa-onnx/c-api/c-api.h",
    "third_party/sherpa_onnx/lib/sherpa-onnx-c-api.dll",
    "third_party/sherpa_onnx/lib/onnxruntime.dll",
    "third_party/sherpa_onnx/lib/onnxruntime_providers_shared.dll",
]

SKIP_DIR_NAMES = {"__pycache__", ".git", ".vs", ".vscode"}
SKIP_FILE_SUFFIXES = {".pyc", ".pyo", ".pdb", ".bak", ".log", ".tmp"}


def should_skip_file(path: pathlib.Path) -> bool:
    if any(part in SKIP_DIR_NAMES for part in path.parts):
        return True
    if path.suffix.lower() in SKIP_FILE_SUFFIXES:
        return True
    return False


def collect_files() -> list[pathlib.Path]:
    files: set[pathlib.Path] = set()

    for rel in INCLUDE_ROOT_FILES:
        p = ROOT / rel
        if p.is_file():
            files.add(p)
        else:
            raise FileNotFoundError(f"Missing required root file: {p}")

    for rel_dir in INCLUDE_DIRS_FULL:
        d = ROOT / rel_dir
        if not d.is_dir():
            raise FileNotFoundError(f"Missing required directory: {d}")
        for p in d.rglob("*"):
            if p.is_file() and not should_skip_file(p.relative_to(ROOT)):
                files.add(p)

    # assets/
    assets_dir = ROOT / "assets"
    for p in assets_dir.rglob("*"):
        if not p.is_file():
            continue
        rel = p.relative_to(ROOT)
        if should_skip_file(rel):
            continue
        # Exclude old AI-generated atlas and QA preview PNGs under assets/icons/source/
        if (
            len(rel.parts) >= 4
            and rel.parts[0] == "assets"
            and rel.parts[1] == "icons"
            and rel.parts[2] == "source"
            and p.suffix.lower() in EXCLUDE_ASSET_SOURCE_EXTS
        ):
            continue
        # Exclude pre-bundled SenseVoice-Small INT8 model (~226MB) so source zip stays lightweight
        if len(rel.parts) >= 3 and rel.parts[0] == "assets" and rel.parts[1] == "asr" and rel.parts[2] == "sense-voice":
            continue
        files.add(p)

    # Minimal Windows x64 third_party/
    for rel in MINIMAL_THIRD_PARTY:
        p = ROOT / rel
        if p.is_file():
            files.add(p)
        elif p.is_dir():
            for child in p.rglob("*"):
                if child.is_file() and not should_skip_file(child.relative_to(ROOT)):
                    files.add(child)
        else:
            raise FileNotFoundError(f"Missing required third_party path: {p}")

    return sorted(files, key=lambda x: x.relative_to(ROOT).as_posix())


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    out_zip = OUT_DIR / ARCHIVE_NAME
    files = collect_files()

    uncompressed_bytes = 0
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for p in files:
            rel = p.relative_to(ROOT).as_posix()
            arcname = f"{TOP_DIR}/{rel}"
            zf.write(p, arcname)
            uncompressed_bytes += p.stat().st_size

    h = hashlib.sha256(out_zip.read_bytes()).hexdigest().upper()
    print(f"Created: {out_zip}")
    print(f"Files: {len(files)}")
    print(f"Uncompressed: {uncompressed_bytes / (1024 * 1024):.2f} MB")
    print(f"Compressed:   {out_zip.stat().st_size / (1024 * 1024):.2f} MB")
    print(f"SHA-256:      {h}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
