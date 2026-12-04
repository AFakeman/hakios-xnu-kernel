#!/usr/bin/env python3
"""
Make xnu/files/bsd/dev/redwood_gsl1691_fw.h, the F22 Pro's GSL1691 touch table, from your own phone's Android
kernel (the Image unpacked from its stock boot_a, or that Image gzipped). Android's gsl driver keeps the table as
an array of {u32 page-relative address, u32 value} records; redwood_gsl1691.c loads it as 5-byte records (the
address byte, then the value little-endian), which is what this writes. The table is the vendor's, made on your
machine and never kept in git (.gitignore). Without it redwood_gsl1691.c builds and f22_touch=5 reports ENOENT.

  tools/mktouchfw_f22pro.py IMAGE [OFFSET] [RECORDS] [OUT]
      OFFSET  0x10a23a0, RECORDS 5148: where the table is in the F22 Pro's stock kernel (Image) and how long;
              another build of Android's kernel has it elsewhere
      OUT     xnu/files/bsd/dev/redwood_gsl1691_fw.h
After it, copy the header into the kernel tree too (or run xnu/apply.sh on a new one).
"""
import gzip
import struct
import sys


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    data = open(sys.argv[1], "rb").read()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    offset = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x10A23A0
    count = int(sys.argv[3], 0) if len(sys.argv) > 3 else 5148
    out = sys.argv[4] if len(sys.argv) > 4 else "xnu/files/bsd/dev/redwood_gsl1691_fw.h"
    if offset + 8 * count > len(data):
        sys.exit("mktouchfw_f22pro.py: the table would run past the end of %s" % sys.argv[1])
    table = bytearray()
    for i in range(count):
        address, value = struct.unpack_from("<II", data, offset + 8 * i)
        # a GSL table: page selects (address 0xf0) and word writes inside a page (addresses 0 to 0x7c, 4-aligned)
        if address > 0xFC or address & 3:
            sys.exit("mktouchfw_f22pro.py: record %d at %#x has address %#x: not a GSL1691 table here" %
                     (i, offset + 8 * i, address))
        table += bytes([address]) + struct.pack("<I", value)
    lines = [",".join("0x%02x" % b for b in table[i:i + 20]) + "," for i in range(0, len(table), 20)]
    with open(out, "w") as f:
        f.write("/* Made by tools/mktouchfw_f22pro.py from the phone's own Android kernel: the vendor's, never in git. */\n")
        f.write("static const unsigned char gsl1691_fw[%d] = {\n%s\n};\n" % (len(table), "\n".join(lines)))
    print("mktouchfw_f22pro.py: %s: %d records, %d bytes" % (out, count, len(table)))


if __name__ == "__main__":
    main()
