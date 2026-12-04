#!/usr/bin/env python3
"""Emulate the actual compiled Android chain stub, including overlapping copies."""
import struct
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_PSTATE

here = Path(__file__).resolve().parent
elf = (here / 'f22diag.elf').read_bytes()
assert elf[:6] == b'\x7fELF\x02\x01'
offset = struct.unpack_from('<Q', elf, 40)[0]
entry_size, count = struct.unpack_from('<HH', elf, 58)
sections = [struct.unpack_from('<IIQQQQIIQQ', elf, offset + i * entry_size) for i in range(count)]
symbols = {}
for section in sections:
    if section[1] != 2:
        continue
    strings_section = sections[section[6]]
    strings = elf[strings_section[4]:strings_section[4] + strings_section[5]]
    for pos in range(section[4], section[4] + section[5], section[9]):
        name, _, _, _, value, _ = struct.unpack_from('<IBBHQQ', elf, pos)
        symbols[strings[name:].split(b'\0')[0].decode()] = value
base, stub, end = (symbols[n] for n in ('_start', 'chain_stub', 'chain_stub_end'))
code = (here / 'f22diag.bin').read_bytes()[stub - base:end - base]
assert 0 < len(code) < 4096
for length in (64, 4096, 0x80000):
    emulator = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    emulator.mem_map(0x40000000, 0x02000000)
    emulator.mem_map(0x4a000000, 0x1000)
    emulator.mem_write(0x4a000000, code)
    data = bytes((i * 13 + i // 257) & 255 for i in range(length))
    emulator.mem_write(base + 0x40000, data)
    emulator.reg_write(UC_ARM64_REG_PSTATE, 0x3c5)
    for reg, value in ((UC_ARM64_REG_X0, 0x4bc80000), (UC_ARM64_REG_X1, base), (UC_ARM64_REG_X2, base + 0x40000), (UC_ARM64_REG_X3, length), (UC_ARM64_REG_X4, base)):
        emulator.reg_write(reg, value)
    reached = []
    def at_entry(machine, address, size, _):
        if address == base:
            reached.append(address)
            machine.emu_stop()
    emulator.hook_add(UC_HOOK_CODE, at_entry)
    emulator.emu_start(0x4a000000, 0, count=length + 100)
    assert reached and bytes(emulator.mem_read(base, length)) == data
    assert emulator.reg_read(UC_ARM64_REG_X0) == 0x4bc80000
    assert all(emulator.reg_read(reg) == 0 for reg in (UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3))
print('ARM64 chain stub passed: 64-byte, 4-KiB and overlapping 512-KiB copies; FDT argument preserved and Linux entry registers cleared.')
