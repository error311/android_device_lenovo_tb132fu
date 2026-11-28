#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Bind the startup checker to the exact matching ARM32 shared-library output."""
import hashlib
from pathlib import Path
import struct
import sys

source, output = map(Path, sys.argv[1:])
data = source.read_bytes()
if data[:6] != b'\x7fELF\x01\x01' or struct.unpack_from('<H', data, 18)[0] != 40:
    raise SystemExit('The fitted shim must be ARM32 little-endian ELF')
digest = hashlib.sha256(data).hexdigest()
output.write_text('/* Generated from the coherent shim; SPDX-License-Identifier: Apache-2.0 */\n'
                  '#define TB132FU_VCODEC_SHIM_SHA "' + digest + '"\n')
