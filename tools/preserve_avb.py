#!/usr/bin/env python3
"""Preserve the working unlocked-phone VBMeta block and relocate its footer.

This preserves structurally valid OEM metadata; it does not sign a custom image
or claim that its changed payload passes OEM hash verification.
"""
import struct
import sys
from pathlib import Path

reference, payload, output = map(Path, sys.argv[1:4])
source = reference.read_bytes()
image = payload.read_bytes()
assert len(source) == 32 * 1024 * 1024
magic, major, minor, old_size, old_offset, metadata_size, reserved = struct.unpack_from('>4sIIQQQ28s', source, len(source) - 64)
assert magic == b'AVBf' and major == 1
assert old_size <= old_offset and old_offset + metadata_size <= len(source) - 64
metadata = source[old_offset:old_offset + metadata_size]
assert metadata[:4] == b'AVB0' and len(metadata) >= 256
authentication, auxiliary = struct.unpack_from('>QQ', metadata, 12)
assert 256 + authentication + auxiliary == len(metadata)
assert image[:8] == b'ANDROID!' and len(image) % 2048 == 0
offset = (len(image) + 4095) & ~4095
assert offset + metadata_size <= len(source) - 64
result = bytearray(len(source))
result[:len(image)] = image
result[offset:offset + metadata_size] = metadata
result[-64:] = struct.pack('>4sIIQQQ28s', magic, major, minor, len(image), offset, metadata_size, reserved)
output.write_bytes(result)
print(f'Full partition image: {len(result)} bytes; payload {len(image)}; VBMeta at {offset}; footer relocated.')
