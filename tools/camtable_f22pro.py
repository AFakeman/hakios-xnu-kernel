#!/usr/bin/env python3
"""
Make the F22 Pro's camera tables (xnu/files/bsd/dev/redwood_imx219_rx.h and redwood_imx219_mode.h) from two
captures of your own phone's Android:
  - cam-on.bin: the MIPI receiver (0x11c10000) and seninf (0x1a040000) while the camera HAL streamed the IMX219's
    scenario 1, read through /dev/camera-isp's mmap; blocks of <u64 base, u64 length, length bytes of registers>;
  - imx219-capture-android.txt: the sensor writes of Android's capture_setting, emulated out of the phone's own
    kernel image, one "0xADDR 0xVALUE" a line (other lines are ignored).
The tables are the vendor's tuning, made on your machine and never kept in git (.gitignore). What is here is only
which registers are taken: the receiver's control registers, in the order the driver writes them; status, debug
and counter registers are left out. Without the two headers redwood_imx219.c builds and f22_cam=2 and above say
so and do nothing.

  tools/camtable_f22pro.py CAM-ON.BIN CAPTURE.TXT [OUT-DIR]     (OUT-DIR: xnu/files/bsd/dev)
After it, copy the two headers into the kernel tree too (or run xnu/apply.sh on a new one).
"""
import os
import struct
import sys

MIPI, SENINF = 0x11C10000, 0x1A040000
TABLES = (      # name, block, offsets (in the order written)
    ("mipi_csi2", MIPI, (0x4004, 0x4008, 0x400C, 0x4010, 0x4018, 0x401C, 0x4024, 0x4048, 0x4080, 0x40A4, 0x40A8,
                         0x5004, 0x5008, 0x5010, 0x5018, 0x501C, 0x5024, 0x5048, 0x5080, 0x50A4, 0x50A8)),
    ("mipi_csi2_en", MIPI, (0x4000, 0x5000)),
    ("seninf_top", SENINF, (0x0000, 0x0008, 0x0010, 0x0014, 0x0018, 0x0024)),
    ("seninf5", SENINF, (0x4200, 0x4204, 0x4208, 0x4604, 0x4608, 0x4824, 0x4834, 0x48C0, 0x48D0, 0x4A00, 0x4A08,
                         0x4A10, 0x4A18, 0x4A20, 0x4A40, 0x4A4C, 0x4A50, 0x4A54, 0x4A58, 0x4A5C, 0x4A60, 0x4A64,
                         0x4A74, 0x4A78, 0x4AA8, 0x4AB0, 0x4B10, 0x4B1C, 0x4B20, 0x4B24, 0x4B40, 0x4D04, 0x4D2C,
                         0x4D3C)),
    ("seninf1", SENINF, (0x0200, 0x0204, 0x0208, 0x0604, 0x0608, 0x0614, 0x0824, 0x0834, 0x08C0, 0x08D0, 0x0A00,
                         0x0A08, 0x0A10, 0x0A20, 0x0A4C, 0x0A50, 0x0A54, 0x0A58, 0x0A5C, 0x0A60, 0x0A64, 0x0A74,
                         0x0A78, 0x0AA8, 0x0AB0, 0x0B10, 0x0B1C, 0x0B20, 0x0B24, 0x0B40, 0x0D04, 0x0D2C, 0x0D3C)),
    ("seninf1_mux", SENINF, (0x0D00,)),
)
CAPTURE_WRITES = 55


def blocks(path):
    data, at, out = open(path, "rb").read(), 0, {}
    while at < len(data):
        base, length = struct.unpack_from("<QQ", data, at)
        at += 16
        out[base] = struct.unpack_from("<%dI" % (length // 4), data, at)
        at += length
    return out


def rows(pairs, fmt, per_line=4):
    cells = [fmt % p for p in pairs]
    return "\n".join("    " + " ".join(cells[i:i + per_line]) for i in range(0, len(cells), per_line))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    regs, out = blocks(sys.argv[1]), sys.argv[3] if len(sys.argv) > 3 else "xnu/files/bsd/dev"
    rx = ["/* Made by tools/camtable_f22pro.py from the phone's own capture (cam-on.bin): the vendor's, never in git. */"]
    for name, block, offsets in TABLES:
        if block not in regs:
            sys.exit("camtable_f22pro.py: %#x is not in %s" % (block, sys.argv[1]))
        pairs = [(o, regs[block][o // 4]) for o in offsets]
        rx.append("static const struct cam_reg %s[] = {\n%s\n};" % (name, rows(pairs, "{%#06x, %#010x},")))
    writes = []
    for line in open(sys.argv[2]):
        f = line.split()
        if len(f) == 2 and f[0].startswith("0x"):
            writes.append((int(f[0], 16), int(f[1], 16)))
    if len(writes) != CAPTURE_WRITES:
        sys.exit("camtable_f22pro.py: %d writes in %s, %d expected" % (len(writes), sys.argv[2], CAPTURE_WRITES))
    mode = ["/* Made by tools/camtable_f22pro.py from Android's capture_setting on the phone: the vendor's, never in git. */",
            "static const struct imx219_write imx219_capture[] = {\n%s\n};" % rows(writes, "{%#06x, %#04x},", 8)]
    for name, text in (("redwood_imx219_rx.h", rx), ("redwood_imx219_mode.h", mode)):
        with open(os.path.join(out, name), "w") as f:
            f.write("\n".join(text) + "\n")
        print("camtable_f22pro.py: %s" % os.path.join(out, name))


if __name__ == "__main__":
    main()
