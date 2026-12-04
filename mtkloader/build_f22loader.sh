#!/bin/bash
# Build the F22 Pro's boot image: f22loader in front of the phone's own rooted Android kernel in boot_a, with XNU
# (and RAMDISK, the small root) as its payload. Writes $F22_ROOT/firmware/f22pro/patched/boot_a-xnu.img, a full
# boot_a partition with the phone's own AVB metadata kept (validate_f22loader.py checks it).
#   CORES, CORE_ORDER, MEM_SIZE, ROOT_EMMC, RETURN_AFTER, CHECKPOINT, LOADER_ONLY, XNU_ARGS, RAMDISK: see docs/f22pro.md
# F22_ROOT: the folder holding firmware/f22pro (the phone's backups and images, never in git) and
# build/porting/f22pro/tools/avbtool.py; by default the first one up from here.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
F22_ROOT=${F22_ROOT:-$(d=$HERE; while [ "$d" != / ] && [ ! -d "$d/firmware/f22pro" ]; do d=$(dirname "$d"); done; echo "$d")}
XNU_SRC=${XNU_SRC:-$ROOT/xnu-src/xnu-8796.121.2}
IMAGES=$F22_ROOT/firmware/f22pro/patched
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-/tmp/hakios-zig-global}
export ZIG_LOCAL_CACHE_DIR=${ZIG_LOCAL_CACHE_DIR:-/tmp/hakios-zig-local}
LLD="$ROOT/xnu-deps/host/zig/zig ld.lld"
CHECKPOINT=${CHECKPOINT:-1}
LOADER_ONLY=${LOADER_ONLY:-1}
RETURN_AFTER=${RETURN_AFTER:-0}
CORES=${CORES:-1}
CORE_ORDER=${CORE_ORDER:-0,7,6,1,2,3,4,5}
MEM_SIZE=${MEM_SIZE:-0x30000000ULL}
ROOT_EMMC=${ROOT_EMMC:-0}
XNU_ARGS=${XNU_ARGS:-cpus=$CORES}
FLAGS=(--target=aarch64-none-elf -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -DXNU_CORES="$CORES" "-DXNU_CORE_ORDER={$CORE_ORDER}" -DXNU_MEM_SIZE="$MEM_SIZE" -DXNU_ROOT_EMMC="$ROOT_EMMC" -DXNU_CHAIN_WDT="${CHAIN_WDT:-0}" -DXNU_CORE_PROBE="${CORE_PROBE:-0}" -DXNU_VERBOSE=0 -DXNU_WDT_SECONDS=25 -DXNU_CHECKPOINT="$CHECKPOINT" -DLOADER_ONLY="$LOADER_ONLY" "-DXNU_RETURN_AFTER=\"$RETURN_AFTER\"" "-DXNU_EXTRA_ARGS=\"$XNU_ARGS\"")
python3 "$HERE/mkf22iphone.py" "$ROOT/xnuloader/identity.h" "$HERE/f22iphone_values.h"
clang "${FLAGS[@]}" -c "$HERE/f22loader.c" -o "$HERE/f22loader.o"
clang "${FLAGS[@]}" -c "$HERE/f22loader_start.S" -o "$HERE/f22loader_start.o"
clang "${FLAGS[@]}" -c "$HERE/f22fdt.c" -o "$HERE/f22fdt.o"
OBJS=("$HERE/f22loader_start.o" "$HERE/f22loader.o" "$HERE/f22fdt.o")
$LLD -T "$HERE/link.ld" -Map="$HERE/f22loader.map" "${OBJS[@]}" -o "$HERE/f22loader.elf"
$LLD -T "$HERE/link.ld" --oformat binary "${OBJS[@]}" -o "$HERE/f22loader.bin"
PAYLOAD_ARGS=("kernel=$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped")
if [ -n "${RAMDISK:-}" ]; then PAYLOAD_ARGS+=("ramdisk=$RAMDISK"); fi
python3 "$ROOT/xnuloader/mkpayload.py" -o "$HERE/f22payload.bin" "${PAYLOAD_ARGS[@]}"
python3 "$ROOT/tools/chainboot.py" "$IMAGES/boot_a-rooted-current.img" "$HERE/f22loader.bin" "$IMAGES/boot_a-xnu-raw.img" "$HERE/f22payload.bin"
python3 "$ROOT/tools/preserve_avb.py" "$IMAGES/boot_a-rooted-current.img" "$IMAGES/boot_a-xnu-raw.img" "$IMAGES/boot_a-xnu.img"
python3 "$F22_ROOT/build/porting/f22pro/tools/avbtool.py" info_image --image "$IMAGES/boot_a-xnu.img"
