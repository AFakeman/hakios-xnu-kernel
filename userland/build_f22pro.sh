#!/bin/bash
# The F22 Pro's additions to the small root that userland/build.sh made (root.apfs): its libraries (brightness,
# keyboard, location: src/inject_*.c, named in etc/inject.conf; the kernel joins several libraries for one program),
# its test programs and their jobs (src/f22_*.c, com.redwood.f22-*.plist), and with CAMERA=1 and WIFI=1 the daemons
# those need; then root.apfs packed again exactly as build.sh does. Rerun after every userland/build.sh.
# The image built before the first run is kept as root.apfs.before-brightness.
# F22_ROOT: the folder holding firmware/f22pro (the phone's backups and images, never in git) and
# build/porting/f22pro/toolchain/theos (the SDK); by default the first one up from here.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
F22_ROOT=${F22_ROOT:-$(d=$HERE; while [ "$d" != / ] && [ ! -d "$d/firmware/f22pro" ]; do d=$(dirname "$d"); done; echo "$d")}
export PATH="$HERE/../xnu-deps/host/bin:$PATH"
THEOS=${THEOS:-$F22_ROOT/build/porting/f22pro/toolchain/theos}
cd "$HERE"
# the names before the move to mtk's layout (libhakios-*, com.hakios.*), out of a root made before it
rm -f root/lib/libhakios-*.dylib root/LaunchDaemons/com.hakios.*.plist root/bin/fka_probe root/bin/mali_test
grep -vF '/redwood/lib/libhakios-' root/etc/inject.conf > root/etc/inject.conf.new || true
mv root/etc/inject.conf.new root/etc/inject.conf
[ -f root.apfs.before-brightness ] || cp root.apfs root.apfs.before-brightness
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -dynamiclib \
	-install_name /redwood/lib/libredwood.dylib -framework CoreFoundation -framework IOKit -lobjc \
	-o obj/libredwood.dylib src/inject.c
cp obj/libredwood.dylib root/lib/
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -dynamiclib \
	-install_name /redwood/lib/libredwood-brightness.dylib -framework CoreFoundation -lobjc \
	-o obj/libredwood-brightness.dylib src/inject_brightness.c
cp obj/libredwood-brightness.dylib root/lib/
line="/redwood/lib/libredwood-brightness.dylib backboardd SpringBoard Preferences"
grep -qxF "$line" root/etc/inject.conf || echo "$line" >> root/etc/inject.conf
# Accessibility is not among the reference image's default launchd jobs. Keep its
# stock Mach services on demand; the SpringBoard helper enables it with f22_fka=1.
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -dynamiclib \
	-install_name /redwood/lib/libredwood-keyboard.dylib -framework Foundation -lobjc \
	-I src -o obj/libredwood-keyboard.dylib src/inject_keyboard.c
cp obj/libredwood-keyboard.dylib root/lib/
# backboardd only observes whether its Accessibility server bundle loaded (f22_fka=1).
line="/redwood/lib/libredwood-keyboard.dylib backboardd SpringBoard Preferences FullKeyboardAccess"
grep -vF '/redwood/lib/libredwood-keyboard.dylib ' root/etc/inject.conf > root/etc/inject.conf.new || true
echo "$line" >> root/etc/inject.conf.new && mv root/etc/inject.conf.new root/etc/inject.conf
OSLOG=com.apple.fullkeyboardaccess python3 mkjobs.py ../ios165/rootfs root/LaunchDaemons com.apple.fullkeyboardaccess
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -o obj/f22_fka_probe src/f22_fka_probe.c
cp obj/f22_fka_probe root/bin/
cp com.redwood.f22-keyboard-probe.plist root/LaunchDaemons/
# The GPU's milestone-4 test (runs only with f22_gpu=4).
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -framework IOKit -o obj/f22_mali_test src/f22_mali_test.c
cp obj/f22_mali_test root/bin/
cp com.redwood.f22-mali-test.plist root/LaunchDaemons/
# CAMERA=1: the back camera for iOS (boot-arg f22_cam=6, the kernel's /dev/redwood-camera): mediaserverd, the
# capture stack's daemon, where the reference's libredwood-media.dylib (src/inject_media.c, camera_device.c, already
# named for it in etc/inject.conf) gives CMCapture a capture device that reads the kernel's frames.
CAMERA_JOBS="com.apple.mediaserverd"
if [ -n "${CAMERA:-}" ]; then
	./mkjobs.py ../ios165/rootfs root/LaunchDaemons $CAMERA_JOBS | tail -2
else
	for j in $CAMERA_JOBS; do rm -f "root/LaunchDaemons/$j.plist"; done
fi
# The back camera's test (with f22_cam=6): f22_camtest=1 runs camera_test and camera_avtest into the log; f22_camtest=2
# opens Camera.app through battery_test, which SpringBoard obeys only with the entitlement in src/battery_test.entitlements
# (the reference signs it with ldid; tools/ldid-codesign.sh does it with macOS codesign).
../tools/ldid-codesign.sh -Ssrc/battery_test.entitlements root/bin/battery_test
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -o obj/f22_camtest src/f22_camtest.c
cp obj/f22_camtest root/bin/
cp com.redwood.f22-camtest.plist root/LaunchDaemons/
# The speaker's test (with f22_audio=3): f22_soundtest=1 runs sound_test once SpringBoard is up, its lines into the log;
# the microphone's (with f22_mic=3): f22_soundtest=2 runs record_test, which records only with the entitlement in
# src/record_test.entitlements
../tools/ldid-codesign.sh -Ssrc/record_test.entitlements root/bin/record_test
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -o obj/f22_soundtest src/f22_soundtest.c
cp obj/f22_soundtest root/bin/
cp com.redwood.f22-soundtest.plist root/LaunchDaemons/
# OpenGL ES on the Mali (boot-arg mali=1: the reference's redwood_mali.c and RedwoodMali): Mesa with panfrost
# (DRIVERS=softpipe,panfrost ../tools/mk-mesa.sh), src/eagl.c over it as libredwood-gl, which src/inject.c loads
# into the window server when the RedwoodMali service is there; gl_test, run by f22_gltest with f22_gltest=1.
M=../xnu-deps/build/mesa/out
if [ -f $M/libOSMesa.8.dylib ]; then
	./mkeagl.py src/eagl_slots.txt $M/gl.xml $M/exported-gl.txt src/eagl.c > obj/eagl_gen.h
	xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -dynamiclib \
		-install_name /redwood/lib/libredwood-gl.dylib -Iobj -framework CoreFoundation -framework IOKit \
		-framework IOSurface -lobjc $M/libOSMesa.8.dylib -o obj/libredwood-gl.dylib src/eagl.c src/gl_osmesa.c
	xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -framework CoreFoundation -framework IOKit \
		$M/libOSMesa.8.dylib -o obj/gl_test src/gl_test.c
	xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -o obj/f22_gltest src/f22_gltest.c
	cp $M/libOSMesa.8.dylib obj/libredwood-gl.dylib root/lib/
	cp obj/gl_test obj/f22_gltest root/bin/
	cp com.redwood.f22-gltest.plist root/LaunchDaemons/
fi
# WIFI=1: Wi-Fi (connsys_step=17). CONNSYS's firmware -- the phone's /vendor/firmware, pulled into
# ../xnu-deps/build/connsys-fw (never in the repository) -- goes into fw/ (stored plain: the kernel reads it out of the
# RAM disk's memory, xnu/files/bsd/dev/redwood_connsys.c); the network to join, ../fw-wifi/network (its name, then its passphrase;
# never in the repository either, and an image carrying it is not to be passed on); and iOS's Wi-Fi daemons, with
# what a network needs (configd, mDNSResponder, trustd and securityd for HTTPS), as the reference's WIFID=1.
# With the network, also the time and the time zone: timed (network time), tzd and tzlinkd (the time zone's data),
# locationd (the time zone's "Set Automatically" goes by where the phone is) with what it asks for at once: geod
# (GeoServices), tccd (privacy permissions), mobileassetd. locationd (31 MB) is not in the
# reference's selection: the system image must be one with it added (docs/f22pro.md, "Build and run").
WIFI_JOBS="com.apple.wifid com.apple.configd com.apple.mDNSResponder com.apple.mDNSResponderHelper com.apple.trustd
	com.apple.securityd com.apple.nsurlsessiond com.apple.cfnetwork.cfnetworkagent
	com.apple.timed com.apple.timezoneupdates.tzd com.apple.tzlinkd com.apple.locationd
	com.apple.geod com.apple.tccd com.apple.mobileassetd"
rm -rf root/fw
if [ -n "${WIFI:-}" ]; then
	mkdir -p root/fw
	for f in soc1_0_patch_mcu_1a_1_hdr.bin soc1_0_ram_mcu_1a_1_hdr.bin soc1_0_ram_bt_1a_1_hdr.bin soc1_0_ram_wifi_1a_1_hdr.bin \
		WIFI_RAM_CODE_soc1_0_1a_1.bin; do
		install -m 0644 "../xnu-deps/build/connsys-fw/$f" root/fw/
	done
	if [ -f ../fw-wifi/network ]; then
		install -m 0600 ../fw-wifi/network root/fw/network
		echo "build_f22pro.sh: fw/network carries your Wi-Fi passphrase: do not pass this image on"
	fi
	# (WIFI_OSLOG="LABEL ...": those daemons' os_log on the console too, and so in the log over USB)
	OSLOG="${WIFI_OSLOG:-}" ./mkjobs.py ../ios165/rootfs root/LaunchDaemons $WIFI_JOBS | tail -3
	# locationd answered as an iPhone X, so it positions by Wi-Fi (inject_location.c)
	python3 ../mtkloader/mkf22iphone.py ../xnuloader/identity.h obj/f22iphone_values.h
	xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 -dynamiclib -Iobj \
		-install_name /redwood/lib/libredwood-location.dylib -framework CoreFoundation -lMobileGestalt \
		-o obj/libredwood-location.dylib src/inject_location.c
	cp obj/libredwood-location.dylib root/lib/
	line="/redwood/lib/libredwood-location.dylib locationd"
	grep -qxF "$line" root/etc/inject.conf || echo "$line" >> root/etc/inject.conf
	# Location Services on from the start: /private/var is a new memory filesystem at every boot, so the
	# switch of Settings would be off again each time (init copies this file in, var.skel's "f" line)
	p=var/mobile/Library/Preferences/com.apple.locationd.plist
	# (written whole: plutil takes the key's dots for a path)
	printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
		'<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
		'<plist version="1.0"><dict><key>LocationServicesEnabledIn8.0</key><true/></dict></plist>' > "root/$p"
	plutil -lint "root/$p" >/dev/null
	line=$(printf 'f\t644\t501\t501\t/private/%s\t/%s' $p $p)
	grep -qxF "$line" root/etc/var.skel || echo "$line" >> root/etc/var.skel
else
	for j in $WIFI_JOBS; do
		rm -f "root/LaunchDaemons/$j.plist"
	done
	grep -vF '/redwood/lib/libredwood-location.dylib ' root/etc/inject.conf > root/etc/inject.conf.new || true
	mv root/etc/inject.conf.new root/etc/inject.conf
	rm -f root/lib/libredwood-location.dylib
	grep -vF 'com.apple.locationd.plist' root/etc/var.skel > root/etc/var.skel.new || true
	mv root/etc/var.skel.new root/etc/var.skel
	rm -f root/var/mobile/Library/Preferences/com.apple.locationd.plist
fi
# init's read and mmap test file (share/pattern.bin, 300 KB, from build.sh) is left out: with it the boot image
# no longer fits boot_a (docs/f22pro.md, "Build and run"); init's one check of it fails and nothing else needs it
rm -f root/share/pattern.bin
# ... and so are build.sh's test programs for what this phone does not have, which no job of the F22's runs: Metal
# (rc.jobs.metal*), the flashlight (rc.jobs.torch), the X6826B's Wi-Fi password test and the launch snapshots
rm -f root/bin/metal_test root/bin/torch_test root/bin/wifipw_test root/bin/snap_test
# ... and the X6826B's system tests that no job runs (CoreGraphics, copy-on-write surfaces, the keychain, fonts, shared
# memory, APFS mmap, volume listing), for the microphone's driver
rm -f root/bin/cg_test root/bin/cow_test root/bin/keychain_test root/bin/font_test root/bin/shm_test \
	root/bin/apfs_mmap_test root/bin/vol_ls
python3 ../tools/apfs/mkapfs.py -z --plain fw -o root.apfs redwood=root | tail -1
shasum -a 256 root.apfs
