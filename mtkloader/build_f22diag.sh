#!/bin/bash
# Build the F22 Pro's first-boot diagnostic (f22diag) in front of the phone's own rooted Android kernel, and run its
# host tests: the device-tree reader against the phone's live and stock device trees (test_f22fdt.c) and the chain
# stub in an emulator (test_f22chain.py; Unicorn, in PYTHON). Writes $F22_ROOT/firmware/f22pro/patched/
# boot_a-loader-diag-host-avb.img. F22_ROOT: as in build_f22loader.sh.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
F22_ROOT=${F22_ROOT:-$(d=$HERE; while [ "$d" != / ] && [ ! -d "$d/firmware/f22pro" ]; do d=$(dirname "$d"); done; echo "$d")}
IMAGES=$F22_ROOT/firmware/f22pro/patched
PYTHON=${PYTHON:-python3}
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-/tmp/hakios-zig-global}
export ZIG_LOCAL_CACHE_DIR=${ZIG_LOCAL_CACHE_DIR:-/tmp/hakios-zig-local}
LLD="$ROOT/xnu-deps/host/zig/zig ld.lld"
FLAGS=(--target=aarch64-none-elf -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror)
for source in f22diag_start.S f22diag.c f22fdt.c; do
    clang "${FLAGS[@]}" -c "$HERE/$source" -o "$HERE/${source%.*}.o"
done
OBJS=("$HERE/f22diag_start.o" "$HERE/f22diag.o" "$HERE/f22fdt.o")
$LLD -T "$HERE/f22diag.ld" -Map="$HERE/f22diag.map" "${OBJS[@]}" -o "$HERE/f22diag.elf"
$LLD -T "$HERE/f22diag.ld" --oformat binary "${OBJS[@]}" -o "$HERE/f22diag.bin"
clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined "$HERE/test_f22fdt.c" "$HERE/f22fdt.c" -o "$HERE/test_f22fdt"
"$HERE/test_f22fdt" "$F22_ROOT/firmware/f22pro/live/fdt.dtb" "$F22_ROOT/firmware/f22pro/unpacked/merged-device-tree.dtb"
"$PYTHON" "$HERE/test_f22chain.py"
python3 "$ROOT/tools/chainboot.py" "$IMAGES/boot_a-rooted-current.img" "$HERE/f22diag.bin" "$IMAGES/boot_a-loader-diag-raw.img"
python3 "$ROOT/tools/preserve_avb.py" "$IMAGES/boot_a-rooted-current.img" "$IMAGES/boot_a-loader-diag-raw.img" "$IMAGES/boot_a-loader-diag-host-avb.img"
python3 "$F22_ROOT/build/porting/f22pro/tools/avbtool.py" info_image --image "$IMAGES/boot_a-loader-diag-host-avb.img"
