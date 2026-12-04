/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro back camera (Sony IMX219), milestone 1: power the sensor and read what it is.
 *
 * Facts from this phone (Android's live FDT, its kernel log and /sys/class/regulator while the camera streamed):
 *   the sensor answers at I2C address 0x1a on I2C2 (SCL GPIO103, SDA GPIO104, open drain, 400 kHz);
 *   kd_camera_hw1 pinctrl: cam0 MCLK GPIO100 function 1, RST GPIO102, PDN GPIO98 (mode 0). Its DVDD switch,
 *   GPIO170, is left alone: LK leaves that pin as MSDC1_CMD (the SD card's), and VCAMD alone powers the core;
 *   supplies VCAMIO 1.8 V, VCAMA1 2.8 V, VCAMD 1.2 V on (and VLDO28 2.8 V, the focus motor's, which the touch
 *   panel already holds on); mclk 24 MHz, 4 MIPI lanes, scenario 1 is 3264 x 2448.
 * Register facts from MediaTek's MT6768 vendor kernel (Motorola kernel-mtk, android-12-release-s3rws32.138-29-5-8):
 *   include/linux/mfd/mt6358/registers.h and drivers/misc/mediatek/pmic: LDO_VCAMA1_CON0 0x1c6c, _CON1 0x1c7a
 *     (bit 15: on), VCAMA1_ANA_CON0 0x1e08 [11:8] VOSEL; LDO_VCAMD_CON0 0x1c9c, _CON1 0x1caa, VCAMD_ANA_CON0 0x1eae;
 *     LDO_VCAMIO_CON0 0x1cb0, _CON1 0x1cbe. drivers/regulator/mt6358-regulator.c: VCAMA1 2.8 V is VOSEL 10,
 *     VCAMD 1.2 V is VOSEL 6, VCAMIO is fixed 1.8 V.
 *   drivers/clk/mediatek/clk-mt6768.c: camtg_sel is topckgen CLK_CFG_1 0x50 (SET 0x54, CLR 0x58) bits 16..18,
 *     gate bit 23, parents clk26m, usb20_192m_d8 (24 MHz), ...; no update bit.
 *   drivers/pinctrl/mediatek/pinctrl-mtk-mt6768.h: GPIO103 function 1 SCL2, GPIO104 function 1 SDA2.
 * GPIO registers as redwood_f22_touch.c: DIR 0x000, DOUT 0x100, DIN 0x200 (32 pins a 0x10, SET +4, CLR +8),
 * MODE 0x300 (8 pins a 0x10, SET +4, CLR +8).
 * The IMX219's registers are Sony's, as Linux's drivers/media/i2c/imx219.c names them: MODEL_ID 0x0000 (0x0219).
 *
 * f22_cam=1: power the sensor up (supplies, MCLK, PDN and RST), read its model ID and a few registers, power
 *   it down again. Everything is logged as "f22cam: ...".
 * f22_cam=3 (milestone 3): also let CAMSV0 (0x1a050000) write one frame to memory: the 3264 x 2448 window Android's
 *   CAM_A took (its TG_SEN_GRAB_PXL/LIN), 16 bits a pixel (the sensor's 10 bits << 2, RGGB), 6528 bytes a line,
 *   into a physically contiguous buffer; then print it into the log as "f22cam: img" lines (base64, 96 bytes each:
 *   printf keeps about 256 characters of a line): 'q' rows, the frame binned 4 x 4 into 816 x 612 RGB (16 bits a
 *   channel), and 'c' rows, a raw 640 x 480 crop from the middle. What it took, each found by a test boot:
 *   - every TG takes seninf1's mux (SENINF_TOP_CAM_MUX_CTRL 0x10 = 0; CAMSV0's TG saw nothing otherwise);
 *   - one pixel a clock: seninf1's mux sent two (SENINF_MUX_CTRL 0xd00 bit 8, PIX_SEL, as MT8183's
 *     mtk_seninf_set_mux names it) for CAM_A's TG_SEN_MODE bit 1 (DBL_DATA_BUS), and CAMSV0 then wrote every
 *     other pixel, two lines to a line, half a frame; so PIX_SEL 0, TG_SEN_MODE 0x10000 and cam_sel syspll1_d2
 *     (273 MHz) for the sensor's ~243 Mpixel/s;
 *   - larb3 (0x1a002000): its ports' MMU off (SMI_LARB_NON_SEC_CON 0x380 + 4p bit 0, MediaTek's m4u_hw.c), so DMA
 *     goes to physical addresses, and MediaTek's settings for it (smi/mt6765/smi_conf.h, offsets mtk-smi-dbg.c:
 *     CMD_THRT_CON 0x24 0x370223, SW_FLAG 0x40 1, OSTDL 0x200 + 4p); CAMSV0's IMGO is larb3's port 12;
 *   - mmsys (0x14000000) MMSYS_CG_CON0 bit 25, mm_smi_cam (clk-mt6768.c), which LK leaves gated: without it larb3's
 *     first request never came back and CAMSV0's TG stalled on its first line.
 *   CAMSV's fields are MediaTek's MT8365 camsv driver's (Linux "media: platform: mediatek: isp_30: add mediatek
 *   ISP3.0 camsv", v4): MODULE_EN bit 4 IMGO, bit 2 PAK, bit 0 TG, bit 30 double buffer; FMT_SEL 1 RAW10; CLK_EN
 *   bits 0 TG, 2 PAK, 15 DMA; SW_CTL bit 2 SW_RST, bit 0 IMGO_RST_TRIG (bit 1 its status); INT bit 10 PASS1_DON.
 *   On the MT6768 they sit where MediaTek's camera_isp.c puts them (CAMSV_REG_*: MODULE_EN 0x10, ..., IMGO 0x220..,
 *   TG 0x500..). With PAK off nothing is written; FMT_SEL 2 gives 8-bit values, 3 half a frame.
 *   Boot-args: f22_camexp (exposure, lines of 2544), f22_camgain (ANALOG_GAIN 0x0157), f22_campat (IMX219 test
 *   pattern; 1, a solid colour, R 0x3ff Gr 0x200 B 0x100 Gb 0x080, read back as 0xffc 0x800 0x400 0x200).
 * f22_cam=4: as 3 with CAMSV0's DMA off (its TG alone). f22_cam=5: as 3, first one frame for each of a list of
 *   FMT_SEL and PAK settings, each summed up in a "sweep" line.
 * f22_cam=2 (milestone 2): also power the camera domain and its clocks, set the MIPI receiver (CSI2A+B), seninf5's
 *   CSI-2 receiver and seninf1's mux up as Android had them while streaming (redwood_imx219_rx.h, redwood_imx219_mode.h), program Android's capture mode
 *   into the sensor and start it, and read what seninf1 sees: the CSI-2 state, interrupts and the frame size.
 *   More facts for it: clk-mt6768-pg.c: CAM_PWR_CON SPM 0x344, PWR_STATUS bit 7, SRAM_PDN bits 8 and 9 with acks
 *   12 and 13; bus protection released after power: infracfg PROTECTEN_CLR 0x2a4 bit 20, SMI common (0x14002000)
 *   SMI_CLAMP_CLR 0x3c8 bit 3, PROTECTEN_1_CLR 0x2ac bits 19|21. clk-mt6768.c: seninf_sel CLK_CFG_6 0xa0 (SET a4,
 *   CLR a8) bits 16..17 gate 23 (clk26m, univpll1_d4, univpll1_d2, univpll2_d2); cam_sel CLK_CFG_7 0xb0 (SET b4,
 *   CLR b8) bits 24..26 gate 31 (clk26m, syspll_d2, syspll1_d2, syspll_d5, ...); camsys CG_CLR 0x1a000008: larb3 0,
 *   dfp_vad 1, cam 6, camtg 7, seninf 8, camsv0..2 9..11, ccu 12. Register names in the logs are MediaTek's MT8183
 *   seninf driver's (Linux RFC "media: platform: mtk-isp: Add Mediatek sensor interface driver" V7), the same IP.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void redwood_pwrap_lock(void);
extern void redwood_pwrap_unlock(void);
void redwood_f22_camera_init(void);

#include <vm/vm_kern.h>
#include <vm/memory_types.h>
extern uint64_t kvtophys(vm_offset_t va);

/* The receiver's and the sensor's tables are the vendor's: tools/camtable_f22pro.py makes them on your machine from
 * the phone's own captures, and they are never in git. Without them f22_cam=1 still powers the sensor and reads its
 * ID; f22_cam=2 and above say so and do nothing. */
struct cam_reg { uint16_t at; uint32_t v; };
struct imx219_write { uint16_t at; uint8_t v; };
#if __has_include("redwood_imx219_rx.h") && __has_include("redwood_imx219_mode.h")
#include "redwood_imx219_rx.h"
#include "redwood_imx219_mode.h"
#define IMX219_TABLES 1
#else
#define IMX219_TABLES 0
static const struct cam_reg mipi_csi2[1], mipi_csi2_en[1], seninf_top[1], seninf5[1], seninf1[1], seninf1_mux[1];
static const struct imx219_write imx219_capture[1];
#endif
static vm_offset_t gpio, pwrap, topck, spm, infra, smi, camsys, mipirx, seninf, camsv, larb3;
static uint32_t cam_mode;
static uint32_t cam_state[16];          /* kern.redwood.f22.camera */

static inline uint32_t rd(vm_offset_t b, uint32_t at) { return *(volatile uint32_t *)(b + at); }
static inline void wr(vm_offset_t b, uint32_t at, uint32_t v) {
    *(volatile uint32_t *)(b + at) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* --- PMIC, as redwood_f22_touch.c reaches it --- */
static int pwrap_wait(uint32_t state) {
    for (unsigned i = 0; i < 200000; i++) if (((rd(pwrap, 0xc24) >> 16) & 7u) == state) return 1;
    return 0;
}
static int pmic_read(uint32_t reg, uint16_t *v) {
    int ok = 0;
    redwood_pwrap_lock();
    if (pwrap_wait(0)) {
        wr(pwrap, 0xc20, (reg >> 1) << 16);
        if (pwrap_wait(6)) { *v = (uint16_t)rd(pwrap, 0xc24); wr(pwrap, 0xc28, 1); ok = 1; }
    }
    redwood_pwrap_unlock();
    return ok;
}
static int pmic_write(uint32_t reg, uint16_t v) {
    int ok = 0;
    redwood_pwrap_lock();
    if (pwrap_wait(0)) { wr(pwrap, 0xc20, (1u << 31) | ((reg >> 1) << 16) | v); ok = pwrap_wait(0); }
    redwood_pwrap_unlock();
    return ok;
}
struct ldo { const char *name; uint16_t en, da, ana; uint16_t vosel; };
static const struct ldo ldos[] = {     /* the order they come up in: I/O, analog, core */
    {"vcamio", 0x1cb0, 0x1cbe, 0,      0},
    {"vcama1", 0x1c6c, 0x1c7a, 0x1e08, 10},
    {"vcamd",  0x1c9c, 0x1caa, 0x1eae, 6},
};
#define NLDO (sizeof(ldos) / sizeof(ldos[0]))
static void ldo_log(const char *when) {
    for (unsigned i = 0; i < NLDO; i++) {
        uint16_t en = 0, da = 0, ana = 0;
        int ok = pmic_read(ldos[i].en, &en) && pmic_read(ldos[i].da, &da) && (!ldos[i].ana || pmic_read(ldos[i].ana, &ana));
        printf("f22cam: %s %s: en %#x on %u vosel %u%s\n", ldos[i].name, when, en, (da >> 15) & 1, (ana >> 8) & 15,
            ok ? "" : " (PMIC read FAILED)");
    }
}
static bool ldo_on(const struct ldo *l) {
    uint16_t en = 0, da = 0, ana = 0;
    if (l->ana) {
        if (!pmic_read(l->ana, &ana)) return false;
        if (((ana >> 8) & 15) != l->vosel) pmic_write(l->ana, (uint16_t)((ana & ~0x0f00u) | (l->vosel << 8)));
    }
    if (!pmic_read(l->en, &en)) return false;
    pmic_write(l->en, en | 1);
    delay(1000);
    return pmic_read(l->da, &da) && (da & 0x8000);
}
static void ldo_off(const struct ldo *l) {
    uint16_t en = 0;
    if (pmic_read(l->en, &en)) pmic_write(l->en, en & ~1u);
}

/* --- GPIO --- */
#define PIN_PDN 98u
#define PIN_MCLK 100u
#define PIN_RST 102u
#define PIN_SCL 103u
#define PIN_SDA 104u
static inline uint32_t bank(unsigned pin) { return (pin / 32) * 0x10; }
static inline uint32_t bit(unsigned pin) { return 1u << (pin % 32); }
static unsigned pin_mode(unsigned pin) { return (rd(gpio, 0x300 + (pin / 8) * 0x10) >> ((pin % 8) * 4)) & 15u; }
static void pin_set_mode(unsigned pin, unsigned mode) {
    uint32_t at = 0x300 + (pin / 8) * 0x10, shift = (pin % 8) * 4;
    wr(gpio, at + 8, 15u << shift);
    wr(gpio, at + 4, (mode & 15u) << shift);
}
static void pin_out(unsigned pin, int high) {
    wr(gpio, 0x100 + bank(pin) + (high ? 4 : 8), bit(pin));
    wr(gpio, bank(pin) + 4, bit(pin));
}
static uint32_t pin_state(unsigned pin) {
    return pin_mode(pin) << 4 | ((rd(gpio, bank(pin)) & bit(pin)) ? 4u : 0) |
        ((rd(gpio, 0x100 + bank(pin)) & bit(pin)) ? 2u : 0) | ((rd(gpio, 0x200 + bank(pin)) & bit(pin)) ? 1u : 0);
}
static void pins_log(const char *when) {
    static const unsigned pins[] = {PIN_PDN, PIN_MCLK, PIN_RST, PIN_SCL, PIN_SDA};
    printf("f22cam: pins %s (mode<<4 | dir 4 | out 2 | in 1):", when);
    for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) printf(" gpio%u %#x", pins[i], pin_state(pins[i]));
    printf("\n");
}

/* --- I2C2, open drain by hand: a line is released (input, pulled up) or driven low --- */
static void line(unsigned pin, int release) {
    if (release) wr(gpio, bank(pin) + 8, bit(pin));
    else { wr(gpio, 0x100 + bank(pin) + 8, bit(pin)); wr(gpio, bank(pin) + 4, bit(pin)); }
    delay(3);
}
static int level(unsigned pin) { return (rd(gpio, 0x200 + bank(pin)) & bit(pin)) != 0; }
static int clock_up(void) {
    line(PIN_SCL, 1);
    for (unsigned i = 0; i < 200; i++) { if (level(PIN_SCL)) return 1; delay(3); }
    return 0;
}
static int start_bus(void) { line(PIN_SDA, 1); if (!clock_up()) return 0; line(PIN_SDA, 0); line(PIN_SCL, 0); return 1; }
static void stop_bus(void) { line(PIN_SDA, 0); (void)clock_up(); line(PIN_SDA, 1); }
static int send_byte(uint8_t v) {
    for (unsigned i = 0; i < 8; i++) { line(PIN_SDA, (v & 0x80) != 0); if (!clock_up()) return 0; line(PIN_SCL, 0); v <<= 1; }
    line(PIN_SDA, 1);
    if (!clock_up()) return 0;
    int ack = !level(PIN_SDA);
    line(PIN_SCL, 0);
    return ack;
}
static int read_byte(uint8_t *v, int ack) {
    *v = 0;
    line(PIN_SDA, 1);
    for (unsigned i = 0; i < 8; i++) {
        if (!clock_up()) return 0;
        *v = (uint8_t)((*v << 1) | level(PIN_SDA));
        line(PIN_SCL, 0);
    }
    line(PIN_SDA, !ack);
    if (!clock_up()) return 0;
    line(PIN_SCL, 0);
    line(PIN_SDA, 1);
    return 1;
}
#define IMX219_ADDR 0x1au
static unsigned i2c_scl_mode, i2c_sda_mode;
static void bus_take(void) {
    i2c_scl_mode = pin_mode(PIN_SCL); i2c_sda_mode = pin_mode(PIN_SDA);
    line(PIN_SCL, 1); line(PIN_SDA, 1);
    pin_set_mode(PIN_SCL, 0); pin_set_mode(PIN_SDA, 0);
    delay(10);
}
static void bus_give(void) {
    line(PIN_SCL, 1); line(PIN_SDA, 1);
    pin_set_mode(PIN_SCL, i2c_scl_mode); pin_set_mode(PIN_SDA, i2c_sda_mode);
}
/* 16-bit register address, as every Sony sensor */
static int sensor_read(uint16_t reg, uint8_t *buf, unsigned n) {
    int ok = start_bus() && send_byte(IMX219_ADDR << 1) && send_byte(reg >> 8) && send_byte(reg & 0xff) &&
        start_bus() && send_byte((IMX219_ADDR << 1) | 1);
    for (unsigned i = 0; ok && i < n; i++) ok = read_byte(&buf[i], i + 1 < n);
    stop_bus();
    return ok;
}

/* --- the sequence --- */
static void power_down(void) {
    pin_out(PIN_RST, 0);
    pin_out(PIN_PDN, 0);
    pin_set_mode(PIN_MCLK, 0);
    pin_out(PIN_MCLK, 0);
    wr(topck, 0x54, 1u << 23);           /* camtg_sel gated */
    for (unsigned i = NLDO; i-- > 0;) ldo_off(&ldos[i]);
}
static int sensor_write(uint16_t reg, uint8_t v) {
    int ok = start_bus() && send_byte(IMX219_ADDR << 1) && send_byte(reg >> 8) && send_byte(reg & 0xff) && send_byte(v);
    stop_bus();
    return ok;
}

/* --- milestone 2: the camera domain, its clocks, the receiver --- */
static bool wait_bits(vm_offset_t b, uint32_t at, uint32_t mask, uint32_t want, unsigned us) {
    for (unsigned i = 0; i < us / 10; i++) { if ((rd(b, at) & mask) == want) return true; delay(10); }
    return (rd(b, at) & mask) == want;
}
static bool cam_domain_on(void) {
    uint32_t con = rd(spm, 0x344);
    printf("f22cam: spm cam_pwr_con %#x status %#x/%#x\n", con, rd(spm, 0x180), rd(spm, 0x184));
    if ((rd(spm, 0x180) & (1u << 7)) && (rd(spm, 0x184) & (1u << 7)) && (con & 1) && !(con & 0x312)) {
        printf("f22cam: the camera domain is already on\n");
        return true;
    }
    wr(spm, 0x000, (0xb16u << 16) | 1u);             /* POWERON_CONFIG_EN */
    wr(spm, 0x344, rd(spm, 0x344) | (1u << 2));      /* PWR_ON */
    wr(spm, 0x344, rd(spm, 0x344) | (1u << 3));      /* PWR_ON_2ND */
    if (!wait_bits(spm, 0x180, 1u << 7, 1u << 7, 10000) || !wait_bits(spm, 0x184, 1u << 7, 1u << 7, 10000)) {
        printf("f22cam: no power ack (con %#x status %#x/%#x)\n", rd(spm, 0x344), rd(spm, 0x180), rd(spm, 0x184));
        return false;
    }
    wr(spm, 0x344, rd(spm, 0x344) & ~(1u << 4));     /* PWR_CLK_DIS */
    wr(spm, 0x344, rd(spm, 0x344) & ~(1u << 1));     /* PWR_ISO */
    wr(spm, 0x344, rd(spm, 0x344) | (1u << 0));      /* PWR_RST_B */
    wr(spm, 0x344, rd(spm, 0x344) & ~(1u << 8));     /* SRAM_PDN, one bit and its ack at a time */
    bool sram = wait_bits(spm, 0x344, 1u << 12, 0, 10000);
    wr(spm, 0x344, rd(spm, 0x344) & ~(1u << 9));
    sram = wait_bits(spm, 0x344, 1u << 13, 0, 10000) && sram;
    wr(infra, 0x2a4, 1u << 20);                      /* bus protection: step 2.0, 2.1, then 1.0 */
    wr(smi, 0x3c8, 1u << 3);
    wr(infra, 0x2ac, (1u << 19) | (1u << 21));
    printf("f22cam: camera domain on (con %#x status %#x/%#x, SRAM %s; protect %#x/%#x, smi clamp %#x)\n",
        rd(spm, 0x344), rd(spm, 0x180), rd(spm, 0x184), sram ? "up" : "ACK STILL SET", rd(infra, 0x228),
        rd(infra, 0x258), rd(smi, 0x3c0));
    return sram;
}
static void cam_clocks_on(void) {
    wr(topck, 0xa8, (3u << 16) | (1u << 23));        /* seninf_sel = univpll1_d4, ungated */
    wr(topck, 0xa4, 1u << 16);
    wr(topck, 0xb8, (7u << 24) | (1u << 31));        /* cam_sel = syspll_d5, ungated */
    wr(topck, 0xb4, 3u << 24);
    delay(100);
    wr(camsys, 0x008, 0x1fc3u);                      /* camsys CG_CLR: every camera clock */
    delay(10);
    printf("f22cam: clk_cfg_6 %#x clk_cfg_7 %#x camsys cg %#x\n", rd(topck, 0xa0), rd(topck, 0xb0), rd(camsys, 0x000));
}
static void regs_write(vm_offset_t base, const struct cam_reg *r, unsigned n) {
    for (unsigned i = 0; i < n; i++) wr(base, r[i].at, r[i].v);
}
#define N(a) (sizeof(a) / sizeof((a)[0]))
static void seninf_log(const char *when) {
    printf("f22cam: %s: seninf5 ctrl %#x csi2_ctl %#x int %#x lnrc_fsm %#x lnrd_fsm %#x frame_line %#x; seninf1 "
        "mux ctrl %#x intsta %#x dbg1 %#x size %#x/%#x dbg4 %#x dbg5 %#x dbg6 %#x data_cnt %#x\n", when,
        rd(seninf, 0x4200), rd(seninf, 0x4a00), rd(seninf, 0x4a14), rd(seninf, 0x4a28), rd(seninf, 0x4a2c),
        rd(seninf, 0x4a30), rd(seninf, 0xd00), rd(seninf, 0xd08), rd(seninf, 0xd10), rd(seninf, 0xd14),
        rd(seninf, 0xd18), rd(seninf, 0xd1c), rd(seninf, 0xd20), rd(seninf, 0xd24), rd(seninf, 0xd34));
}
/* --- milestone 3: CAMSV0 writes one frame to memory --- */
#define FRAME_W     3264u
#define FRAME_H     2448u
#define FRAME_BPL   (FRAME_W * 2u)                  /* CAMSV0 writes 16 bits a pixel (the 10 bits shifted up by 2) */
#define FRAME_SIZE  ((FRAME_BPL * FRAME_H + 16383u) & ~16383u)
static vm_offset_t frame;
static uint64_t frame_pa;
static void cache_flush(vm_offset_t va, vm_size_t n) {
    for (vm_offset_t l = va & ~63ul; l < va + n; l += 64) __asm__ volatile("dc civac, %0" : : "r"(l));
    __asm__ volatile("dsb sy" ::: "memory");
}
static vm_offset_t tgs[7];                    /* CAM_A, CAMSV0..5: their TGs all sit at 0x500 */
static void camsv_log(const char *when) {
    printf("f22cam: %s: camsv0 module_en %#x fmt_sel %#x int_status %#x sw_ctl %#x clk_en %#x pak %#x\n", when,
        rd(camsv, 0x10), rd(camsv, 0x14), rd(camsv, 0x1c), rd(camsv, 0x20), rd(camsv, 0x30), rd(camsv, 0x4c));
    printf("f22cam: %s: camsv0 imgo base %#x x %#x y %#x stride %#x con %#x err %#x; dma rststat %#x debug_addr %#x "
        "fbc %#x/%#x cur %#x\n", when, rd(camsv, 0x220), rd(camsv, 0x230), rd(camsv, 0x234), rd(camsv, 0x238),
        rd(camsv, 0x23c), rd(camsv, 0x444), rd(camsv, 0x200), rd(camsv, 0x46c), rd(camsv, 0x110), rd(camsv, 0x114),
        rd(camsv, 0x11c));
    for (unsigned i = 0; i < 7; i++) if (tgs[i])
        printf("f22cam: %s: %s%d tg sen_mode %#x vf %#x grab %#x/%#x dat_no %#x frm_cnt %#x frmsize %#x inter %#x\n",
            when, i ? "camsv" : "cam_a", i ? (int)i - 1 : 0, rd(tgs[i], 0x500), rd(tgs[i], 0x504), rd(tgs[i], 0x508),
            rd(tgs[i], 0x50c), rd(tgs[i], 0x530), rd(tgs[i], 0x534), rd(tgs[i], 0x538), rd(tgs[i], 0x53c));
}
static void larb_log(const char *when) {
    printf("f22cam: %s: larb3 stat %#x thrt %#x sw_flag %#x ongoing %#x mon_req %#x ostdl %#x %#x %#x .. %#x; smi "
        "l1len %#x l1arb3 %#x bus_sel %#x\n", when, rd(larb3, 0x0), rd(larb3, 0x24), rd(larb3, 0x40), rd(larb3, 0xc8),
        rd(larb3, 0xbc), rd(larb3, 0x200), rd(larb3, 0x204), rd(larb3, 0x208), rd(larb3, 0x250), rd(smi, 0x100),
        rd(smi, 0x110), rd(smi, 0x220));
}
static bool memory_path_up(void) {
    if (!camsv) camsv = ml_io_map(0x1a050000, 0x1000);
    if (!larb3) larb3 = ml_io_map(0x1a002000, 0x1000);
    if (!camsv || !larb3) { printf("f22cam: cannot map CAMSV0 or larb3\n"); return false; }
    printf("f22cam: larb3 mmu_en ports 0..7 %#x %#x %#x %#x %#x %#x %#x %#x\n", rd(larb3, 0x380), rd(larb3, 0x384),
        rd(larb3, 0x388), rd(larb3, 0x38c), rd(larb3, 0x390), rd(larb3, 0x394), rd(larb3, 0x398), rd(larb3, 0x39c));
    /* SMI_LARB_NON_SEC_CON(port) 0x380 + 4 * port, bit 0 MMU_EN: off for every camera port, so DMA goes to physical
     * addresses (MediaTek's smi driver; the larb's ports, 0..31, are all the camera's) */
    for (unsigned port = 0; port < 32; port++) wr(larb3, 0x380 + 4 * port, rd(larb3, 0x380 + 4 * port) & ~1u);
    printf("f22cam: larb3 mmu_en now %#x %#x .. %#x\n", rd(larb3, 0x380), rd(larb3, 0x384), rd(larb3, 0x3fc));
    larb_log("as LK left it");
    /* MediaTek's smi driver (smi/mt6765/smi_conf.h, MT6768's sibling; offsets from mtk-smi-dbg.c): larb3's
     * SMI_LARB_CMD_THRT_CON 0x24 = 0x370223, SW_FLAG 0x40 = 1, and each port's outstanding limit, OSTDL 0x200 + 4p */
    static const uint8_t ostdl[21] = {0x16, 0x14, 2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 4, 4, 4, 2, 2, 2, 2, 2, 2};
    wr(larb3, 0x24, 0x370223);
    wr(larb3, 0x40, 1);
    for (unsigned port = 0; port < 21; port++) wr(larb3, 0x200 + 4 * port, ostdl[port]);
    /* and SMI common's arbiter for larb3, SMI_L1ARB(3) 0x110 = 0x1000 (smi_comm_init_pair) */
    printf("f22cam: smi l1arb0..3 %#x %#x %#x %#x\n", rd(smi, 0x104), rd(smi, 0x108), rd(smi, 0x10c), rd(smi, 0x110));
    wr(smi, 0x110, 0x1000);
    /* mmsys (0x14000000) MMSYS_CG_CON0 0x100 (SET 0x104, CLR 0x108), clk-mt6768.c: smi_comm0 21, smi_comm1 22,
     * smi_cam 25: the camera's way into SMI common */
    vm_offset_t mmsys = ml_io_map(0x14000000, 0x1000);
    if (mmsys) {
        uint32_t was = rd(mmsys, 0x100);
        wr(mmsys, 0x108, (1u << 21) | (1u << 22) | (1u << 25));
        printf("f22cam: mmsys cg %#x -> %#x\n", was, rd(mmsys, 0x100));
    }
    larb_log("set");
    return true;
}
/* One pixel a clock: CAMSV takes one pixel a cycle, while seninf1's mux sent two (SENINF_MUX_CTRL bit 8, PIX_SEL,
 * MT8183's mtk_seninf_set_mux) and CAM_A took them with TG_SEN_MODE bit 1 (DBL_DATA_BUS). The camera clock goes
 * from syspll_d5 (218 MHz) to syspll1_d2 (273 MHz) to keep up with the sensor's ~243 Mpixel/s. Every TG takes
 * mux1 (SENINF_TOP_CAM_MUX_CTRL 0). Then CAMSV0's TG and IMGO for frames at `pa`; VF is left to the caller. */
static bool camsv_program(uint64_t pa) {
    wr(seninf, 0x0010, 0);
    wr(seninf, 0x0d00, rd(seninf, 0x0d00) & ~(1u << 8));
    wr(topck, 0xb8, 7u << 24);
    wr(topck, 0xb4, 2u << 24);
    wr(camsv, 0x500, 0x10000);                       /* TG_SEN_MODE: time stamps, one pixel a clock; CMOS_EN off */
    wr(camsv, 0x508, (4u + FRAME_W) << 16 | 4u);     /* TG_SEN_GRAB_PXL, as CAM_A's: 0x0cc40004 */
    wr(camsv, 0x50c, (4u + FRAME_H) << 16 | 4u);     /* TG_SEN_GRAB_LIN: 0x09940004 */
    wr(camsv, 0x20, 4); wr(camsv, 0x20, 0); wr(camsv, 0x20, 1);   /* SW_RST, then IMGO_RST_TRIG */
    bool reset = wait_bits(camsv, 0x20, 3, 3, 2000);
    wr(camsv, 0x20, 0);
    wr(camsv, 0x18, 0x480);                          /* INT_EN: PASS1_DON, SOF */
    wr(camsv, 0x10, 0x40000000u | 4u | 1u);          /* MODULE_EN: double buffer, PAK, TG */
    wr(camsv, 0x14, 0x101);                          /* FMT_SEL: RAW10 */
    wr(camsv, 0x4c, 6);                              /* PAK: RAW10 */
    wr(camsv, 0x30, 0x8005);                         /* CLK_EN: TG, PAK, DMA */
    wr(camsv, 0x220, (uint32_t)pa);                  /* IMGO_BASE_ADDR */
    wr(camsv, 0x228, 0);
    wr(camsv, 0x230, FRAME_BPL - 1);
    wr(camsv, 0x234, FRAME_H - 1);
    wr(camsv, 0x238, FRAME_BPL);
    wr(camsv, 0x2c, 1);                              /* IMGO_FBC */
    wr(camsv, 0x500, rd(camsv, 0x500) | 1);          /* CMOS_EN */
    if (cam_mode != 4) wr(camsv, 0x10, rd(camsv, 0x10) | 0x10);   /* IMGO DMA on (f22_cam=4: left off, the TG alone) */
    (void)rd(camsv, 0x1c);
    printf("f22cam: one pixel a clock: mux ctrl %#x clk_cfg_7 %#x; camsv0 %s\n", rd(seninf, 0x0d00), rd(topck, 0xb0),
        reset ? "reset" : "IMGO RESET NOT ACKED");
    return reset;
}
static bool camsv_setup(void) {
    if (!memory_path_up()) return false;
    tgs[0] = ml_io_map(0x1a004000, 0x1000);
    tgs[1] = camsv;
    for (unsigned i = 2; i < 7; i++) tgs[i] = ml_io_map(0x1a050000 + 0x1000 * (i - 1), 0x1000);
    if (kmem_alloc_contig(kernel_map, &frame, FRAME_SIZE, 0, 0, 0, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
        KERN_SUCCESS) { printf("f22cam: no %u contiguous bytes for the frame\n", FRAME_SIZE); frame = 0; return false; }
    frame_pa = kvtophys(frame);
    memset((void *)frame, 0xa5, FRAME_SIZE);
    cache_flush(frame, FRAME_SIZE);
    printf("f22cam: frame buffer %u bytes at pa %#llx\n", FRAME_SIZE, frame_pa);
    if (frame_pa + FRAME_SIZE > (1ull << 32)) { printf("f22cam: the buffer is above 4 GiB\n"); return false; }

    camsv_log("as it was");
    bool reset = camsv_program(frame_pa);
    wr(camsv, 0x504, 1);                             /* VFDATA_EN */
    for (unsigned i = 0; i < 7; i++) if (tgs[i] && i != 1) {    /* the other TGs, no DMA: which of them sees data? */
        wr(tgs[i], 0x508, rd(camsv, 0x508)); wr(tgs[i], 0x50c, rd(camsv, 0x50c));
        wr(tgs[i], 0x500, 0x10003); wr(tgs[i], 0x504, 1);
    }
    camsv_log(reset ? "set up" : "set up (IMGO RESET NOT ACKED)");
    return true;
}
static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void dump_bytes(char kind, unsigned row, unsigned from, const uint8_t *p, unsigned n) {
    char out[4 * 32 + 1];                        /* printf keeps about 256 characters of a line */
    for (unsigned at = 0; at < n; at += 96) {
        unsigned m = n - at < 96 ? n - at : 96, o = 0;
        for (unsigned i = 0; i < m; i += 3) {
            uint32_t v = (uint32_t)p[at + i] << 16 | (i + 1 < m ? (uint32_t)p[at + i + 1] << 8 : 0) |
                (i + 2 < m ? p[at + i + 2] : 0);
            out[o++] = b64[v >> 18]; out[o++] = b64[(v >> 12) & 63];
            out[o++] = i + 1 < m ? b64[(v >> 6) & 63] : '='; out[o++] = i + 2 < m ? b64[v & 63] : '=';
        }
        out[o] = 0;
        printf("f22cam: img %c %u %u %s\n", kind, row, from + at, out);
    }
}
static void dump(char kind, unsigned row, unsigned from, unsigned n) {
    dump_bytes(kind, row, from, (const uint8_t *)frame + row * FRAME_BPL + from, n);
}
/* one row of the 4 x 4 binned picture: RGGB, each output pixel R, G, B (16 bits each, the sensor's 10 bits << 2) */
#define BIN_W (FRAME_W / 4)
#define BIN_H (FRAME_H / 4)
static void dump_binned(unsigned y) {
    static uint16_t out[BIN_W * 3];
    const uint16_t *f = (const uint16_t *)frame;
    for (unsigned x = 0; x < BIN_W; x++) {
        uint32_t r = 0, g = 0, b = 0;
        for (unsigned dy = 0; dy < 4; dy += 2) for (unsigned dx = 0; dx < 4; dx += 2) {
            const uint16_t *q = f + (y * 4 + dy) * FRAME_W + x * 4 + dx;
            r += q[0]; g += q[1] + q[FRAME_W]; b += q[FRAME_W + 1];
        }
        out[x * 3] = (uint16_t)(r / 4); out[x * 3 + 1] = (uint16_t)(g / 8); out[x * 3 + 2] = (uint16_t)(b / 4);
    }
    dump_bytes('q', y, 0, (const uint8_t *)out, sizeof(out));
}
/* f22_cam=5: one frame for each FMT_SEL and PAK setting below, each summed up in one log line */
static void frame_stats(const char *what) {
    cache_flush(frame, FRAME_SIZE);
    const uint8_t *f = (const uint8_t *)frame;
    unsigned written = 0, last = 0, n = 0, mult4 = 0, hi = 0;
    uint32_t max = 0, sum = 0;
    for (unsigned i = 0; i < FRAME_BPL * FRAME_H; i += 64) if (f[i] != 0xa5 || f[i + 1] != 0xa5) { written++; last = i; }
    for (unsigned r = FRAME_H / 4; r < FRAME_H * 3 / 4; r += 8)
        for (unsigned x = 0; x < FRAME_BPL; x += 34) {
            uint32_t v = f[r * FRAME_BPL + x] | (uint32_t)f[r * FRAME_BPL + x + 1] << 8;
            n++; sum += v; if (v > max) max = v; if (!(v & 3)) mult4++; if (v >= 2048) hi++;
        }
    printf("f22cam: sweep %s: written %u/%u (last byte %u) u16 mean %u max %#x mult4 %u%% >=2048 %u%%; bytes %02x %02x %02x "
        "%02x %02x %02x %02x %02x %02x %02x\n", what, written, FRAME_BPL * FRAME_H / 64, last, n ? sum / n : 0, max,
        n ? mult4 * 100 / n : 0, n ? hi * 100 / n : 0, f[FRAME_BPL * 1200], f[FRAME_BPL * 1200 + 1],
        f[FRAME_BPL * 1200 + 2], f[FRAME_BPL * 1200 + 3], f[FRAME_BPL * 1200 + 4], f[FRAME_BPL * 1200 + 5],
        f[FRAME_BPL * 1200 + 6], f[FRAME_BPL * 1200 + 7], f[FRAME_BPL * 1200 + 8], f[FRAME_BPL * 1200 + 9]);
}
static void camsv_sweep(void) {
    static const struct { uint32_t fmt, pak, pak_en; } tries[] = {
        {0x101, 6, 1}, {0x101, 6, 0}, {0x001, 6, 1}, {0x001, 6, 0}, {0x100, 6, 1}, {0x102, 5, 1}, {0x002, 5, 1},
        {0x103, 6, 1}, {0x003, 6, 1}, {0x10001, 6, 1}, {0x20001, 6, 1}, {0x30001, 6, 1}, {0x1000101, 6, 1},
    };
    for (unsigned t = 0; t < N(tries); t++) {
        wr(camsv, 0x504, 0);
        delay(70000);
        memset((void *)frame, 0xa5, FRAME_SIZE);
        cache_flush(frame, FRAME_SIZE);
        wr(camsv, 0x14, tries[t].fmt);
        wr(camsv, 0x4c, tries[t].pak);
        wr(camsv, 0x10, (rd(camsv, 0x10) & ~4u) | (tries[t].pak_en ? 4u : 0));
        wr(camsv, 0x1c, rd(camsv, 0x1c));
        wr(camsv, 0x504, 1);
        delay(150000);
        wr(camsv, 0x504, 0);
        delay(70000);
        char what[64];
        snprintf(what, sizeof(what), "fmt %#x pak %u%s int %#x err %#x", tries[t].fmt, tries[t].pak,
            tries[t].pak_en ? "" : " (off)", rd(camsv, 0x1c), rd(camsv, 0x444));
        frame_stats(what);
    }
    wr(camsv, 0x14, 0x101); wr(camsv, 0x4c, 6); wr(camsv, 0x10, rd(camsv, 0x10) | 4u);
    memset((void *)frame, 0xa5, FRAME_SIZE);
    cache_flush(frame, FRAME_SIZE);
    wr(camsv, 0x504, 1);
    delay(150000);
}
static void camsv_finish(void) {
    if (cam_mode == 5) camsv_sweep();
    camsv_log("after 500 ms");
    larb_log("after 500 ms");
    cam_state[7] = rd(camsv, 0x538);
    cam_state[8] = rd(camsv, 0x444);
    cam_state[9] = rd(camsv, 0x1c);
    for (unsigned i = 0; i < 7; i++) if (tgs[i]) wr(tgs[i], 0x504, 0);   /* VF off: the frame in flight ends */
    delay(100000);
    wr(camsv, 0x10, rd(camsv, 0x10) & ~0x10u);
    for (unsigned i = 0; i < 7; i++) if (tgs[i]) wr(tgs[i], 0x500, rd(tgs[i], 0x500) & ~1u);
    camsv_log("stopped");
    cache_flush(frame, FRAME_SIZE);
    const uint8_t *f = (const uint8_t *)frame;
    unsigned changed = 0, first = ~0u, last = 0;
    for (unsigned i = 0; i < FRAME_BPL * FRAME_H; i++)
        if (f[i] != 0xa5) { changed++; if (first == ~0u) first = i; last = i; }
    cam_state[6] = changed;
    printf("f22cam: frame: %u of %u bytes written (first %u, last %u); first bytes %02x %02x %02x %02x %02x %02x %02x "
        "%02x\n", changed, FRAME_BPL * FRAME_H, first, last, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
    if (!changed) return;
    cam_state[0] = 9;
    printf("f22cam: img begin %u %u %u (q: %u x %u RGB, 16 bits each; c: raw RGGB)\n", FRAME_W, FRAME_H, FRAME_BPL, BIN_W,
        BIN_H);
    for (unsigned y = 0; y < BIN_H; y++) { dump_binned(y); delay(8000); }
    for (unsigned r = FRAME_H / 2 - 240; r < FRAME_H / 2 + 240; r++) {
        dump('c', r, (FRAME_W / 2 - 320) * 2, 1280);
        delay(5000);
    }
    printf("f22cam: img end\n");
}
/* the receiver: the camera domain and clocks, the MIPI receiver (CSI2A+B), seninf5 and seninf1's mux as Android had them */
static bool receiver_up(void) {
    if (!camsys) camsys = ml_io_map(0x1a000000, 0x1000);
    if (!mipirx) mipirx = ml_io_map(0x11c10000, 0x6000);
    if (!seninf) seninf = ml_io_map(0x1a040000, 0x5000);
    if (!camsys || !mipirx || !seninf) { printf("f22cam: cannot map camsys, MIPI RX or seninf\n"); return false; }
    if (!cam_domain_on()) return false;
    cam_clocks_on();
    cam_state[0] = 6;
    regs_write(mipirx, mipi_csi2, N(mipi_csi2));
    delay(30);
    regs_write(mipirx, mipi_csi2_en, N(mipi_csi2_en));
    delay(100);
    printf("f22cam: csi2a ana00 %#x wrapper80 %#x csi2b ana00 %#x\n", rd(mipirx, 0x4000), rd(mipirx, 0x4080),
        rd(mipirx, 0x5000));
    regs_write(seninf, seninf_top, N(seninf_top));
    regs_write(seninf, seninf5, N(seninf5));
    regs_write(seninf, seninf1, N(seninf1));
    wr(seninf, 0x4a14, 0xffffffffu);                 /* seninf5 CSI2_INT_STATUS, write 1 to clear */
    wr(seninf, 0x0d08, 0xffffffffu);                 /* seninf1 MUX_INTSTA */
    regs_write(seninf, seninf1_mux, N(seninf1_mux));
    seninf_log("set up");
    cam_state[0] = 7;
    return true;
}
/* IMX219 exposure: COARSE_INTEGRATION_TIME 0x015a/b in lines; ANALOG_GAIN 0x0157, gain 256 / (256 - code), code at most
 * 232 (10.7x); FRM_LENGTH_A 0x0160/1 in lines. Called with the bus taken. */
#define IMX219_FRAME_LINES 2544u                     /* Android's capture mode: 0x0160/1 = 0x09f0, 30 frames a second */
#define IMX219_MARGIN      4u
#define IMX219_GAIN_UNITY  256u
#define IMX219_GAIN_MAX    2730u                     /* 256 * 256 / (256 - 232) */
static void sensor_exposure(uint32_t lines, uint32_t frame_lines, uint32_t gain_code) {
    (void)sensor_write(0x0160, (uint8_t)(frame_lines >> 8)); (void)sensor_write(0x0161, (uint8_t)frame_lines);
    (void)sensor_write(0x015a, (uint8_t)(lines >> 8)); (void)sensor_write(0x015b, (uint8_t)lines);
    (void)sensor_write(0x0157, (uint8_t)gain_code);
}
/* Android's capture mode into the sensor (plus the boot-args' test pattern and exposure), then streaming on */
static bool sensor_start(void) {
    bus_take();
    unsigned bad = 0;
    for (unsigned i = 0; i < N(imx219_capture); i++) if (!sensor_write(imx219_capture[i].at, imx219_capture[i].v)) bad++;
    uint8_t b[2] = {0, 0};
    (void)sensor_read(0x0114, b, 1);
    printf("f22cam: capture mode written (%u of %u writes unanswered), lanes %u\n", bad, (unsigned)N(imx219_capture),
        b[0] + 1);
    uint32_t pattern = 0;                            /* boot-arg f22_campat: IMX219 TEST_PATTERN_MODE (2: colour bars) */
    if (PE_parse_boot_argn("f22_campat", &pattern, sizeof(pattern)) && pattern) {
        /* pattern 1 is a solid colour: TP_RED 0x0602, TP_GREENR 0x0604, TP_BLUE 0x0606, TP_GREENB 0x0608 (10 bits each) */
        static const struct { uint16_t at; uint16_t v; } colour[] = {{0x0602, 0x3ff}, {0x0604, 0x200}, {0x0606, 0x100}, {0x0608, 0x080}};
        for (unsigned i = 0; i < 4; i++) {
            (void)sensor_write(colour[i].at, (uint8_t)(colour[i].v >> 8)); (void)sensor_write(colour[i].at + 1, (uint8_t)colour[i].v);
        }
        /* and its window, TP_WINDOW_WIDTH 0x0624 / HEIGHT 0x0626: the whole array, as Linux's imx219.c sets it */
        (void)sensor_write(0x0624, 0x0c); (void)sensor_write(0x0625, 0xd0);
        (void)sensor_write(0x0626, 0x09); (void)sensor_write(0x0627, 0xa0);
        (void)sensor_write(0x0600, 0); (void)sensor_write(0x0601, (uint8_t)pattern);
        printf("f22cam: test pattern %u\n", pattern);
    }
    /* boot-args f22_camexp (lines of 2544) and f22_camgain (ANALOG_GAIN's code); Android's AE sets them */
    uint32_t exposure = 0, gain = 0;
    if (PE_parse_boot_argn("f22_camexp", &exposure, sizeof(exposure)) && exposure) {
        (void)sensor_write(0x015a, (uint8_t)(exposure >> 8)); (void)sensor_write(0x015b, (uint8_t)exposure);
    }
    if (PE_parse_boot_argn("f22_camgain", &gain, sizeof(gain)) && gain) (void)sensor_write(0x0157, (uint8_t)gain);
    uint8_t e[3] = {0, 0, 0};
    (void)sensor_read(0x015a, e, 2); (void)sensor_read(0x0157, &e[2], 1);
    printf("f22cam: exposure %u lines, analog gain %#x\n", (unsigned)e[0] << 8 | e[1], e[2]);
    bool on = sensor_write(0x0100, 1);
    (void)sensor_read(0x0100, b, 1);
    bus_give();
    printf("f22cam: streaming %s (mode_select %#x)\n", on ? "started" : "NOT STARTED", b[0]);
    return on;
}
static void sensor_stop(void) {
    bus_take();
    (void)sensor_write(0x0100, 0);
    bus_give();
}
static void cam_stream(void) {
    if (!receiver_up()) return;
    bool capture = cam_mode >= 3 && camsv_setup();
    (void)sensor_start();
    cam_state[0] = 8;
    for (unsigned i = 0; i < 5; i++) { delay(100000); seninf_log(i == 0 ? "100 ms" : "later"); }
    if (capture) camsv_finish();
    cam_state[3] = rd(seninf, 0xd14);
    cam_state[4] = rd(seninf, 0x4a14);
    cam_state[5] = rd(seninf, 0xd08);
    sensor_stop();
    delay(50000);
    seninf_log("sensor stopped");
}
/* the sensor's supplies, MCLK, PDN and RST, then its model ID: true if an IMX219 answered */
static bool sensor_up(void) {
    pins_log("as LK left them");
    ldo_log("as LK left it");
    printf("f22cam: clk_cfg_1 %#x (camtg_sel %u, gated %u)\n", rd(topck, 0x50), (rd(topck, 0x50) >> 16) & 7,
        (rd(topck, 0x50) >> 23) & 1);
    cam_state[0] = 1;
    pin_out(PIN_RST, 0);
    pin_out(PIN_PDN, 0);
    for (unsigned i = 0; i < NLDO; i++) {
        if (!ldo_on(&ldos[i])) { printf("f22cam: %s did not come on: stopping\n", ldos[i].name); ldo_log("stopped"); return false; }
    }
    delay(2000);
    ldo_log("now");
    cam_state[0] = 2;
    wr(topck, 0x58, (7u << 16) | (1u << 23));   /* camtg_sel: clear the parent and the gate */
    wr(topck, 0x54, 1u << 16);                  /* usb20_192m_d8, 24 MHz */
    pin_set_mode(PIN_MCLK, 1);
    delay(1000);
    printf("f22cam: mclk: clk_cfg_1 %#x\n", rd(topck, 0x50));
    pin_out(PIN_PDN, 1);
    delay(1000);
    pin_out(PIN_RST, 1);
    delay(10000);
    pins_log("powered");
    cam_state[0] = 3;
    bus_take();
    uint8_t id[2] = {0, 0}, b[4] = {0, 0, 0, 0};
    int ok = sensor_read(0x0000, id, 2);
    printf("f22cam: MODEL_ID: %s %02x%02x\n", ok ? "read" : "NO ANSWER", id[0], id[1]);
    if (ok && sensor_read(0x0100, b, 1)) printf("f22cam: mode_select %#x (0 standby)\n", b[0]);
    bus_give();
    cam_state[1] = ok;
    cam_state[2] = (uint32_t)id[0] << 8 | id[1];
    cam_state[0] = ok && cam_state[2] == 0x0219 ? 4 : 5;
    return cam_state[0] == 4;
}
static void cam_thread(__unused void *p, __unused wait_result_t w) {
    if (sensor_up() && cam_mode >= 2) cam_stream();
    power_down();
    pins_log("powered down");
    ldo_log("powered down");
}

/*
 * f22_cam=6: the back camera for iOS, as /dev/redwood-camera (the reference userland's interface, its
 * bsd/sys/redwood_camera.h: libredwood-media.dylib's capture device in mediaserverd, camera_device.c, reads it).
 * Made at boot, before mediaserverd looks for cameras; nothing is powered until the first open. The first open
 * brings the sensor, the receiver and CAMSV0 up and starts the frames into a ring of three buffers; the last
 * close puts it all down again. A kernel thread watches CAMSV0's INT_STATUS (read clears it): at each frame's
 * end (PASS1_DON) the buffer the frame went to becomes the newest; at each frame's start (SOF) the next frame's
 * buffer is written into IMGO_BASE_ADDR, which the hardware takes at the following start (MODULE_EN bit 30, double
 * buffering), never the one a reader holds. A read hands over the newest frame not read yet, as MIPI RAW10 (four
 * pixels in five bytes; CAMSV0's 16-bit samples are the 10 bits << 2), RGGB, black 64. REDWOOD_CAMERA_EXPOSURE
 * reaches the sensor at the next frame start.
 */
#include <kern/locks.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/systm.h>
#include <miscfs/devfs/devfs.h>
#include <sys/redwood_camera.h>
extern uint64_t mach_absolute_time(void);

#define RING 3
#define RAW10_BPL (FRAME_W * 5u / 4u)
static vm_offset_t ring_va[RING];
static uint64_t ring_pa[RING], ring_seq[RING], ring_time[RING];
static uint32_t ring_lines[RING], ring_gain[RING], ring_frame_lines[RING];
static int ring_cur = -1, ring_next = -1, ring_ready = -1, ring_reading = -1;
static uint64_t frames_done, frames_given;
static unsigned users;
static bool streaming, failed, stop_thread, thread_running;
static uint8_t *raw10;                               /* one frame as RAW10, for the reader */
static LCK_GRP_DECLARE(cam_lck_grp, "f22cam");
static LCK_MTX_DECLARE(cam_lock, &cam_lck_grp);      /* the ring's state */
static LCK_MTX_DECLARE(cam_open_lock, &cam_lck_grp); /* open and close, and the reader's RAW10 buffer */
static struct { bool pending; uint32_t lines, gain, frame_lines; } ask;
static uint32_t now_lines = 2400, now_gain = 512, now_frame_lines = IMX219_FRAME_LINES;

static uint32_t gain_code(uint32_t gain) {        /* linear (256 = 1x) to ANALOG_GAIN's code */
    if (gain < IMX219_GAIN_UNITY) gain = IMX219_GAIN_UNITY;
    if (gain > IMX219_GAIN_MAX) gain = IMX219_GAIN_MAX;
    uint32_t code = 256u - (256u * 256u + gain / 2) / gain;
    return code > 232u ? 232u : code;
}
static int pick_next(void) {
    for (int i = 0; i < RING; i++) if (i != ring_cur && i != ring_reading && i != ring_ready) return i;
    for (int i = 0; i < RING; i++) if (i != ring_cur && i != ring_reading) return i;
    return ring_cur;
}
static void frames_thread(__unused void *p, __unused wait_result_t w) {
    uint64_t sofs = 0, dones = 0, errors = 0;
    unsigned quiet = 0;
    while (!stop_thread) {
        uint32_t st = rd(camsv, 0x1c);
        if (st) wr(camsv, 0x1c, st);                 /* (in case it is cleared by writing, not by reading) */
        if (st & 0x30010u) errors++;                 /* TG_ERR, IMGO_ERR, overrun */
        lck_mtx_lock(&cam_lock);
        if ((st & 0x400u) && ring_cur >= 0) {        /* PASS1_DON: the frame that started at the last SOF is whole */
            dones++;
            ring_seq[ring_cur] = ++frames_done;
            ring_time[ring_cur] = mach_absolute_time();
            ring_lines[ring_cur] = now_lines; ring_gain[ring_cur] = now_gain; ring_frame_lines[ring_cur] = now_frame_lines;
            if (ring_cur != ring_reading) ring_ready = ring_cur;
            ring_cur = -1;
            wakeup(&frames_done);
        }
        bool exposure = false;
        if (st & 0x80u) {                            /* SOF: this frame goes to ring_next; choose the one after */
            sofs++;
            ring_cur = ring_next;
            if (ring_ready == ring_cur) ring_ready = -1;
            ring_next = pick_next();
            wr(camsv, 0x220, (uint32_t)ring_pa[ring_next]);
            exposure = ask.pending;
        }
        uint32_t lines = ask.lines, gain = ask.gain, fl = ask.frame_lines;
        ask.pending = ask.pending && !exposure;
        lck_mtx_unlock(&cam_lock);
        if (exposure) {
            if (fl < IMX219_FRAME_LINES) fl = IMX219_FRAME_LINES;
            if (fl > IMX219_FRAME_LINES * 4) fl = IMX219_FRAME_LINES * 4;
            if (lines + IMX219_MARGIN > fl) lines = fl - IMX219_MARGIN;
            if (lines < 1) lines = 1;
            bus_take();
            sensor_exposure(lines, fl, gain_code(gain));
            bus_give();
            now_lines = lines; now_gain = gain < IMX219_GAIN_UNITY ? IMX219_GAIN_UNITY : gain > IMX219_GAIN_MAX ?
                IMX219_GAIN_MAX : gain; now_frame_lines = fl;
        }
        if (st) quiet = 0; else if (++quiet == 2000) printf("f22cam: ios: no frames for 2 s (%llu sofs, %llu done)\n", sofs, dones);
        if (dones && (dones <= 3 || dones % 300 == 0) && (st & 0x400u))
            printf("f22cam: ios: frame %llu (%llu sofs, %llu errors, status %#x)\n", dones, sofs, errors, st);
        delay(1000);
    }
    thread_running = false;
    wakeup(&thread_running);
}
static bool ring_alloc(void) {
    for (int i = 0; i < RING; i++) {
        if (ring_va[i]) continue;
        if (kmem_alloc_contig(kernel_map, &ring_va[i], FRAME_SIZE, 0, 0, 0, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
            KERN_SUCCESS) { ring_va[i] = 0; printf("f22cam: ios: no contiguous memory for buffer %d\n", i); return false; }
        ring_pa[i] = kvtophys(ring_va[i]);
        if (ring_pa[i] + FRAME_SIZE > (1ull << 32)) { printf("f22cam: ios: buffer %d above 4 GiB\n", i); return false; }
    }
    if (!raw10 && kmem_alloc(kernel_map, (vm_offset_t *)&raw10, RAW10_BPL * FRAME_H, KMA_KOBJECT | KMA_DATA,
        VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) { raw10 = NULL; return false; }
    return true;
}
static bool ios_start(void) {
    if (!ring_alloc() || !sensor_up() || !receiver_up() || !memory_path_up()) return false;
    for (int i = 0; i < RING; i++) cache_flush(ring_va[i], FRAME_SIZE);
    lck_mtx_lock(&cam_lock);
    ring_cur = -1; ring_ready = -1; ring_reading = -1; ring_next = 0;
    lck_mtx_unlock(&cam_lock);
    if (!camsv_program(ring_pa[0])) return false;
    wr(camsv, 0x504, 1);                             /* VFDATA_EN */
    if (!sensor_start()) return false;
    bus_take();
    sensor_exposure(now_lines, now_frame_lines, gain_code(now_gain));
    bus_give();
    stop_thread = false; thread_running = true;
    thread_t thread;
    if (kernel_thread_start(frames_thread, NULL, &thread) != KERN_SUCCESS) { thread_running = false; return false; }
    thread_deallocate(thread);
    streaming = true;
    cam_state[0] = 10;
    return true;
}
static void ios_stop(void) {
    if (thread_running) {
        stop_thread = true;
        while (thread_running) (void)tsleep(&thread_running, PZERO, "f22cam", 1);
    }
    if (camsv) {
        wr(camsv, 0x504, 0);
        delay(40000);
        wr(camsv, 0x10, rd(camsv, 0x10) & ~0x10u);
        wr(camsv, 0x500, rd(camsv, 0x500) & ~1u);
    }
    if (streaming) sensor_stop();
    streaming = false;
    power_down();
    printf("f22cam: ios: stopped after %llu frames (%llu read)\n", frames_done, frames_given);
}
static int camdev_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p) {
    int error = 0;
    lck_mtx_lock(&cam_open_lock);
    if (failed) error = EIO;
    else if (users++ == 0) {
        printf("f22cam: ios: opened: starting the camera\n");
        if (!ios_start()) { printf("f22cam: ios: the camera did not start\n"); ios_stop(); failed = true; users = 0; error = EIO; }
    }
    lck_mtx_unlock(&cam_open_lock);
    return error;
}
static int camdev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p) {
    lck_mtx_lock(&cam_open_lock);
    if (users && --users == 0) ios_stop();
    lck_mtx_unlock(&cam_open_lock);
    return 0;
}
static void to_raw10(const uint16_t *in, uint8_t *out) {
    for (unsigned y = 0; y < FRAME_H; y++) {
        const uint16_t *s = in + (size_t)y * FRAME_W;
        uint8_t *d = out + (size_t)y * RAW10_BPL;
        for (unsigned x = 0; x < FRAME_W; x += 4, s += 4, d += 5) {
            uint32_t a = s[0] >> 2, b = s[1] >> 2, c = s[2] >> 2, e = s[3] >> 2;
            d[0] = (uint8_t)(a >> 2); d[1] = (uint8_t)(b >> 2); d[2] = (uint8_t)(c >> 2); d[3] = (uint8_t)(e >> 2);
            d[4] = (uint8_t)((a & 3) | (b & 3) << 2 | (c & 3) << 4 | (e & 3) << 6);
        }
    }
}
static int camdev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag) {
    struct redwood_camera_frame f;
    int error = 0, b;
    lck_mtx_lock(&cam_lock);
    for (unsigned waited = 0;; waited++) {
        if (!streaming) { lck_mtx_unlock(&cam_lock); return EIO; }
        b = ring_ready;
        if (b >= 0 && ring_seq[b] > frames_given) break;
        if (waited >= 10) { lck_mtx_unlock(&cam_lock); return EAGAIN; }
        struct timespec ts = {0, 100 * NSEC_PER_MSEC};
        error = msleep(&frames_done, &cam_lock, PZERO | PCATCH, "f22cam", &ts);
        if (error != 0 && error != EWOULDBLOCK) { lck_mtx_unlock(&cam_lock); return error; }
    }
    ring_reading = b;
    frames_given = ring_seq[b];
    bzero(&f, sizeof(f));
    memcpy(f.magic, REDWOOD_CAMERA_MAGIC, 8);
    f.header_bytes = sizeof(f);
    f.width = FRAME_W; f.height = FRAME_H; f.stride = RAW10_BPL;
    f.format = 1; f.bayer = 0; f.black = 64;
    f.sequence = ring_seq[b]; f.time = ring_time[b];
    f.exposure_lines = ring_lines[b]; f.line_ns = 13100;   /* 2544 lines in 33.3 ms */
    f.gain = ring_gain[b]; f.gain_unity = IMX219_GAIN_UNITY; f.gain_max = IMX219_GAIN_MAX;
    f.frame_lines = ring_frame_lines[b]; f.frame_lines_min = IMX219_FRAME_LINES; f.frame_lines_max = IMX219_FRAME_LINES * 4;
    f.margin = IMX219_MARGIN; f.sensor = 1;
    lck_mtx_unlock(&cam_lock);

    error = uiomove((caddr_t)&f, (int)MIN(sizeof(f), (size_t)uio_resid(uio)), uio);
    if (error == 0 && uio_resid(uio) > 0) {
        uint64_t t0 = mach_absolute_time();
        cache_flush(ring_va[b], FRAME_BPL * FRAME_H);
        lck_mtx_lock(&cam_open_lock);
        to_raw10((const uint16_t *)ring_va[b], raw10);
        uint64_t t1 = mach_absolute_time();
        error = uiomove((caddr_t)raw10, (int)MIN((uint64_t)RAW10_BPL * FRAME_H, (uint64_t)uio_resid(uio)), uio);
        lck_mtx_unlock(&cam_open_lock);
        if (f.sequence <= 3 || f.sequence % 300 < 2) {
            uint64_t a, c;
            absolutetime_to_nanoseconds(t1 - t0, &a);
            absolutetime_to_nanoseconds(mach_absolute_time() - t1, &c);
            printf("f22cam: ios: frame %llu read: converted in %llu us, copied in %llu us\n", f.sequence, a / 1000, c / 1000);
        }
    }
    lck_mtx_lock(&cam_lock);
    if (ring_reading == b) ring_reading = -1;
    lck_mtx_unlock(&cam_lock);
    return error;
}
static int camdev_write(__unused dev_t dev, struct uio *uio, __unused int ioflag) {
    struct redwood_camera_command c;
    if (uio_resid(uio) < (user_ssize_t)sizeof(c) || uiomove((caddr_t)&c, sizeof(c), uio) != 0) return EINVAL;
    if (c.command == REDWOOD_CAMERA_EXPOSURE) {
        lck_mtx_lock(&cam_lock);
        ask.lines = c.a; ask.gain = c.b; ask.frame_lines = c.c; ask.pending = true;
        lck_mtx_unlock(&cam_lock);
        return 0;
    }
    return EINVAL;                                   /* one camera, and no pictures kept for the host */
}
static const struct cdevsw camdev_cdevsw = {
    .d_open = camdev_open, .d_close = camdev_close, .d_read = camdev_read, .d_write = camdev_write,
    .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

void redwood_f22_camera_init(void) {
    uint32_t mode = 0;
    DTEntry chosen; const void *value; unsigned length;
    if (!PE_parse_boot_argn("f22_cam", &mode, sizeof(mode)) || mode < 1 || mode > 6 ||
        SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "darwin-board", &value, &length) != kSuccess ||
        length != sizeof("f22pro") || memcmp(value, "f22pro", sizeof("f22pro")) != 0) return;
    if (!IMX219_TABLES && mode >= 2) {
        printf("f22cam: f22_cam=%u needs the tables, and they are not in this build (redwood_imx219_rx.h and "
            "redwood_imx219_mode.h: tools/camtable_f22pro.py): nothing done\n", mode);
        return;
    }
    gpio = ml_io_map(0x10005000, 0x1000);
    pwrap = ml_io_map(0x1000d000, 0x1000);
    topck = ml_io_map(0x10000000, 0x1000);
    spm = ml_io_map(0x10006000, 0x1000);
    infra = ml_io_map(0x10001000, 0x1000);
    smi = ml_io_map(0x14002000, 0x1000);
    if (!gpio || !pwrap || !topck || !spm || !infra || !smi) { printf("f22cam: cannot map the always-on blocks\n"); return; }
    cam_mode = mode;
    if (mode == 6) {
        int major = cdevsw_add(-1, &camdev_cdevsw);
        bool made = major >= 0 && devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "redwood-camera") != NULL;
        printf("f22cam: ios: /dev/redwood-camera %s\n", made ? "made" : "NOT MADE");
        return;
    }
    thread_t thread;
    if (kernel_thread_start(cam_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

static int f22_camera_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!cam_state[0]) return ENXIO;
    return SYSCTL_OUT(req, cam_state, sizeof(cam_state));
}
SYSCTL_DECL(_kern_redwood_f22);
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, camera, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_camera_sysctl,
    "S", "Camera (f22_cam=1..6): stage (4: the IMX219 answered, 8: it streamed, 9: a frame reached memory, 10: serving iOS), "
    "answered, model ID, seninf1 frame size, CSI-2 and mux interrupt status, frame bytes written, CAMSV0 TG frame size, "
    "IMGO error, CAMSV0 interrupt status");
