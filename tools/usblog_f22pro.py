#!/usr/bin/env python3
"""Read the F22 Pro's kernel log over USB (boot-arg f22_usb=2, bsd/dev/redwood_musb.c).

While iOS runs, the phone is a USB serial port that macOS names /dev/cu.usbmodemf22pro*. This waits for it, opens
it once in raw mode (the phone starts sending only once the port is open, from the first line of the boot) and
copies everything to standard output and, with --out, to a file, until the phone returns to Android. The first
time, macOS asks to allow the accessory.

    python3 tools/usblog_f22pro.py --out logs/f22pro/NAME-usb.log
"""
import argparse, fcntl, glob, os, select, sys, termios, time, tty

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--out', help='also append to this file')
p.add_argument('--once', action='store_true', help='stop when the phone leaves iOS (default: wait for the next boot)')
a = p.parse_args()
out = open(a.out, 'ab') if a.out else None
while True:
    ports = sorted(glob.glob('/dev/cu.usbmodemf22pro*'))
    if not ports:
        time.sleep(0.5)
        continue
    print(f'--- {ports[0]} ---', file=sys.stderr)
    try:
        fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)    # (a plain open waits for a carrier)
        fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) & ~os.O_NONBLOCK)
    except OSError as e:
        print(f'--- cannot open: {e} ---', file=sys.stderr)
        time.sleep(1)
        continue
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[2] |= termios.CLOCAL | termios.CREAD                          # no carrier to wait for
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    node = os.fstat(fd)
    while True:
        # a port left over from the boot before never answers: gone or replaced, it is let go
        if not select.select([fd], [], [], 2)[0]:
            try:
                now = os.stat(ports[0])
            except OSError:
                break
            if (now.st_ino, now.st_ctime) != (node.st_ino, node.st_ctime):
                break
            continue
        try:
            b = os.read(fd, 65536)
        except OSError:
            break
        if not b:
            break
        sys.stdout.buffer.write(b); sys.stdout.buffer.flush()
        if out:
            out.write(b); out.flush()
    os.close(fd)
    print('--- the phone left iOS ---', file=sys.stderr)
    if a.once:
        break
