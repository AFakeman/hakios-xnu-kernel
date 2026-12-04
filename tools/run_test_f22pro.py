#!/usr/bin/env python3
"""Install (optionally) and run one F22 Pro HakiOS test image; Android remains the default.

flash: push image, dd to boot_a from Android root, read back and compare SHA256.
run:   verify installed hash, request one XNU boot through pmsg, wait for Android, save pstore.
"""
import argparse, hashlib, os, shutil, subprocess, sys, time
from pathlib import Path
# F22_ROOT: the folder holding firmware/f22pro (never in git); by default the first one up from here
root = Path(os.environ['F22_ROOT']) if os.environ.get('F22_ROOT') else \
    next(d for d in Path(__file__).resolve().parents if (d / 'firmware/f22pro').is_dir())
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('action', choices=['flash', 'run'])
p.add_argument('image')
p.add_argument('--log', help='name under logs/f22pro for run output, e.g. touch-console')
p.add_argument('--adb', default='/tmp/hakios-phone-tools/platform-tools/adb')
p.add_argument('--serial', required=True)
p.add_argument('--timeout', type=int, default=240)
a = p.parse_args()
adb = [a.adb, '-s', a.serial]
def call(*args, timeout=15, check=True):
    return subprocess.run(adb+list(args), capture_output=True, timeout=timeout, check=check)
def root_sh(cmd, timeout=60):
    return call('shell', "su -c '%s'" % cmd, timeout=timeout).stdout.decode()
image = Path(a.image).resolve()
want = hashlib.sha256(image.read_bytes()).hexdigest()
assert image.stat().st_size == 32 << 20, 'expected a full 32-MiB boot image'
assert 'uid=0' in root_sh('id'), 'ADB root grant unavailable'
def installed():
    return root_sh('sha256sum /dev/block/by-name/boot_a').split()[0]
if a.action == 'flash':
    call('push', str(image), '/data/local/tmp/hakios-boot.img', timeout=120)
    assert root_sh('sha256sum /data/local/tmp/hakios-boot.img').split()[0] == want, 'push mismatch'
    root_sh('dd if=/data/local/tmp/hakios-boot.img of=/dev/block/by-name/boot_a bs=1048576 2>/dev/null; sync', timeout=120)
    got = installed()
    root_sh('rm -f /data/local/tmp/hakios-boot.img')
    print('boot_a readback', got, 'MATCH' if got == want else 'MISMATCH')
    sys.exit(0 if got == want else 1)
assert a.log, '--log is required for run'
assert installed() == want, 'Installed boot_a differs from the requested image; no request sent'
root_sh('printf F22PRO:BOOT-XNU-ONCE > /dev/pmsg0')
print('Requested one HakiOS boot of', image.name, want, flush=True)
call('reboot', timeout=15, check=False)
start = time.monotonic(); changed = False
while time.monotonic() < start + a.timeout:
    try:
        st = call('shell', 'getprop', 'sys.boot_completed', timeout=4, check=False)
        ready = st.returncode == 0 and st.stdout.strip() == b'1'
        changed |= not ready
        if changed and ready and b'uid=0' in call('shell', 'su', '-c', 'id', timeout=5, check=False).stdout:
            break
    except subprocess.TimeoutExpired:
        changed = True
    time.sleep(2)
else:
    raise SystemExit('Android has not returned within %d s. Hold Power ~15 s; the next boot defaults to Android.' % a.timeout)
print('Android returned after %.0f s' % (time.monotonic() - start))
raw = call('shell', 'su', '-c', 'cat /sys/fs/pstore/console-ramoops-0', check=False).stdout
out = root/'logs/f22pro'/(a.log+'.log')
out.write_bytes(raw)
text = raw.split(b'\x00\x00\x00PMOC')[0].decode('utf-8', 'replace')
out.with_suffix('.txt').write_text(text)
print('saved', out, len(raw), 'bytes')
for line in text.splitlines():
    if any(s in line for s in ('Darwin Kernel Version', 'F22UI', 'F22TOUCH', 'F22KEY', 'loader_return_after', 'Returning to Android', 'panic(')):
        print(line[:300])
