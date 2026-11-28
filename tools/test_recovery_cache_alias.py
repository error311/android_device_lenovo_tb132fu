#!/usr/bin/env python3
"""Execute the admitted legacy recovery instructions in an isolated ARM64 model.

The filesystem/unmount and UI boundaries are mocks. No recovery executable is
launched and no block device is opened. Requires python3-unicorn and the exact
fitted recovery ELF extracted from the admitted ramdisk.
"""
import argparse
import hashlib
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_TPIDR_EL0,
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X23, UC_ARM64_REG_X30,
)

args = argparse.ArgumentParser(description=__doc__)
args.add_argument("recovery_elf", type=Path)
args.add_argument("--wrapped-ramdisk", type=Path)
args.add_argument("--policy", type=Path)
args.add_argument("--archive-helper", type=Path)
options = args.parse_args()
spec = importlib.util.spec_from_file_location(
    "recovery_alias", Path(__file__).with_name("patch_recovery_cache_alias.py"))
patcher = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patcher)
ORIGINAL = options.recovery_elf.read_bytes()
PATCHED = patcher.patch_k1_recovery(ORIGINAL)
print("patcher_sha256=" + hashlib.sha256(Path(patcher.__file__).read_bytes()).hexdigest())
print("test_sha256=" + hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
BASE = 0x100000
STACK = 0x408000
RETURN = 0x600100
PRINT = 0x600000
UI_STATE = 0x600020


def machine(blob):
    cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    cpu.mem_map(BASE, 0x200000)
    cpu.mem_write(BASE, blob)
    for address, size in ((0x400000, 0x10000), (0x500000, 0x10000),
                          (0x600000, 0x1000), (0x700000, 0x1000)):
        cpu.mem_map(address, size)
    cpu.reg_write(UC_ARM64_REG_SP, STACK)
    cpu.reg_write(UC_ARM64_REG_TPIDR_EL0, 0x700000)
    cpu.mem_write(0x700028, struct.pack("<Q", 0x12345678))
    cpu.reg_write(UC_ARM64_REG_X30, RETURN)
    return cpu


def text(cpu, address):
    result = bytearray()
    for _ in range(256):
        byte = cpu.mem_read(address + len(result), 1)[0]
        if not byte:
            return result.decode()
        result.append(byte)
    raise AssertionError("unbounded string")


class RecoveryAliasInstructions(unittest.TestCase):
    def wipe_cache(self, blob):
        cpu = machine(blob)
        cpu.mem_write(0x500000, struct.pack("<Q", 0x501000))
        for offset in (0x28, 0x38, 0x68):
            cpu.mem_write(0x501000 + offset,
                          struct.pack("<Q", PRINT if offset == 0x68 else UI_STATE))
        cpu.reg_write(UC_ARM64_REG_X0, 0x500000)
        cpu.reg_write(UC_ARM64_REG_X1, 0x502000)
        events = {"lookups": 0, "erases": [], "messages": []}

        def call(uc, address, size, unused):
            if address == RETURN:
                uc.emu_stop()
                return
            if address == BASE + 0xF62E0:
                events["lookups"] += 1
                # The fitted fstab has a /cache entry aliasing metadata.
                self.assertEqual(bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 8)),
                                 b"\x0c/cache\0")
                uc.reg_write(UC_ARM64_REG_X0, 0x500800)
            elif address == BASE + 0xE4370:
                events["erases"].append(text(uc, uc.reg_read(UC_ARM64_REG_X0)))
                uc.reg_write(UC_ARM64_REG_X0, 1)
            elif address == PRINT:
                events["messages"].append(text(uc, uc.reg_read(UC_ARM64_REG_X1)))
            elif address != UI_STATE:
                return
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

        cpu.hook_add(UC_HOOK_CODE, call)
        cpu.emu_start(BASE + 0xE4218, RETURN, count=1000)
        return cpu.reg_read(UC_ARM64_REG_X0), events

    def test_original_would_erase_alias(self):
        result, events = self.wipe_cache(ORIGINAL)
        self.assertEqual(result, 1)
        self.assertEqual(events["erases"], ["/cache"])

    def test_standalone_cache_reports_no_partition_without_erasing(self):
        result, events = self.wipe_cache(PATCHED)
        self.assertEqual(result, 0)
        self.assertEqual(events["lookups"], 0)
        self.assertEqual(events["erases"], [])
        self.assertIn("No /cache partition found.\n", events["messages"])

    def test_factory_reset_drain_and_failure_paths(self):
        for prior_success in (0, 1):
            # The fitted helper returns zero both after a successful unmount
            # and when the alias is already unmounted; -1 means failure.
            for state, result in (("mounted", 0), ("already unmounted", 0),
                                  ("unmount failed", -1)):
                with self.subTest(prior_success=prior_success, state=state):
                    cpu = machine(PATCHED)
                    cpu.mem_write(STACK + 0x10, b"\x0c/cache\0" + bytes(16))
                    cpu.reg_write(UC_ARM64_REG_X23, prior_success)
                    cpu.reg_write(UC_ARM64_REG_X19, 0x1234)
                    cpu.reg_write(UC_ARM64_REG_X20, 0x5678)
                    observed = []

                    def call(uc, address, size, unused):
                        if address == BASE + patcher.K1_UNMOUNT_OFFSET:
                            self.assertEqual(uc.reg_read(UC_ARM64_REG_X0), STACK + 0x10)
                            self.assertEqual(bytes(uc.mem_read(STACK + 0x10, 8)),
                                             b"\x0c/cache\0")
                            observed.append("unmount")
                            uc.reg_write(UC_ARM64_REG_X0, result & 0xFFFFFFFFFFFFFFFF)
                            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))
                        elif address in (BASE + 0xE4DEC,
                                         BASE + patcher.K1_WIPE_FAILURE_OFFSET):
                            observed.append("metadata" if address == BASE + 0xE4DEC
                                            else "failure")
                            uc.emu_stop()
                        self.assertNotEqual(address, BASE + 0xE4370)

                    cpu.hook_add(UC_HOOK_CODE, call)
                    cpu.emu_start(BASE + patcher.K1_DATA_CACHE_OFFSET, RETURN, count=40)
                    success = bool(prior_success and result == 0)
                    self.assertEqual(observed, ["unmount", "metadata" if success else "failure"])
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_X23), int(success))
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_SP), STACK)
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_X19), 0x1234)
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_X20), 0x5678)

    def test_other_executable_bytes_are_unchanged(self):
        allowed = set(range(0xE4268, 0xE426C)) | set(range(0xE4DD4, 0xE4DEC))
        changed = {i for i, pair in enumerate(zip(ORIGINAL, PATCHED)) if pair[0] != pair[1]}
        self.assertTrue(changed <= allowed)
        self.assertEqual(len(ORIGINAL), len(PATCHED))

    def test_rejects_other_recovery_bytes(self):
        altered = bytearray(ORIGINAL)
        altered[-1] ^= 1
        with self.assertRaises(ValueError):
            patcher.patch_k1_recovery(bytes(altered))

    def test_rejects_an_already_wrapped_archive_without_publishing(self):
        if not options.wrapped_ramdisk:
            self.skipTest("wrapped-archive integration fixture not supplied")
        self.assertIsNotNone(options.policy)
        self.assertIsNotNone(options.archive_helper)
        before = options.wrapped_ramdisk.read_bytes()
        with tempfile.TemporaryDirectory(prefix="recovery-alias-reject-") as directory:
            output = Path(directory) / "ramdisk"
            with self.assertRaises(ValueError):
                patcher.derive_k1(options.wrapped_ramdisk, output, options.policy,
                                  options.archive_helper, False)
            self.assertFalse(output.exists())
        self.assertEqual(options.wrapped_ramdisk.read_bytes(), before)


unittest.main(argv=["test_recovery_cache_alias"], verbosity=2)
