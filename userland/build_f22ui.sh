#!/bin/bash
# The F22 Pro's native programs (no dyld, raw system calls): src/f22_hello.c, the first one, and src/f22_ui.c, the
# launcher with the boot-arg f22_ui. Static arm64 Mach-Os, written to obj/. f22_ui takes the font of mtkloader/ and,
# when tools/mktouchfw_f22pro.py has made it, the touch table (else it never uploads one).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
FLAGS=(-arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra -Wl,-e,_start -Wl,-pagezero_size,0x100000000)
mkdir -p "$HERE/obj"
XNU_SDK_VERSION=16.5 "$HERE/../xnu-deps/host/bin/xnu-clang" "${FLAGS[@]}" -o "$HERE/obj/f22_hello" "$HERE/src/f22_hello.c"
XNU_SDK_VERSION=16.5 "$HERE/../xnu-deps/host/bin/xnu-clang" "${FLAGS[@]}" -I"$HERE/../mtkloader" -I"$HERE/../xnu/files/bsd/dev" \
	-o "$HERE/obj/f22_ui" "$HERE/src/f22_ui.c"
