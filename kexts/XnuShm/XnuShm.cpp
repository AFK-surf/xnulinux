// SPDX-License-Identifier: APSL-2.0
// XnuShm: 64 KiB of memory that a process of the hosted system and a process of the Linux host both map.
//
// The pages are the hosted kernel's own: wired, in one physical run, kept for the life of the system. Here a process
// maps them through the user client (IOConnectMapMemory64, type 0): root and coreaudiod's user only, since what goes
// through them is the sound the system plays. The host is told where they are (linux64_shm_publish: fki's
// /dev/xnu-shm maps the same frames). What is in the memory is the two processes' own.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <mach/kmod.h>
#include <sys/kauth.h>

extern "C" long linux64_shm_publish(uint64_t pa, uint64_t len);

namespace {
enum : uint32_t { kBytes = 65536 };
IOBufferMemoryDescriptor *gShared;
}

class XnuShm : public IOService {
	OSDeclareDefaultStructors(XnuShm)
public:
	bool start(IOService *provider) override;
};

class XnuShmUserClient : public IOUserClient {
	OSDeclareDefaultStructors(XnuShmUserClient)
public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
	IOReturn clientClose() override;
};

OSDefineMetaClassAndStructors(XnuShm, IOService)
OSDefineMetaClassAndStructors(XnuShmUserClient, IOUserClient)

bool XnuShm::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	IOOptionBits options = kIODirectionInOut;
	options |= kIOMemoryKernelUserShared;
	options |= kIOMemoryPhysicallyContiguous;
	IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, options, kBytes, page_size);
	if (!md) { IOLog("XnuShm: no %u contiguous bytes\n", kBytes); return false; }
	bzero(md->getBytesNoCopy(), kBytes);
	IOByteCount run = 0;
	addr64_t pa = md->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
	long err = pa && run >= kBytes ? linux64_shm_publish(pa, kBytes) : -1;
	if (err) {
		IOLog("XnuShm: %llu bytes at %#llx not published (%ld)\n", (uint64_t)run, pa, err);
		md->release();
		return false;
	}
	gShared = md;	// the host has it from here: never freed
	setProperty("IOUserClientClass", "XnuShmUserClient");
	registerService();
	IOLog("XnuShm: %u bytes shared with the host\n", kBytes);
	return true;
}

bool XnuShmUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (uid != 0 && uid != 202) return false;	// 202: _coreaudiod
	return IOUserClient::initWithTask(owningTask, securityID, type);
}

IOReturn XnuShmUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	if (type != 0 || !gShared) return kIOReturnBadArgument;
	gShared->retain();
	*memory = gShared;
	return kIOReturnSuccess;
}

IOReturn XnuShmUserClient::clientClose()
{
	terminate();
	return kIOReturnSuccess;
}

extern "C" {
kern_return_t native_kext_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t native_kext_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
}
