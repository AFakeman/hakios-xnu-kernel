# The QIN F22 Pro (MT6768)

The QIN F22 Pro is a MediaTek MT6768 feature phone with a 640×960 panel, a touch screen and a keypad. It
has the SoC of this branch's first phone, the Infinix Hot 20 (X6826B), so it runs the same kernel (`xnu/`), the same
way of loading it (a program in front of Android's kernel in `boot_a`) and the same iOS 16.5 side, with drivers and a
loader of its own. Android stays the phone's default boot; iOS runs when chosen in the loader's boot menu or asked
for once over `adb`.

## Hardware

| Part | What it is | Driver |
| --- | --- | --- |
| SoC | MediaTek MT6768: 6 Cortex-A55 (cores 0–5) and 2 Cortex-A75 (6–7) | `loader_return.c`, `f22loader.c` (bring-up order `0,7,6,1,2,3,4,5`) |
| RAM | 4 GiB of DRAM; XNU gets 2046 MiB in one block from `0xc0000000` | `f22loader.c` (`MEM_SIZE`) |
| PMIC | MT6358, through the PMIC wrapper at `0x1000d000` | shared X6826B code |
| Charger | ETA6965 on I2C0, address `0x6b`, active-low enable GPIO153; shared SDA82/SCL83 with touch | `redwood_mtkbatt.c`, I2C0 through `redwood_gsl1691.c` |
| Panel | 640×960, 32 bpp, refreshed every 17.85 ms (56 Hz); LK's framebuffer at `0x7e9c0000` | `MiniIOMobileFramebuffer.cpp` |
| Backlight | display PWM at `0x1100e000` | `redwood_f22.c` |
| Touch | GSL1691 on bit-banged I2C (SDA GPIO82, SCL GPIO83, address `0x40`), reset GPIO52, interrupt GPIO1 (EINT 1), power VLDO28 | `redwood_gsl1691.c` |
| Keys | keypad matrix at `0x10010000` (map: the device tree's `kpd-hw-init-map`, its lower rows one index lower); power key and volume up on the MT6358 | `redwood_f22.c` |
| GPU | Mali-G52 MC2 (GPU_ID `0x74021000`) | the X6826B's `redwood_mali.c` (`mali=1`); `redwood_f22gpu.c` for bring-up tests |
| Storage | eMMC on MSDC0 (`0x11230000`), PIO | `redwood_emmc.c` |
| Wi-Fi | CONNSYS with the MT6631 radio, the X6826B's | `redwood_connsys.c`, `redwood_mtkwifi.c`, `redwood_sta.c` |
| Back camera | Sony IMX219 on MIPI CSI-2 (receiver `0x11c10000`, seninf `0x1a040000`) | `redwood_imx219.c` |
| USB | MUSB controller | `redwood_musb.c` (the kernel's log, as a serial port) |
| Speaker | Awinic AW88395 smart amplifier (chip ID `0x2049`) on I2C7 by hand (SCL GPIO175, SDA GPIO176, address `0x34`), reset GPIO152; fed over I2S3 (GPIO36–38) by the audio front end's DL1 (`0x11220000`) | `redwood_f22audio.c` |
| Microphone | At AIN0 of the MT6358 PMIC's audio codec (MICBIAS0), its uplink over MTKAIF (GPIO140–143) to the audio front end's ADDA uplink and VUL12 | `redwood_f22mic.c` |

## What works

Seen on the phone with every working feature's boot arguments on ("Build and run"):

- [x] Boot menu in the loader: Android by default after 3 s, iOS on a key; LK's "Orange State" warning hidden while it shows
- [x] All eight cores, the A75s at 2.0 GHz and the A55s at 1.8 GHz (`mtk_cpufreq=4`)
- [x] 2046 MiB of RAM, 16 KiB pages
- [x] iOS 16.5 from a spare span of `super` on the eMMC, to SpringBoard in about 2–2.5 minutes
- [x] Touch, woken by its interrupt
- [x] Keys: Power is Lock, the top-left key is Home; the keypad drives Full Keyboard Access (focus and activation on the home screen and in apps)
- [x] The keypad types its digits 0–9 (* is Tab, # types nothing) and Back (top right) deletes; both volume keys change the volume
- [x] Display power with lock and wake fades; the brightness sliders in Settings and Control Center
- [x] The GPU: CoreAnimation draws through OpenGL ES (Mesa's panfrost) on the Mali at 850 MHz, page flips on the panel's 56 Hz refresh
- [x] Wi-Fi with WPA2, kept through the access point's key renewals and rejoined after a drop; DHCP, DNS, HTTPS
- [x] Network time, and the time zone set automatically from the Wi-Fi position
- [x] The back camera live in Camera.app (with `f22_ident=x`, the phone calling itself an iPhone X)
- [x] The kernel's log live over USB
- [x] The speaker (the phone's only one, also its earpiece): iOS's sounds through the audio server (tones, system
  sounds, keyboard clicks, sound files), through the amplifier's DSP (Awinic's speaker protection and tuning, the
  acf's firmware and configuration, loaded at boot), the amplifier switched on at the first sound and off 2 s after
  the last (`f22_audio=3`)
- [x] The microphone: iOS records it as an application does (`record_test`, AVAudioRecorder through the built-in
  microphone), with the speaker playing at the same time; the kernel hears the room as Android does (RMS about 100
  of 32768) (`f22_mic=3`)
- [x] Charging from an enumerated USB host (500 mA input) and a detected CDP (1500 mA input), with positive battery
  current and an increasing fuel-gauge counter;
  battery percentage, voltage, current and charging state reach iOS through its power source (`f22_charge=2`);
  cable unplug/replug works (confirmed on the phone by the user)
- [x] Back to Android: shutting iOS down, or the loader's timer, warm-resets into Android with the log kept in pstore

Partly, or with known faults:

- [ ] The camera's live preview: the system has frozen 70–90 s in, in runs that also took a screenshot every 5 s
- [ ] The way back to Android sometimes ends in a panic (`redwood_apple80211_summary` prints with interrupts off, from `redwood_wifi_quiesce` in `loader_return`); Android comes up regardless
- [ ] With `f22_ident=x`, Home + Lock takes no screenshot
- [ ] Automatic brightness: the switch is kept, but there is no light-sensor input
- [ ] The back camera's picture is upside down
- [ ] The Wi-Fi indicator always shows the weakest signal
- [ ] The speaker plays 6 dB under Android's level (`f22_audio_below`); the amplifier's DSP runs without Android's
  monitor (VMAX lowered as the battery runs down) and its feedback is not read; a few underruns of the DL1 ring a
  stretch, not heard

Not working or not ported: wired headphones (the MT6358's codec); the front camera; the modem
(cellular); Bluetooth; Metal; sensors; RAM above 2 GiB.

## Where things live

The F22 Pro's files sit where the X6826B's do, named as `mtk`'s are: drivers `redwood_<name>`, its own programs and
scripts with `f22`/`f22pro` in the name.

| Path | What |
| --- | --- |
| `xnu/redwood.patch`, `xnu/files/` | The kernel, the X6826B's and the F22 Pro's together. The F22's drivers: `bsd/dev/redwood_f22.c` (board, keypad, native UI transport, `kern.redwood.f22.*`), `redwood_gsl1691.c` (touch), `redwood_f22gpu.c` and `iokit/Kernel/RedwoodF22GPU.cpp` (the GPU bring-up), `redwood_musb.c` (the log over USB), `redwood_imx219.c` (the back camera), `redwood_f22audio.c` (the speaker), `redwood_f22mic.c` (the microphone), `bsd/sys/redwood_keyboard.h`; and its changes to the shared `redwood_*.c` |
| `mtkloader/f22loader.c`, `f22loader_start.S`, `f22dbg.h`, `f22fdt.c`, `f22board.h`, `f22identity.h`, `mkf22iphone.py` | The F22's loader (boot menu, Android by default), beside the X6826B's `mtkloader.c` as `fbdiag.c` is. `build_f22loader.sh` builds `boot_a-xnu.img`, `validate_f22loader.py` checks it |
| `mtkloader/f22diag.c`, `f22diag_start.S`, `f22diag.ld`, `build_f22diag.sh`, `test_f22fdt.c`, `test_f22chain.py` | The first-boot diagnostic and its host tests |
| `userland/build_f22pro.sh` | The F22's additions to `userland/root.apfs`: `src/inject_brightness.c`, `inject_keyboard.c`, `inject_location.c` (`libredwood-brightness`, `-keyboard`, `-location`), the test programs `src/f22_*.c` and their jobs `com.redwood.f22-*.plist` |
| `userland/build_f22ui.sh` | The native programs `src/f22_hello.c` and `src/f22_ui.c` (no dyld), into `userland/obj/` |
| `userland/src/inject.c`, `redwood_keyboard.h`, `f22_virtual_keyboard.h` | The keypad as an iOS keyboard service |
| `tools/*_f22pro.py` | `run_test_f22pro.py` (flash, run, collect the log), `run_xnu_f22pro.py`, `wait_android_f22pro.py`, `write_span_f22pro.py` (the system span), `usblog_f22pro.py`, `prepare_accessibility_f22pro.py`; the generators `mktouchfw_f22pro.py`, `camtable_f22pro.py` and `audiotable_f22pro.py`. `tools/preserve_avb.py` keeps the phone's AVB metadata in a rebuilt `boot_a` |

The phone's own files are never in git: they are found under `F22_ROOT` ("Build and run").

### The vendor's tables

As with the X6826B's camera (`tools/camtable.py`, `camrx.py`), the F22's tables are the vendor's: generators made
from the phone's own Android write them, `.gitignore` keeps them out, and the drivers build without them
(`__has_include`):

| Made by | Writes (in `xnu/files/bsd/dev/`) | Without it |
| --- | --- | --- |
| `tools/mktouchfw_f22pro.py $F22_ROOT/firmware/f22pro/unpacked/kernel.gz` | `redwood_gsl1691_fw.h`, the GSL1691's 5148-record table | `f22_touch=5` reports ENOENT: no touch |
| `tools/camtable_f22pro.py $F22_ROOT/build/porting/f22pro/private-fw/camera/cam-on.bin $F22_ROOT/build/porting/f22pro/private-fw/camera/imx219-capture-android.txt` | `redwood_imx219_rx.h` (the MIPI receiver and seninf), `redwood_imx219_mode.h` (Android's 55 sensor writes) | `f22_cam=2` and above say so and do nothing |
| `tools/audiotable_f22pro.py $F22_ROOT/build/porting/f22pro/private-fw/audio/aw883xx_acf.bin $F22_ROOT/build/porting/f22pro/private-fw/audio/aw_cali.bin` (the phone's `/vendor/firmware/aw883xx_acf.bin` and `aw_cali.bin`) | `redwood_f22audio_amp.h`: the acf's Music profile (the amplifier's 46 registers, its DSP's firmware and configuration) and the speaker's calibrated resistance | `f22_audio=2` and `3` say so and play nothing |

Run them before `xnu/apply.sh` (it copies `xnu/files/` whole, these too), or copy the headers into the tree. Also
ignored: `fw-wifi/network` and `xnu-deps/build/connsys-fw/` (Wi-Fi), `ios165/` (Apple's files).

### The shared drivers

The X6826B's drivers are shared. Every change the F22 makes to one is its alone: it asks `redwood_f22_board()`
(`redwood_f22.c`: `darwin-board` "f22pro" in `/chosen`, which only `f22loader.c` writes) or reads an `f22_*`
boot-arg, so the X6826B runs as it did. In `redwood_mtkkeys.c`, `redwood_emmc.c` and `redwood_musb.c` a local
`f22_board()` asks the same. That holds for `mtk_cpufreq=4` and the lower PLL bound, the Wi-Fi changes (the TX
rings pumped during a TX wait, EAPOL as data, the stale station record, the rejoin after a loss, `fw/` of the small
image as CONNSYS's firmware), `f22_wfdiag` and `f22_droptest`.

## Build and run

From this checkout's root. The first time, the kernel tree's dependencies, zig and iOS's files come as for the X6826B
([from-a-clone.md](from-a-clone.md): `xnu-deps/setup.sh`, `tools/get-zig.sh`, `ios165/fetch.sh`, `userland/build.sh`),
and Mesa as `DRIVERS=softpipe,panfrost tools/mk-mesa.sh` (meson, ninja, Homebrew's bison and a GNU `sha256sum` first on
`PATH`). The phone needs an unlocked bootloader and rooted Android (Magisk) in slot `a`, and its own files under
`F22_ROOT`:

| Under `F22_ROOT` | |
| --- | --- |
| `firmware/f22pro/patched/boot_a-rooted-current.img` | the phone's own rooted `boot_a`: the loader is packed in front of its kernel |
| `firmware/f22pro/unpacked/kernel.gz` | its stock Android kernel (for the touch table) |
| `firmware/f22pro/live/fdt.dtb`, `unpacked/merged-device-tree.dtb` | its device trees (the diagnostic's tests) |
| `firmware/f22pro/stock/` | the backups `write_span_f22pro.py` checks before writing `super` |
| `build/porting/f22pro/private-fw/camera/` | the camera captures (for the camera tables) |
| `build/porting/f22pro/private-fw/audio/aw883xx_acf.bin`, `aw_cali.bin` | the amplifier's configuration and the speaker's calibration (for the speaker's table) |
| `build/porting/f22pro/tools/avbtool.py`, `build/porting/f22pro/toolchain/theos/` | AOSP's avbtool, the iPhoneOS 16.5 SDK |
| `logs/f22pro/` | where `run_test_f22pro.py` saves the logs |

Wi-Fi needs the phone's `/vendor/firmware/{soc1_0_*_hdr.bin,WIFI_RAM_CODE_soc1_0_1a_1.bin}` in
`xnu-deps/build/connsys-fw/` and the network, two lines (name, passphrase), in `fw-wifi/network`.

```sh
export F22_ROOT=<the folder above>  HAKIOS_SERIAL=<the phone's adb serial>     # never in a file
export THEOS=$F22_ROOT/build/porting/f22pro/toolchain/theos

# 1. the vendor's tables from the phone's own Android, the kernel tree, the kernel
python3 tools/mktouchfw_f22pro.py $F22_ROOT/firmware/f22pro/unpacked/kernel.gz
python3 tools/camtable_f22pro.py $F22_ROOT/build/porting/f22pro/private-fw/camera/cam-on.bin \
  $F22_ROOT/build/porting/f22pro/private-fw/camera/imx219-capture-android.txt
python3 tools/audiotable_f22pro.py $F22_ROOT/build/porting/f22pro/private-fw/audio/aw883xx_acf.bin \
  $F22_ROOT/build/porting/f22pro/private-fw/audio/aw_cali.bin
xnu/apply.sh
./xnu-build.sh -j8 -k MEMORY_SIZE=17179869184 SYSCTL_HW_PHYSICALCPU=8 SYSCTL_HW_LOGICALCPU=8 \
  KERNEL_BUILDS_IN_PARALLEL=1 BUILD_DSYM=0

# 2. the small root: userland/build.sh's, then the F22's part (again after every userland/build.sh)
./userland/build.sh
CAMERA=1 WIFI=1 userland/build_f22pro.sh

# 3. the boot image, $F22_ROOT/firmware/f22pro/patched/boot_a-xnu.img, with every working feature; all checks PASS
#    (XNU_ARGS on one line: a line break inside it breaks the loader's build)
ARGS="cpus=8 small_cores_after=0 f22_wdtfeed=1 f22_emmc=1 fbwidth=640 fbheight=960 fb_threads=1 f22_input=1 f22_fka=1"
ARGS="$ARGS f22_touch=5 f22_backlight=1 f22_ovlclean=1 mali=1 mtk_cpufreq=4 f22_teint=1 mali_mhz=850 mali_irq=1 fb_flip=1"
ARGS="$ARGS fb_queue=1 fb_vsync=1 fb_hz=56 connsys_step=17 f22_usb=2 f22_cam=6 f22_ident=x f22_audio=3 f22_charge=2"
ARGS="$ARGS f22_mic=3"
LOADER_ONLY=0 CHECKPOINT=0 CORES=8 CORE_ORDER=0,7,6,1,2,3,4,5 ROOT_EMMC=1 MEM_SIZE=0x7fe00000ULL RETURN_AFTER=600 \
  XNU_ARGS="$ARGS" RAMDISK="$PWD/userland/root.apfs" mtkloader/build_f22loader.sh
CHECKPOINT=0 python3 mtkloader/validate_f22loader.py

# 4. flash it (dd from rooted Android, read back, compare), then one iOS boot with its log
python3 tools/run_test_f22pro.py flash $F22_ROOT/firmware/f22pro/patched/boot_a-xnu.img --serial $HAKIOS_SERIAL
python3 tools/run_test_f22pro.py run   $F22_ROOT/firmware/f22pro/patched/boot_a-xnu.img --serial $HAKIOS_SERIAL \
  --log run1-console --timeout 900
python3 tools/usblog_f22pro.py --out $F22_ROOT/logs/f22pro/run1-usb.log     # the live log over USB (f22_usb=2)
```

- **`boot_a` is nearly full.** With the arguments above the image leaves a few hundred bytes of the 32 MiB partition;
  one more 2 KiB page and `preserve_avb.py` stops. For that `build_f22pro.sh` leaves init's 300 KB test file
  (`share/pattern.bin`) out of the root, `build.sh`'s tests for what the F22 does not have (`metal_test`,
  `torch_test`, `wifipw_test`, `snap_test`), and the X6826B's system tests no F22 job runs (`cg_test`, `cow_test`,
  `keychain_test`, `font_test`, `shm_test`, `apfs_mmap_test`, `vol_ls`).
- After making or deleting a vendor's table, `touch` its driver (`redwood_gsl1691.c`, `redwood_imx219.c`, `redwood_f22audio.c`): `make`
  does not see a header that `__has_include` did not find.
- `run` writes `F22PRO:BOOT-XNU-ONCE` to pmsg, reboots, waits for Android and saves pstore. It takes 4–9 minutes.
- Images built with `WIFI=1` carry the Wi-Fi passphrase: never pass one on.
- **The system image** in `super` is written once, not with every build: `userland/system.apfs` with the
  Accessibility bundles that Full Keyboard Access needs (`tools/prepare_accessibility_f22pro.py`) and `locationd`
  (from `ios165/rootfs.dmg`; `ios165/select-system.py` leaves it out), written with `tools/write_span_f22pro.py`, which
  checks `super`'s metadata, the OTA state and the span's bytes before writing and reads it back after. Adding
  `locationd` is not scripted yet ("Open work").

## Recovery

- **A frozen iOS:** the loader's 30 s watchdog or `RETURN_AFTER` brings Android back; otherwise hold Power about
  15 s. A plain boot is Android.
- **A broken `boot_a`:** flash `boot_a-rooted-current.img` with `run_test_f22pro.py flash`. Always full 32 MiB images
  with the relocated AVB footer that `build_f22loader.sh` makes.
- **Android itself does not boot:** the boot ROM's download mode with mtkclient (`mtk.py w boot_a ...`).

## Boot arguments

All opt-in. A value that maps the X6826B's registers (`touchscreen=2`, `buttons=2`, ...) is never used on this phone.

| Argument | Effect |
| --- | --- |
| `cpus=8 small_cores_after=0` | Start every core at boot (otherwise GenericARMPE starts the small cores after 28 s) |
| `f22_wdtfeed=1` | A thread call feeds the TOPRGU watchdog every 5 s |
| `f22_emmc=1` | The native eMMC root on the super span (`redwood_emmc.c`) |
| `f22_touch=1..5` | GSL1691: 1 read-only, 2 wake, 3 power on VLDO28, 4 accept a firmware table via sysctl, 5 load the built-in table at boot |
| `f22_fka=1` | Enable Full Keyboard Access from the SpringBoard helper; the switch otherwise resets with RAM /var |
| `f22_input=1` | The input thread: touch (needs `f22_touch=5`) and keys → `redwood_touch_post` → `/dev/redwood-touch` → backboardd |
| `f22_backlight=1` | `hw.backlight.*`, PWM ramps, and the framebuffer's selector 12 (display power) |
| `f22_gpu=1` / `2` / `3` | GPU: 1 logs the rails, `mfg_sel` and the MFG domains; 2 also powers the Mali-G52 up at 26 MHz, reads its ID/feature registers and powers its L2, tiler and cores; 3 also resets it, maps AS 0 and runs WRITE_VALUE jobs plus a deliberate MMU fault, all by interrupt (`redwood_f22gpu.c`, `kern.redwood.f22.gpu`); 4 instead keeps it on as an engine and starts the `RedwoodF22GPU` service for programs (panfrost's requests; `f22_mali_test` runs) |
| `mali=1` | The GPU for iOS: the reference's `redwood_mali.c` (the Infinix X6826B's Mali-G52, same SoC registers) brings it up and starts `RedwoodMali`; `inject.c` then loads `libredwood-gl` into the window server, and CoreAnimation draws with OpenGL ES on the Mali. Don't combine with `f22_gpu` |
| `f22_gltest=1` | With `mali=1`: 25 s after launch, run `gl_test` (a triangle at 640×960) and copy its output into the kernel log |
| `mtk_cpufreq=4` | F22 Pro only (the X6826B leaves its clocks as they are): raise the A75s to 2000 MHz (Vproc step 83) and the A55s to 1800 MHz (step 77), Android's top points, from LK's 1086/1174 MHz at 0.8 V (`redwood_mtkkeys.c`'s clocks thread) |
| `mali_mhz=850` | With `mali=1`: move the Mali onto GPUPLL at 850 MHz (VGPU stays at LK's 0.8 V) |
| `mali_irq=1` | With `mali=1`: GPU job completion by the job interrupt (SPI 0x114, inverted in sysirq) instead of 200 µs naps (`redwood_mali.c`) |
| `f22_teint=1` | With `f22_input=1`: the touch controller's EINT 1 (EINT block on SPI 186) wakes the input thread; the 10 ms poll stays as a fallback |
| `fb_flip=1 fb_queue=1` | Page flipping between two pictures in LK's framebuffer reservation (0x7e9c0000, 0x840000 bytes) instead of copying, one swap queued |
| `fb_vsync=1 fb_hz=56` | With `fb_flip=1`: flips on RDMA0's frame-start interrupt (SPI 231) instead of the driver's own 60 Hz beat; the F22 panel refreshes every 17.85 ms, so CoreAnimation is told 56 Hz (`MiniIOMobileFramebuffer.cpp`; `fb_vprobe=1` measures the refresh) |
| `f22_usb=2` | The kernel's log over USB (`redwood_musb.c`): a full-speed CDC-ACM serial port (VID 0x1209, PID 0x0001) on the MT6768's MUSB controller, polled every millisecond; every character of the log from early boot, kept in an 8 MiB ring until the Mac opens the port. `f22_usb=1` only logs the controller's registers; `f22_usb=3` adds 30000 numbered test lines once the port is open |
| `f22_charge=1` / `2` | ETA6965: 1 observes CE, charger registers, cable detection and the raw fuel gauge every 2 s; 2 controls charging and reports the battery to iOS. Takes precedence over `mtkbatt`. An SDP gets 100 mA until USB configuration, then 500 mA (`f22_usb=2`); USB suspend puts the input in HIZ. BC1.2 CDP/DCP use up to 1500 mA, unclassified adapters 500 mA. SDP and CDP are verified; DCP and unclassified supplies remain unverified. |
| `connsys_step=17` | Wi-Fi: the reference's Infinix MT6768 driver (`redwood_connsys.c`, `redwood_mtkwifi.c`; same CONNSYS, MT6631 radio and firmware files). Powers CONNSYS up, loads its firmware from the small image's `fw/` (`redwood_connsys.c`), scans, and joins the network in `fw/network` with WPA2; iOS's wifid, configd and the rest do DHCP, DNS and HTTPS. Needs a root image built with `WIFI=1` |
| `f22_gpu_mhz=N` | With `f22_gpu=3` or `4`: move the GPU onto MFGPLL, stepping through 299/586/850 MHz up to N (at most 850, LK's 0.8 V), each measured by the GPU's cycle counter and checked with the job chain |
| `f22_cam=6` | The back camera for iOS: `/dev/redwood-camera` (the reference's interface, RAW10 frames at 30 fps), plus the loader's `/arm-io/isp` and `/product/camera`. Needs a root built with `CAMERA=1` (mediaserverd and `libredwood-media`) |
| `f22_audio=1` / `2` / `3` | The speaker (`redwood_f22audio.c`, `kern.redwood.f22.audio`): 1 only logs the AFE's clocks and registers, the pins and the amplifier's registers; 2 also sets the AFE and the amplifier up and plays 2 s of 1 kHz at −24 dBFS straight into DL1's ring, about a second after the drivers start; 3 makes the speaker the sink of `/dev/redwood-audio`, the audio server's output (`RedwoodAudio.driver`, which needs mediaserverd: `CAMERA=1`), with iOS's volume on the amplifier. Needs the amplifier's table ("The vendor's tables") |
| `f22_audio_dsp=0` | With `f22_audio=2` or `3`: the amplifier's DSP bypassed, the samples played as they come (also what a table made before the DSP was taken does) |
| `f22_audio_dump=1` | With `f22_audio=3`: every amplifier register Android's driver lists, at the start and end of each stretch of playing (to compare with Android's) |
| `f22_audio_below=N` | With `f22_audio=2` or `3`: the amplifier's volume N eighths of a dB under the acf's Music profile (default 48, 6 dB); iOS's volume comes on top |
| `f22_soundtest=1` | With `f22_audio=3`: once SpringBoard is up, `sound_test` plays a 3 s tone, the lock sound, a keyboard click and the fanfare (as `rc.jobs.sound`), its lines in the kernel log |
| `f22_soundtest=2` | With `f22_mic=3`: once SpringBoard is up, a 1 s tone, then `record_test` records 5 s (AVAudioRecorder through the built-in microphone) and says how loud each tenth of a second was; its lines in the kernel log, said again every 15 s |
| `f22_mic=1` / `2` / `3` | The microphone (`redwood_f22mic.c`, `kern.redwood.f22.mic`): 1 only logs the codec's and the AFE's registers and the pins; 2 also listens 5 s, 20 s after the drivers start, each second's peak, RMS and mean in the log; 3 makes `/dev/redwood-mic` for iOS (`RedwoodAudio.driver`'s "Codec", the built-in microphone), the path up while the audio server has it open. The lines are kept and said again every 15 s |
| `f22_mic_shift=N` | With `f22_mic=3`: the samples N bits louder, saturating (at most 8; default 0) |
| `f22_mic_sram=1` | With `f22_mic`: VUL12's ring in the audio SRAM, as Android has it when it records alone (a test: DL1 has that SRAM while the speaker plays); otherwise a 16 KiB page of DRAM |
| `f22_ident=x` | Loader: the device tree names the phone an iPhone X (iPhone10,3, D22AP, its product-id), which CMCapture needs to find a camera setup and AVFoundation to list a camera. The default stays this phone's own identity |
| `f22_camtest=1` / `2` | With `f22_cam=6`: 1 runs `camera_test raw 60` and `camera_avtest`; 2 logs MobileGestalt's camera answers, lists AVFoundation's devices, opens Camera.app and dismisses its location prompt. With the live preview the system has frozen after 70–90 s in some runs (open) |
| `f22_ovlclean=1` / `f22_ovllog=1` | Switch off (or only log) the OVL layers LK leaves over the framebuffer |
| `bl_trace=1` | The brightness library logs every CoreBrightness key |
| `bl_level=N` | Boot brightness, 0–1000 (default 1000; iOS sets its own once it starts) |
| `f22_csdebug=1`, `f22_emmchash=1` | Diagnostics: code-signature blob logging, and hashing the native eMMC span |
| `f22_ui=1 f22_keypad=1 f22_feed=1` | The native diagnostic UI (RAMDISK `userland/obj/f22_ui`, `userland/build_f22ui.sh`), not iOS |

## Hardware notes

Measured on the phone; what a driver relies on.

- **Cores.** Once a core has been switched off with PSCI CPU_OFF before Android runs, the firmware never completes
  the next CPU_ON for it, so a multi-core XNU goes back to Android through a TOPRGU warm reset (`0x10007000`), never by
  chaining Android's kernel. MPIDR is `core << 8`.
- **RAM.** Every static reservation is below `0xc0000000`, and LK's device tree sits at `0x4bc80000`. Using the holes
  below `0xc0000000` would need kernel changes (about 3–3.3 GiB at most). XNU uses 16 KiB pages only above 1 GiB of
  RAM, and iOS 16.5's cache signatures are refused with 4 KiB pages: the full interface needs more than 1 GiB.
- **Touch.** The table (25740 bytes, 5-byte records; register `0xf0` selects a page) reads back `0x5a5a5a5a` once
  loaded. Register `0x80` holds the finger count, `0x84` the first point: raw Y = p0 | p1<<8 (above `0xfff` are flags),
  raw X = p2 | (p3&15)<<8; on screen x = rawY·640/576, y = 959 − rawX·960/768. The interrupt line pulses rather
  than holding a level; the input thread keeps a 10 ms poll as a fallback.
- **Keys.** `KP_MEM1..5` at `0x04`–`0x14` of the keypad; a bit is clear while its key is down. Index 16 is OK, 12
  Back. Keys 1–6, 0 and # answer one index below the device tree's map (1 at 70, not 71); 7–9 and * where it says.
  The power key is the MT6358's TOPSTATUS (`0x28`) bit 1, volume up (its home key) bit 3, each clear while down.
- **Backlight.** Enable at `0x00` bit 0, CON_1 at `0x1c` = high width << 16 | period; LK leaves `0x3ff03ff` (full).
  Writes take effect once BLS_DEBUG (`0x80`) bits 0–1 bypass the shadow registers (the MT8183 layout of Linux's
  `pwm-mtk-disp.c`).
- **Display.** OVL0 at `0x1400b000` (layer 0 scans the framebuffer), OVL0_2L at `0x1400c000`. LK's "Orange State"
  text is on an extra enabled layer (`f22_ovlclean=1`).
- **Speaker.** LK leaves the amplifier's reset, GPIO152, in function 5 and low: the chip does not answer on I2C until
  the pin is made a GPIO and driven high. LK leaves I2S3's BCK and LRCK in function 2 already, and the AFE's infra
  clocks (CG3 bit 25, CG4 bit 4) ungated. Under Android the AFE plays 16-bit stereo from a 16 KiB ring in the audio
  SRAM (`0x11221000`) and I2S3 sends it as 32-bit I2S at 48 kHz (`AFE_I2S_CON3` `0xa0b`, "Normal", not the APLL);
  the amplifier locks to it (SYSST `0x0311`). The acf's Music profile is 46 registers, a DSP configuration (712
  words at `0x9c80`) and DSP firmware (1978 words at `0x8c00`), little-endian in the file. The DSP's memory is
  written only with the chip powered up (SYSCTRL bit 0 clear, the amplifier still down): powered down, DSPMADD reads
  0 and the bus fails. Five configuration words differ under Android: VCALB (`0x9cf7`, from the chip's eFuses: `0x78`
  and `0x79`, as mainline's `aw_dev_set_vcalb`), the speaker's resistance (`0x9d00`, milliohms << 12 / 1000, from
  `aw_cali.bin`), VMAX (`0x9c94`, Android's monitor) and the CRC (`0x9f42`), a crc32c over the words before it; ours
  matches Android's. Loading takes 2 s over the bus by hand, so `f22_audio=3` does it at boot; the memory lasts
  through power-down. The phone has one speaker: Android's earpiece path (RCV_OUT) goes to the same amplifier, with
  the acf's Receiver profile.
- **Microphone.** Android records with the codec's AIN0 into both preamplifiers at 18 dB, MICBIAS0 at 1.9 V, both
  ADCs, and the codec's uplink over MTKAIF protocol 1: the PMIC's GPIO_MODE3 `0x249` and its AFE_AUD_PAD_TOP
  (`0x22cc`) `0x3100` (the TX FIFO on) on the codec's side, GPIO140–143 in function 1 on the SoC's, the AFE's ADDA
  uplink at 48 kHz with its 35 Hz high-pass, joined to VUL12 (CONN21 bit 3, CONN22 bit 4). The codec's
  AFE_ADDA_MTKAIF_CFG0 is `0x22b4`; with the pad register unwritten the AFE's MTKAIF monitors stay still and VUL12
  fills with zeros. Android puts VUL12's ring in the audio SRAM when it records alone and in DRAM while DL1 has the
  SRAM; DRAM works here too (cache lines invalidated before each read). Both Android and the port see a spike near
  full scale in the first moments after the codec comes up; `f22_mic=3` leaves the first 50 ms out. The AFE's
  clock setup (infra gates, `audio_sel`, `aud_intbus_sel` and `CLK_CFG_UPDATE`) is done only when the AFE is off:
  done again by the speaker's start while the microphone runs, it slips MTKAIF, and the samples come shifted by a
  few bits, a different number each time (RMS 4000–25000 of 32768, bursts where the room is loud).
- **Storage.** `super` is `mmcblk0p44`, 8 GiB from whole-disk byte `0x3a000000`. Both LP metadata slots allocate
  nothing past super-relative byte 4,087,844,864 (the inactive `system_b` included). The system span starts at
  super-relative `0x120000000` and is 2.5 GiB; an OTA could reclaim it.
- **Charging.** ETA6965 reads back part ID `0x3c` in register `0x0b`. Its I2C transactions take the F22 mutex,
  restore SDA82/SCL83 after each request and use touch's bus recovery on return to Android. `f22_charge=2`
  checks the ID and every setting's readback before pulling CE low; an I2C error after takeover disables CE.
  It feeds the 40 s charger watchdog every 2 s, keeps hardware NTC/JEITA, termination and the 10 h safety timer,
  and latches a safety-timer fault until a cable removal is observed. Regulation is 4.392 V (the stock setting,
  below the device tree's 4.4 V limit); charge current is 480 mA on a host or unknown adapter, 1500 mA on CDP/DCP.
  The register definitions come from [ETA's datasheet](https://www.eta-semi.com/wp-content/uploads/2022/03/ETA6965-V1.2.pdf).
  This phone's gauge sense resistor is 10 mOhm: current is one's complement, 381.47 µA/count; the counter changes
  by 0.0529819 µAh/count. SOC starts with Android's RTC percentage and tracks charge against a nominal 2940 mAh;
  without a valid RTC value it uses a rough voltage estimate. Temperature is unknown and omitted from the iOS
  power source. On the host, boot and rendering loads can briefly draw more than the 500 mA input supplies:
  iOS is told "charging" only while measured battery current is positive and the charger reports a charge phase.
- **How iOS reaches the drivers.** backboardd gets touch and keys from `/dev/redwood-touch` through `libredwood`'s
  virtual HID service (`redwood_touch_post()` must not be called from an interrupt). It switches the display with
  the framebuffer's selector 12 (0 off, 1 on), after setting `DisplayBrightnessFactorWithFade` (0.05 dim, 0 lock, 1
  wake). CoreBrightness knows no panel here: `inject_brightness.c` answers for it in backboardd, SpringBoard and
  Preferences; the slider sets `DisplayBrightness` as a `{Brightness, Commit}` dictionary, and Control Center's
  slider moves only when `CBBrightnessControlAvailable` says yes.

## Open work

- Audio: wired headphones (the MT6358's codec); the speaker at
  Android's full level; the acf's Receiver profile for calls.
- The front camera; the back camera's orientation (its picture is upside down).
- Charging: verify USB suspend/resume, DCP wall supplies and unclassified adapters on the phone; run a full
  charge/termination/recharge cycle and temperature-fault tests. Read the actual battery temperature; calibrate
  the SOC fallback and learned capacity (the source currently uses nominal capacity).
- The modem: calls, SMS and mobile data.
- Bluetooth (on CONNSYS, beside Wi-Fi).
- The Wi-Fi signal strength, which iOS always shows at its weakest.
- Boot time: eMMC PIO (about 14 MB/s) and zlib; MSDC DMA or an uncompressed image.
- Automatic brightness (no light-sensor input yet); Metal and DVFS on the GPU; RAM above 2 GiB.
- The camera's freeze; the panic on the way back to Android.
- `locationd` added to the system image by a script, so the system image can be made from a clone.
- Room in `boot_a`.

Where the F22 still differs from how `mtk` does things (each needs runs on the phone):

- **One loader.** `f22loader.c` began as a copy of `mtkloader.c` (a962798) and grew apart; the two should become
  one program with the board chosen by its constants (`mtkdbg.h` / `f22board.h`), as `docs/mtk-porting.md` asks of a
  new phone.
- **The camera on the skeleton.** `redwood_imx219.c` drives the receiver itself; `mtk`'s cameras sit on
  `redwood_mtkcam_skel.c` ([camera-mtk-porting.md](camera-mtk-porting.md)).
- **The pmsg word.** The F22 loader starts XNU on `F22PRO:BOOT-XNU-ONCE`, `mtkloader.c` on `DARWIN-REDWOOD:BOOT-XNU`.

## Provenance

`f22loader.c`, `f22loader_start.S`, `f22dbg.h` and `f22diag_start.S` derive from `mtk`'s `mtkloader/` at
a962798418fa (MIT); the bounded device-tree reader (`f22fdt.c`), `tools/preserve_avb.py`, the keyboard protocol, the
keypad decoder, the virtual keyboard service and the host tests were written for this port (MIT).
`userland/src/f22_hello.c` derives from `userland/src/hello.c` (APSL-2.0); `f22_soundtest.c` from `f22_gltest.c`.
`redwood_f22audio.c` and `redwood_f22mic.c` were written for the port (APSL-2.0) from register facts in MediaTek's MT6768 vendor kernel
(`sound/soc/mediatek/mt6768`, `sound/soc/codecs/mt6358.c`, `clk-mt6768.c`, `pinctrl-mtk-mt6768.h`) and mainline Linux's AW88395 driver
(`sound/soc/codecs/aw88395`), and Android's register values seen on the phone; `tools/audiotable_f22pro.py` reads
the acf's layout as that driver's `aw88395_lib.c` does. `f22identity.h` is the phone's own
identity, written for the port; the iPhone X's (`f22_ident=x`) comes from `xnuloader/identity.h` by name
(`mtkloader/mkf22iphone.py`, for the loader and for `inject_location.c`). The HID descriptor follows the USB HID Usage Tables. `f22board.h` holds the F22's memory map, read
from its live device tree and boot image header, as `mtkdbg.h` holds the X6826B's; the loader's font is `mtkloader/
font8x16.h`. `tools/prepare_accessibility_f22pro.py` works only on local Apple-derived inputs and puts none of them
in git.
