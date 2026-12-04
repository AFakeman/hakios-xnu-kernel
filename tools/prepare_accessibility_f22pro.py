#!/usr/bin/env python3
"""Prepare a system-image candidate with the omitted Accessibility bundle resources.

Usage: tools/prepare_accessibility_f22pro.py REFERENCE EXTRACTED_RESOURCES NEW_STAGE

EXTRACTED_RESOURCES holds System/Library/AccessibilityBundles from the private stock
rootfs.dmg. Keep that data private. NEW_STAGE must not exist; its files are hard links
until they need editing. The original source tree and system.apfs are never written.
After preparing, build with the reference tools/apfs/mkapfs.py and verify the image
fits write_span_f22pro.py's existing span before any phone write. See docs/f22pro.md ("Build and run").
"""
import argparse
import os
from pathlib import Path
import plistlib
import shutil
import stat
import sys

PREFIX = 'System/Library/AccessibilityBundles'
LANGUAGES = {'en', 'en_GB', 'en_AU', 'LocProvenance'}
# Existing system files reduced to the languages above to make room for the added bundles,
# within the audited span. Verification accepts exactly that reduction of the original, nothing else.
TRIM_EXISTING = ('System/Library/OnBoardingBundles/com.apple.onboarding.appleid.bundle/AppleID.loctable',)
# Accessibility bundles SpringBoard's home screen, lock screen, Control Center, notifications and
# widgets map to (target frameworks in SpringBoard's dependency closure).
SPRINGBOARD_BUNDLES = ('FrontBoard', 'BaseBoardUI', 'CoverSheet', 'CoverSheetKit', 'ControlCenterUI',
                       'ControlCenterUIKit', 'MediaControls', 'PlatterKit', 'BannerKit', 'NotificationCenter',
                       'UserNotificationsUI', 'UserNotificationsUIKit', 'Widgets', 'PosterKit', 'FocusUI',
                       'SystemApertureUI', 'BatteryCenterUI', 'AppPredictionUIWidget', 'SwiftUI')


def english(data):
    table = plistlib.loads(data)
    assert isinstance(table, dict) and 'en' in table
    return plistlib.dumps({k: v for k, v in table.items() if k in LANGUAGES},
                          fmt=plistlib.FMT_BINARY, sort_keys=False)


def rewrite(path, data):
    mode = path.stat().st_mode & 0o777
    path.unlink()  # break the hard link before editing only this candidate
    path.write_bytes(data)
    path.chmod(mode)


def linked(source, destination):
    shutil.copytree(source, destination, symlinks=True, copy_function=os.link, dirs_exist_ok=True)


def prepare(reference, resources, stage):
    userland, ios = reference/'userland', reference/'ios165'
    assert (reference/'tools/apfs/mkapfs.py').is_file(), 'Pinned reference is missing'
    required_files = ['UIKit.axbundle/Info.plist','BackBoard.axbundle/BackBoard','mainbundles.axbundlemap','watchbundles.axbundlemap']
    required_files += [f'{name}.axbundle/{name}' for name in SPRINGBOARD_BUNDLES]
    for required in required_files:
        assert (resources/PREFIX/required).is_file(), f'Extract the required private Accessibility component: {required}'
    assert not stage.exists(), 'Choose a new stage directory; existing builds are kept'
    linked(ios/'rootfs', stage)
    for name in ('LaunchDaemons', 'NanoLaunchDaemons', 'LaunchAngels'):
        shutil.rmtree(stage/'System/Library'/name)
    (stage/'System/Library/xpc/launchd.plist').unlink()
    (stage/'System/Library/LaunchDaemons').symlink_to('/redwood/LaunchDaemons')
    (stage/'redwood').mkdir(exist_ok=True)
    (stage/'System/Volumes/iOS').mkdir(parents=True, exist_ok=True)
    staged = stage/'private/var/staged_system_apps'
    if staged.exists():
        for path in staged.iterdir():
            shutil.move(str(path), stage/'Applications'/path.name)
        shutil.rmtree(stage/'private/var')
    (stage/'sbin/launchd').rename(stage/'sbin/launchd.ios')
    shutil.copy2(userland/'obj/stage0', stage/'sbin/launchd')
    (stage/'System/Library/Audio/Plug-Ins/HAL').mkdir(parents=True, exist_ok=True)
    (stage/'System/Library/Audio/Plug-Ins/HAL/RedwoodAudio.driver').symlink_to('/redwood/lib/RedwoodAudio.driver')
    for source, name in (('cryptex', 'OS'), ('cryptex-app', 'App')):
        linked(ios/source, stage/'System/Cryptexes'/name)
    cache = stage/'System/Cryptexes/OS/System/Library/Caches/com.apple.dyld'
    cache.mkdir(parents=True, exist_ok=True)
    for source in (ios/'20F66__iPhone10,3_6').glob('dyld_shared_cache_arm64*'):
        if source.name.endswith('.symbols'):
            continue
        destination = cache/source.name
        if destination.exists():
            destination.unlink()
        os.link(source, destination)
    linked(resources/PREFIX, stage/PREFIX)
    tables = 0
    for path in (stage/PREFIX).rglob('*.loctable'):
        rewrite(path, english(path.read_bytes()))
        tables += 1
    assert tables > 0, 'No localization tables found'
    for name in TRIM_EXISTING:
        rewrite(stage/name, english((stage/name).read_bytes()))
    verify_baseline(reference, stage)
    print(f'Prepared {stage}: {tables} new English Accessibility tables, '
          f'{len(TRIM_EXISTING)} existing table(s) reduced to English; baseline otherwise preserved')


def verify_baseline(reference, stage):
    """Fail if the candidate changes any existing path, mode, owner, link or file byte."""
    sys.path.insert(0, str(reference/'tools/apfs'))
    import apfs
    import mkapfs
    root = mkapfs.read_tree(str(stage))
    mkapfs.apply_manifest(root, str(reference/'ios165/system.manifest'))
    nodes = {}

    def flatten(node, prefix=''):
        for name, child in node.children.items():
            path = prefix+name
            nodes[path] = child
            if stat.S_ISDIR(child.mode):
                flatten(child, path+'/')
    flatten(root)
    volume = apfs.Container(str(reference/'userland/system.apfs')).volumes()[0]
    seen, files = set(), 0
    for path, name, fid, kind in apfs.walk(volume, 2):
        key = path.lstrip('/')
        assert key in nodes, ('missing', path)
        node, inode = nodes[key], volume.inode(fid)
        assert (inode.mode, inode.owner, inode.group) == (node.mode, node.uid, node.gid), ('metadata', path)
        if kind == 8 and key in TRIM_EXISTING:
            assert Path(node.source).read_bytes() == english(inode.contents()), ('trim', path)
            files += 1
        elif kind == 8:
            assert inode.contents() == Path(node.source).read_bytes(), ('bytes', path)
            files += 1
        elif kind == 10:
            assert inode.symlink_target_bytes() == node.target, ('link', path)
        seen.add(key)
    assert all(name in seen for name in TRIM_EXISTING), 'Trimmed table missing from the original'
    additions = set(nodes)-seen
    assert additions and all(p == PREFIX or p.startswith(PREFIX+'/') for p in additions), 'Unrelated additions'
    print(f'Verified {files} existing files byte for byte; {len(additions)} Accessibility entries added', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('reference', type=Path)
    parser.add_argument('resources', type=Path)
    parser.add_argument('stage', type=Path)
    options = parser.parse_args()
    prepare(options.reference.resolve(), options.resources.resolve(), options.stage.resolve())
