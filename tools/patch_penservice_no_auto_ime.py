#!/usr/bin/env python3

"""Disable Lenovo PenService's unconditional fresh-user IME enrollment.

The stock application remains otherwise byte-for-byte intact. The selected
DEX invoke is replaced with three NOP code units, then the DEX and ZIP
integrity fields are repaired. Android's normal app-import pipeline re-signs
the derived APK with the ROM platform certificate.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import struct
import tempfile
import zipfile
import zlib


DEX_ENTRY = "classes4.dex"
STOCK_APK_SHA256 = "7d43d5a67de8934bd96dfa4119caf145937f78353d25f493fcc812a661f967ef"
STOCK_DEX_SHA256 = "0d325af2fcd489959e802bb3465d8fcea6cdd05e0e00ed97671fa30348d51091"
INVOKE_OFFSET = 0x1669A4
CONTEXT_OFFSET = 0x16699E
STOCK_CONTEXT = bytes.fromhex("7110960502007010e90602006e10ea060200")
PATCHED_CONTEXT = bytes.fromhex("7110960502000000000000006e10ea060200")

LOCAL_FILE_HEADER_SIGNATURE = 0x04034B50
CENTRAL_FILE_HEADER_SIGNATURE = 0x02014B50
END_OF_CENTRAL_DIRECTORY_SIGNATURE = 0x06054B50
LOCAL_FILE_HEADER_SIZE = 30
CENTRAL_FILE_HEADER_SIZE = 46


def sha256(data: bytes | bytearray) -> str:
    return hashlib.sha256(data).hexdigest()


def validate_dex_header(dex: bytes | bytearray) -> None:
    if dex[:8] != b"dex\n039\0":
        raise ValueError("PenService classes4.dex is not the qualified DEX 039 input")
    expected_signature = hashlib.sha1(dex[32:]).digest()
    if dex[12:32] != expected_signature:
        raise ValueError("PenService classes4.dex SHA-1 header is invalid")
    expected_checksum = zlib.adler32(dex[12:]) & 0xFFFFFFFF
    observed_checksum = struct.unpack_from("<I", dex, 8)[0]
    if observed_checksum != expected_checksum:
        raise ValueError("PenService classes4.dex Adler-32 header is invalid")


def patch_dex(stock_dex: bytes) -> bytes:
    validate_dex_header(stock_dex)
    if sha256(stock_dex) != STOCK_DEX_SHA256:
        raise ValueError("PenService classes4.dex does not match the qualified stock input")
    if stock_dex[CONTEXT_OFFSET : CONTEXT_OFFSET + len(STOCK_CONTEXT)] != STOCK_CONTEXT:
        raise ValueError("PenService initLenovoIME invoke contract moved; refusing to guess")

    patched = bytearray(stock_dex)
    patched[INVOKE_OFFSET : INVOKE_OFFSET + 6] = b"\0" * 6
    patched[12:32] = hashlib.sha1(patched[32:]).digest()
    struct.pack_into("<I", patched, 8, zlib.adler32(patched[12:]) & 0xFFFFFFFF)
    validate_dex_header(patched)
    if patched[CONTEXT_OFFSET : CONTEXT_OFFSET + len(PATCHED_CONTEXT)] != PATCHED_CONTEXT:
        raise ValueError("PenService derived DEX did not receive the exact guarded NOP patch")
    return bytes(patched)


def local_data_offset(apk: bytearray, info: zipfile.ZipInfo) -> int:
    fields = struct.unpack_from("<IHHHHHIIIHH", apk, info.header_offset)
    if fields[0] != LOCAL_FILE_HEADER_SIGNATURE:
        raise ValueError("PenService classes4.dex local ZIP header is invalid")
    flags = fields[2]
    compression = fields[3]
    filename_length = fields[9]
    extra_length = fields[10]
    if flags & 0x08:
        raise ValueError("PenService classes4.dex unexpectedly uses a ZIP data descriptor")
    if compression != zipfile.ZIP_STORED or info.compress_type != zipfile.ZIP_STORED:
        raise ValueError("PenService classes4.dex must remain stored, not compressed")
    return info.header_offset + LOCAL_FILE_HEADER_SIZE + filename_length + extra_length


def update_central_crc(apk: bytearray, info: zipfile.ZipInfo, crc: int) -> None:
    marker = b"PK\x05\x06"
    eocd_offset = apk.rfind(marker)
    if eocd_offset < 0:
        raise ValueError("PenService APK has no end-of-central-directory record")
    eocd = struct.unpack_from("<IHHHHIIH", apk, eocd_offset)
    if eocd[0] != END_OF_CENTRAL_DIRECTORY_SIGNATURE or eocd[1] != 0 or eocd[2] != 0:
        raise ValueError("PenService APK unexpectedly uses a split ZIP archive")
    entry_count = eocd[4]
    cursor = eocd[6]
    matches = 0
    for _ in range(entry_count):
        if struct.unpack_from("<I", apk, cursor)[0] != CENTRAL_FILE_HEADER_SIGNATURE:
            raise ValueError("PenService APK central directory is malformed")
        flags = struct.unpack_from("<H", apk, cursor + 8)[0]
        filename_length = struct.unpack_from("<H", apk, cursor + 28)[0]
        extra_length = struct.unpack_from("<H", apk, cursor + 30)[0]
        comment_length = struct.unpack_from("<H", apk, cursor + 32)[0]
        header_offset = struct.unpack_from("<I", apk, cursor + 42)[0]
        raw_name = bytes(apk[cursor + CENTRAL_FILE_HEADER_SIZE :
                             cursor + CENTRAL_FILE_HEADER_SIZE + filename_length])
        encoding = "utf-8" if flags & 0x0800 else "cp437"
        if raw_name.decode(encoding) == DEX_ENTRY:
            if header_offset != info.header_offset:
                raise ValueError("PenService classes4.dex ZIP header offsets disagree")
            struct.pack_into("<I", apk, cursor + 16, crc)
            matches += 1
        cursor += CENTRAL_FILE_HEADER_SIZE + filename_length + extra_length + comment_length
    if matches != 1:
        raise ValueError("PenService APK must contain exactly one classes4.dex entry")


def derive_apk(input_path: Path, output_path: Path, replace: bool) -> None:
    original = input_path.read_bytes()
    if sha256(original) != STOCK_APK_SHA256:
        raise ValueError("PenService APK does not match the qualified stock input")
    if output_path.exists() and not replace:
        raise FileExistsError(f"refusing to overwrite {output_path}; pass --replace explicitly")

    with zipfile.ZipFile(input_path) as archive:
        entries = [entry for entry in archive.infolist() if entry.filename == DEX_ENTRY]
        if len(entries) != 1:
            raise ValueError("PenService APK must contain exactly one classes4.dex entry")
        info = entries[0]

    apk = bytearray(original)
    data_offset = local_data_offset(apk, info)
    stock_dex = bytes(apk[data_offset : data_offset + info.file_size])
    patched_dex = patch_dex(stock_dex)
    apk[data_offset : data_offset + info.file_size] = patched_dex
    crc = zlib.crc32(patched_dex) & 0xFFFFFFFF
    struct.pack_into("<I", apk, info.header_offset + 14, crc)
    update_central_crc(apk, info, crc)

    output_path.parent.mkdir(parents=True, exist_ok=True)
    mode = input_path.stat().st_mode & 0o777
    with tempfile.NamedTemporaryFile(
        mode="wb", prefix=f".{output_path.name}.", dir=output_path.parent, delete=False
    ) as temporary:
        temporary_path = Path(temporary.name)
        temporary.write(apk)
        temporary.flush()
        os.fsync(temporary.fileno())
    try:
        os.chmod(temporary_path, mode)
        os.replace(temporary_path, output_path)
    finally:
        if temporary_path.exists():
            temporary_path.unlink()
    verify_apk(output_path)


def verify_apk(path: Path) -> None:
    with zipfile.ZipFile(path) as archive:
        entries = [entry for entry in archive.infolist() if entry.filename == DEX_ENTRY]
        if len(entries) != 1:
            raise ValueError("PenService APK must contain exactly one classes4.dex entry")
        dex = archive.read(entries[0])
    validate_dex_header(dex)
    if dex[CONTEXT_OFFSET : CONTEXT_OFFSET + len(PATCHED_CONTEXT)] != PATCHED_CONTEXT:
        raise ValueError("PenService still auto-enrolls LenovoIME from Application.onCreate")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    patch_parser = subparsers.add_parser("patch", help="derive a patched APK from stock")
    patch_parser.add_argument("input", type=Path)
    patch_parser.add_argument("output", type=Path)
    patch_parser.add_argument("--replace", action="store_true")
    verify_parser = subparsers.add_parser("verify", help="verify an already patched APK")
    verify_parser.add_argument("apk", type=Path)
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    if args.command == "patch":
        derive_apk(args.input.resolve(strict=True), args.output.resolve(), args.replace)
        print(f"Patched PenService APK: {args.output}")
        print(f"SHA-256: {sha256(args.output.read_bytes())}")
    else:
        verify_apk(args.apk.resolve(strict=True))
        print(f"PASS: {args.apk} does not auto-enroll LenovoIME from Application.onCreate")


if __name__ == "__main__":
    main()
