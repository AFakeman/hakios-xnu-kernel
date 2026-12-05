#!/usr/bin/env python3
"""
Make the F22 Pro's speaker table (xnu/files/bsd/dev/redwood_f22audio_amp.h) from your own phone's
/vendor/firmware/aw883xx_acf.bin, Awinic's configuration file for its AW88395 amplifier (chip ID 0x2049):
the profile Android plays music with ("Music", the first profile of the device at I2C address 0x34) -- its
registers, its DSP firmware and its DSP configuration -- and, if given, the speaker's calibrated resistance from
the phone's aw_cali.bin. The table is the vendor's tuning, made on your machine and never kept in git
(.gitignore); without it redwood_f22audio.c builds, and f22_audio=2 and 3 say so and do nothing.

  adb shell su -c 'cat /vendor/firmware/aw883xx_acf.bin' > aw883xx_acf.bin
  adb shell su -c 'cat /vendor/firmware/aw_cali.bin' > aw_cali.bin
  tools/audiotable_f22pro.py aw883xx_acf.bin [aw_cali.bin] [OUT-DIR]          (OUT-DIR: xnu/files/bsd/dev)
After it, copy the header into the kernel tree too (or run xnu/apply.sh on a new one), and touch
redwood_f22audio.c.

The file's layout is the one mainline Linux reads (sound/soc/codecs/aw88395/aw88395_lib.c): a header, a table of
64-byte entries (version 0), and per profile a "multiple bin" whose members are 60-byte-headed bins, each checked
by its byte sum: type 0 the registers (a count, then 16-bit address and value pairs), 0x10 the DSP configuration,
0x21 the DSP firmware (an app version, its address, its length in bytes, then the code), 0x10 the DSP
configuration (its address, a count of 4-byte entries, their size, then the data). Both are written to the chip's
DSP memory as 16-bit words, read little-endian from the file (which is what Android's DSP holds afterwards). The
calibration file is the resistance in milliohms, as decimal text.
"""
import os
import struct
import sys

SEC_MULTIPLE_BIN = 7
BIN_REGISTERS, BIN_DSP_CFG, BIN_DSP_FW, BIN_MULTI = 0x0, 0x10, 0x21, 0x2000
DSP_FW_ADDR, DSP_CFG_ADDR = 0x8c00, 0x9c80


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def members(d, at, out):
    btype, blen = u32(d, at + 8), u32(d, at + 16)
    data = at + 60
    if sum(d[at + 4:data + blen]) & 0xffffffff != u32(d, at):
        sys.exit("bin at %#x: its byte sum does not match" % at)
    if btype == BIN_MULTI:
        p = data + u32(d, data + 4)
        for _ in range(u32(d, data)):
            members(d, p, out)
            p += 60 + u32(d, p + 16)
    else:
        out.append((btype, at, data, blen))
    return out


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = open(sys.argv[1], "rb").read()
    rest = sys.argv[2:]
    cali_re = 0
    if rest and not os.path.isdir(rest[0]):
        cali_re = int(open(rest.pop(0), "rb").read().strip(b" \0\n") or b"0")
        if not 4000 < cali_re < 15000:
            sys.exit("calibration %d milliohms: out of the 4000..15000 the driver takes" % cali_re)
    out_dir = rest[0] if rest else "xnu/files/bsd/dev"
    entry_size, entries, table = u32(d, 0x34), u32(d, 0x38), u32(d, 0x3c)
    if entry_size != entries * 64 or u32(d, 0x40) != 1:
        sys.exit("not a version-0 acf this tool knows (entries %d, %d bytes, header version %#x)" % (
            entries, entry_size, u32(d, 0x40)))
    regs = fw = cfg = None
    for i in range(entries):
        o = table + 64 * i
        name = d[o + 4:o + 20].split(b"\0")[0]
        addr = struct.unpack_from("<H", d, o + 24)[0]
        sec, size, off = u32(d, o + 28), u32(d, o + 32), u32(d, o + 36)
        if sec != SEC_MULTIPLE_BIN or name != b"aw883xx" or addr not in (0x34, 0xffff):
            continue
        for btype, at, data, blen in members(d, off, []):
            if btype == BIN_DSP_FW:
                where, size = u32(d, data + 4), u32(d, data + 8)
                if where != DSP_FW_ADDR or size % 2 or 12 + size > blen:
                    sys.exit("DSP firmware at %#x, %d bytes: not what this tool knows" % (where, size))
                fw = struct.unpack_from("<%dH" % (size // 2), d, data + 12)
                continue
            if btype == BIN_DSP_CFG:
                where, count, each = u32(d, data), u32(d, data + 4), u32(d, data + 8)
                if where != DSP_CFG_ADDR or 12 + count * each > blen or count * each % 2:
                    sys.exit("DSP configuration at %#x, %d of %d bytes: not what this tool knows" % (where, count, each))
                cfg = struct.unpack_from("<%dH" % (count * each // 2), d, data + 12)
                continue
            if btype != BIN_REGISTERS:
                continue
            chip = d[at + 24:at + 32].split(b"\0")[0].decode()
            rbl, dbl = u32(d, at + 32), u32(d, at + 36)
            n = u32(d, data)
            if chip != "AW88395" or (rbl, dbl) != (2, 2) or 4 + 4 * n != blen:
                sys.exit("register bin of %s, %d/%d-byte pairs, %d of them: not what this tool knows" % (chip, rbl, dbl, n))
            regs = [struct.unpack_from("<HH", d, data + 4 + 4 * k) for k in range(n)]
        break
    if not regs or not fw or not cfg:
        sys.exit("no AW88395 registers, DSP firmware and DSP configuration in this file's first profile")

    def words(name, ws):
        rows = ["   " + "".join(" 0x%04x," % w for w in ws[k:k + 12]) for k in range(0, len(ws), 12)]
        return "static const uint16_t %s[%d] = {\n%s\n};\n" % (name, len(ws), "\n".join(rows))
    rows = ["    {0x%02x, 0x%04x}," % rv for rv in regs]
    text = ("/* Made by tools/audiotable_f22pro.py from the phone's own aw883xx_acf.bin (its first profile: the registers,\n"
            " * the DSP's firmware at 0x8c00 and configuration at 0x9c80) and aw_cali.bin: the vendor's, never in git. */\n"
            "static const struct amp_reg amp_music[] = {\n" + "\n".join(rows) + "\n};\n" +
            words("amp_dsp_fw", fw) + words("amp_dsp_cfg", cfg) +
            "#define AMP_CALI_RE %d   /* milliohms; 0: none given */\n" % cali_re)
    path = os.path.join(out_dir, "redwood_f22audio_amp.h")
    with open(path, "w") as f:
        f.write(text)
    print("%s: %d registers, DSP firmware %d words, configuration %d words, calibration %d mOhm" % (
        path, len(regs), len(fw), len(cfg), cali_re))


if __name__ == "__main__":
    main()
