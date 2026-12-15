#!/usr/bin/env python3
"""Read-only preflight for EyeCare Flash-Encrypted + Dual-slot OTA artifacts."""

from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

BASE_REQUIRED_CONFIG = {
    "CONFIG_PARTITION_TABLE_OFFSET": "0x10000",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y",
    "CONFIG_SECURE_FLASH_ENC_ENABLED": "y",
    "CONFIG_SECURE_FLASH_ENCRYPTION_AES256": "y",
    "CONFIG_NVS_ENCRYPTION": "y",
}

EXPECTED_PARTITIONS = {
    "nvs": (0x11000, 0x6000, False),
    "otadata": (0x17000, 0x2000, False),
    "phy_init": (0x19000, 0x1000, False),
    "nvs_keys": (0x1A000, 0x1000, True),
    "ota_0": (0x20000, 0x300000, False),
    "ota_1": (0x320000, 0x300000, False),
    "storage": (0x620000, 0x100000, False),
}

PARTITION_ENTRY = struct.Struct("<HBBII16sI")
PARTITION_MAGIC = 0x50AA
PARTITION_FLAG_ENCRYPTED = 1
MEDIA_HEADER = struct.Struct("<4sHHHHI")
MEDIA_ENTRY = struct.Struct("<BBHIII48s")
PRIVATE_MARKERS = (
    b"OPENSSH PRIVATE KEY",
    b"BEGIN PRIVATE KEY",
    b"BEGIN RSA PRIVATE KEY",
    b"BEGIN EC PRIVATE KEY",
)


def fail(message: str) -> None:
    raise SystemExit(f"FAIL: {message}")


def passed(message: str) -> None:
    print(f"PASS: {message}")


def parse_sdkconfig(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
    return values


def check_config(
    path: Path, mode: str, require_unlock: bool, require_secure_boot: bool
) -> None:
    values = parse_sdkconfig(path)
    required = dict(BASE_REQUIRED_CONFIG)
    if mode == "dev":
        required["CONFIG_SECURE_FLASH_ENCRYPTION_MODE_DEVELOPMENT"] = "y"
    else:
        required["CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE"] = "y"
        required["CONFIG_SECURE_ENABLE_SECURE_ROM_DL_MODE"] = "y"
    if require_unlock:
        required["CONFIG_EYECARE_PRODUCTION_LOCK"] = "y"
    if require_secure_boot:
        required["CONFIG_SECURE_BOOT_V2_ENABLED"] = "y"
        required["CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME"] = "y"

    wrong = {
        key: (values.get(key), expected)
        for key, expected in required.items()
        if values.get(key) != expected
    }
    if wrong:
        fail(f"sdkconfig mismatch ({mode}): {wrong}")

    forbidden = []
    if not require_unlock:
        forbidden.append("CONFIG_EYECARE_PRODUCTION_LOCK")
    if not require_secure_boot:
        forbidden.extend(["CONFIG_SECURE_BOOT", "CONFIG_SECURE_BOOT_V2_ENABLED"])
    if mode == "dev":
        forbidden.append("CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE")
    else:
        forbidden.append("CONFIG_SECURE_FLASH_ENCRYPTION_MODE_DEVELOPMENT")
    unexpected = {k: values.get(k) for k in forbidden if values.get(k) == "y"}
    if unexpected:
        fail(f"sdkconfig has forbidden enabled options ({mode}): {unexpected}")

    passed(f"security config ({mode})")


def parse_partitions(path: Path) -> dict[str, tuple[int, int, bool]]:
    data = path.read_bytes()
    result: dict[str, tuple[int, int, bool]] = {}
    for offset in range(0, len(data), PARTITION_ENTRY.size):
        entry = data[offset : offset + PARTITION_ENTRY.size]
        if len(entry) != PARTITION_ENTRY.size:
            break
        magic, _type, _subtype, address, size, raw_name, flags = (
            PARTITION_ENTRY.unpack(entry)
        )
        if magic != PARTITION_MAGIC:
            break
        name = raw_name.split(b"\0", 1)[0].decode("ascii")
        result[name] = (
            address,
            size,
            bool(flags & PARTITION_FLAG_ENCRYPTED),
        )
    return result


def check_partitions(path: Path) -> None:
    actual = parse_partitions(path)
    for name, expected in EXPECTED_PARTITIONS.items():
        if actual.get(name) != expected:
            fail(
                f"partition {name}: actual={actual.get(name)}, expected={expected}"
            )
    passed("dual-slot OTA + 1M storage partition offsets and encryption flags")


def check_storage_media(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 4096:
        fail(f"storage image is too small: {path}")
    magic, version, count, entry_size, _reserved, index_size = MEDIA_HEADER.unpack(
        data[: MEDIA_HEADER.size]
    )
    if magic != b"FMD1" or version != 2 or entry_size != MEDIA_ENTRY.size:
        fail("storage image has an invalid Flash media header")
    if index_size != 4096 or count == 0 or count > 63:
        fail("storage image has an invalid media index")
    names: set[str] = set()
    for index in range(count):
        start = MEDIA_HEADER.size + index * MEDIA_ENTRY.size
        end = start + MEDIA_ENTRY.size
        if end <= len(data):
            entry = MEDIA_ENTRY.unpack(data[start:end])
        else:
            fail("storage media index is truncated")
        name = entry[-1].split(b"\0", 1)[0].decode("utf-8", errors="strict")
        names.add(name.casefold())
    if "sdcard.jpg" not in names:
        fail("storage image does not contain SDCard.jpg")
    if len(data) > EXPECTED_PARTITIONS["storage"][1]:
        fail("storage image exceeds the 1M storage partition")
    passed("storage image contains SDCard.jpg and fits within 1M partition")


def check_binary_markers(paths: list[Path]) -> None:
    for path in paths:
        data = path.read_bytes()
        if any(marker in data for marker in PRIVATE_MARKERS):
            fail(f"private-key marker found in {path}")
    passed("binaries contain no private-key PEM/OpenSSH markers")


def verify_optional_keys(
    project: Path,
    app: Path,
    bootloader: Path,
    unlock_key_path: Path | None,
    secure_boot_key_path: Path | None,
) -> None:
    if not unlock_key_path and not secure_boot_key_path:
        return
    try:
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric import ec, rsa
    except ModuleNotFoundError as exc:
        fail("missing Python dependency 'cryptography' for key verification")
        raise AssertionError from exc

    if unlock_key_path:
        unlock_data = unlock_key_path.read_bytes()
        try:
            unlock_key = serialization.load_pem_private_key(unlock_data, password=None)
        except ValueError:
            unlock_key = serialization.load_ssh_private_key(unlock_data, password=None)
        if not isinstance(unlock_key, ec.EllipticCurvePrivateKey) or not isinstance(
            unlock_key.curve, ec.SECP256R1
        ):
            fail("unlock key is not ECDSA P-256")
        header_path = project / "main/include/unlock_public_key.h"
        expected = unlock_key.public_key().public_bytes(
            serialization.Encoding.DER,
            serialization.PublicFormat.SubjectPublicKeyInfo,
        )
        actual = bytes(
            int(v, 16)
            for v in re.findall(r"0x([0-9a-fA-F]{2})", header_path.read_text(encoding="utf-8"))
        )
        if actual != expected:
            fail("embedded unlock public key does not match private signing key")
        passed("ECDSA P-256 unlock key matches embedded public key")

    if secure_boot_key_path:
        sb_key = serialization.load_pem_private_key(
            secure_boot_key_path.read_bytes(), password=None
        )
        if not isinstance(sb_key, rsa.RSAPrivateKey) or sb_key.key_size != 3072:
            fail("Secure Boot key is not RSA-3072")
        idf_path = os.environ.get("IDF_PATH")
        if not idf_path:
            fail("IDF_PATH is not set; activate ESP-IDF first")
        espsecure = Path(idf_path) / "components/esptool_py/esptool/espsecure.py"
        for binary in (app, bootloader):
            res = subprocess.run(
                [sys.executable, str(espsecure), "verify_signature", "--version", "2", "--keyfile", str(secure_boot_key_path), str(binary)],
                cwd=project,
                check=False,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            if res.returncode != 0:
                fail(f"Secure Boot signature invalid for {binary}:\n{res.stdout}")
        passed("bootloader and application RSA-3072 signatures")


def main() -> None:
    script = Path(__file__).resolve()
    default_project = script.parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=default_project)
    parser.add_argument("--build-dir", type=Path, default=Path("build-production"))
    parser.add_argument("--sdkconfig", type=Path, default=Path("sdkconfig.production"))
    parser.add_argument("--mode", choices=("dev", "release"), default="release")
    parser.add_argument("--require-unlock", action="store_true")
    parser.add_argument("--require-secure-boot", action="store_true")
    parser.add_argument("--unlock-key", type=Path)
    parser.add_argument("--secure-boot-key", type=Path)
    args = parser.parse_args()

    project = args.project.resolve()
    build = (project / args.build_dir).resolve()
    sdkconfig = (project / args.sdkconfig).resolve()
    partition_table = build / "partition_table/partition-table.bin"
    app = build / "template-app.bin"
    bootloader = build / "bootloader/bootloader.bin"
    storage = build / "storage.bin"

    for path in (sdkconfig, partition_table, app, bootloader, storage):
        if not path.is_file():
            fail(f"required file missing: {path}")

    check_config(sdkconfig, args.mode, args.require_unlock, args.require_secure_boot)
    check_partitions(partition_table)
    check_storage_media(storage)
    check_binary_markers([app, bootloader])
    verify_optional_keys(
        project,
        app,
        bootloader,
        args.unlock_key.resolve() if args.require_unlock and args.unlock_key else None,
        args.secure_boot_key.resolve() if args.require_secure_boot and args.secure_boot_key else None,
    )
    passed(f"preflight complete ({args.mode}, no device was accessed)")


if __name__ == "__main__":
    main()
