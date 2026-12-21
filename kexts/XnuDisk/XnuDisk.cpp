// SPDX-License-Identifier: APSL-2.0
// XnuDisk: the hosted macOS's internal disk, a block storage device whose blocks are a file on the Linux side.
//
// The file is a whole disk as macOS makes one: a GUID partition table and an APFS container (System and Data volumes),
// built on a macOS host with Apple's own tools (scripts/mk-macvm-disk.sh). IOStorageFamily's IOBlockStorageDriver takes
// this device, publishes its media, the GUID partition scheme finds the container partition and APFS mounts its volumes,
// as on a Mac's internal SSD. I/O goes through non-blocking host worker submission (LINUX64_CALL_DISK_SUBMIT / _COMPLETE
// in bsd/kern/linux64_host.c) so no XNU CPU blocks inside Linux disk I/O or vfs_fsync (which would starve cross-CPU
// IPIs such as SIGPdebug). The host worker raises LINUX64_EVENT_DISK on completion, waking sleeping XNU I/O threads.
// IOBlockStorageDevice.h declares some of its virtual methods (doLockUnlockMedia, reportLockability,
// reportPollRequirements, doDiscard) only under TARGET_OS_OSX; the collection's IOStorageFamily is the macOS one, so
// without it this class's vtable is three slots short of the family's and the family's calls land on the wrong methods
// (a PAC failure at the first, reportRemovability, from IOBlockStorageDriver::handleStart).
#include <TargetConditionals.h>
#undef TARGET_OS_OSX
#define TARGET_OS_OSX 1
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <kern/thread.h>
#include <linux64/linux64_abi.h>

extern "C" {
typedef void (*linux64_disk_handler_t)(void *arg);
uint64_t linux64_disk_size(void);
long linux64_disk_rw(int write, void *buffer, unsigned long length, unsigned long offset);
void linux64_disk_set_handler(linux64_disk_handler_t handler, void *arg);
long linux64_disk_submit(unsigned int op, void *buffer, unsigned long length, unsigned long offset, unsigned int *slot_out);
long linux64_disk_complete(unsigned int slot, void *buffer, unsigned long length, long *res_out);
}

namespace {
constexpr UInt64 kBlockSize = 512;                     // the partition table's LBA size as the host tools wrote it
constexpr IOByteCount kBounce = LINUX64_DISK_ASYNC_MAX; // the largest piece one async op moves (128 KiB)
constexpr unsigned kBounceSlots = 4;                   // concurrent XNU I/O threads sharing bounce buffers
constexpr long kLinuxEagain = -11;
}

class XnuDisk : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(XnuDisk)
    UInt64 fBlocks = 0, fBlockSize = kBlockSize;
    IOLock *fWaitLock = nullptr;
    uint64_t fDoneGen = 0;
    unsigned fBounceBusy = 0;
    int fWaitEvent = 0;
    uint8_t *fBounce[kBounceSlots] = {};
    char fVendor[8] = "Apple", fProduct[24] = "xnulinux Disk", fRevision[8] = "1.0", fInfo[4] = "";

    static void diskEvent(void *arg);
    unsigned acquireBounce();
    void releaseBounce(unsigned idx);
    long runAsyncOp(unsigned int op, void *buf, unsigned long len, unsigned long off);

public:
    bool start(IOService *provider) override;
    static void publishAfterBSD(void *self, wait_result_t);
    void free() override;
    IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
    UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 max) const override
    {
        if (capacities && max)
            capacities[0] = fBlocks * fBlockSize;
        return 1;
    }
    char *getVendorString() override { return fVendor; }
    char *getProductString() override { return fProduct; }
    char *getRevisionString() override { return fRevision; }
    char *getAdditionalDeviceInfoString() override { return fInfo; }
    IOReturn reportBlockSize(UInt64 *size) override { *size = fBlockSize; return kIOReturnSuccess; }
    IOReturn reportEjectability(bool *ejectable) override { *ejectable = false; return kIOReturnSuccess; }
    IOReturn reportMaxValidBlock(UInt64 *block) override { *block = fBlocks - 1; return kIOReturnSuccess; }
    IOReturn reportMediaState(bool *present, bool *changed) override
    {
        *present = true;
        if (changed)
            *changed = false;
        return kIOReturnSuccess;
    }
    IOReturn reportRemovability(bool *removable) override { *removable = false; return kIOReturnSuccess; }
    IOReturn reportWriteProtection(bool *protect) override { *protect = false; return kIOReturnSuccess; }
    IOReturn getWriteCacheState(bool *enabled) override { *enabled = false; return kIOReturnSuccess; }
    IOReturn setWriteCacheState(bool) override { return kIOReturnSuccess; }
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override;
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes,
                              IOStorageCompletion *completion) override;
};

OSDefineMetaClassAndStructors(XnuDisk, IOBlockStorageDevice)

bool XnuDisk::start(IOService *provider)
{
    UInt64 bytes = linux64_disk_size();
    if (bytes < 2 * 4096 || !IOBlockStorageDevice::start(provider))
        return false;
    fWaitLock = IOLockAlloc();
    if (!fWaitLock)
        return false;
    for (unsigned i = 0; i < kBounceSlots; i++) {
        fBounce[i] = (uint8_t *)IOMallocData(kBounce);
        if (!fBounce[i])
            return false;
    }
    // ... or 4096, when the GPT header (LBA 1) is at byte 4096 and not at 512
    if (linux64_disk_rw(0, fBounce[0], 8, 4096) == 8 && !memcmp(fBounce[0], "EFI PART", 8) &&
        !(linux64_disk_rw(0, fBounce[0], 8, 512) == 8 && !memcmp(fBounce[0], "EFI PART", 8)))
        fBlockSize = 4096;
    fBlocks = bytes / fBlockSize;
    // an internal disk, as the Mac's own: APFS and the system treat the container on it as the boot disk's
    OSDictionary *protocol = OSDictionary::withCapacity(2);
    OSDictionary *device = OSDictionary::withCapacity(2);
    if (protocol && device) {
        OSString *virt = OSString::withCString(kIOPropertyPhysicalInterconnectTypeVirtual);
        OSString *internal = OSString::withCString(kIOPropertyInternalKey);
        OSString *product = OSString::withCString(fProduct);
        OSString *vendor = OSString::withCString(fVendor);
        protocol->setObject(kIOPropertyPhysicalInterconnectTypeKey, virt);
        protocol->setObject(kIOPropertyPhysicalInterconnectLocationKey, internal);
        device->setObject(kIOPropertyProductNameKey, product);
        device->setObject(kIOPropertyVendorNameKey, vendor);
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        OSData *medium = chosen ? OSDynamicCast(OSData, chosen->getProperty("disk-medium-type")) : nullptr;
        if (medium && medium->getLength() > 1 && !((const char *)medium->getBytesNoCopy())[medium->getLength() - 1]) {
            OSString *type = OSString::withCString((const char *)medium->getBytesNoCopy());
            if (type)
                device->setObject(kIOPropertyMediumTypeKey, type);
            OSSafeReleaseNULL(type);
        }
        OSSafeReleaseNULL(chosen);
        setProperty(kIOPropertyProtocolCharacteristicsKey, protocol);
        setProperty(kIOPropertyDeviceCharacteristicsKey, device);
        OSSafeReleaseNULL(virt);
        OSSafeReleaseNULL(internal);
        OSSafeReleaseNULL(product);
        OSSafeReleaseNULL(vendor);
    }
    OSSafeReleaseNULL(protocol);
    OSSafeReleaseNULL(device);
    /*
     * The disk is published once the IOBSD resource is (bsd_init's IOKitBSDInit publishes it, then waits for the root
     * disk). Published earlier, it can deadlock the boot: APFS starts the first container's volumes holding its lock and
     * waits there for IOBSD on IOResources, while IOResources' own matching (re-run when IOBSD is published) probes
     * an APFS personality that needs that lock; the main container is never probed and bsd_init waits for its root
     * volume forever (often, on one CPU). A Mac's internal disk sits under its PCIe controller and
     * appears in its own time; ours hangs off IOResources and appears at once.
     */
    thread_t thread;
    retain();
    if (kernel_thread_start(&XnuDisk::publishAfterBSD, this, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        release();
        linux64_disk_set_handler(diskEvent, this);
        registerService();
    }
    IOLog("XnuDisk: %llu blocks of %llu bytes (%llu MB)\n", fBlocks, fBlockSize, bytes >> 20);
    return true;
}

void XnuDisk::diskEvent(void *arg)
{
    XnuDisk *self = (XnuDisk *)arg;
    IOLockLock(self->fWaitLock);
    self->fDoneGen++;
    IOLockWakeup(self->fWaitLock, &self->fWaitEvent, false);
    IOLockUnlock(self->fWaitLock);
}

unsigned XnuDisk::acquireBounce()
{
    IOLockLock(fWaitLock);
    for (;;) {
        for (unsigned i = 0; i < kBounceSlots; i++) {
            if (!(fBounceBusy & (1u << i))) {
                fBounceBusy |= (1u << i);
                IOLockUnlock(fWaitLock);
                return i;
            }
        }
        IOLockSleep(fWaitLock, &fWaitEvent, THREAD_UNINT);
    }
}

void XnuDisk::releaseBounce(unsigned idx)
{
    IOLockLock(fWaitLock);
    fBounceBusy &= ~(1u << idx);
    IOLockWakeup(fWaitLock, &fWaitEvent, false);
    IOLockUnlock(fWaitLock);
}

long XnuDisk::runAsyncOp(unsigned int op, void *buf, unsigned long len, unsigned long off)
{
    unsigned int slot = 0;
    for (;;) {
        IOLockLock(fWaitLock);
        uint64_t gen = fDoneGen;
        IOLockUnlock(fWaitLock);
        long err = linux64_disk_submit(op, buf, len, off, &slot);
        if (err == 0)
            break;
        if (err != kLinuxEagain)
            return err;
        IOLockLock(fWaitLock);
        if (fDoneGen == gen)
            IOLockSleep(fWaitLock, &fWaitEvent, THREAD_UNINT);
        IOLockUnlock(fWaitLock);
    }
    for (;;) {
        IOLockLock(fWaitLock);
        uint64_t gen = fDoneGen;
        IOLockUnlock(fWaitLock);
        long res = 0;
        long err = linux64_disk_complete(slot, buf, len, &res);
        if (err != kLinuxEagain) {
            // The host's event says DONE; the slot is free only now, for a submitter that found them all taken.
            diskEvent(this);
            return err == 0 ? res : err;
        }
        IOLockLock(fWaitLock);
        if (fDoneGen == gen)
            IOLockSleep(fWaitLock, &fWaitEvent, THREAD_UNINT);
        IOLockUnlock(fWaitLock);
    }
}

void XnuDisk::publishAfterBSD(void *arg, wait_result_t)
{
    XnuDisk *self = (XnuDisk *)arg;
    OSDictionary *match = IOService::resourceMatching("IOBSD");
    IOService *bsd = match ? IOService::waitForMatchingService(match) : nullptr;
    OSSafeReleaseNULL(match);
    OSSafeReleaseNULL(bsd);
    linux64_disk_set_handler(diskEvent, self);
    self->registerService();
    IOLog("XnuDisk: published after IOBSD\n");
    self->release();
    thread_terminate(current_thread());
}

void XnuDisk::free()
{
    linux64_disk_set_handler(nullptr, nullptr);
    for (unsigned i = 0; i < kBounceSlots; i++) {
        if (fBounce[i])
            IOFreeData(fBounce[i], kBounce);
    }
    if (fWaitLock)
        IOLockFree(fWaitLock);
    IOBlockStorageDevice::free();
}

IOReturn XnuDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *,
                                   IOStorageCompletion *completion)
{
    if (!buffer || block + nblks > fBlocks)
        return kIOReturnBadArgument;
    bool write = buffer->getDirection() == kIODirectionOut;
    IOByteCount total = nblks * fBlockSize, done = 0;
    IOReturn status = buffer->prepare();
    if (status == kIOReturnSuccess) {
        unsigned bidx = acquireBounce();
        uint8_t *bounce = fBounce[bidx];
        while (done < total) {
            IOByteCount piece = total - done < kBounce ? total - done : kBounce;
            if (write && buffer->readBytes(done, bounce, piece) != piece) {
                status = kIOReturnIOError;
                break;
            }
            long moved = runAsyncOp(write ? LINUX64_DISK_OP_WRITE : LINUX64_DISK_OP_READ,
                                    bounce, piece, block * fBlockSize + done);
            if (moved != (long)piece) {
                IOLog("XnuDisk: %s of %llu bytes at block %llu failed (%ld)\n", write ? "write" : "read", (UInt64)piece,
                      block + done / fBlockSize, moved);
                status = kIOReturnIOError;
                break;
            }
            if (!write && buffer->writeBytes(done, bounce, piece) != piece) {
                status = kIOReturnIOError;
                break;
            }
            done += piece;
        }
        releaseBounce(bidx);
        buffer->complete();
    }
    IOStorage::complete(completion, status, status == kIOReturnSuccess ? total : done);
    return kIOReturnSuccess;
}

// The whole file to stable storage, whatever range was asked (an fsync has no smaller unit). Offloaded to a host
// worker thread so this XNU thread sleeps while the XNU CPU remains free for other work and cross-CPU IPIs.
IOReturn XnuDisk::doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions)
{
    long status = runAsyncOp(LINUX64_DISK_OP_SYNC, nullptr, 0, 0);
    if (status == 0)
        return kIOReturnSuccess;
    IOLog("XnuDisk: the host could not flush the disk (%ld)\n", status);
    return kIOReturnIOError;
}

// Module start/stop for the collection's kext entry; the driver starts through IOKit matching.
#include <mach/kmod.h>
extern "C" {
kern_return_t native_kext_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t native_kext_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
}
