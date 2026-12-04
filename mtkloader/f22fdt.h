/* SPDX-License-Identifier: MIT */
#ifndef F22FDT_H
#define F22FDT_H
#include <stddef.h>
#include <stdint.h>
struct fdt_layout {
    uint64_t framebuffer, framebuffer_size, pstore, pstore_size, tag_framebuffer;
    uint32_t tag_size;
    unsigned framebuffer_count, pstore_count, tag_count;
};
int fdt_layout_read(const void *blob, size_t available, struct fdt_layout *out);
#endif
