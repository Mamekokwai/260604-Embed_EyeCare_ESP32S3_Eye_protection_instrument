#!/usr/bin/env python3
"""Download, verify and install external assets for the ESP32-S3 eye-care firmware.

Usage:
    python tools/fetch_assets.py                 # read tools/assets.config.json
    python tools/fetch_assets.py --url URL --sha256 ARCHIVE_SHA256
    python tools/fetch_assets.py --verify-only   # only check local files

The archive must contain files at repo-relative paths, e.g.
    Public/SD_Source/video/....avi
    Public/UI/out/....jpg
    main/Sequence_3s.avi
    main/testimage_0.rgb565
A single top-level folder inside the archive is accepted automatically.
"""

import argparse
import hashlib
import json
import os
import shutil
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_CONFIG = HERE / "assets.config.json"
DEFAULT_MANIFEST = HERE / "assets.sha256"
CHUNK = 1 << 20


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(CHUNK), b""):
            h.update(block)
    return h.hexdigest()


def download(url: str, dest: Path) -> None:
    """Download with a direct connection first.

    Environment proxies can stall or abort large GitHub Release downloads,
    so bypass them by default and only fall back if the direct attempt fails.
    """
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    req = urllib.request.Request(url, headers={"User-Agent": "eyecare-assets-fetch/1.0"})
    try:
        with opener.open(req, timeout=120) as response, dest.open("wb") as out:
            shutil.copyfileobj(response, out, CHUNK)
        return
    except Exception as exc:
        print(f"  direct download failed ({exc}); retrying with environment proxy")

    urllib.request.urlretrieve(url, dest)


def load_manifest(path: Path) -> dict:
    entries = {}
    if not path.is_file():
        raise SystemExit(f"manifest not found: {path}")
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        digest, rel = parts[0].lower(), parts[1].replace("\\", "/").lstrip("./")
        entries[rel] = digest
    if not entries:
        raise SystemExit(f"manifest has no entries: {path}")
    return entries


def verify_files(base: Path, manifest: dict) -> list:
    problems = []
    for rel, expected in sorted(manifest.items()):
        target = base / rel
        if not target.is_file():
            problems.append(f"MISSING  {rel}")
            continue
        actual = sha256_file(target)
        if actual != expected:
            problems.append(f"MISMATCH {rel}\n         expected {expected}\n         actual   {actual}")
    return problems


def safe_extract(archive: Path, dest: Path, fmt: str) -> None:
    dest_resolved = dest.resolve()

    def check(name: str) -> None:
        target = (dest_resolved / name).resolve()
        if target != dest_resolved and dest_resolved not in target.parents:
            raise RuntimeError(f"unsafe path in archive: {name}")

    if fmt == "zip":
        with zipfile.ZipFile(archive) as zf:
            for info in zf.infolist():
                check(info.filename)
            zf.extractall(dest)
    elif fmt in ("tar", "tar.gz", "tgz", "tar.bz2", "tar.xz"):
        with tarfile.open(archive, "r:*") as tf:
            for member in tf.getmembers():
                check(member.name)
            tf.extractall(dest)
    else:
        raise RuntimeError(f"unsupported archive format: {fmt}")


def find_base(extracted: Path) -> Path:
    candidates = [extracted]
    candidates += [p for p in extracted.iterdir() if p.is_dir()]
    for candidate in candidates:
        if (candidate / "Public" / "SD_Source").is_dir():
            return candidate
    listing = ", ".join(p.name for p in extracted.iterdir())
    raise RuntimeError(
        f"cannot locate Public/SD_Source in extracted archive; top level: {listing}"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", help="download URL (overrides config/env)")
    parser.add_argument("--sha256", help="expected SHA256 of the archive")
    parser.add_argument("--format", help="zip | tar.gz | tar.bz2 | tar.xz")
    parser.add_argument("--config", default=str(DEFAULT_CONFIG))
    parser.add_argument("--manifest", default=str(DEFAULT_MANIFEST))
    parser.add_argument("--root", default=str(ROOT), help="repo root to install into")
    parser.add_argument("--verify-only", action="store_true", help="verify local files only")
    parser.add_argument("--force", action="store_true", help="overwrite existing files")
    args = parser.parse_args()

    config = {}
    config_path = Path(args.config)
    if config_path.is_file():
        config = json.loads(config_path.read_text(encoding="utf-8"))

    url = args.url or os.environ.get("ASSETS_URL") or config.get("url")
    expected_archive = args.sha256 or config.get("sha256")
    fmt = (args.format or config.get("format") or "zip").lower()
    root = Path(args.root).resolve()
    manifest = load_manifest(Path(args.manifest))

    if args.verify_only:
        problems = verify_files(root, manifest)
        if problems:
            print(f"FAILED: {len(problems)} problem(s):")
            for item in problems:
                print("  " + item)
            return 1
        print(f"OK: {len(manifest)} files verified against {Path(args.manifest).name}")
        return 0

    if not url or str(url).startswith("PASTE_"):
        print("ERROR: no download URL. Set it in tools/assets.config.json or pass --url / ASSETS_URL.")
        return 2
    if not expected_archive or str(expected_archive).startswith("PASTE_"):
        print("ERROR: no archive SHA256. Set it in tools/assets.config.json or pass --sha256.")
        return 2

    with tempfile.TemporaryDirectory(prefix="eyecare_assets_") as tmp:
        tmp_path = Path(tmp)
        archive = tmp_path / "assets_archive"
        print(f"downloading {url}")
        download(url, archive)

        actual_archive = sha256_file(archive)
        if actual_archive != expected_archive.lower():
            print(
                "ERROR: archive SHA256 mismatch\n"
                f"  expected {expected_archive.lower()}\n"
                f"  actual   {actual_archive}"
            )
            return 1
        print(f"archive SHA256 OK ({actual_archive})")

        extracted = tmp_path / "extracted"
        extracted.mkdir()
        safe_extract(archive, extracted, fmt)
        base = find_base(extracted)

        problems = verify_files(base, manifest)
        if problems:
            print(f"FAILED: archive contents invalid ({len(problems)} problem(s)):")
            for item in problems:
                print("  " + item)
            return 1
        print(f"archive contents OK ({len(manifest)} files)")

        for rel in manifest:
            src = base / rel
            dst = root / rel
            if dst.exists() and not args.force:
                print(f"  skip existing {rel} (use --force to overwrite)")
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
        print(f"installed into {root}")

    problems = verify_files(root, manifest)
    if problems:
        print("FAILED: post-install verification:")
        for item in problems:
            print("  " + item)
        return 1
    print(f"DONE: {len(manifest)} files verified in {root}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
