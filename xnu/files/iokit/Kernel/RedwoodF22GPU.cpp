/* SPDX-License-Identifier: APSL-2.0
 * RedwoodF22GPU: the F22 Pro's Mali-G52 for programs, as RedwoodGPU (RedwoodGPU.cpp) offers the redwood's Adreno.
 *
 * bsd/dev/redwood_f22_gpu.c (boot-arg f22_gpu=4) brings the GPU up, keeps it on and starts this service. A program
 * that opens it speaks the interface of Linux's panfrost driver (include/uapi/drm/panfrost_drm.h), the one Mesa's
 * panfrost knows: a request is a call of the user client whose selector is the request's DRM number
 * (DRM_COMMAND_BASE 0x40 + DRM_PANFROST_*, and 0x09 for DRM_IOCTL_GEM_CLOSE) and whose structure goes in and
 * comes back as it is. What Linux does with mmap() at MMAP_BO's offset is the client memory of the type that is
 * the buffer's handle (MMAP_BO's offset is the handle).
 *
 * What there is: GET_PARAM, CREATE_BO (zeroed, write-combined for the program as for the CPU's view in Linux,
 * entered page by page into the GPU's page table; NOEXEC honoured, HEAP refused), MMAP_BO, GET_BO_OFFSET, SUBMIT
 * (a job chain and the buffers it names; in_syncs and out_sync must be 0, there are no sync objects here),
 * WAIT_BO (timeout_ns an absolute time of mach_absolute_time in nanoseconds, a program's CLOCK_UPTIME_RAW: on this
 * port a program's CLOCK_MONOTONIC does not run with the kernel's clocks; 0 asks without waiting), MADVISE (always retained), GEM_CLOSE (waits up to a second for the GPU to be done
 * with the buffer). One of ours: 0x7d, what the engine has seen (f22_mali_stats()).
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <sys/systm.h>

extern "C" {
bool f22_mali_ready(void);
bool f22_mali_param(uint32_t which, uint64_t * value);
uint64_t f22_mali_va_alloc(uint64_t size);
bool f22_mali_map(uint64_t va, uint32_t count, uint64_t (*pa)(void * context, uint32_t page), void * context, bool noexec);
void f22_mali_unmap(uint64_t va, uint32_t count);
bool f22_mali_done(uint32_t fence);
uint32_t f22_mali_submit(uint64_t jc, uint32_t requirements);
bool f22_mali_wait(uint32_t fence, uint64_t deadline);
void f22_mali_stats(uint32_t out[10]);
void RedwoodF22GPUStart(void);
}

enum {
	kDrmGemClose            = 0x09,
	kPanfrostSubmit         = 0x40,
	kPanfrostWaitBo         = 0x41,
	kPanfrostCreateBo       = 0x42,
	kPanfrostMmapBo         = 0x43,
	kPanfrostGetParam       = 0x44,
	kPanfrostGetBoOffset    = 0x45,
	kPanfrostMadvise        = 0x48,
	kF22Stats               = 0x7d,         /* ours */
};

struct drm_panfrost_submit {
	uint64_t jc, in_syncs;
	uint32_t in_sync_count, out_sync;
	uint64_t bo_handles;
	uint32_t bo_handle_count, requirements, jm_ctx_handle, pad;
};
struct drm_panfrost_wait_bo {
	uint32_t handle, pad;
	int64_t timeout_ns;
};
struct drm_panfrost_create_bo {
	uint32_t size, flags, handle, pad;
	uint64_t offset;
};
struct drm_panfrost_mmap_bo {
	uint32_t handle, flags;
	uint64_t offset;
};
struct drm_panfrost_get_param {
	uint32_t param, pad;
	uint64_t value;
};
struct drm_panfrost_get_bo_offset {
	uint32_t handle, pad;
	uint64_t offset;
};
struct drm_panfrost_madvise {
	uint32_t handle, madv, retained;
};
struct drm_gem_close {
	uint32_t handle, pad;
};
struct f22_stats {
	uint32_t value[10];
};
#define PANFROST_BO_NOEXEC      1
#define PANFROST_BO_HEAP        2
#define F22_BUFFERS             1024
#define F22_BUFFER_MAX          (256ull << 20)
#define F22_SUBMIT_BOS          256

static IOLock * gF22Lock;

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class RedwoodF22GPU : public IOService
{
	OSDeclareDefaultStructors(RedwoodF22GPU);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(RedwoodF22GPU, IOService);

bool
RedwoodF22GPU::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "RedwoodF22GPUUserClient");
	setName("RedwoodF22GPU");
	registerService();
	return true;
}

void
RedwoodF22GPUStart(void)
{
	IOService * provider = IOService::getPlatform();
	RedwoodF22GPU * gpu;

	gF22Lock = IOLockAlloc();
	gpu = OSTypeAlloc(RedwoodF22GPU);
	if (gF22Lock == NULL || gpu == NULL || provider == NULL || !gpu->init() || !gpu->attach(provider)) {
		OSSafeReleaseNULL(gpu);
		IOLog("RedwoodF22GPU: cannot create the service\n");
		return;
	}
	if (!gpu->start(provider)) {
		gpu->detach(provider);
		IOLog("RedwoodF22GPU: the service did not start\n");
	}
	gpu->release();
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct f22_buffer {
	IOBufferMemoryDescriptor *      memory;         /* NULL: this handle is free */
	uint64_t                        address;        /* the GPU's for it */
	uint64_t                        size;
	uint32_t                        fence;          /* the last submission that names it (0: none has) */
};

static uint64_t
pagePhysical(void * context, uint32_t page)
{
	IOBufferMemoryDescriptor * memory = (IOBufferMemoryDescriptor *) context;
	IOByteCount length = 0;

	return memory->getPhysicalSegment(4096ull * page, &length, kIOMemoryMapperNone);
}

class RedwoodF22GPUUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(RedwoodF22GPUUserClient);

	struct f22_buffer *     fBuffers;               /* handle n is fBuffers[n - 1] */
	uint32_t                fNext;

	struct f22_buffer * buffer(uint32_t handle);
	void freeBuffer(struct f22_buffer * b);
	IOReturn createBo(struct drm_panfrost_create_bo * request);
	IOReturn submit(struct drm_panfrost_submit * request);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(RedwoodF22GPUUserClient, IOUserClient);

bool
RedwoodF22GPUUserClient::start(IOService * provider)
{
	if (!f22_mali_ready() || !IOUserClient::start(provider)) {
		return false;
	}
	fBuffers = IONewZero(struct f22_buffer, F22_BUFFERS);
	return fBuffers != NULL;
}

struct f22_buffer *
RedwoodF22GPUUserClient::buffer(uint32_t handle)
{
	if (fBuffers == NULL || handle == 0 || handle > F22_BUFFERS || fBuffers[handle - 1].memory == NULL) {
		return NULL;
	}
	return &fBuffers[handle - 1];
}

/* With the lock held. A buffer the GPU may still be writing stays its memory's, for good: it is not given back. */
void
RedwoodF22GPUUserClient::freeBuffer(struct f22_buffer * b)
{
	uint64_t deadline;

	clock_interval_to_deadline(1000, kMillisecondScale, &deadline);
	if (b->fence != 0 && !f22_mali_wait(b->fence, deadline)) {
		IOLog("RedwoodF22GPU: the GPU is not done with a buffer of %llu bytes: it stays the GPU's\n", b->size);
		b->memory->retain();
	} else {
		f22_mali_unmap(b->address, (uint32_t) (b->size / 4096));
	}
	b->memory->release();
	bzero(b, sizeof(*b));
}

IOReturn
RedwoodF22GPUUserClient::createBo(struct drm_panfrost_create_bo * request)
{
	uint64_t size = round_page_64(request->size);
	IOBufferMemoryDescriptor * memory;
	struct f22_buffer * b = NULL;
	uint64_t address;

	if (size == 0 || size > F22_BUFFER_MAX || (request->flags & PANFROST_BO_HEAP) || (request->flags & ~7u)) {
		return kIOReturnBadArgument;
	}
	memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryKernelUserShared |
	    kIOMapWriteCombineCache, (vm_size_t) size, PAGE_SIZE);
	if (memory == NULL) {
		return kIOReturnNoMemory;
	}
	address = f22_mali_va_alloc(size);
	if (address == 0 || !f22_mali_map(address, (uint32_t) (size / 4096), pagePhysical, memory,
	    (request->flags & PANFROST_BO_NOEXEC) != 0)) {
		if (address != 0) {
			f22_mali_unmap(address, (uint32_t) (size / 4096));
		}
		memory->release();
		return kIOReturnNoMemory;
	}
	IOLockLock(gF22Lock);
	for (uint32_t n = 0; n < F22_BUFFERS; n++) {
		uint32_t h = (fNext + n) % F22_BUFFERS;
		if (fBuffers[h].memory == NULL) {
			b = &fBuffers[h];
			b->memory = memory;
			b->address = address;
			b->size = size;
			b->fence = 0;
			request->handle = h + 1;
			request->offset = address;
			fNext = h + 1;
			break;
		}
	}
	IOLockUnlock(gF22Lock);
	if (b == NULL) {
		f22_mali_unmap(address, (uint32_t) (size / 4096));
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
RedwoodF22GPUUserClient::submit(struct drm_panfrost_submit * request)
{
	uint32_t handles[F22_SUBMIT_BOS], fence;

	if (request->jc == 0 || request->in_sync_count != 0 || request->out_sync != 0 || request->jm_ctx_handle != 0 ||
	    request->bo_handle_count > F22_SUBMIT_BOS) {
		return kIOReturnBadArgument;
	}
	if (request->bo_handle_count != 0 &&
	    copyin((user_addr_t) request->bo_handles, handles, request->bo_handle_count * sizeof(uint32_t)) != 0) {
		return kIOReturnVMError;
	}
	IOLockLock(gF22Lock);
	for (uint32_t i = 0; i < request->bo_handle_count; i++) {
		if (buffer(handles[i]) == NULL) {
			IOLockUnlock(gF22Lock);
			return kIOReturnBadArgument;
		}
	}
	fence = f22_mali_submit(request->jc, request->requirements);
	if (fence != 0) {
		for (uint32_t i = 0; i < request->bo_handle_count; i++) {
			buffer(handles[i])->fence = fence;
		}
	}
	IOLockUnlock(gF22Lock);
	return fence != 0 ? kIOReturnSuccess : kIOReturnBusy;
}

IOReturn
RedwoodF22GPUUserClient::clientClose(void)
{
	if (fBuffers != NULL) {
		IOLockLock(gF22Lock);
		for (uint32_t h = 0; h < F22_BUFFERS; h++) {
			if (fBuffers[h].memory != NULL) {
				freeBuffer(&fBuffers[h]);
			}
		}
		IOLockUnlock(gF22Lock);
	}
	terminate();
	return kIOReturnSuccess;
}

void
RedwoodF22GPUUserClient::free(void)
{
	if (fBuffers != NULL) {
		IODelete(fBuffers, struct f22_buffer, F22_BUFFERS);   /* clientClose gave every buffer back */
		fBuffers = NULL;
	}
	IOUserClient::free();
}

IOReturn
RedwoodF22GPUUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory)
{
	struct f22_buffer * b;
	IOReturn ret = kIOReturnBadArgument;

	IOLockLock(gF22Lock);
	b = buffer(type);
	if (b != NULL) {
		b->memory->retain();
		*memory = b->memory;
		*options = 0;
		ret = kIOReturnSuccess;
	}
	IOLockUnlock(gF22Lock);
	return ret;
}

IOReturn
RedwoodF22GPUUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	union {
		struct drm_panfrost_submit submit;
		struct drm_panfrost_wait_bo wait;
		struct drm_panfrost_create_bo create;
		struct drm_panfrost_mmap_bo mmap;
		struct drm_panfrost_get_param param;
		struct drm_panfrost_get_bo_offset offset;
		struct drm_panfrost_madvise madvise;
		struct drm_gem_close close;
		struct f22_stats stats;
	} r;
	size_t size = args->structureInputSize;
	struct f22_buffer * b;
	IOReturn ret = kIOReturnSuccess;
	uint32_t fence;
	uint64_t deadline, now;

	if (args->structureInput == NULL || size > sizeof(r) || fBuffers == NULL) {
		return kIOReturnBadArgument;
	}
	if (!f22_mali_ready()) {
		return kIOReturnNotReady;
	}
	bzero(&r, sizeof(r));
	memcpy(&r, args->structureInput, size);

	switch (selector) {
	case kPanfrostGetParam:
		ret = f22_mali_param(r.param.param, &r.param.value) ? kIOReturnSuccess : kIOReturnBadArgument;
		break;
	case kPanfrostCreateBo:
		ret = createBo(&r.create);
		break;
	case kPanfrostMmapBo:
	case kPanfrostGetBoOffset:
		IOLockLock(gF22Lock);
		b = buffer(selector == kPanfrostMmapBo ? r.mmap.handle : r.offset.handle);
		if (b == NULL) {
			ret = kIOReturnBadArgument;
		} else if (selector == kPanfrostMmapBo) {
			r.mmap.offset = r.mmap.handle;          /* the memory type of clientMemoryForType */
		} else {
			r.offset.offset = b->address;
		}
		IOLockUnlock(gF22Lock);
		break;
	case kPanfrostSubmit:
		ret = submit(&r.submit);
		break;
	case kPanfrostWaitBo:
		IOLockLock(gF22Lock);
		b = buffer(r.wait.handle);
		fence = b != NULL ? b->fence : 0;
		IOLockUnlock(gF22Lock);
		if (b == NULL) {
			ret = kIOReturnBadArgument;
			break;
		}
		/* timeout_ns: absolute, of mach_absolute_time in nanoseconds (a program's CLOCK_UPTIME_RAW) */
		absolutetime_to_nanoseconds(mach_absolute_time(), &now);
		if (r.wait.timeout_ns <= 0 || (uint64_t) r.wait.timeout_ns <= now) {
			ret = f22_mali_done(fence) ? kIOReturnSuccess : kIOReturnTimeout;
		} else {
			nanoseconds_to_absolutetime((uint64_t) r.wait.timeout_ns - now, &deadline);
			ret = f22_mali_wait(fence, mach_absolute_time() + deadline) ? kIOReturnSuccess : kIOReturnTimeout;
		}
		break;
	case kPanfrostMadvise:
		r.madvise.retained = 1;
		break;
	case kDrmGemClose:
		IOLockLock(gF22Lock);
		b = buffer(r.close.handle);
		if (b == NULL) {
			ret = kIOReturnBadArgument;
		} else {
			freeBuffer(b);
		}
		IOLockUnlock(gF22Lock);
		break;
	case kF22Stats:
		f22_mali_stats(r.stats.value);
		size = sizeof(r.stats);
		break;
	default:
		ret = kIOReturnUnsupported;
		break;
	}
	if (ret == kIOReturnSuccess && args->structureOutput != NULL) {
		if (args->structureOutputSize > size) {
			args->structureOutputSize = (uint32_t) size;
		}
		memcpy(args->structureOutput, &r, args->structureOutputSize);
	}
	return ret;
}
