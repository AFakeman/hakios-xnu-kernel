#!/usr/bin/env python3
"""Run the installed F22 Pro HakiOS bootstrap once; Android remains the default."""
import argparse, json, os, shutil, subprocess, time
from pathlib import Path
here = Path(__file__).resolve().parent
# F22_ROOT: the folder holding firmware/f22pro (never in git); by default the first one up from here
root = Path(os.environ['F22_ROOT']) if os.environ.get('F22_ROOT') else \
    next(d for d in Path(__file__).resolve().parents if (d / 'firmware/f22pro').is_dir())
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--adb', default=shutil.which('adb') or '/tmp/hakios-phone-tools/platform-tools/adb')
p.add_argument('--serial', required=True, help='ADB serial of the intended F22 Pro')
a = p.parse_args()
adb = [a.adb, '-s', a.serial]
def call(*args, timeout=10, check=True):
    return subprocess.run(adb+list(args), capture_output=True, timeout=timeout, check=check)
manifest = json.loads((root/'firmware/f22pro/patched/xnu-userland-manifest.json').read_text())
assert b'uid=0' in call('shell', 'su', '-c', 'id').stdout, 'ADB shell requires its existing Magisk root grant'
actual = call('shell', 'su', '-c', 'sha256sum /dev/block/by-name/boot_a').stdout.decode().split()[0]
assert actual == manifest['image_sha256'], 'Installed boot_a differs from the tested image; no request sent'
call('shell', "su -c 'printf F22PRO:BOOT-XNU-ONCE > /dev/pmsg0'")
print('Starting one HakiOS test boot; waiting for Android to return...', flush=True)
call('reboot', timeout=15)
end = time.monotonic()+180
changed = False
while time.monotonic() < end:
    try:
        state = call('shell', 'getprop', 'sys.boot_completed', timeout=4, check=False)
        ready = state.returncode == 0 and state.stdout.strip() == b'1'
        changed |= not ready
        if changed and ready:
            uid = call('shell','su','-c','id',timeout=5,check=False)
            if b'uid=0' in uid.stdout: break
    except subprocess.TimeoutExpired:
        changed = True
    time.sleep(2)
else:
    raise SystemExit('Android has not returned within 180 seconds. The next normal restart defaults to Android.')
raw = call('shell','su','-c','cat /sys/fs/pstore/console-ramoops-0').stdout
out = root/'logs/f22pro/xnu-userland-console.log'
out.write_bytes(raw)
text = raw.split(b'\x00\x00\x00PMOC')[0].decode('utf-8','replace')
out.with_suffix('.txt').write_text(text)
for line in text.splitlines():
    if any(s in line for s in ('Darwin Kernel Version','native Darwin user space','I am process','loader_return_after expired','Returning to Android','panic(')):
        print(line)
assert 'native Darwin user space is running!' in text, 'Kernel returned, but native userspace was not confirmed; inspect '+str(out)
print('Native userspace confirmed. Android is running again. Log: '+str(out))
