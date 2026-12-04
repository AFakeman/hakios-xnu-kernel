/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "f22fdt.h"
#include "f22board.h"
int main(int argc, char **argv) {
    assert(argc == 3);
    FILE *f = fopen(argv[1], "rb"); assert(f);
    assert(!fseek(f, 0, SEEK_END)); long length = ftell(f); assert(length > 40);
    rewind(f); uint8_t *b = malloc((size_t)length), *copy = malloc((size_t)length);
    assert(b && copy && fread(b, 1, (size_t)length, f) == (size_t)length); fclose(f);
    struct fdt_layout layout;
    assert(fdt_layout_read(b, (size_t)length, &layout));
    assert(layout.framebuffer == LK_FB_BASE && layout.framebuffer_size == LK_FB_SIZE);
    assert(layout.pstore == PSTORE_BASE && layout.pstore_size == PSTORE_SIZE);
    assert(layout.tag_framebuffer == LK_FB_BASE && layout.tag_size == LK_FB_SIZE);
    assert(!fdt_layout_read(b, (size_t)length - 1, &layout));
    for (size_t i = 0; i < (size_t)length; i += 127) assert(!fdt_layout_read(b, i, &layout));
    memcpy(copy, b, (size_t)length); copy[0] = 0; assert(!fdt_layout_read(copy, (size_t)length, &layout));
    memcpy(copy, b, (size_t)length); memset(copy + 4, 0xff, 4); assert(!fdt_layout_read(copy, (size_t)length, &layout));
    memcpy(copy, b, (size_t)length); memset(copy + 12, 0xff, 4); assert(!fdt_layout_read(copy, (size_t)length, &layout));
    unsigned random = 0x6768;
    for (unsigned i = 0; i < 5000; i++) {
        memcpy(copy, b, (size_t)length); random = random * 1664525u + 1013904223u;
        size_t offset = random % (size_t)length;
        copy[offset] ^= (uint8_t)(1u << (random >> 29));
        (void)fdt_layout_read(copy, (size_t)length, &layout);
    }
    f = fopen(argv[2], "rb"); assert(f); fseek(f, 0, SEEK_END); long static_size = ftell(f);
    rewind(f); uint8_t *s = malloc((size_t)static_size); assert(s);
    assert(fread(s, 1, (size_t)static_size, f) == (size_t)static_size); fclose(f);
    assert(!fdt_layout_read(s, (size_t)static_size, &layout));
    free(s); free(copy); free(b);
    puts("FDT checks passed: live layout, rejected static placeholders/truncation/invalid bounds, 5000 mutations under ASan/UBSan.");
    return 0;
}
