/* SPDX-License-Identifier: MIT
 * Where the F22 Pro's LK leaves things in memory (read from the phone's live device tree and its boot image's header),
 * for f22loader.c and f22diag.c, as mtkdbg.h holds the X6826B's: the ramoops zones, LK's framebuffer and the panel,
 * and where the Android kernel and the chain stub go.
 */
#ifndef F22BOARD_H
#define F22BOARD_H
#define PSTORE_BASE 0x4d010000ULL
#define PSTORE_SIZE 0xe0000ULL
#define RAMOOPS_CONSOLE 0x4d09f000ULL
#define RAMOOPS_CONSOLE_SIZE 0x40000ULL
#define RAMOOPS_PMSG 0x4d0e0000ULL
#define RAMOOPS_PMSG_SIZE 0x10000ULL
#define LK_FB_BASE 0x7e9c0000ULL
#define LK_FB_SIZE 0x840000ULL
#define LK_FB_PITCH 0xa00ULL
#define PANEL_W 0x280ULL
#define PANEL_H 0x3c0ULL
#define CHAIN_STUB_PA 0x4a000000ULL
#define KERNEL_PA 0x40080000ULL
#define MAX_ANDROID_IMAGE 0x2000000ULL
#endif
