#!/usr/bin/env python3

"""Derive the TB132FU R7 recovery ramdisk without a duplicate cache erase.

The qualified K52 ramdisk contains Lenovo's Android 12 recovery userspace.
During WipeData(), that exact recovery calls EraseVolume("/cache") and then
EraseVolume("/metadata"), although both mount points name the same physical
partition on TB132FU.  Replace only the first call with ``mov w0, #1`` so the
existing success accumulator proceeds directly to the real metadata erase.

The input gzip stream, decompressed newc archive, recovery ELF, instruction
context, output hashes, and four-byte diff are all fixed gates.  Standalone
WipeCache() is a different call site and remains untouched.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import importlib.util
import os
from pathlib import Path
import struct
import tempfile


STOCK_RAMDISK_SHA256 = "db93c8b4d564037750059afe2e40ce22f6c6c158da866550574fcc3119b0cc14"
STOCK_CPIO_SHA256 = "3c75a5bebcd03805222937fa4c177174568f1182d69fffbdad4d4a323caebfcf"
STOCK_RECOVERY_SHA256 = "b87c74b3d8d0dac39c9f9f98be95608bd718c76d0bd55edb97084c9882d0498e"

PATCHED_RAMDISK_SHA256 = "fca4f4f5014064d87c9520fba4633a20d944e8617f6461de1f551e6bf42defb1"
PATCHED_CPIO_SHA256 = "c82916ad9a995743bbf3a11808fee8ce5913b473a5feb2d75ff3157af07fee9d"
PATCHED_RECOVERY_SHA256 = "f23898a6ef284e058eaff2b425fc1afd4bdeeca39135af47bee63a30adac9839"

RAMDISK_MEMBER = "system/bin/recovery"
STOCK_CPIO_SIZE = 37_430_528
STOCK_RECOVERY_SIZE = 1_850_808
PATCH_OFFSET = 0xE4DE4
CONTEXT_OFFSET = 0xE4DDC
STOCK_CONTEXT = bytes.fromhex("e10313aae2031f2a63fdff97f702000a")
PATCHED_CONTEXT = bytes.fromhex("e10313aae2031f2a20008052f702000a")
GZIP_HEADER = bytes.fromhex("1f8b0800000000000203")

CPIO_MAGIC = b"070701"
CPIO_HEADER_SIZE = 110
CPIO_TRAILER = "TRAILER!!!"

# K1 retains the fitted Lenovo recovery. Its cache mount is a metadata alias,
# never an independently erasable volume. Keep the earlier K52 derivation above
# reproducible; this separate derivation also drains the alias before WipeData.
# Exact 472-entry Android archive retained by the qualified shared bootstrap.
# An outer Arch wrapper is intentionally not an accepted derivation input.
K1_CPIO_SHA256 = "3a261ab096d1ccc3a77178e017d6561da75a5fdecac5a0e398b6506c725defee"
K1_POLICY_SHA256 = "2cedc8afc029e2b50de514b0aa7ae6e65f878ce620f8b2b31e1840d06b862165"
K1_CACHE_POLICY_SHA256 = "535d5ef95ba8039de362d71a792c84a1f51239317c1ab99a0ce460b5a4aa4874"
ARCHIVE_HELPER_SHA256 = "2833e0193ad42469babb6301fbe8d7771e403b3c2cbd161ae6c1e347e2a5def1"
K1_CACHE_LOOKUP_OFFSET = 0xE4268
K1_DATA_CACHE_OFFSET = 0xE4DD4
K1_UNMOUNT_OFFSET = 0xF6394
K1_WIPE_FAILURE_OFFSET = 0xE4E7C
K1_CACHE_LOOKUP_CONTEXT = bytes.fromhex(
    "e00300911e480094e8034039f50300aa68000036e00b40f925510394550500b4"
)
K1_DATA_CACHE_CONTEXT = bytes.fromhex(
    "88018052e9658c52296cac72ffff01a90aad8c52e8430039e91301b8ea530178"
    "ff5f0039e04300914a450094e8434039f60300aa68000036e01340f9514e0394"
    "f60000b480faffd000942691e10313aae2031f2a63fdff97f702000a"
)
K1_UNMOUNT_CONTEXT = bytes.fromhex(
    "fd7bbfa9fd030091e10300aa4006009000203c910e0c03940800001200050051"
    "fd7bc1a8c0035fd6"
)


def patch_k1_recovery(recovery: bytes) -> bytes:
    """Retire only /cache in WipeData; reject standalone cache formatting.

    The original cache lookup constructs a short std::string at sp+0x10.
    Its exact construction and the unmount helper's 0/-1 ABI are pinned below.
    Reuse that string and helper, preserve an earlier failure, and stop before
    metadata formatting if the alias cannot be retired. No new function,
    library, system call, executable section or stack layout is introduced.
    """
    if sha256(recovery) != STOCK_RECOVERY_SHA256:
        raise ValueError("K1 recovery is not the exact fitted Lenovo executable")
    for start, expected in (
        (0xE4264, K1_CACHE_LOOKUP_CONTEXT),
        (0xE4D90, K1_DATA_CACHE_CONTEXT),
        (K1_UNMOUNT_OFFSET, K1_UNMOUNT_CONTEXT),
    ):
        if recovery[start : start + len(expected)] != expected:
            raise ValueError(f"K1 recovery alias ABI/context mismatch at {start:#x}")

    patched = bytearray(recovery)
    # There is no dedicated /cache partition. Return the existing no-cache
    # result before the standalone wipe confirmation or EraseVolume call.
    struct.pack_into("<I", patched, K1_CACHE_LOOKUP_OFFSET, 0xD2800000)  # mov x0, #0
    call_at = K1_DATA_CACHE_OFFSET + 4
    branch_at = K1_DATA_CACHE_OFFSET + 16
    call_delta = (K1_UNMOUNT_OFFSET - call_at) // 4
    branch_delta = (K1_WIPE_FAILURE_OFFSET - branch_at) // 4
    instructions = (
        0x910043E0,  # add x0, sp, #0x10: the checked /cache short string
        0x94000000 | (call_delta & 0x03FFFFFF),  # bl ensure_path_unmounted
        0x7100001F,  # cmp w0, #0: helper returns 0 or -1
        0x1A9F02F7,  # csel w23, w23, wzr, eq: retain first failure
        0x34000017 | ((branch_delta & 0x7FFFF) << 5),  # cbz w23, existing failure
        0xD503201F,  # nop
    )
    struct.pack_into("<6I", patched, K1_DATA_CACHE_OFFSET, *instructions)
    allowed = set(range(K1_CACHE_LOOKUP_OFFSET, K1_CACHE_LOOKUP_OFFSET + 4))
    allowed.update(range(K1_DATA_CACHE_OFFSET, K1_DATA_CACHE_OFFSET + 24))
    changed = {i for i, pair in enumerate(zip(recovery, patched)) if pair[0] != pair[1]}
    if not changed or not changed <= allowed or len(patched) != len(recovery):
        raise ValueError("K1 recovery changed outside the two admitted alias call sites")
    return bytes(patched)


def derive_k1(input_path: Path, output_path: Path, policy_path: Path,
              archive_helper: Path, replace: bool) -> None:
    if output_path.exists() and not replace:
        raise FileExistsError(f"refusing to overwrite {output_path}")
    cpio = gzip.decompress(input_path.read_bytes())
    if sha256(cpio) != K1_CPIO_SHA256:
        raise ValueError("K1 ramdisk does not match the admitted pre-Arch native archive")
    policy = policy_path.read_bytes()
    if sha256(policy) != K1_CACHE_POLICY_SHA256:
        raise ValueError("recovery policy is not the reviewed cache-alias derivation")
    if sha256(archive_helper.read_bytes()) != ARCHIVE_HELPER_SHA256:
        raise ValueError("newc replacement helper identity changed")
    spec = importlib.util.spec_from_file_location("tb132fu_newc_entry", archive_helper)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)

    def member(name: str) -> bytes:
        offset, size = locate_member(cpio, name)
        return cpio[offset : offset + size]

    fstab = member("system/etc/recovery.fstab").decode()
    for line in (
        "/dev/block/by-name/metadata /metadata ext4 noatime,nosuid,nodev,discard wait,check,formattable,first_stage_mount",
        "/dev/block/by-name/metadata /cache ext4 noatime,nosuid,nodev,discard wait,check,first_stage_mount",
    ):
        if fstab.splitlines().count(line) != 1:
            raise ValueError("fitted cache/metadata alias changed; refusing an unconditional guard")
    recovery = member(RAMDISK_MEMBER)
    original_policy = member("sepolicy")
    if sha256(original_policy) != K1_POLICY_SHA256:
        raise ValueError("original fitted recovery policy changed")
    patched = patch_k1_recovery(recovery)
    updated = module.replace_entry(cpio, RAMDISK_MEMBER.encode(), patched)
    updated = module.replace_entry(updated, b"sepolicy", policy)
    restored = module.replace_entry(updated, b"sepolicy", original_policy)
    restored = module.replace_entry(restored, RAMDISK_MEMBER.encode(), recovery)
    if restored != cpio:
        raise ValueError("non-owned ramdisk bytes or entry metadata changed")
    compressed = bytearray(gzip.compress(updated, compresslevel=9, mtime=0))
    compressed[9] = 3
    write_atomic(output_path, bytes(compressed), input_path.stat().st_mode & 0o777)
    print(f"K1 recovery alias derivation: {output_path}")
    print(f"Recovery SHA-256: {sha256(patched)}")
    print(f"Ramdisk SHA-256: {sha256(compressed)}")


def sha256(data: bytes | bytearray) -> str:
    return hashlib.sha256(data).hexdigest()


def align4(value: int) -> int:
    return (value + 3) & ~3


def locate_member(cpio: bytes | bytearray, wanted: str) -> tuple[int, int]:
    cursor = 0
    matches: list[tuple[int, int]] = []
    saw_trailer = False
    while cursor + CPIO_HEADER_SIZE <= len(cpio):
        if cpio[cursor : cursor + 6] != CPIO_MAGIC:
            raise ValueError(f"ramdisk newc magic mismatch at offset {cursor:#x}")
        try:
            fields = [
                int(cpio[cursor + 6 + index * 8 : cursor + 14 + index * 8], 16)
                for index in range(13)
            ]
        except ValueError as error:
            raise ValueError(f"ramdisk newc header is malformed at {cursor:#x}") from error
        file_size = fields[6]
        name_size = fields[11]
        if name_size < 1:
            raise ValueError(f"ramdisk newc member has an empty name at {cursor:#x}")
        name_start = cursor + CPIO_HEADER_SIZE
        name_end = name_start + name_size
        if name_end > len(cpio) or cpio[name_end - 1] != 0:
            raise ValueError(f"ramdisk newc member name is invalid at {cursor:#x}")
        try:
            name = bytes(cpio[name_start : name_end - 1]).decode("utf-8")
        except UnicodeDecodeError as error:
            raise ValueError(f"ramdisk newc member name is not UTF-8 at {cursor:#x}") from error
        data_start = align4(name_end)
        data_end = data_start + file_size
        if data_end > len(cpio):
            raise ValueError(f"ramdisk newc member {name!r} exceeds the archive")
        if name == wanted:
            matches.append((data_start, file_size))
        cursor = align4(data_end)
        if name == CPIO_TRAILER:
            saw_trailer = True
            break
    if not saw_trailer:
        raise ValueError("ramdisk newc archive has no TRAILER!!! entry")
    if len(matches) != 1:
        raise ValueError(f"ramdisk must contain exactly one {wanted}; found {len(matches)}")
    return matches[0]


def decompress_ramdisk(ramdisk: bytes) -> bytes:
    if ramdisk[: len(GZIP_HEADER)] != GZIP_HEADER:
        raise ValueError("recovery ramdisk lost its deterministic gzip header")
    try:
        cpio = gzip.decompress(ramdisk)
    except (EOFError, OSError) as error:
        raise ValueError("recovery ramdisk gzip stream is invalid") from error
    if len(cpio) != STOCK_CPIO_SIZE:
        raise ValueError(
            f"recovery ramdisk CPIO size mismatch: expected {STOCK_CPIO_SIZE}, got {len(cpio)}"
        )
    return cpio


def recovery_from_cpio(cpio: bytes | bytearray) -> bytes:
    offset, size = locate_member(cpio, RAMDISK_MEMBER)
    if size != STOCK_RECOVERY_SIZE:
        raise ValueError(
            f"recovery ELF size mismatch: expected {STOCK_RECOVERY_SIZE}, got {size}"
        )
    return bytes(cpio[offset : offset + size])


def verify_patched_ramdisk_bytes(ramdisk: bytes) -> None:
    if sha256(ramdisk) != PATCHED_RAMDISK_SHA256:
        raise ValueError("recovery ramdisk does not match the qualified R7 derivation")
    cpio = decompress_ramdisk(ramdisk)
    if sha256(cpio) != PATCHED_CPIO_SHA256:
        raise ValueError("R7 recovery CPIO hash mismatch")
    recovery = recovery_from_cpio(cpio)
    if sha256(recovery) != PATCHED_RECOVERY_SHA256:
        raise ValueError("R7 recovery ELF hash mismatch")
    if recovery[CONTEXT_OFFSET : CONTEXT_OFFSET + len(PATCHED_CONTEXT)] != PATCHED_CONTEXT:
        raise ValueError("R7 WipeData cache-alias instruction context moved")


def patch_ramdisk(stock_ramdisk: bytes) -> bytes:
    if sha256(stock_ramdisk) != STOCK_RAMDISK_SHA256:
        raise ValueError("recovery ramdisk does not match the qualified K52 input")
    stock_cpio = decompress_ramdisk(stock_ramdisk)
    if sha256(stock_cpio) != STOCK_CPIO_SHA256:
        raise ValueError("qualified K52 recovery CPIO hash mismatch")
    recovery_offset, recovery_size = locate_member(stock_cpio, RAMDISK_MEMBER)
    stock_recovery = bytes(stock_cpio[recovery_offset : recovery_offset + recovery_size])
    if recovery_size != STOCK_RECOVERY_SIZE or sha256(stock_recovery) != STOCK_RECOVERY_SHA256:
        raise ValueError("recovery ELF does not match the qualified Lenovo input")
    if stock_recovery[CONTEXT_OFFSET : CONTEXT_OFFSET + len(STOCK_CONTEXT)] != STOCK_CONTEXT:
        raise ValueError("WipeData cache EraseVolume call moved; refusing to guess")

    patched_cpio = bytearray(stock_cpio)
    absolute_patch_offset = recovery_offset + PATCH_OFFSET
    patched_cpio[absolute_patch_offset : absolute_patch_offset + 4] = bytes.fromhex("20008052")
    if sum(left != right for left, right in zip(stock_cpio, patched_cpio)) != 4:
        raise ValueError("R7 recovery derivation changed more than the four guarded bytes")

    patched_ramdisk = bytearray(gzip.compress(bytes(patched_cpio), compresslevel=9, mtime=0))
    # Python deliberately emits an unknown-OS marker for reproducible gzip.
    # Restore GNU gzip's Unix marker so the header remains identical to K52.
    patched_ramdisk[9] = GZIP_HEADER[9]
    result = bytes(patched_ramdisk)
    verify_patched_ramdisk_bytes(result)
    return result


def write_atomic(output: Path, data: bytes, mode: int) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        mode="wb", prefix=f".{output.name}.", dir=output.parent, delete=False
    ) as temporary:
        temporary_path = Path(temporary.name)
        temporary.write(data)
        temporary.flush()
        os.fsync(temporary.fileno())
    try:
        os.chmod(temporary_path, mode)
        os.replace(temporary_path, output)
    finally:
        if temporary_path.exists():
            temporary_path.unlink()


def derive(input_path: Path, output_path: Path, replace: bool) -> None:
    if output_path.exists() and not replace:
        raise FileExistsError(f"refusing to overwrite {output_path}; pass --replace explicitly")
    result = patch_ramdisk(input_path.read_bytes())
    write_atomic(output_path, result, input_path.stat().st_mode & 0o777)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    patch_parser = subparsers.add_parser("patch", help="derive the R7 ramdisk from K52")
    patch_parser.add_argument("input", type=Path)
    patch_parser.add_argument("output", type=Path)
    patch_parser.add_argument("--replace", action="store_true")
    verify_parser = subparsers.add_parser("verify", help="verify an R7-derived ramdisk")
    verify_parser.add_argument("ramdisk", type=Path)
    k1_parser = subparsers.add_parser("derive-k1", help="derive the fitted K1 cache-alias correction")
    k1_parser.add_argument("input", type=Path)
    k1_parser.add_argument("output", type=Path)
    k1_parser.add_argument("--policy", type=Path, required=True)
    k1_parser.add_argument("--archive-helper", type=Path, required=True)
    k1_parser.add_argument("--replace", action="store_true")
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    if args.command == "patch":
        input_path = args.input.resolve(strict=True)
        output_path = args.output.resolve()
        derive(input_path, output_path, args.replace)
        print(f"Derived TB132FU R7 recovery ramdisk: {output_path}")
        print(f"SHA-256: {sha256(output_path.read_bytes())}")
    elif args.command == "verify":
        ramdisk = args.ramdisk.resolve(strict=True)
        verify_patched_ramdisk_bytes(ramdisk.read_bytes())
        print(f"PASS: {ramdisk} skips only WipeData's duplicate cache erase")
    else:
        derive_k1(args.input.resolve(strict=True), args.output.resolve(),
                  args.policy.resolve(strict=True), args.archive_helper.resolve(strict=True),
                  args.replace)


if __name__ == "__main__":
    main()
