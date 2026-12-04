/* SPDX-License-Identifier: MIT
 * Step 4 of the F22 Pro's GPU bring-up: a program drives the Mali-G52 through the RedwoodF22GPU
 * service (kernel iokit/Kernel/RedwoodF22GPU.cpp), which speaks Linux panfrost's requests. Runs at boot with f22_gpu=4
 * and prints to the console:
 *   1. GET_PARAM: the GPU's id and cores;
 *   2. buffers: CREATE_BO, MMAP_BO and a mapping in this program, GET_BO_OFFSET;
 *   3. a chain of two WRITE_VALUE jobs written here, SUBMIT, WAIT_BO, the values the GPU wrote;
 *   4. 1000 submissions one after another, timed;
 *   5. a job that writes where nothing is mapped (it must fail with a fault), then a good job again;
 *   6. GEM_CLOSE of every buffer.
 * The last line says MALITEST PASS or MALITEST FAIL.
 */
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

struct submit { uint64_t jc, in_syncs; uint32_t in_sync_count, out_sync; uint64_t bo_handles;
	uint32_t bo_handle_count, requirements, jm_ctx_handle, pad; };
struct wait_bo { uint32_t handle, pad; int64_t timeout_ns; };
struct create_bo { uint32_t size, flags, handle, pad; uint64_t offset; };
struct mmap_bo { uint32_t handle, flags; uint64_t offset; };
struct get_param { uint32_t param, pad; uint64_t value; };
struct gem_close { uint32_t handle, pad; };
struct stats { uint32_t value[10]; };

/* Each line to the console and into the kernel's log (kern.redwood.say): launchd's chatter soon overwrites the
 * console's share of the saved log, the kernel's share keeps it. */
#include <stdarg.h>
static int say(const char *format, ...) {
	char line[512];
	va_list args;
	va_start(args, format);
	int n = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	fputs(line, stdout);
	fflush(stdout);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
	return n;
}
#define printf say

static io_connect_t gpu;
static int failures;

static kern_return_t call(uint32_t selector, void *request, size_t size) {
	size_t out = size;
	return IOConnectCallStructMethod(gpu, selector, request, size, request, &out);
}

static void check(bool ok, const char *what) {
	printf("malitest: %s: %s\n", ok ? "ok  " : "FAIL", what);
	fflush(stdout);
	if (!ok) failures++;
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }  /* WAIT_BO's clock */

struct bo { uint32_t handle; uint64_t gpu; volatile uint32_t *cpu; };

static bool make_bo(struct bo *b, uint32_t size, uint32_t flags) {
	struct create_bo c = { .size = size, .flags = flags };
	if (call(0x42, &c, sizeof(c)) != KERN_SUCCESS) return false;
	struct mmap_bo m = { .handle = c.handle };
	if (call(0x43, &m, sizeof(m)) != KERN_SUCCESS) return false;
	mach_vm_address_t address = 0;
	mach_vm_size_t length = 0;
	if (IOConnectMapMemory64(gpu, (uint32_t)m.offset, mach_task_self(), &address, &length, kIOMapAnywhere) != KERN_SUCCESS)
		return false;
	b->handle = c.handle; b->gpu = c.offset; b->cpu = (volatile uint32_t *)address;
	return length >= size;
}

/* A WRITE_VALUE job (Mesa's v7.xml "Job Header" and "Write Value Job"): 64 bytes at `at` in the job buffer. */
static void write_value(struct bo *jobs, unsigned at, unsigned index, uint64_t next, uint64_t address, uint32_t type,
    uint64_t value) {
	volatile uint32_t *j = jobs->cpu + at / 4;
	for (unsigned i = 0; i < 16; i++) j[i] = 0;
	j[4] = 1u | 2u << 1 | index << 16;
	j[6] = (uint32_t)next; j[7] = (uint32_t)(next >> 32);
	j[8] = (uint32_t)address; j[9] = (uint32_t)(address >> 32);
	j[10] = type;
	j[12] = (uint32_t)value; j[13] = (uint32_t)(value >> 32);
}

static kern_return_t run(struct bo *jobs, uint64_t head, uint32_t *handles, uint32_t count, int64_t timeout_ns) {
	__asm__ volatile("dsb sy" ::: "memory");
	struct submit s = { .jc = head, .bo_handles = (uint64_t)(uintptr_t)handles, .bo_handle_count = count };
	kern_return_t ret = call(0x40, &s, sizeof(s));
	if (ret != KERN_SUCCESS) return ret;
	struct wait_bo w = { .handle = jobs->handle, .timeout_ns = (int64_t)(now_ns() + (uint64_t)timeout_ns) };
	return call(0x41, &w, sizeof(w));
}

static void stats(const char *when) {
	struct stats s = { { 0 } };
	call(0x7d, &s, sizeof(s));
	printf("malitest: engine %s: last fence %u, done %u, failed %u, MMU faults %u (status %#x at %#x%08x), "
	    "slot status %#x %#x, %u MHz\n", when, s.value[0], s.value[1], s.value[2], s.value[3], s.value[4], s.value[6],
	    s.value[5], s.value[7], s.value[8], s.value[9]);
	fflush(stdout);
}

int main(void) {
	char args[2048] = ""; size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) || !strstr(args, "f22_gpu=4")) return 0;
	setvbuf(stdout, NULL, _IOLBF, 0);

	io_service_t service = 0;
	for (int i = 0; i < 50 && !service; i++) {
		service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("RedwoodF22GPU"));
		if (!service) usleep(100000);
	}
	check(service != 0, "the RedwoodF22GPU service is there");
	if (!service || IOServiceOpen(service, mach_task_self(), 0, &gpu) != KERN_SUCCESS) {
		check(false, "open RedwoodF22GPU");
		printf("malitest: MALITEST FAIL\n");
		return 1;
	}

	/* WAIT_BO's clock is CLOCK_UPTIME_RAW (the kernel's mach_absolute_time); CLOCK_MONOTONIC has been seen to differ */
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	printf("malitest: clocks: CLOCK_MONOTONIC %llu ns, CLOCK_UPTIME_RAW %llu ns, mach_continuous_time %llu, "
	    "mach_absolute_time %llu, timebase %u/%u\n", clock_gettime_nsec_np(CLOCK_MONOTONIC),
	    clock_gettime_nsec_np(CLOCK_UPTIME_RAW), mach_continuous_time(), mach_absolute_time(), tb.numer, tb.denom);

	/* 1 */
	static const struct { uint32_t param; const char *name; } params[] = {
		{ 0, "PROD_ID" }, { 1, "GPU_REVISION" }, { 2, "SHADER_PRESENT" }, { 3, "TILER_PRESENT" }, { 4, "L2_PRESENT" },
		{ 6, "AS_PRESENT" }, { 7, "JS_PRESENT" }, { 8, "L2_FEATURES" }, { 9, "CORE_FEATURES" }, { 10, "TILER_FEATURES" },
		{ 11, "MEM_FEATURES" }, { 12, "MMU_FEATURES" }, { 13, "THREAD_FEATURES" }, { 14, "MAX_THREADS" }, { 17, "COHERENCY_FEATURES" }, { 22, "JS_FEATURES0" }, { 40, "AFBC_FEATURES" },
	};
	uint64_t value[64] = { 0 };
	for (unsigned i = 0; i < sizeof(params) / sizeof(params[0]); i++) {
		struct get_param p = { .param = params[i].param };
		kern_return_t ret = call(0x44, &p, sizeof(p));
		value[params[i].param] = p.value;
		printf("malitest: param %-18s %#llx%s\n", params[i].name, p.value, ret ? " (refused)" : "");
	}
	check(value[0] == 0x7402 && value[2] == 0x3 && value[3] == 1 && value[4] == 1, "GET_PARAM: Mali-G52 with 2 cores");
	struct get_param bad = { .param = 1000 };
	check(call(0x44, &bad, sizeof(bad)) != KERN_SUCCESS, "GET_PARAM refuses an unknown parameter");

	/* 2 */
	struct bo jobs, target, big;
	check(make_bo(&jobs, 4096, 0), "a job buffer, mapped here");
	check(make_bo(&target, 4096, 1), "a target buffer (NOEXEC), mapped here");
	check(make_bo(&big, 1 << 20, 1), "a 1 MiB buffer, mapped here");
	struct mmap_bo nobody = { .handle = 999 };
	check(call(0x43, &nobody, sizeof(nobody)) != KERN_SUCCESS, "MMAP_BO refuses a handle nobody has");
	printf("malitest: GPU addresses: jobs %#llx, target %#llx, big %#llx\n", jobs.gpu, target.gpu, big.gpu);
	check(jobs.gpu >= (32ull << 20) && target.gpu > jobs.gpu && big.gpu > target.gpu, "the buffers have GPU addresses");
	struct mmap_bo o = { .handle = target.handle };
	check(call(0x45, &o, sizeof(o)) == KERN_SUCCESS && o.offset == target.gpu, "GET_BO_OFFSET");

	/* 3 */
	for (unsigned i = 0; i < 8; i++) target.cpu[i] = 0xdeadbeef;
	big.cpu[(1 << 18) - 1] = 0xdeadbeef;
	write_value(&jobs, 0, 1, jobs.gpu + 64, target.gpu, 6, 0xc0ffee52u);
	write_value(&jobs, 64, 2, jobs.gpu + 128, target.gpu + 8, 7, 0x0123456789abcdefull);
	write_value(&jobs, 128, 3, 0, big.gpu + (1 << 20) - 4, 6, 0x600df00du);
	uint32_t handles[3] = { jobs.handle, target.handle, big.handle };
	kern_return_t ret = run(&jobs, jobs.gpu, handles, 3, 1000000000);
	printf("malitest: chain: %#x; target %08x %08x %08x %08x %08x, end of big %08x; job status %#x %#x %#x\n", ret,
	    target.cpu[0], target.cpu[1], target.cpu[2], target.cpu[3], target.cpu[4], big.cpu[(1 << 18) - 1],
	    jobs.cpu[0], jobs.cpu[16], jobs.cpu[32]);
	check(ret == KERN_SUCCESS && target.cpu[0] == 0xc0ffee52u && target.cpu[1] == 0xdeadbeef &&
	    target.cpu[2] == 0x89abcdefu && target.cpu[3] == 0x01234567u && target.cpu[4] == 0xdeadbeef &&
	    big.cpu[(1 << 18) - 1] == 0x600df00du && jobs.cpu[0] == 1 && jobs.cpu[16] == 1 && jobs.cpu[32] == 1,
	    "a chain of three WRITE_VALUE jobs wrote into this program's buffers");
	stats("after the chain");

	/* 4 */
	unsigned good = 0;
	uint64_t start = now_ns();
	for (unsigned n = 0; n < 1000; n++) {
		write_value(&jobs, 0, 1, 0, target.gpu + 16, 6, n);
		if (run(&jobs, jobs.gpu, handles, 2, 1000000000) == KERN_SUCCESS && target.cpu[4] == n) good++;
	}
	uint64_t took = now_ns() - start;
	printf("malitest: 1000 submissions in %llu us (%llu us each), %u right\n", took / 1000, took / 1000000, good);
	check(good == 1000, "1000 submissions, each waited for");

	/* 5 */
	write_value(&jobs, 0, 1, 0, 0x100000, 6, 0xbad);    /* below every buffer: nothing is mapped there */
	ret = run(&jobs, jobs.gpu, handles, 1, 1000000000);
	printf("malitest: bad job: %#x, job status %#x\n", ret, jobs.cpu[0]);
	stats("after the bad job");
	struct stats s = { { 0 } };
	call(0x7d, &s, sizeof(s));
	check(ret == KERN_SUCCESS && s.value[3] >= 1 && s.value[2] >= 1 && (s.value[4] & 0xf8) == 0xc0 &&
	    s.value[5] == 0x100000, "a write where nothing is mapped faults, and the job ends");
	write_value(&jobs, 0, 1, 0, target.gpu + 20, 6, 0xa11600d);
	ret = run(&jobs, jobs.gpu, handles, 2, 1000000000);
	check(ret == KERN_SUCCESS && target.cpu[5] == 0xa11600du && jobs.cpu[0] == 1, "a good job after the fault");
	struct wait_bo poll = { .handle = jobs.handle, .timeout_ns = 0 };
	check(call(0x41, &poll, sizeof(poll)) == KERN_SUCCESS, "WAIT_BO without waiting, on a buffer the GPU is done with");

	/* 6 */
	for (unsigned i = 0; i < 3; i++) {
		struct gem_close c = { .handle = handles[i] };
		check(call(0x09, &c, sizeof(c)) == KERN_SUCCESS, "GEM_CLOSE");
	}
	struct gem_close again = { .handle = jobs.handle };
	check(call(0x09, &again, sizeof(again)) != KERN_SUCCESS, "GEM_CLOSE refuses a closed handle");
	stats("at the end");
	IOServiceClose(gpu);
	printf("malitest: MALITEST %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
