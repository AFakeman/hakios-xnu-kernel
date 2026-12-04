# Working on the QIN F22 Pro

This branch, `mtk-f22pro`, is `mtk` plus the port to one phone: the **QIN F22 Pro** (MediaTek MT6768). The Infinix Hot
20 (X6826B) that `mtk` was written for has the same SoC, so the F22 shares its kernel, its way of loading XNU and its
iOS 16.5 side, and adds drivers and a loader of its own. Work here is F22 Pro work; the X6826B must keep running as
it did.

## Read first

| File | What it tells you |
| --- | --- |
| [docs/f22pro.md](docs/f22pro.md) | The phone: hardware, what works and what does not, where its files are, build and run, recovery, boot arguments, hardware notes, open work. **The one page to keep current.** |
| [docs/mtk-porting.md](docs/mtk-porting.md) | How a MediaTek phone is ported on `mtk`, and what is never in the tree |
| [docs/from-a-clone.md](docs/from-a-clone.md) | Every command from an empty folder to the X6826B's home screen: the first-time setup the F22 shares |
| [xnu/README.md](xnu/README.md) | The kernel: `xnu/redwood.patch` and `xnu/files/`, `apply.sh`, `export.sh` |
| [README.md](README.md), [docs/README.md](docs/README.md) | The project, and the index of every document |

For a feature, the X6826B's notes are the starting point: [docs/camera-mtk-porting.md](docs/camera-mtk-porting.md)
and [docs/camera-x6826b.md](docs/camera-x6826b.md) (cameras), [docs/wifi-x6826b.md](docs/wifi-x6826b.md) (Wi-Fi),
[docs/bluetooth-mtk-porting.md](docs/bluetooth-mtk-porting.md) and [docs/bluetooth-x6826b.md](docs/bluetooth-x6826b.md)
(Bluetooth), [docs/sensors-x6826b.md](docs/sensors-x6826b.md) (sensors), [docs/metal.md](docs/metal.md) (Metal),
[docs/x6826b-emmc.md](docs/x6826b-emmc.md) (the system image on the eMMC).

## Layout and names

The F22's files sit beside the X6826B's and are named as `mtk`'s are ([docs/f22pro.md](docs/f22pro.md), "Where things
live"); there is no `f22pro/` folder.

- Drivers: `xnu/files/bsd/dev/redwood_<name>.c`. A change to a shared X6826B driver runs only on the F22: it asks
  `redwood_f22_board()` or reads an `f22_*` boot-arg.
- Loader: `mtkloader/f22*`. Userland: `userland/src/`, `userland/build_f22pro.sh`, `userland/build_f22ui.sh`. Tools:
  `tools/*_f22pro.py`.

## The process

1. **One feature at a time**, one session and one commit each (the open ones are in docs/f22pro.md's "What works"
   and "Open work").
2. **The kernel** is edited in `xnu-src/xnu-8796.121.2` and saved with `xnu/export.sh` before every commit that
   touches it; `xnu/apply.sh` rebuilds the tree from the patch.
3. **Build and run** as in docs/f22pro.md's "Build and run". Watch the boot image's size: `boot_a` is nearly full.
4. **On the phone, one variable per experiment**, and one session on the phone at a time. Keep every image put on
   the phone and its raw log outside the tree. Work on the phone needs no permission: flash, reboot, boot iOS or
   Android, run the tools in `tools/*_f22pro.py` and collect logs as often as the work needs, without asking.
5. **Commit when a step is verified on the phone.** Subject `f22pro/<feature>: <what>` (bootstrap, touch, storage,
   smp, memory, springboard, input, display, keyboard, gpu, cpufreq, wifi, usblog, location, bootmenu, camera, audio,
   ...). The body says what was seen on the phone and what was not. When what works changes, update docs/f22pro.md's
   checklist in the same commit. A change to AGENTS.md is always a commit of its own, never in one with code.
6. **Push** only when asked, and only to the fork you were asked to push to, never to upstream. History rewrites of
   a pushed branch need the owner's OK.

## Never in git

- The phone's own files: the vendor's touch and camera tables (made by `tools/mktouchfw_f22pro.py` and
  `tools/camtable_f22pro.py`; check `git status` shows none before committing), firmware, backups, boot images.
- Anything of Apple's, the Wi-Fi network or passphrase, an ADB serial, a LAN address, a home path.
- Run journals, image names and hashes, and personal notes: keep them in `notes/` (ignored).
