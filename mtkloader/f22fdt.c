/* SPDX-License-Identifier: MIT
 * Bounded, read-only FDT decoder for the bootloader's reserved-memory handoff.
 */
#include "f22fdt.h"

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}
static int equal(const uint8_t *p, size_t len, const char *s) {
    size_t i = 0;
    while (s[i]) { if (i >= len || p[i] != (uint8_t)s[i]) return 0; i++; }
    return i < len && p[i] == 0;
}
static int compatible(const uint8_t *p, size_t len, const char *s) {
    size_t pos = 0;
    while (pos < len) {
        if (equal(p + pos, len - pos, s)) return 1;
        while (pos < len && p[pos]) pos++;
        if (pos == len) return 0;
        pos++;
    }
    return 0;
}
int fdt_layout_read(const void *blob, size_t available, struct fdt_layout *out) {
    const uint8_t *b = blob;
    struct node { uint64_t base, size; unsigned kind, have_reg, reserved, chosen; } nodes[32];
    size_t depth = 0, pos, end, strings, strings_size, total;
    out->framebuffer = out->framebuffer_size = out->pstore = out->pstore_size = 0;
    out->tag_framebuffer = 0; out->tag_size = 0;
    out->framebuffer_count = out->pstore_count = out->tag_count = 0;
    if (available < 40 || be32(b) != 0xd00dfeed) return 0;
    total = be32(b + 4);
    if (total < 40 || total > available || total > 0x100000) return 0;
    pos = be32(b + 8); strings = be32(b + 12); strings_size = be32(b + 32);
    size_t structure_size = be32(b + 36);
    if (pos < 40 || pos > total || structure_size > total - pos ||
        strings > total || strings_size > total - strings || (pos & 3)) return 0;
    end = pos + structure_size;
    while (pos <= end && end - pos >= 4) {
        uint32_t token = be32(b + pos); pos += 4;
        if (token == 1) {
            if (depth == 32) return 0;
            size_t start = pos;
            while (pos < end && b[pos]) pos++;
            if (pos == end) return 0;
            struct node *n = &nodes[depth];
            n->base = n->size = 0; n->kind = n->have_reg = 0;
            n->reserved = depth == 1 && equal(b + start, pos - start + 1, "reserved-memory");
            if (depth && nodes[depth - 1].reserved) n->reserved = 1;
            n->chosen = depth == 1 && equal(b + start, pos - start + 1, "chosen");
            depth++; pos = (pos + 4) & ~(size_t)3;
            if (pos > end) return 0;
        } else if (token == 2) {
            if (!depth) return 0;
            struct node *n = &nodes[--depth];
            if (n->have_reg && n->reserved && n->kind == 1) {
                out->framebuffer = n->base; out->framebuffer_size = n->size; out->framebuffer_count++;
            }
            if (n->have_reg && n->reserved && n->kind == 2) {
                out->pstore = n->base; out->pstore_size = n->size; out->pstore_count++;
            }
        } else if (token == 3) {
            if (!depth || end - pos < 8) return 0;
            uint32_t len = be32(b + pos), name = be32(b + pos + 4); pos += 8;
            if (len > end - pos || name >= strings_size) return 0;
            const uint8_t *key = b + strings + name;
            size_t key_available = strings_size - name;
            size_t key_len = 0;
            while (key_len < key_available && key[key_len]) key_len++;
            if (key_len == key_available) return 0;
            struct node *n = &nodes[depth - 1];
            if (equal(key, key_available, "reg") && len == 16) {
                n->base = be64(b + pos); n->size = be64(b + pos + 8); n->have_reg = 1;
            } else if (equal(key, key_available, "compatible")) {
                if (compatible(b + pos, len, "mediatek,framebuffer")) n->kind = 1;
                if (compatible(b + pos, len, "mediatek,pstore")) n->kind = 2;
            } else if (n->chosen && equal(key, key_available, "atag,videolfb") && len >= 20) {
                out->tag_framebuffer = (uint64_t)le32(b + pos + 4) << 32 | le32(b + pos);
                out->tag_size = le32(b + pos + 16); out->tag_count++;
            }
            pos = (pos + len + 3) & ~(size_t)3;
            if (pos > end) return 0;
        } else if (token == 9) {
            return depth == 0 && out->framebuffer_count == 1 && out->pstore_count == 1 && out->tag_count == 1;
        } else if (token != 4) return 0;
    }
    return 0;
}
