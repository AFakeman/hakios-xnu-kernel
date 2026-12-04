#!/usr/bin/env python3
"""Write an APFS container into the audited unallocated span of the F22 Pro's super partition.

Fail closed. Immediately before writing, from Android root:
  - super must be mmcblk0p44 starting at block 1900544, 8 GiB;
  - the first MiB of super (LP metadata) must still have the audited SHA256;
  - snapshotctl must report no update in progress;
  - the target range must hold either the audited original bytes (from the private backup)
    or exactly the bytes of the --previous image (a deliberate rewrite).
Afterwards, read the written range back, compare it, and re-check the metadata.
"""
import argparse, gzip, hashlib, os, subprocess, sys
from pathlib import Path
# F22_ROOT: the folder holding firmware/f22pro/stock (never in git); by default the first one up from here
root = Path(os.environ['F22_ROOT']) if os.environ.get('F22_ROOT') else \
    next(d for d in Path(__file__).resolve().parents if (d / 'firmware/f22pro/stock').is_dir())
SUPER_LBA = 1900544
SPAN_BYTE = SUPER_LBA * 512 + 0x120000000
SPAN_LEN = 2684354560          # 2.5 GiB; grown from 2476736512 for locationd (both end well inside super's 8 GiB)
# The span's bytes before anything was written: the first 2476736512 audited at the start, the rest (all zeros,
# read 2026-12-04 before the span grew) after it
ORIGINALS = ('super-free-before.img.gz', 'super-free-before-ext.img.gz')
META_SHA = '742f07672bd98fa6108e0f2da730b013559fdf18fdb1b823369c8ded65bc7579'
BS = 1 << 20
assert SPAN_BYTE % BS == 0
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('image')
p.add_argument('--serial', required=True)
p.add_argument('--adb', default='/tmp/hakios-phone-tools/platform-tools/adb')
p.add_argument('--previous', help='image currently in the span, for a deliberate rewrite')
a = p.parse_args()
adb = [a.adb, '-s', a.serial]
def sh(cmd, timeout=600, data=None):
    r = subprocess.run(adb + ['shell', "su -c '%s'" % cmd], capture_output=True, timeout=timeout, input=data)
    if r.returncode: raise SystemExit('remote failed: %s\n%s' % (cmd, r.stderr.decode()))
    return r.stdout.decode()
def remote_sha(offset, length):
    assert offset % BS == 0
    full, rest = divmod(length, BS)
    cmd = 'dd if=/dev/block/mmcblk0 bs=%d skip=%d count=%d 2>/dev/null' % (BS, offset // BS, full)
    if rest:
        cmd = '(%s; dd if=/dev/block/mmcblk0 bs=4096 skip=%d count=%d 2>/dev/null)' % (cmd, (offset + full * BS) // 4096, rest // 4096)
    return sh(cmd + ' | sha256sum', timeout=3600).split()[0]
def checks():
    start = sh('cat /sys/block/mmcblk0/mmcblk0p44/start').strip()
    size = sh('cat /sys/block/mmcblk0/mmcblk0p44/size').strip()
    meta = sh('dd if=/dev/block/mmcblk0p44 bs=1048576 count=1 2>/dev/null | sha256sum').split()[0]
    ota = sh('snapshotctl dump 2>/dev/null | grep -i \"update state\"').strip()
    print('super start', start, 'blocks', size, 'metadata', meta[:16], ota, flush=True)
    assert start == str(SUPER_LBA) and size == str(8 << 21), 'super moved'
    assert meta == META_SHA, 'LP metadata changed since the audit; refusing'
    assert ota.lower().endswith('none'), 'an update is in progress; refusing'
def originals(n):
    out = b''
    for name in ORIGINALS:
        with gzip.open(root / 'firmware/f22pro/stock' / name) as g:
            out += g.read(n - len(out))
    assert len(out) == n, 'the originals do not cover the span'
    return out
image = Path(a.image).resolve()
data = image.read_bytes()
n = len(data)
assert n % 4096 == 0 and 0 < n <= SPAN_LEN and data[32:36] == b'NXSB', 'not a fitting APFS container'
want = hashlib.sha256(data).hexdigest()
assert 'uid=0' in sh('id')
checks()
current = remote_sha(SPAN_BYTE, n)
if a.previous:
    prev = Path(a.previous).read_bytes()[:n]
    # beyond a shorter previous image the span must still hold its audited original bytes
    orig = originals(n)
    allowed = hashlib.sha256(prev + orig[len(prev):]).hexdigest()
else:
    allowed = hashlib.sha256(originals(n)).hexdigest()
print('target now', current[:16], 'allowed', allowed[:16], flush=True)
if current == want:
    print('span already holds this image; nothing written'); sys.exit(0)
assert current == allowed, 'target range is not in its expected state; refusing'
print('writing %d bytes at byte %#x (block %d)' % (n, SPAN_BYTE, SPAN_BYTE // 512), flush=True)
dd = 'dd of=/dev/block/mmcblk0 bs=%d seek=%d 2>/dev/null; sync' % (BS, SPAN_BYTE // BS) if n % BS == 0 else \
     'dd of=/dev/block/mmcblk0 bs=4096 seek=%d 2>/dev/null; sync' % (SPAN_BYTE // 4096)
proc = subprocess.run(adb + ['exec-in', "su -c '%s'" % dd], input=data, capture_output=True, timeout=7200)
assert proc.returncode == 0, proc.stderr.decode()
got = remote_sha(SPAN_BYTE, n)
print('readback', got, 'MATCH' if got == want else 'MISMATCH', flush=True)
checks()
sys.exit(0 if got == want else 1)
