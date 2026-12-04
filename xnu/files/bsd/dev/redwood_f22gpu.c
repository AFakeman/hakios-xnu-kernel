/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro GPU, milestone 1: power the Mali up and read what it is.
 *
 * The phone's device tree: mali@13040000 ("mediatek,mali", "arm,mali-valhall"; IRQs GPU/MMU/JOB/EVENT/PWR
 * 0x112..0x116), mfg_cfg@13000000, gpufreq (clocks mfg_sel, mtcmos_mfg_async/mfg/core0/core1,
 * subsys_mfg_cg; supply buck_vgpu). MT6768's GPU is a Mali-G52 (Bifrost).
 *
 * Every sequence below is MediaTek's own for MT6768, from the vendor kernel Xiaomi publishes for the
 * Redmi Note 9 (MiCode/Xiaomi_Kernel_OpenSource, branch merlin-r-oss):
 *   drivers/clk/mediatek/clk-mt6768-pg.c: SPM 0x10006000, POWERON_CONFIG_EN 0x000 = 0xb16 << 16 | 1,
 *     PWR_STATUS 0x180 / _2ND 0x184 (MFG bit 11, CORE0 12, CORE1 13, ASYNC 14), MFG_ASYNC_PWR_CON 0x334,
 *     MFG_PWR_CON 0x338, MFG_CORE0_PWR_CON 0x34c, MFG_CORE1_PWR_CON 0x310; per domain: PWR_ON, PWR_ON_2ND,
 *     wait for both status bits, clear CLK_DIS and ISO, set RST_B, clear SRAM_PDN (bit 8) and wait for its
 *     ack (bit 12) to clear; MFG's bus protection (infracfg 0x10001000, PROTECTEN_CLR 0x2a4: bits 21|22,
 *     then 25) is released after its SRAM is up. Order: ASYNC, MFG, CORE0, CORE1 (the parents first).
 *   drivers/clk/mediatek/clk-mt6768.c: topckgen 0x10000000 CLK_CFG_1 0x50 (SET 0x54, CLR 0x58) mfg_sel
 *     bits 0..1 (clk26m, mfgpll, syspll_d3, univpll_d3), PDN bit 7, update CLK_CFG_UPDATE 0x004 bit 4;
 *     mfgcfg MFG_CG_CLR 0x008 bit 0 (BG3D), only once MFG is powered ("mfg register would cause hang").
 *   PMIC (MT6358, Linux's include/linux/mfd/mt6358/registers.h and mt6358-regulator.c): BUCK_VGPU_CON0
 *     0x1508 bit 0 enable, ELR0 0x1526 [6:0] vsel, DBG0 0x151e [6:0] what it runs at, DBG1 0x1520 bit 0
 *     on; LDO_VSRAM_GPU_CON0 0x1bc8 bit 0 enable, VSRAM_CON3 0x1bf4 [6:0] vsel, DBG0 0x1be2 [14:8];
 *     both 500 mV + 6.25 mV a step.
 * The Mali registers are Arm's (Linux panfrost's panfrost-regs.h): GPU_ID 0x000, L2_FEATURES 0x004,
 * CORE_FEATURES 0x008, TILER_FEATURES 0x00c, MEM_FEATURES 0x010, MMU_FEATURES 0x014, AS_PRESENT 0x018,
 * JS_PRESENT 0x01c, GPU_IRQ_RAWSTAT 0x020, GPU_STATUS 0x034, THREAD_MAX_THREADS 0x0a0, SHADER_PRESENT 0x100,
 * TILER_PRESENT 0x110, L2_PRESENT 0x120, SHADER_READY 0x140, TILER_READY 0x150, L2_READY 0x160,
 * SHADER_PWRON 0x180, TILER_PWRON 0x190, L2_PWRON 0x1a0.
 *
 * f22_gpu=1: read only. Log the rails, the clock mux and the power domains as LK left them.
 * f22_gpu=2: also power the GPU up at 26 MHz (mfg_sel = clk26m: no PLL is touched): the rails, if off,
 *   at VSRAM_GPU 0.9 V then VGPU 0.8 V; the four domains; the BG3D clock gate. Then read the Mali's ID and
 *   feature registers and switch on its L2 cache, tiler and shader cores, waiting for each READY.
 *   Every wait is bounded; the GPU's own registers are read only after every domain acknowledged.
 * f22_gpu=3 (milestone 2): also soft-reset the GPU, give address space 0 a page table, run a chain of two
 *   WRITE_VALUE jobs on job slot 1 with completion by interrupt, then one job that writes outside the table,
 *   to see the MMU fault arrive by interrupt, unmap the address space as panfrost does with a fault it cannot
 *   serve, and see the job's failure arrive by interrupt too (see mali_jobs()).
 * f22_gpu_mhz=N (milestone 3, with f22_gpu=3): before the fault test, move the GPU from clk26m to its own PLL,
 *   stepping through the OPP table's 299, 586 and 850 MHz up to N, each measured and checked (see clock_steps()).
 * f22_gpu=4 (milestone 4): bring the GPU up (reset, configuration, cores, interrupts, f22_gpu_mhz's clock), keep it
 *   on, and offer it to programs through the IOKit service RedwoodF22GPU (iokit/Kernel/RedwoodRedwoodF22GPU.cpp), which speaks
 *   Linux panfrost's requests. This file is the engine under it: the GPU's page table, submission, fences.
 * The GPU is left as it is on return: the return is a warm reset, and Android powers the GPU itself.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void redwood_pwrap_lock(void);
extern void redwood_pwrap_unlock(void);
void redwood_f22_gpu_init(void);

static vm_offset_t pwrap, spm, topck, infra, mfgcfg, mali, apmixed;
static uint32_t gpu_state[32];          /* kern.redwood.f22.gpu: what the probe found (see gpu_record) */

static inline uint32_t rd(vm_offset_t base, uint32_t at) { return *(volatile uint32_t *)(base + at); }
static inline void wr(vm_offset_t base, uint32_t at, uint32_t v) {
    *(volatile uint32_t *)(base + at) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static inline void gpu_set(vm_offset_t b, uint32_t at, uint32_t m) { wr(b, at, rd(b, at) | m); }
static inline void gpu_clr(vm_offset_t b, uint32_t at, uint32_t m) { wr(b, at, rd(b, at) & ~m); }

/* --- PMIC, as redwood_f22_touch.c reaches it (WACS2 of the wrapper at 0x1000d000) --- */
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
#define VGPU_CON0 0x1508u
#define VGPU_DBG0 0x151eu
#define VGPU_DBG1 0x1520u
#define VGPU_ELR0 0x1526u
#define VSRAM_GPU_CON0 0x1bc8u
#define VSRAM_GPU_DBG0 0x1be2u
#define VSRAM_GPU_DBG1 0x1be4u
#define VSRAM_CON3 0x1bf4u
#define UV(sel) (500000u + 6250u * (uint32_t)(sel))
#define SEL(uv) ((uint16_t)(((uv) - 500000u) / 6250u))

struct rails { uint16_t vgpu_en, vgpu_sel, vgpu_da, vgpu_on, vsram_en, vsram_sel, vsram_da, vsram_on; int ok; };
static struct rails rails_read(void) {
    struct rails r = {0};
    r.ok = pmic_read(VGPU_CON0, &r.vgpu_en) && pmic_read(VGPU_ELR0, &r.vgpu_sel) && pmic_read(VGPU_DBG0, &r.vgpu_da) &&
        pmic_read(VGPU_DBG1, &r.vgpu_on) && pmic_read(VSRAM_GPU_CON0, &r.vsram_en) && pmic_read(VSRAM_CON3, &r.vsram_sel) &&
        pmic_read(VSRAM_GPU_DBG0, &r.vsram_da) && pmic_read(VSRAM_GPU_DBG1, &r.vsram_on);
    return r;
}
static void rails_log(const char *when, struct rails r) {
    printf("f22gpu: rails %s (read %s): VGPU en %#x sel %#x (%u uV) runs %#x (%u uV) on %#x; "
        "VSRAM_GPU en %#x sel %#x (%u uV) runs %#x (%u uV) on %#x\n", when, r.ok ? "ok" : "FAILED",
        r.vgpu_en, r.vgpu_sel & 0x7f, UV(r.vgpu_sel & 0x7f), r.vgpu_da & 0x7f, UV(r.vgpu_da & 0x7f), r.vgpu_on,
        r.vsram_en, r.vsram_sel & 0x7f, UV(r.vsram_sel & 0x7f), (r.vsram_da >> 8) & 0x7f, UV((r.vsram_da >> 8) & 0x7f),
        r.vsram_on);
}

/* --- SPM power domains --- */
#define POWERON_CONFIG_EN 0x000u
#define PWR_STATUS 0x180u
#define PWR_STATUS_2ND 0x184u
#define PWR_RST_B (1u << 0)
#define PWR_ISO (1u << 1)
#define PWR_ON (1u << 2)
#define PWR_ON_2ND (1u << 3)
#define PWR_CLK_DIS (1u << 4)
#define SRAM_PDN (1u << 8)
#define SRAM_PDN_ACK (1u << 12)
struct domain { const char *name; uint32_t con, sta; bool sram; };
static const struct domain domains[] = {
    {"mfg_async", 0x334, 1u << 14, false},
    {"mfg",       0x338, 1u << 11, true},
    {"mfg_core0", 0x34c, 1u << 12, true},
    {"mfg_core1", 0x310, 1u << 13, true},
};
static void spm_log(const char *when) {
    printf("f22gpu: spm %s: status %#x/%#x async %#x mfg %#x core0 %#x core1 %#x; infra protect %#x sta1 %#x; "
        "clk_cfg_1 %#x\n", when, rd(spm, PWR_STATUS), rd(spm, PWR_STATUS_2ND), rd(spm, 0x334), rd(spm, 0x338),
        rd(spm, 0x34c), rd(spm, 0x310), rd(infra, 0x220), rd(infra, 0x228), rd(topck, 0x50));
}
static bool wait_bits(vm_offset_t b, uint32_t at, uint32_t mask, uint32_t want, unsigned us) {
    for (unsigned i = 0; i < us / 10; i++) { if ((rd(b, at) & mask) == want) return true; delay(10); }
    return (rd(b, at) & mask) == want;
}
static bool domain_on(const struct domain *d) {
    if ((rd(spm, PWR_STATUS) & d->sta) && (rd(spm, PWR_STATUS_2ND) & d->sta) && (rd(spm, d->con) & PWR_RST_B) &&
        !(rd(spm, d->con) & (PWR_ISO | PWR_CLK_DIS | (d->sram ? SRAM_PDN : 0)))) {
        printf("f22gpu: %s already on (con %#x)\n", d->name, rd(spm, d->con));
        return true;
    }
    gpu_set(spm, d->con, PWR_ON);
    gpu_set(spm, d->con, PWR_ON_2ND);
    bool acked = wait_bits(spm, PWR_STATUS, d->sta, d->sta, 10000) && wait_bits(spm, PWR_STATUS_2ND, d->sta, d->sta, 10000);
    if (!acked) {
        printf("f22gpu: %s: no power ack (con %#x status %#x/%#x): stopping\n", d->name, rd(spm, d->con),
            rd(spm, PWR_STATUS), rd(spm, PWR_STATUS_2ND));
        return false;
    }
    gpu_clr(spm, d->con, PWR_CLK_DIS);
    gpu_clr(spm, d->con, PWR_ISO);
    gpu_set(spm, d->con, PWR_RST_B);
    if (d->sram) {
        gpu_clr(spm, d->con, SRAM_PDN);
        if (!wait_bits(spm, d->con, SRAM_PDN_ACK, 0, 10000)) {
            printf("f22gpu: %s: SRAM ack still set (con %#x): stopping\n", d->name, rd(spm, d->con));
            return false;
        }
    }
    if (d->con == 0x338) {               /* MFG: release its bus protection, step 2 then step 1 */
        wr(infra, 0x2a4, (1u << 21) | (1u << 22));
        wr(infra, 0x2a4, 1u << 25);
        (void)wait_bits(infra, 0x228, (1u << 21) | (1u << 22) | (1u << 25), 0, 1000);
    }
    printf("f22gpu: %s on (con %#x status %#x/%#x)\n", d->name, rd(spm, d->con), rd(spm, PWR_STATUS),
        rd(spm, PWR_STATUS_2ND));
    return true;
}

/* --- the Mali --- */
static void mali_power(const char *what, uint32_t present_at, uint32_t ready_at, uint32_t pwron_at) {
    uint32_t present = rd(mali, present_at);
    if (!present) { printf("f22gpu: %s: none present\n", what); return; }
    wr(mali, pwron_at, present);
    bool ready = wait_bits(mali, ready_at, present, present, 20000);
    printf("f22gpu: %s present %#x: %s (ready %#x)\n", what, present, ready ? "READY" : "not ready",
        rd(mali, ready_at));
}
static void mali_probe(void) {
    static const struct { const char *name; uint32_t at; } regs[] = {
        {"GPU_ID", 0x000}, {"L2_FEATURES", 0x004}, {"CORE_FEATURES", 0x008}, {"TILER_FEATURES", 0x00c},
        {"MEM_FEATURES", 0x010}, {"MMU_FEATURES", 0x014}, {"AS_PRESENT", 0x018}, {"JS_PRESENT", 0x01c},
        {"GPU_IRQ_RAWSTAT", 0x020}, {"GPU_STATUS", 0x034}, {"THREAD_MAX_THREADS", 0x0a0},
        {"SHADER_PRESENT", 0x100}, {"TILER_PRESENT", 0x110}, {"L2_PRESENT", 0x120},
        {"SHADER_READY", 0x140}, {"TILER_READY", 0x150}, {"L2_READY", 0x160},
    };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        uint32_t v = rd(mali, regs[i].at);
        if (i + 8 < sizeof(gpu_state) / sizeof(gpu_state[0])) gpu_state[8 + i] = v;
        printf("f22gpu: mali %s = %#x\n", regs[i].name, v);
    }
    uint32_t id = rd(mali, 0x000);
    printf("f22gpu: GPU_ID %#x: arch %u.%u rev %u, product major %u, version r%up%u status %u%s\n", id,
        id >> 28, (id >> 24) & 15, (id >> 20) & 15, (id >> 16) & 15, (id >> 12) & 15, (id >> 4) & 255, id & 15,
        ((id >> 16) & 0xf00f) == 0x7002 ? " -- a Mali-G52" : "");   /* panfrost_model_cmp: 0x7402 & 0xf00f */
    mali_power("l2", 0x120, 0x160, 0x1a0);
    mali_power("tiler", 0x110, 0x150, 0x190);
    mali_power("shader", 0x100, 0x140, 0x180);
    gpu_state[1] = rd(mali, 0x140); gpu_state[2] = rd(mali, 0x150); gpu_state[3] = rd(mali, 0x160);
    printf("f22gpu: after power-on: GPU_STATUS %#x IRQ_RAWSTAT %#x\n", rd(mali, 0x034), rd(mali, 0x020));
}

/* --- milestone 2: an address space, jobs, interrupts ---------------------------------------------------------
 * Linux panfrost (drivers/gpu/drm/panfrost) is the reference for every register here, and Mesa's
 * src/panfrost/genxml/v7.xml for the job descriptors:
 *   - soft reset: GPU_INT_MASK 0, GPU_CMD 0x30 = 1, wait for RESET_COMPLETED (bit 8) in GPU_INT_RAWSTAT 0x20;
 *     then, for a G52 (hw_features_g52: IDVS_GROUP_SIZE, COHERENCY_REG), JM_CONFIG 0xf00 = 0xf << 16 and
 *     GPU_COHERENCY_ENABLE 0x304 = 31 (none: this phone's GPU is not cache-coherent with the CPUs);
 *   - the page table: panfrost's default for a G52 (no FORCE_AARCH64_PGTABLE quirk, as on MT8186) is io-pgtable's
 *     ARM_MALI_LPAE: always four levels of 4 KiB tables, a table entry `pa | 3`, a leaf at level 3 `pa | 1`
 *     (BLOCK, not PAGE) | attribute index 1 << 2 | HAP read 1 << 6 | write 2 << 6 | outer-shareable 2 << 8;
 *     TRANSTAB = level 0 | READ_INNER 4 | ADRMODE_TABLE 3; MEMATTR 0x888d88; TRANSCFG 0 (legacy);
 *   - enabling AS 0 (panfrost_mmu_enable): lock all (LOCKADDR 63), FLUSH_MEM (5), the three registers, UPDATE (1),
 *     each command after AS_STATUS's ACTIVE bit clears; AS n at 0x2400 + 0x40 n;
 *   - a job chain (panfrost_job_hw_submit): JS n at 0x1800 + 0x80 n: HEAD_NEXT 0x40, AFFINITY_NEXT 0x50 =
 *     SHADER_PRESENT, CONFIG_NEXT 0x58 = AS | THREAD_PRI(8) << 16 | flush clean+invalidate at start (3 << 8) and
 *     end (3 << 12), COMMAND_NEXT 0x60 = START; JOB_INT bits: slot n done = bit n, failed = bit 16 + n;
 *   - the job: a 64-byte "Job Header" (word 4: is-64-bit 1, type << 1 with Write value = 2, index << 16; words 6-7
 *     the next job) and at byte 32 the "Write Value Job Payload" (address, type: Immediate 32 = 6, Immediate 64 = 7,
 *     the value at byte 48). The GPU writes the header's word 0 back with the exception status (DONE = 1).
 * The interrupts: mali@13040000's GPU, MMU and JOB lines are SPIs 0x112, 0x113, 0x114 (INTIDs 306..308), level,
 * active low (flag 8). The GIC takes active-high lines only; MediaTek's sysirq (intpol-controller, 0xc53a650,
 * Linux's mtk-sysirq.c) inverts a line whose bit is set: word SPI / 32, bit SPI % 32.
 * Memory the GPU sees is one physical piece mapped write-combined for the CPU, as redwood_lx.c does. */
#include <vm/vm_kern.h>
#include <vm/memory_types.h>
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern uint64_t kvtophys(vm_offset_t va);
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_spi_mask(uint32_t intid);
extern uint64_t gic_v3_spi_count(uint32_t intid);

#define GMEM_SIZE (32 * 1024)            /* 8 GPU pages: L0..L3 tables, jobs, target */
#define GVA 0x1000000ull                 /* where the jobs and the target sit in the GPU's address space */
#define G_L0 0
#define G_JOBS 4
#define G_TARGET 5
static vm_offset_t gmem;
static uint64_t gmem_pa;
static volatile uint32_t irq_count[3], irq_seen[3], irq_spurious[3], mmu_fault[4];
static const uint32_t irq_stat[3] = {0x002c, 0x200c, 0x100c}, irq_clear[3] = {0x0024, 0x2004, 0x1004};
static const char *const irq_name[3] = {"gpu", "mmu", "job"};
#define SPI_GPU 0x112u

static inline volatile uint64_t *gpage(unsigned n) { return (volatile uint64_t *)(gmem + 4096u * n); }
static inline uint64_t gpage_pa(unsigned n) { return gmem_pa + 4096u * n; }

static bool engine_on;
static void engine_irq(unsigned which, uint32_t stat);
static void gpu_irq(void *context, uint32_t intid) {
    unsigned which = (unsigned)(uintptr_t)context;
    uint32_t stat = rd(mali, irq_stat[which]);
    irq_count[which]++;
    if (!stat) {                         /* a line held with nothing behind it: wrong polarity, so stop it */
        if (++irq_spurious[which] >= 64) gic_v3_spi_mask(intid);
        return;
    }
    if (engine_on) { engine_irq(which, stat); return; }
    if (which == 1) {
        mmu_fault[0] = rd(mali, 0x2400 + 0x1c);   /* AS 0 FAULTSTATUS, FAULTADDRESS lo/hi, STATUS */
        mmu_fault[1] = rd(mali, 0x2400 + 0x20);
        mmu_fault[2] = rd(mali, 0x2400 + 0x24);
        mmu_fault[3] = rd(mali, 0x2400 + 0x28);
    }
    irq_seen[which] |= stat;
    wr(mali, irq_clear[which], stat);
}

static bool as_wait(void) { return wait_bits(mali, 0x2400 + 0x28, 1u, 0, 100000); }
static void as_cmd(uint32_t cmd) { (void)as_wait(); wr(mali, 0x2400 + 0x18, cmd); }

static bool gmem_setup(void) {
    vm_offset_t cached = 0;
    if (kmem_alloc_contig(kernel_map, &cached, GMEM_SIZE, 0, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
        VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return false;
    gmem_pa = kvtophys(cached);
    for (vm_offset_t line = cached; line < cached + GMEM_SIZE; line += 64) __asm__ volatile("dc civac, %0" : : "r"(line));
    __asm__ volatile("dsb sy" ::: "memory");
    gmem = ml_io_map_unmappable(gmem_pa, GMEM_SIZE, VM_WIMG_WCOMB);
    if (!gmem) return false;
    for (unsigned i = 0; i < GMEM_SIZE / 8; i++) ((volatile uint64_t *)gmem)[i] = 0;
    /* GVA: level-0 index 0, level-1 index 0, level-2 index 8, level-3 index 0 (jobs) and 1 (target) */
    uint64_t leaf = 1ull | 1ull << 2 | 3ull << 6 | 2ull << 8;
    gpage(G_L0)[(GVA >> 39) & 511] = gpage_pa(1) | 3;
    gpage(1)[(GVA >> 30) & 511] = gpage_pa(2) | 3;
    gpage(2)[(GVA >> 21) & 511] = gpage_pa(3) | 3;
    gpage(3)[(GVA >> 12) & 511] = gpage_pa(G_JOBS) | leaf;
    gpage(3)[((GVA >> 12) + 1) & 511] = gpage_pa(G_TARGET) | leaf;
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}

/* one WRITE_VALUE job at byte `at` of the jobs page */
static void job_write_value(unsigned at, unsigned index, uint64_t next, uint64_t address, uint32_t type, uint64_t value) {
    volatile uint32_t *j = (volatile uint32_t *)(gmem + 4096u * G_JOBS + at);
    for (unsigned i = 0; i < 16; i++) j[i] = 0;
    j[4] = 1u | 2u << 1 | index << 16;
    j[6] = (uint32_t)next; j[7] = (uint32_t)(next >> 32);
    j[8] = (uint32_t)address; j[9] = (uint32_t)(address >> 32);
    j[10] = type;
    j[12] = (uint32_t)value; j[13] = (uint32_t)(value >> 32);
}

static uint32_t job_run(uint64_t head, const char *what) {
    uint32_t before = irq_count[2];
    irq_seen[2] = 0; irq_seen[1] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    wr(mali, 0x1800 + 0x80 + 0x40, (uint32_t)head);
    wr(mali, 0x1800 + 0x80 + 0x44, (uint32_t)(head >> 32));
    wr(mali, 0x1800 + 0x80 + 0x50, rd(mali, 0x100));
    wr(mali, 0x1800 + 0x80 + 0x54, 0);
    wr(mali, 0x1800 + 0x80 + 0x58, 0u | 8u << 16 | 3u << 8 | 3u << 12);
    wr(mali, 0x1800 + 0x80 + 0x60, 1u);
    for (unsigned i = 0; i < 1000 && !irq_seen[2]; i++) delay(1000);
    uint32_t seen = irq_seen[2];
    printf("f22gpu: %s: %s, JOB_INT %#x (by interrupt: %u), raw now %#x, JS1_STATUS %#x, MMU_INT seen %#x\n", what,
        seen ? "finished" : "NO job interrupt in 1 s", seen, irq_count[2] - before, rd(mali, 0x1000),
        rd(mali, 0x1800 + 0x80 + 0x24), irq_seen[1]);
    return seen;
}

/* The chain of two WRITE_VALUE jobs, checked word for word. */
static bool chain_test(void) {
    volatile uint32_t *target = (volatile uint32_t *)(gmem + 4096u * G_TARGET);
    volatile uint32_t *jobs = (volatile uint32_t *)(gmem + 4096u * G_JOBS);
    for (unsigned i = 0; i < 8; i++) target[i] = 0xdeadbeefu;
    job_write_value(0, 1, GVA + 64, GVA + 0x1000, 6, 0xc0ffee52u);
    job_write_value(64, 2, 0, GVA + 0x1008, 7, 0x0123456789abcdefull);
    uint32_t seen = job_run(GVA, "chain of two WRITE_VALUE jobs");
    printf("f22gpu: target %08x %08x %08x %08x %08x (want c0ffee52 deadbeef 89abcdef 01234567 deadbeef); "
        "job status words %#x %#x\n", target[0], target[1], target[2], target[3], target[4], jobs[0], jobs[16]);
    bool ok = seen == 2u && target[0] == 0xc0ffee52u && target[1] == 0xdeadbeefu && target[2] == 0x89abcdefu &&
        target[3] == 0x01234567u && target[4] == 0xdeadbeefu;
    printf("f22gpu: JOBS %s\n", ok ? "RAN: the GPU wrote both values through its MMU" : "did not run as expected");
    gpu_state[25] = seen; gpu_state[26] = target[0]; gpu_state[27] = target[2]; gpu_state[28] = target[3];
    return ok;
}

/* --- milestone 3: the GPU's own PLL ---------------------------------------------------------------------------
 * MediaTek's MT6768 gpufreq (merlin-r-oss drivers/misc/mediatek/base/power/mt6768/mtk_gpufreq_core.[ch]):
 *   MFGPLL at apmixed 0x1000c000 + 0x248 (CON0, enable bit 0), CON1 0x24c = 0x80000000 (PCW change) |
 *   post divider << 24 (/1 /2 /4 /8 /16 = 0..4) | DDS [21:0], CON3 0x254 the power (PWR_ON bit 0, ISO_EN bit 1:
 *   Linux's clk-pll.c mtk_pll_prepare: PWR_ON, 1 us, ISO off, 1 us, enable, 20 us);
 *   f = 26 MHz * DDS / 2^14 / 2^post; post /4 from 375 to 950 MHz, /8 below, /2 above;
 *   DDS = ((kHz / 100 * 2^post) << 14) / 26 + 5) / 10;
 *   a change of post divider is made "parked": mfg_sel to syspll_d3 (2), write CON1, 20 us, back to mfgpll (1).
 *   The OPP table (SEG_GPU_DVFS_*): 850 MHz at 0.800 V, 586 MHz at 0.700 V, 299 MHz at 0.6xx V (VSRAM 0.9 V at
 *   0.8 V). LK leaves VGPU at 0.800 V, so every step here is at or under the table's voltage for it.
 * Each step is measured, not assumed: GPU_CMD CYCLE_COUNT_START (5), then GPU_CYCLE_COUNT 0x90/0x94 over 20 ms of
 * the CPU's clock; and the job chain is run again at that clock. f22_gpu_mhz=N (with f22_gpu=3) steps to every
 * table point up to N (at most 850) and stays at the last one that passed. */
static uint32_t gpu_measure_mhz(void) {
    uint64_t c0, c1, t0, t1, ns;
    wr(mali, 0x030, 5u);
    delay(100);
    t0 = mach_absolute_time(); c0 = rd(mali, 0x90) | (uint64_t)rd(mali, 0x94) << 32;
    delay(20000);
    t1 = mach_absolute_time(); c1 = rd(mali, 0x90) | (uint64_t)rd(mali, 0x94) << 32;
    absolutetime_to_nanoseconds(t1 - t0, &ns);
    wr(mali, 0x030, 6u);
    return ns ? (uint32_t)((c1 - c0) * 1000ull / ns) : 0;
}
static void mfg_sel(uint32_t parent) {
    wr(topck, 0x58, 0x83u);              /* CLK_CFG_1_CLR: mfg_sel and its PDN */
    if (parent) wr(topck, 0x54, parent);  /* CLK_CFG_1_SET */
    wr(topck, 0x004, 1u << 4);           /* CLK_CFG_UPDATE: mfg_sel */
    delay(10);
}
static void mfgpll_log(const char *when) {
    uint32_t con1 = rd(apmixed, 0x24c), dds = con1 & 0x3fffff, post = (con1 >> 24) & 7;
    printf("f22gpu: mfgpll %s: con0 %#x con1 %#x con2 %#x con3 %#x -> %llu kHz; mfg_sel %u\n", when,
        rd(apmixed, 0x248), con1, rd(apmixed, 0x250), rd(apmixed, 0x254),
        (26000ull * dds >> 14) >> post, rd(topck, 0x50) & 3);
}
static void mfgpll_set(uint32_t khz) {
    uint32_t post = khz > 950000 ? 1 : khz < 375000 ? 3 : 2;
    uint32_t dds = ((((khz / 100) << post) << 14) / 26 + 5) / 10;
    mfg_sel(2);                          /* park on syspll_d3 */
    if (!(rd(apmixed, 0x248) & 1)) {
        gpu_set(apmixed, 0x254, 1u); delay(1);
        gpu_clr(apmixed, 0x254, 2u); delay(1);
        wr(apmixed, 0x24c, 0x80000000u | post << 24 | dds);
        gpu_set(apmixed, 0x248, 1u);
    } else {
        wr(apmixed, 0x24c, 0x80000000u | post << 24 | dds);
    }
    delay(20);
    mfg_sel(1);                          /* mfgpll */
}
static bool clock_steps(uint32_t max_mhz) {
    static const uint32_t steps[] = {299000, 586000, 850000};
    uint32_t last = 26;
    mfgpll_log("before");
    printf("f22gpu: clock 26 MHz (clk26m): measured %u MHz\n", gpu_measure_mhz());
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (steps[i] / 1000 > max_mhz || steps[i] > 850000) break;
        mfgpll_set(steps[i]);
        mfgpll_log("set");
        uint32_t measured = gpu_measure_mhz();
        printf("f22gpu: clock %u MHz (mfgpll): measured %u MHz\n", steps[i] / 1000, measured);
        if (measured < steps[i] / 1000 * 95 / 100 || measured > steps[i] / 1000 * 105 / 100 || !chain_test()) {
            printf("f22gpu: clock step %u MHz FAILED: back to 26 MHz\n", steps[i] / 1000);
            mfg_sel(0);
            return false;
        }
        last = measured;
        gpu_state[24] = measured;
    }
    printf("f22gpu: CLOCK: the GPU runs from mfgpll at %u MHz\n", last);
    return true;
}

static void mali_jobs(void) {
    /* Soft reset, then the G52's configuration and the cores again. */
    wr(mali, 0x028, 0); wr(mali, 0x024, 1u << 8);
    wr(mali, 0x030, 1u);
    bool reset = wait_bits(mali, 0x020, 1u << 8, 1u << 8, 10000);
    printf("f22gpu: soft reset %s (raw %#x)\n", reset ? "completed" : "TIMED OUT", rd(mali, 0x020));
    if (!reset) return;
    wr(mali, 0x024, 0xffffffffu);
    wr(mali, 0xf00, 0xfu << 16);
    wr(mali, 0x304, 31u);
    mali_power("l2", 0x120, 0x160, 0x1a0);
    mali_power("tiler", 0x110, 0x150, 0x190);
    mali_power("shader", 0x100, 0x140, 0x180);

    if (!gmem_setup()) { printf("f22gpu: no memory for the GPU\n"); return; }
    printf("f22gpu: GPU memory %#llx, page table at %#llx\n", gmem_pa, gpage_pa(G_L0));

    /* Interrupts: polarity, then each line attached with the GPU's own mask still 0. */
    vm_offset_t sysirq = ml_io_map(0xc53a000, 0x1000);
    if (sysirq) {
        uint32_t at = 0x650 + (SPI_GPU / 32) * 4, before = rd(sysirq, at);
        wr(sysirq, at, before | 7u << (SPI_GPU % 32));
        printf("f22gpu: sysirq %#x: %#x -> %#x\n", 0xc53a650 + (SPI_GPU / 32) * 4, before, rd(sysirq, at));
    }
    wr(mali, 0x028, 0); wr(mali, 0x2008, 0); wr(mali, 0x1008, 0);
    wr(mali, 0x024, 0xffffffffu); wr(mali, 0x2004, 0xffffffffu); wr(mali, 0x1004, 0xffffffffu);
    for (unsigned i = 0; i < 3; i++) {
        kern_return_t kr = gic_v3_spi_attach(32 + SPI_GPU + i, false, gpu_irq, (void *)(uintptr_t)i);
        printf("f22gpu: %s interrupt (INTID %u) attach %d\n", irq_name[i], 32 + SPI_GPU + i, kr);
    }
    delay(10000);
    printf("f22gpu: idle lines: interrupts gpu %u mmu %u job %u (spurious %u %u %u)\n", irq_count[0], irq_count[1],
        irq_count[2], irq_spurious[0], irq_spurious[1], irq_spurious[2]);
    wr(mali, 0x028, 1u | 1u << 7);                       /* GPU: FAULT, MULTIPLE_FAULT */
    wr(mali, 0x2008, 0x00010001u);                       /* MMU: AS 0 fault and error */
    wr(mali, 0x1008, 0x00070007u);                       /* JOB: slots 0..2 done and failed */

    /* Address space 0. */
    wr(mali, 0x2400 + 0x10, 63); wr(mali, 0x2400 + 0x14, 0);
    as_cmd(2); as_cmd(5); (void)as_wait();
    uint64_t transtab = gpage_pa(G_L0) | 4u | 3u;
    wr(mali, 0x2400 + 0x00, (uint32_t)transtab); wr(mali, 0x2400 + 0x04, (uint32_t)(transtab >> 32));
    wr(mali, 0x2400 + 0x08, 0x888d88u); wr(mali, 0x2400 + 0x0c, 0);
    wr(mali, 0x2400 + 0x30, 0); wr(mali, 0x2400 + 0x34, 0);
    as_cmd(1);
    printf("f22gpu: AS0 %s: transtab %#x memattr %#x status %#x\n", as_wait() ? "updated" : "STUCK",
        rd(mali, 0x2400), rd(mali, 0x2408), rd(mali, 0x2428));

    /* Two jobs in one chain. */
    bool ok = chain_test();
    volatile uint32_t *jobs = (volatile uint32_t *)(gmem + 4096u * G_JOBS);
    uint32_t mhz = 0;
    if (ok && PE_parse_boot_argn("f22_gpu_mhz", &mhz, sizeof(mhz)) && mhz) ok = clock_steps(mhz);

    /* A job that writes outside the page table: an MMU fault, then the job's failure. */
    if (ok) {
        job_write_value(128, 1, 0, GVA + 0x100000, 6, 0x5a5a5a5au);
        uint32_t fault = job_run(GVA + 128, "job writing to an unmapped address");
        for (unsigned i = 0; i < 100 && !irq_seen[1]; i++) delay(1000);
        printf("f22gpu: fault: MMU_INT seen %#x, AS0 FAULTSTATUS %#x address %#x%08x status %#x; job status word %#x\n",
            irq_seen[1], mmu_fault[0], mmu_fault[2], mmu_fault[1], mmu_fault[3], jobs[32]);
        /* The GPU holds the faulting job (JS_STATUS 8, active) until the fault is dealt with. As panfrost
         * does with a fault it cannot serve (panfrost_mmu_disable), the address space is unmapped: lock all,
         * FLUSH_MEM, TRANSTAB and MEMATTR 0, TRANSCFG ADRMODE_UNMAPPED (1), UPDATE. The job then fails. */
        irq_seen[2] = 0;
        uint32_t jobs_before = irq_count[2];
        wr(mali, 0x2400 + 0x10, 63); wr(mali, 0x2400 + 0x14, 0);
        as_cmd(2); as_cmd(5); (void)as_wait();
        wr(mali, 0x2400 + 0x00, 0); wr(mali, 0x2400 + 0x04, 0);
        wr(mali, 0x2400 + 0x08, 0); wr(mali, 0x2400 + 0x0c, 0);
        wr(mali, 0x2400 + 0x30, 1); wr(mali, 0x2400 + 0x34, 0);
        as_cmd(1); (void)as_wait();
        for (unsigned i = 0; i < 1000 && !irq_seen[2]; i++) delay(1000);
        printf("f22gpu: AS0 unmapped: JOB_INT %#x (by interrupt: %u), JS1_STATUS %#x, job status word %#x\n",
            irq_seen[2], irq_count[2] - jobs_before, rd(mali, 0x1800 + 0x80 + 0x24), jobs[32]);
        gpu_state[29] = fault | irq_seen[2]; gpu_state[30] = irq_seen[1]; gpu_state[31] = mmu_fault[0];
    }
    printf("f22gpu: interrupts gpu %u mmu %u job %u (spurious %u %u %u; GIC counted %llu %llu %llu)\n", irq_count[0],
        irq_count[1], irq_count[2], irq_spurious[0], irq_spurious[1], irq_spurious[2],
        gic_v3_spi_count(32 + SPI_GPU), gic_v3_spi_count(33 + SPI_GPU), gic_v3_spi_count(34 + SPI_GPU));
    /* Quiet: the GPU raises nothing more; the lines stay attached to this handler. */
    wr(mali, 0x028, 0); wr(mali, 0x2008, 0); wr(mali, 0x1008, 0);
}

/* --- milestone 4: the engine under RedwoodF22GPU -------------------------------------------------------------------
 * The page table is the same Mali LPAE format as milestone 2's, now built as buffers come and go: level 0 and 1
 * one table each, level 2 one table per GiB of the 4 GiB the GPU's addresses are given out from (panfrost's
 * drm_mm range, 32 MiB to 4 GiB), level 3 one per 2 MiB, made when first needed. Table pages are carved four to
 * a 16 KiB kernel page and mapped write-combined, so the GPU's walker reads what was written. After a change the
 * range is flushed from the GPU's TLBs: LOCKADDR, then FLUSH_PT (4), as panfrost's mmu_hw_do_operation.
 * Submission: one job chain in flight per job slot (fragment jobs on JS 0, the rest on JS 1, as panfrost's
 * panfrost_job_get_slot); a submission waits for its slot to be free. A fence is a sequence number; it is done
 * when it was issued and is no longer in a slot. The JOB interrupt frees the slot; a failed chain's exception
 * status is kept. An MMU fault is ended as milestone 2 showed: the address space is unmapped (the chain then
 * fails), and set up again before the next submission. Known limits, for now: addresses are not reused once
 * given back (the 4 GiB run out after that much has been made), one address space for every program, no
 * recovery from a GPU that stops answering beyond a hard stop of the slot. */
#define ENGINE_VA_START (32ull << 20)
#define ENGINE_VA_END (4ull << 30)
static LCK_GRP_DECLARE(engine_group, "redwood-f22gpu");
static LCK_MTX_DECLARE(engine_mutex, &engine_group);
static vm_offset_t pt_chunk;              /* the 16 KiB page table pages are being carved from */
static uint64_t pt_chunk_pa;
static unsigned pt_chunk_used = 4;
static volatile uint64_t *pt_l0, *pt_l1, *pt_l2[4], *pt_l3[2048];
static uint64_t pt_l0_pa;
static uint64_t va_next = ENGINE_VA_START;
static volatile uint32_t slot_fence[2], slot_status[2], slot_head_fail[2];
static volatile uint32_t last_fence, jobs_done, jobs_failed, mmu_faults, as_unmapped, fault_status, fault_addr_lo, fault_addr_hi;
static uint32_t engine_mhz;

static volatile uint64_t *pt_page(uint64_t *pa) {
    if (pt_chunk_used == 4) {
        vm_offset_t cached = 0;
        if (kmem_alloc_contig(kernel_map, &cached, 16384, 0, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
            VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return NULL;
        pt_chunk_pa = kvtophys(cached);
        for (vm_offset_t line = cached; line < cached + 16384; line += 64) __asm__ volatile("dc civac, %0" : : "r"(line));
        __asm__ volatile("dsb sy" ::: "memory");
        pt_chunk = ml_io_map_unmappable(pt_chunk_pa, 16384, VM_WIMG_WCOMB);
        if (!pt_chunk) return NULL;
        for (unsigned i = 0; i < 2048; i++) ((volatile uint64_t *)pt_chunk)[i] = 0;
        pt_chunk_used = 0;
    }
    *pa = pt_chunk_pa + 4096u * pt_chunk_used;
    return (volatile uint64_t *)(pt_chunk + 4096u * pt_chunk_used++);
}

static void as_enable(void) {
    wr(mali, 0x2400 + 0x10, 63); wr(mali, 0x2400 + 0x14, 0);
    as_cmd(2); as_cmd(5); (void)as_wait();
    uint64_t transtab = pt_l0_pa | 4u | 3u;
    wr(mali, 0x2400 + 0x00, (uint32_t)transtab); wr(mali, 0x2400 + 0x04, (uint32_t)(transtab >> 32));
    wr(mali, 0x2400 + 0x08, 0x888d88u); wr(mali, 0x2400 + 0x0c, 0);
    wr(mali, 0x2400 + 0x30, 0); wr(mali, 0x2400 + 0x34, 0);
    as_cmd(1); (void)as_wait();
}
static void as_unmap_all(void) {          /* the fault's end (panfrost_mmu_disable) */
    wr(mali, 0x2400 + 0x10, 63); wr(mali, 0x2400 + 0x14, 0);
    as_cmd(2); as_cmd(5); (void)as_wait();
    wr(mali, 0x2400 + 0x00, 0); wr(mali, 0x2400 + 0x04, 0);
    wr(mali, 0x2400 + 0x08, 0); wr(mali, 0x2400 + 0x0c, 0);
    wr(mali, 0x2400 + 0x30, 1); wr(mali, 0x2400 + 0x34, 0);
    as_cmd(1);
}

static void engine_irq(unsigned which, uint32_t stat) {
    wr(mali, irq_clear[which], stat);
    if (which == 1) {
        fault_status = rd(mali, 0x2400 + 0x1c);
        fault_addr_lo = rd(mali, 0x2400 + 0x20);
        fault_addr_hi = rd(mali, 0x2400 + 0x24);
        mmu_faults++;
        as_unmap_all();
        as_unmapped = 1;
        return;
    }
    if (which != 2) return;
    for (unsigned s = 0; s < 2; s++) {
        if (!(stat & (1u << s | 1u << (16 + s)))) continue;
        if (stat & 1u << (16 + s)) {
            slot_status[s] = rd(mali, 0x1800 + 0x80 * s + 0x24);
            slot_head_fail[s] = rd(mali, 0x1800 + 0x80 * s + 0x00);
            wr(mali, 0x1800 + 0x80 * s + 0x60, 0);   /* JS_COMMAND_NEXT NOP */
            jobs_failed++;
        } else {
            jobs_done++;
        }
        slot_fence[s] = 0;
        thread_wakeup((event_t)&slot_fence[s]);
    }
    thread_wakeup((event_t)&last_fence);
}

bool f22_mali_ready(void);
bool f22_mali_ready(void) { return engine_on; }

bool f22_mali_param(uint32_t which, uint64_t *value);
bool f22_mali_param(uint32_t which, uint64_t *value) {
    /* drm_panfrost.h's DRM_PANFROST_PARAM_* in order, and the registers panfrost_gpu_init_features reads */
    static const uint16_t reg[] = {0, 0, 0x100, 0x110, 0x120, 0xe00, 0x018, 0x01c, 0x004, 0x008, 0x00c, 0x010, 0x014,
        0x0ac, 0x0a0, 0x0a4, 0x0a8, 0x300, 0x0b0, 0x0b4, 0x0b8, 0x0bc};
    if (!engine_on) return false;
    if (which == 0) { *value = rd(mali, 0) >> 16; return true; }
    if (which == 1) { *value = rd(mali, 0) & 0xffff; return true; }
    if (which < sizeof(reg) / sizeof(reg[0])) { *value = rd(mali, reg[which]); return true; }
    if (which >= 22 && which <= 37) { *value = which - 22 < 3 ? rd(mali, 0x0c0 + 4 * (which - 22)) : 0; return true; }
    if (which == 38) { *value = 1; return true; }                      /* NR_CORE_GROUPS: one L2 */
    if (which == 39) { *value = rd(mali, 0x310); return true; }        /* THREAD_TLS_ALLOC */
    if (which == 40) { *value = rd(mali, 0x04c); return true; }        /* AFBC_FEATURES */
    if (which == 44) { *value = 31; return true; }                     /* SELECTED_COHERENCY: none */
    return false;
}

uint64_t f22_mali_va_alloc(uint64_t size);
uint64_t f22_mali_va_alloc(uint64_t size) {
    uint64_t va;
    size = (size + 4095) & ~4095ull;
    lck_mtx_lock(&engine_mutex);
    va = va_next + size <= ENGINE_VA_END ? va_next : 0;
    if (va) va_next += size + 4096;          /* a page between buffers: an overrun faults instead of landing */
    lck_mtx_unlock(&engine_mutex);
    return va;
}

/* Enter one 4 KiB page; with engine_mutex held. */
static bool pt_enter(uint64_t va, uint64_t pa, bool noexec) {
    unsigned i2 = (unsigned)(va >> 30), i3 = (unsigned)(va >> 21);
    if (va < ENGINE_VA_START || va >= ENGINE_VA_END) return false;
    if (!pt_l3[i3]) {
        uint64_t l3pa;
        volatile uint64_t *l3 = pt_page(&l3pa);
        if (!l3) return false;
        pt_l3[i3] = l3;
        pt_l2[i2][(va >> 21) & 511] = l3pa | 3;
    }
    pt_l3[i3][(va >> 12) & 511] = pa | 1ull | 1ull << 2 | 3ull << 6 | 2ull << 8 | (noexec ? 3ull << 53 : 0);
    return true;
}
static void pt_flush(uint64_t va, uint64_t size) {
    uint64_t end = va + size, region;
    unsigned width = 15;
    __asm__ volatile("dsb sy" ::: "memory");
    while (width < 63 && ((va ^ (end - 1)) >> (width + 1))) width++;
    region = (va & ~((1ull << (width + 1)) - 1)) | width;
    wr(mali, 0x2400 + 0x10, (uint32_t)region); wr(mali, 0x2400 + 0x14, (uint32_t)(region >> 32));
    as_cmd(2); as_cmd(4); (void)as_wait();
}

/* Map `count` 4 KiB pages at va; pa(i) gives each one's physical address. */
bool f22_mali_map(uint64_t va, uint32_t count, uint64_t (*pa)(void *context, uint32_t page), void *context, bool noexec);
bool f22_mali_map(uint64_t va, uint32_t count, uint64_t (*pa)(void *context, uint32_t page), void *context, bool noexec) {
    bool ok = true;
    lck_mtx_lock(&engine_mutex);
    for (uint32_t i = 0; i < count && ok; i++) {
        uint64_t phys = pa(context, i);
        ok = phys != 0 && pt_enter(va + 4096ull * i, phys, noexec);
    }
    pt_flush(va, 4096ull * count);
    lck_mtx_unlock(&engine_mutex);
    return ok;
}
void f22_mali_unmap(uint64_t va, uint32_t count);
void f22_mali_unmap(uint64_t va, uint32_t count) {
    lck_mtx_lock(&engine_mutex);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t a = va + 4096ull * i;
        unsigned i3 = (unsigned)(a >> 21);
        if (a >= ENGINE_VA_START && a < ENGINE_VA_END && pt_l3[i3]) pt_l3[i3][(a >> 12) & 511] = 0;
    }
    pt_flush(va, 4096ull * count);
    lck_mtx_unlock(&engine_mutex);
}

bool f22_mali_done(uint32_t fence);
bool f22_mali_done(uint32_t fence) {
    return fence == 0 || ((int32_t)(last_fence - fence) >= 0 && slot_fence[0] != fence && slot_fence[1] != fence);
}

/* A job chain at GPU address jc; the fence, or 0 when the slot did not come free within a second. */
uint32_t f22_mali_submit(uint64_t jc, uint32_t requirements);
uint32_t f22_mali_submit(uint64_t jc, uint32_t requirements) {
    unsigned s = (requirements & 1u) ? 0 : 1;
    uint32_t fence = 0;
    uint64_t deadline;
    lck_mtx_lock(&engine_mutex);
    clock_interval_to_deadline(1000, NSEC_PER_MSEC, &deadline);
    while (slot_fence[s] && mach_absolute_time() < deadline) {
        assert_wait_deadline((event_t)&slot_fence[s], THREAD_UNINT, deadline);
        if (!slot_fence[s]) { clear_wait(current_thread(), THREAD_AWAKENED); break; }
        lck_mtx_unlock(&engine_mutex);
        thread_block(THREAD_CONTINUE_NULL);
        lck_mtx_lock(&engine_mutex);
    }
    if (!slot_fence[s]) {
        if (as_unmapped) { as_enable(); as_unmapped = 0; }
        fence = ++last_fence;
        if (!fence) fence = ++last_fence;
        slot_fence[s] = fence;
        __asm__ volatile("dsb sy" ::: "memory");
        wr(mali, 0x1800 + 0x80 * s + 0x40, (uint32_t)jc);
        wr(mali, 0x1800 + 0x80 * s + 0x44, (uint32_t)(jc >> 32));
        wr(mali, 0x1800 + 0x80 * s + 0x50, rd(mali, 0x100));
        wr(mali, 0x1800 + 0x80 * s + 0x54, 0);
        wr(mali, 0x1800 + 0x80 * s + 0x58, 0u | 8u << 16 | 3u << 8 | 3u << 12);
        wr(mali, 0x1800 + 0x80 * s + 0x60, 1u);
    }
    lck_mtx_unlock(&engine_mutex);
    return fence;
}

/* Wait for a fence until `deadline` (mach_absolute_time); true when it is done. */
bool f22_mali_wait(uint32_t fence, uint64_t deadline);
bool f22_mali_wait(uint32_t fence, uint64_t deadline) {
    while (!f22_mali_done(fence)) {
        if (mach_absolute_time() >= deadline) return false;
        assert_wait_deadline((event_t)&last_fence, THREAD_UNINT, deadline);
        if (f22_mali_done(fence)) { clear_wait(current_thread(), THREAD_AWAKENED); break; }
        thread_block(THREAD_CONTINUE_NULL);
    }
    return true;
}

/* What the engine has seen: [0] fences issued, [1] chains done, [2] failed, [3] MMU faults, [4] last fault
 * status, [5..6] its address, [7..8] JS0/JS1 status of the last failure, [9] the clock in MHz. */
void f22_mali_stats(uint32_t out[10]);
void f22_mali_stats(uint32_t out[10]) {
    out[0] = last_fence; out[1] = jobs_done; out[2] = jobs_failed; out[3] = mmu_faults; out[4] = fault_status;
    out[5] = fault_addr_lo; out[6] = fault_addr_hi; out[7] = slot_status[0]; out[8] = slot_status[1]; out[9] = engine_mhz;
}

extern void RedwoodF22GPUStart(void);
static void mali_engine_start(void) {
    /* As milestone 2: reset, the G52's configuration, the cores. */
    wr(mali, 0x028, 0); wr(mali, 0x024, 1u << 8);
    wr(mali, 0x030, 1u);
    if (!wait_bits(mali, 0x020, 1u << 8, 1u << 8, 10000)) { printf("f22gpu: engine: soft reset timed out\n"); return; }
    wr(mali, 0x024, 0xffffffffu);
    wr(mali, 0xf00, 0xfu << 16);
    wr(mali, 0x304, 31u);
    mali_power("l2", 0x120, 0x160, 0x1a0);
    mali_power("tiler", 0x110, 0x150, 0x190);
    mali_power("shader", 0x100, 0x140, 0x180);

    /* The clock: f22_gpu_mhz, else as LK leaves MFGPLL. */
    uint32_t mhz = 0;
    if (PE_parse_boot_argn("f22_gpu_mhz", &mhz, sizeof(mhz)) && mhz >= 299 && mhz <= 850) mfgpll_set(mhz * 1000);
    else mfg_sel(1);
    mfgpll_log("engine");
    engine_mhz = gpu_measure_mhz();

    /* The page table's fixed levels. */
    uint64_t pa;
    pt_l0 = pt_page(&pt_l0_pa);
    pt_l1 = pt_page(&pa);
    if (!pt_l0 || !pt_l1) { printf("f22gpu: engine: no memory for the page table\n"); return; }
    pt_l0[0] = pa | 3;
    for (unsigned i = 0; i < 4; i++) {
        uint64_t l2pa;
        pt_l2[i] = pt_page(&l2pa);
        if (!pt_l2[i]) { printf("f22gpu: engine: no memory for the page table\n"); return; }
        pt_l1[i] = l2pa | 3;
    }
    __asm__ volatile("dsb sy" ::: "memory");

    /* Interrupts, as milestone 2, now to the engine. */
    vm_offset_t sysirq = ml_io_map(0xc53a000, 0x1000);
    if (sysirq) wr(sysirq, 0x650 + (SPI_GPU / 32) * 4, rd(sysirq, 0x650 + (SPI_GPU / 32) * 4) | 7u << (SPI_GPU % 32));
    wr(mali, 0x028, 0); wr(mali, 0x2008, 0); wr(mali, 0x1008, 0);
    wr(mali, 0x024, 0xffffffffu); wr(mali, 0x2004, 0xffffffffu); wr(mali, 0x1004, 0xffffffffu);
    engine_on = true;
    for (unsigned i = 0; i < 3; i++) (void)gic_v3_spi_attach(32 + SPI_GPU + i, false, gpu_irq, (void *)(uintptr_t)i);
    as_enable();
    wr(mali, 0x028, 1u | 1u << 7);
    wr(mali, 0x2008, 0x00010001u);
    wr(mali, 0x1008, 0x00030003u);
    printf("f22gpu: ENGINE ON: %u MHz, page table at %#llx, GPU addresses %#llx..%#llx; starting RedwoodF22GPU\n", engine_mhz,
        pt_l0_pa, ENGINE_VA_START, ENGINE_VA_END);
    gpu_state[0] = 4;
    RedwoodF22GPUStart();
}

static bool f22_gpu_mode(uint32_t *mode) {
    DTEntry chosen;
    const void *value;
    unsigned length;
    return PE_parse_boot_argn("f22_gpu", mode, sizeof(*mode)) && (*mode >= 1 && *mode <= 4) &&
        SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
        SecureDTGetProperty(chosen, "darwin-board", &value, &length) == kSuccess &&
        length == sizeof("f22pro") && memcmp(value, "f22pro", sizeof("f22pro")) == 0;
}

void redwood_f22_gpu_init(void) {
    uint32_t mode = 0;
    if (!f22_gpu_mode(&mode)) return;
    pwrap = ml_io_map(0x1000d000, 0x1000);
    spm = ml_io_map(0x10006000, 0x1000);
    topck = ml_io_map(0x10000000, 0x1000);
    infra = ml_io_map(0x10001000, 0x1000);
    apmixed = ml_io_map(0x1000c000, 0x1000);
    if (!pwrap || !spm || !topck || !infra || !apmixed) { printf("f22gpu: cannot map the always-on blocks\n"); return; }
    gpu_state[0] = 1;
    struct rails r = rails_read();
    rails_log("as LK left them", r);
    spm_log("as LK left it");
    mfgpll_log("as LK left it");
    if (mode < 2) return;

    /* Rails: only if off, VSRAM first and above VGPU. */
    if (!r.ok) { printf("f22gpu: PMIC unreadable: stopping\n"); return; }
    if (!(r.vsram_en & 1)) {
        pmic_write(VSRAM_CON3, (uint16_t)((r.vsram_sel & ~0x7fu) | SEL(900000)));
        pmic_write(VSRAM_GPU_CON0, r.vsram_en | 1);
        delay(1000);
    }
    if (!(r.vgpu_en & 1)) {
        pmic_write(VGPU_ELR0, (uint16_t)((r.vgpu_sel & ~0x7fu) | SEL(800000)));
        pmic_write(VGPU_CON0, r.vgpu_en | 1);
        delay(1000);
    }
    r = rails_read();
    rails_log("now", r);
    if (!(r.vgpu_on & 1) || !(r.vsram_on & 1)) { printf("f22gpu: a GPU rail is not on: stopping\n"); return; }

    /* The GPU's clock: clk26m, ungated. */
    wr(topck, 0x58, 0x83u);              /* CLK_CFG_1_CLR: mfg_sel = 0 (clk26m), PDN off */
    wr(topck, 0x004, 1u << 4);           /* CLK_CFG_UPDATE: mfg_sel */
    delay(100);
    printf("f22gpu: mfg_sel: clk_cfg_1 %#x\n", rd(topck, 0x50));

    wr(spm, POWERON_CONFIG_EN, (0xb16u << 16) | 1u);
    for (unsigned i = 0; i < sizeof(domains) / sizeof(domains[0]); i++) if (!domain_on(&domains[i])) { spm_log("stopped"); return; }
    spm_log("powered");
    gpu_state[0] = 2;

    mfgcfg = ml_io_map(0x13000000, 0x1000);
    mali = ml_io_map(0x13040000, 0x4000);
    if (!mfgcfg || !mali) { printf("f22gpu: cannot map the GPU\n"); return; }
    wr(mfgcfg, 0x008, 1u);               /* MFG_CG_CLR: BG3D */
    delay(10);
    printf("f22gpu: mfg_cg %#x\n", rd(mfgcfg, 0x000));
    mali_probe();
    gpu_state[0] = 3;
    if (mode == 3) mali_jobs();
    if (mode == 4) mali_engine_start();
}

static int f22_gpu_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!gpu_state[0]) return ENXIO;
    return SYSCTL_OUT(req, gpu_state, sizeof(gpu_state));
}
SYSCTL_DECL(_kern_redwood_f22);
SYSCTL_PROC(_kern_redwood_f22, OID_AUTO, gpu, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, f22_gpu_sysctl, "S",
    "GPU probe (f22_gpu=1/2/3): stage, shader/tiler/L2 ready, Mali ID and feature registers");
