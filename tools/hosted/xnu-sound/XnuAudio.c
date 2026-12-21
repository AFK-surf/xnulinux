// SPDX-License-Identifier: GPL-2.0-only
// XnuAudio: the hosted macOS's sound output. An AudioServerPlugIn (coreaudiod's user-space driver interface) with one
// device and one stereo 48 kHz float stream. What is mixed into it goes as s16 frames into a ring in the memory
// kexts/XnuShm shares with the host (xnu-sound.h), where the host's player takes it. The device's clock is the host
// clock (mach_absolute_time).
#include <CoreAudio/AudioServerPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <math.h>
#include <os/log.h>
#include <pthread.h>
#include <string.h>
#include "xnu-sound.h"

enum { kDevice = 2, kStream = 3, kRate = XNU_SOUND_RATE, kChannels = 2, kPeriod = 16384 };

static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static UInt32 gRunning;          // StartIO count
static UInt64 gAnchor, gPeriods; // host time of sample 0, zero time stamps passed
static double gTicksPerPeriod;

static AudioStreamBasicDescription format(void)
{
    return (AudioStreamBasicDescription){ kRate, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked,
                                          4 * kChannels, 1, 4 * kChannels, kChannels, 32, 0 };
}

static struct xnu_sound *gShared;

static void hostOpen(void)   // XnuShm's memory, which the host's player maps too
{
    io_service_t sv = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XnuShm"));
    io_connect_t c = IO_OBJECT_NULL; mach_vm_address_t at = 0; mach_vm_size_t size = 0;
    kern_return_t r = sv ? IOServiceOpen(sv, mach_task_self(), 0, &c) : kIOReturnNotFound;
    if (sv) IOObjectRelease(sv);
    if (!r) r = IOConnectMapMemory64(c, 0, mach_task_self(), &at, &size, kIOMapAnywhere);
    if (!r && size < XNU_SOUND_BYTES) r = kIOReturnNoSpace;
    if (r) {
        if (c) IOServiceClose(c);   // (which takes a mapping with it)
        os_log_error(OS_LOG_DEFAULT, "XnuAudio: no shared memory (%#x): the device is silent", r);
        return;
    }
    gShared = (struct xnu_sound *)at;   // the connection stays open: the mapping lives with it
    atomic_store(&gShared->magic, XNU_SOUND_MAGIC);
}

// ---- properties: one function fills the value; the size and existence queries call it on a scratch buffer
#define PUT(type, ...) do { type v_[] = { __VA_ARGS__ }; *size = sizeof v_; memcpy(out, v_, sizeof v_); return 0; } while (0)

static OSStatus value(AudioObjectID object, const AudioObjectPropertyAddress *a, UInt32 qualifierSize, const void *qualifier,
                      UInt32 *size, void *out)
{
    const bool output = a->mScope == kAudioObjectPropertyScopeGlobal || a->mScope == kAudioObjectPropertyScopeOutput;
    switch (object) {
    case kAudioObjectPlugInObject:
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: PUT(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR("xnulinux"));
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: PUT(AudioObjectID, kDevice);
        case kAudioPlugInPropertyTranslateUIDToDevice:
            if (qualifierSize != sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            PUT(AudioObjectID, CFEqual(*(CFStringRef *)qualifier, CFSTR("XnuAudio:0")) ? kDevice : kAudioObjectUnknown);
        case kAudioPlugInPropertyResourceBundle: PUT(CFStringRef, CFSTR(""));
        }
        break;
    case kDevice:
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: PUT(AudioObjectID, kAudioObjectPlugInObject);
        case kAudioObjectPropertyName: PUT(CFStringRef, CFSTR("Host Audio"));
        case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR("xnulinux"));
        case kAudioDevicePropertyDeviceUID: PUT(CFStringRef, CFSTR("XnuAudio:0"));
        case kAudioDevicePropertyModelUID: PUT(CFStringRef, CFSTR("XnuAudio"));
        case kAudioDevicePropertyTransportType: PUT(UInt32, kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices: PUT(AudioObjectID, kDevice);
        case kAudioDevicePropertyClockDomain: PUT(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: PUT(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: PUT(UInt32, gRunning != 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: PUT(UInt32, output);
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset: PUT(UInt32, 0);
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            if (!output) { *size = 0; return 0; }
            PUT(AudioObjectID, kStream);
        case kAudioObjectPropertyControlList: *size = 0; return 0;
        case kAudioDevicePropertyNominalSampleRate: PUT(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: PUT(AudioValueRange, { kRate, kRate });
        case kAudioDevicePropertyIsHidden: PUT(UInt32, 0);
        case kAudioDevicePropertyPreferredChannelsForStereo: PUT(UInt32, 1, 2);
        case kAudioDevicePropertyZeroTimeStampPeriod: PUT(UInt32, kPeriod);
        case kAudioDevicePropertyPreferredChannelLayout: {
            struct { AudioChannelLayout l; AudioChannelDescription second; } v = {
                .l = { .mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions, .mNumberChannelDescriptions = 2,
                       .mChannelDescriptions = { { .mChannelLabel = kAudioChannelLabel_Left } } },
                .second = { .mChannelLabel = kAudioChannelLabel_Right } };
            *size = offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription);
            memcpy(out, &v, *size); return 0;
        }
        }
        break;
    case kStream:
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: PUT(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *size = 0; return 0;
        case kAudioStreamPropertyIsActive: PUT(UInt32, 1);
        case kAudioStreamPropertyDirection: PUT(UInt32, 0);
        case kAudioStreamPropertyTerminalType: PUT(UInt32, kAudioStreamTerminalTypeSpeaker);
        case kAudioStreamPropertyStartingChannel: PUT(UInt32, 1);
        case kAudioStreamPropertyLatency: PUT(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: PUT(AudioStreamBasicDescription, format());
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: PUT(AudioStreamRangedDescription, { format(), { kRate, kRate } });
        }
        break;
    default:
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareUnknownPropertyError;
}

static Boolean hasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a)
{
    char scratch[512]; UInt32 size; CFStringRef none = CFSTR("");
    return value(o, a, sizeof none, &none, &size, scratch) == 0;
}

static OSStatus isSettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, Boolean *out)
{
    char scratch[512]; UInt32 size; CFStringRef none = CFSTR("");
    *out = false;   // one rate, one format
    return value(o, a, sizeof none, &none, &size, scratch);
}

static OSStatus dataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs,
                         const void *q, UInt32 *out)
{
    char scratch[512]; CFStringRef none = CFSTR("");
    return value(o, a, q ? qs : sizeof none, q ? q : &none, out, scratch);
}

static OSStatus getData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs,
                        const void *q, UInt32 size, UInt32 *outSize, void *out)
{
    char scratch[512]; UInt32 full;
    OSStatus e = value(o, a, qs, q, &full, scratch);
    if (e) return e;
    *outSize = full < size ? full : size;   // a caller with room for fewer items of a list gets the first ones
    memcpy(out, scratch, *outSize);
    return 0;
}

static OSStatus setData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t p, const AudioObjectPropertyAddress *a, UInt32 qs,
                        const void *q, UInt32 size, const void *data)
{
    AudioStreamBasicDescription f = format();   // setting what is already set is accepted: clients do it
    if (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate && size == sizeof(Float64))
        return *(const Float64 *)data == kRate ? 0 : kAudioHardwareIllegalOperationError;
    if (o == kStream && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat) &&
        size == sizeof f)
        return memcmp(data, &f, sizeof f) ? kAudioDeviceUnsupportedFormatError : 0;
    return kAudioHardwareUnsupportedOperationError;
}

// ---- IO
static OSStatus startIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client)
{
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gRunning++ == 0) {
        mach_timebase_info_data_t tb; mach_timebase_info(&tb);
        gTicksPerPeriod = (double)kPeriod / kRate * 1e9 * tb.denom / tb.numer;
        gAnchor = mach_absolute_time(); gPeriods = 0;
        if (!gShared) hostOpen();
        if (gShared) atomic_fetch_add(&gShared->runs, 1);
    }
    pthread_mutex_unlock(&gLock);
    return 0;
}

static OSStatus stopIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client)
{
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gRunning) gRunning--;
    pthread_mutex_unlock(&gLock);
    return 0;
}

static OSStatus zeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, Float64 *sample, UInt64 *host, UInt64 *seed)
{
    pthread_mutex_lock(&gLock);
    if (mach_absolute_time() >= gAnchor + (UInt64)((gPeriods + 1) * gTicksPerPeriod)) gPeriods++;
    *sample = (Float64)gPeriods * kPeriod; *host = gAnchor + (UInt64)(gPeriods * gTicksPerPeriod); *seed = 1;
    pthread_mutex_unlock(&gLock);
    return 0;
}

static OSStatus willDo(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, Boolean *will, Boolean *inPlace)
{
    *will = op == kAudioServerPlugInIOOperationWriteMix; *inPlace = true;
    return 0;
}

static OSStatus doIO(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID stream, UInt32 client, UInt32 op, UInt32 frames,
                     const AudioServerPlugInIOCycleInfo *cycle, void *main, void *secondary)
{
    if (op != kAudioServerPlugInIOOperationWriteMix || !gShared) return 0;
    const float *mix = main;
    uint64_t w = atomic_load_explicit(&gShared->written, memory_order_relaxed);
    for (UInt32 i = 0; i < frames; i++) {
        int16_t *to = &gShared->ring[((w + i) % XNU_SOUND_FRAMES) * 2];
        for (int ch = 0; ch < 2; ch++) {
            float v = mix[i * 2 + ch] * 32767.0f;
            to[ch] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : lrintf(v));
        }
    }
    atomic_store_explicit(&gShared->written, w + frames, memory_order_release);
    return 0;
}

static OSStatus ioNothing(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames,
                          const AudioServerPlugInIOCycleInfo *cycle) { return 0; }

// ---- the driver object
static AudioServerPlugInDriverInterface gInterface, *gInterfacePtr = &gInterface;
static AudioServerPlugInDriverRef gDriver = &gInterfacePtr;

static HRESULT queryInterface(void *d, REFIID iid, LPVOID *out)
{
    CFUUIDRef asked = CFUUIDCreateFromUUIDBytes(NULL, iid);
    const bool ours = CFEqual(asked, IUnknownUUID) || CFEqual(asked, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(asked);
    if (!ours) { *out = NULL; return E_NOINTERFACE; }
    *out = gDriver; return S_OK;
}
static ULONG refCount(void *d) { return 1; }   // one object for the life of the process
static OSStatus initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host) { return 0; }
static OSStatus createDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *o)
{ return kAudioHardwareUnsupportedOperationError; }
static OSStatus destroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) { return kAudioHardwareUnsupportedOperationError; }
static OSStatus client(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) { return 0; }
static OSStatus configChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 action, void *info) { return 0; }

static AudioServerPlugInDriverInterface gInterface = {
    NULL, queryInterface, refCount, refCount, initialize, createDevice, destroyDevice, client, client, configChange, configChange,
    hasProperty, isSettable, dataSize, getData, setData, startIO, stopIO, zeroTimeStamp, willDo, ioNothing, doIO, ioNothing,
};

void *XnuAudio_Create(CFAllocatorRef allocator, CFUUIDRef type)
{
    return CFEqual(type, kAudioServerPlugInTypeUUID) ? gDriver : NULL;
}
