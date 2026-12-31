/*
 * OP2NullAudio: a silent built-in audio device for iOS 12 on the OnePlus 2 (AudioServerPlugIn).
 *
 * The phone has no audio driver yet (the real codec is a Qualcomm WCD9330 behind the ADSP), and iOS's own
 * built-in device stack (VirtualAudio over AppleEmbeddedAudio/IOAudio2 kernel drivers) has nothing under it, so
 * mediaserverd never got a usable device. This plug-in, loaded by CoreAudio from
 * /Library/Audio/Plug-Ins/HAL/OP2NullAudio.driver, publishes one built-in output device: 48 kHz, stereo,
 * 32-bit float. It keeps time from the host clock and discards the samples. Everything else in the system
 * (audio sessions, AVPlayer clocks) can then run as if there were a speaker.
 *
 * Objects: plug-in (1) -> device (2) -> output stream (3) and master volume (4).
 */
#include <CoreAudio/AudioServerPlugIn.h>
#include <dlfcn.h>
#include <math.h>
#include <stdlib.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include "sumire_pcm.h"
#include <string.h>

#define kPlugIn       kAudioObjectPlugInObject   /* 1 */
#define kDevice       2
#define kStream       3
#define kRate         48000.0
#define kChannels     2
#define kPeriod       512                         /* zero time stamp period, frames */
#define kDeviceUID    "OP2NullAudio_Device"
#define kModelUID     "OP2NullAudio_Model"

static AudioServerPlugInHostRef gHost;
static atomic_uint gRefs = 1;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static UInt32 gIORunning;
static UInt64 gAnchorHost, gTimestampCount;
static Float64 gHostTicksPerFrame;

/* One output master, entirely in RAM. Values only describe a silent
 * virtual device. There is no codec or amplifier programming here. */
#define kVolume 4u
#define OP2_MIN_DB (-96.0f)
static _Atomic(Float32) gLevel = 0.5f;
static Boolean s48_native;
#include <sys/sysctl.h>
#include <notify.h>
#include <dispatch/dispatch.h>
#define S48_NAME "org.oneios.sumire.nullvolume.v49"
static int
s48_read(uint64_t pair[2])
{
    size_t n=2*sizeof(uint64_t);
    return !sysctlbyname("kern.sumire_click",pair,&n,NULL,0) && n==2*sizeof(uint64_t);
}


/* Private numeric signpost for a development build of this board. No UI
 * strings, pointers, process IDs, or sample data are sent. No calls in IO. */
#if defined(__arm64__) && !defined(SUMIRE_HOST_TEST)
extern int __kdebug_trace64(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t)
    __attribute__((weak_import));
#endif
static void
volumeMark(unsigned what, unsigned value)
{
#if defined(__arm64__) && !defined(SUMIRE_HOST_TEST)
    static atomic_uint once, sets;
    if (!__kdebug_trace64)
        return;
    if (what == 5 || what == 6 || what == 7) {
        if (atomic_fetch_add_explicit(&sets, 1, memory_order_relaxed) >= 24)
            return;
    } else {
        if (atomic_fetch_or_explicit(&once, 1u << what, memory_order_relaxed) & (1u << what))
            return;
    }
    (void)__kdebug_trace64(0x2104b454u, 0x534d3435u, what, value, 0u);
#else
    (void)what; (void)value;
#endif
}

/* The AudioServerPlugIn SDK lists the AudioLevelControl selectors.
 * The corresponding AudioHardware device selectors have different codes.
 * Expose only master output mappings, all backed by the same scalar. */
static atomic_uint gAskedForDeviceLevel;
static Boolean
deviceLevel(AudioObjectID obj, const AudioObjectPropertyAddress *a, AudioObjectPropertyAddress *level)
{
    if (!a || obj != kDevice || a->mScope != kAudioObjectPropertyScopeOutput ||
        a->mElement != kAudioObjectPropertyElementMaster) return false;
    AudioObjectPropertySelector id;
    switch (a->mSelector) {
    case 'volm': id = kAudioLevelControlPropertyScalarValue; break;
    case 'vold': id = kAudioLevelControlPropertyDecibelValue; break;
    case 'vdb#': id = kAudioLevelControlPropertyDecibelRange; break;
    case 'v2db': id = kAudioLevelControlPropertyConvertScalarToDecibels; break;
    case 'db2v': id = kAudioLevelControlPropertyConvertDecibelsToScalar; break;
    default: return false;
    }
    *level = (AudioObjectPropertyAddress){id, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMaster};
    atomic_store_explicit(&gAskedForDeviceLevel, 1u, memory_order_relaxed);
    volumeMark(9, 1);
    return true;
}

static Float32
clampVolume(Float32 v)
{
    return v < 0 ? 0 : v > 1 ? 1 : v;
}
static Float32
decibels(Float32 level)
{
    return OP2_MIN_DB * (1.0f - clampVolume(level));
}
static Float32
scalarLevel(Float32 db)
{
    return clampVolume(1.0f - db / OP2_MIN_DB);
}

static Boolean
volumeWritable(AudioObjectPropertySelector selector)
{
    return selector == kAudioLevelControlPropertyScalarValue ||
        selector == kAudioLevelControlPropertyDecibelValue;
}

static UInt32
volumeSize(const AudioObjectPropertyAddress *a)
{
    if (a->mScope != kAudioObjectPropertyScopeGlobal ||
        a->mElement != kAudioObjectPropertyElementMaster)
        return 0;
    switch (a->mSelector) {
    case kAudioObjectPropertyOwner: return sizeof(AudioObjectID);
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass: return sizeof(AudioClassID);
    case kAudioObjectPropertyOwnedObjects: return 1; /* present and empty */
    case kAudioControlPropertyScope: return sizeof(AudioObjectPropertyScope);
    case kAudioControlPropertyElement: return sizeof(AudioObjectPropertyElement);
    case kAudioLevelControlPropertyDecibelRange: return sizeof(AudioValueRange);
    case kAudioLevelControlPropertyScalarValue:
    case kAudioLevelControlPropertyDecibelValue:
    case kAudioLevelControlPropertyConvertScalarToDecibels:
    case kAudioLevelControlPropertyConvertDecibelsToScalar:
        return sizeof(Float32);
    default: return 0;
    }
}

/* OwnedObjects optionally filters by class, including parent classes.
 * A short destination gets a prefix of complete object IDs only. */
static OSStatus
deviceList(const AudioObjectPropertyAddress *a, UInt32 qs, const void *q,
    UInt32 capacity, UInt32 *size, void *dst)
{
    if (!size) return kAudioHardwareIllegalOperationError;
    *size = 0;
    if (a->mScope != kAudioObjectPropertyScopeGlobal && a->mScope != kAudioObjectPropertyScopeOutput)
        return 0;
    Boolean stream = a->mSelector == kAudioDevicePropertyStreams;
    Boolean volume = a->mSelector == kAudioObjectPropertyControlList;
    if (a->mSelector == kAudioObjectPropertyOwnedObjects) {
        if (qs % sizeof(AudioClassID) || (qs && !q))
            return kAudioHardwareBadPropertySizeError;
        stream = volume = qs == 0;
        for (UInt32 i = 0; i < qs; i += sizeof(AudioClassID)) {
            AudioClassID id;
            memcpy(&id, (const char *)q + i, sizeof(id));
            stream |= id == kAudioObjectClassID || id == kAudioStreamClassID;
            volume |= id == kAudioObjectClassID || id == kAudioControlClassID ||
                id == kAudioLevelControlClassID || id == kAudioVolumeControlClassID;
        }
    }
    AudioObjectID ids[2];
    UInt32 n = 0;
    if (stream) ids[n++] = kStream;
    if (volume) ids[n++] = kVolume;
    if (capacity / sizeof(AudioObjectID) < n) n = capacity / sizeof(AudioObjectID);
    *size = n * sizeof(AudioObjectID);
    if (dst && n) {
        memcpy(dst, ids, *size);
        if (volume && n > (UInt32)stream) volumeMark(3, 1);
    }
    return 0;
}

static OSStatus
volumeRead(const AudioObjectPropertyAddress *a, UInt32 capacity, UInt32 *size, void *out)
{
    if (!size) return kAudioHardwareIllegalOperationError;
    *size = 0;
    UInt32 len = volumeSize(a);
    if (!len) return kAudioHardwareUnknownPropertyError;
    if (len == 1) return 0;
    if (capacity < len || !out) return kAudioHardwareBadPropertySizeError;
    if (a->mSelector == kAudioObjectPropertyClass) volumeMark(8, 1);
    if (a->mSelector == kAudioControlPropertyScope) volumeMark(15, 1);
    UInt32 id;
    Float32 level;
    switch (a->mSelector) {
    case kAudioObjectPropertyOwner: id = kDevice; break;
    case kAudioObjectPropertyBaseClass: id = kAudioLevelControlClassID; break;
    case kAudioObjectPropertyClass: id = kAudioVolumeControlClassID; break;
    case kAudioControlPropertyScope: id = kAudioObjectPropertyScopeOutput; break;
    case kAudioControlPropertyElement: id = kAudioObjectPropertyElementMaster; break;
    case kAudioLevelControlPropertyDecibelRange: {
        AudioValueRange r = {OP2_MIN_DB, 0.0};
        memcpy(out, &r, sizeof(r));
        *size = sizeof(r);
        return 0;
    }
    case kAudioLevelControlPropertyConvertScalarToDecibels:
    case kAudioLevelControlPropertyConvertDecibelsToScalar:
        memcpy(&level, out, sizeof(level));
        if (!isfinite(level)) return kAudioHardwareIllegalOperationError;
        level = a->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels ?
            decibels(level) : scalarLevel(level);
        memcpy(out, &level, sizeof(level));
        *size = sizeof(level);
        return 0;
    case kAudioLevelControlPropertyScalarValue:
    case kAudioLevelControlPropertyDecibelValue:
        pthread_mutex_lock(&gLock);
        level = gLevel;
        pthread_mutex_unlock(&gLock);
        volumeMark(4, (unsigned)(level * 1000.0f + 0.5f));
        if (a->mSelector == kAudioLevelControlPropertyDecibelValue) level = decibels(level);
        memcpy(out, &level, sizeof(level));
        *size = sizeof(level);
        return 0;
    default: return kAudioHardwareUnknownPropertyError;
    }
    memcpy(out, &id, sizeof(id));
    *size = sizeof(id);
    return 0;
}

static void
volumeNotify(Boolean changed, Float32 level, AudioServerPlugInHostRef host)
{
    volumeMark(changed ? 5 : 6, (unsigned)(level * 1000.0f + 0.5f));
    if (changed && host && host->PropertiesChanged) {
        const AudioObjectPropertyAddress which[] = {
            {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMaster},
            {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMaster}
        };
        /* The host can synchronously query us from this callback. */
        if (host->PropertiesChanged(host, kVolume, 2, which)) volumeMark(7, 1);
        if (atomic_load_explicit(&gAskedForDeviceLevel, memory_order_relaxed)) {
            const AudioObjectPropertyAddress legacy[] = {
                {'volm', kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMaster},
                {'vold', kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMaster}
            };
            if (host->PropertiesChanged(host, kDevice, 2, legacy)) volumeMark(7, 2);
        }
    }
}

/* Only this driver's in-memory scalar is changed. A notification carries
 * the time of a completed hardware click. No client can supply a level.
 * Native property writes always win, including inside a host callback. */
static uint64_t s48_last;
static unsigned
s48_step(uint64_t requested, uint64_t click, uint64_t now)
{
    uint64_t start=click>>1;
    if (!click || click!=requested || now<start ||
        now-start<55*19200ULL || now-start>650*19200ULL) return 1001;
    pthread_mutex_lock(&gLock);
    if (click<=s48_last || !gHost || gIORunning || s48_native) {
        pthread_mutex_unlock(&gLock);
        return 1001;
    }
    s48_last=click;
    Float32 before=gLevel;
    Float32 wanted=clampVolume(before+((click&1) ? 0.0625f : -0.0625f));
    gLevel=wanted;
    AudioServerPlugInHostRef host=gHost;
    pthread_mutex_unlock(&gLock);
    volumeNotify(before!=wanted,wanted,host);
    const AudioObjectPropertyAddress master={kAudioLevelControlPropertyScalarValue,
        kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMaster};
    UInt32 bytes=0;
    Float32 actual=-1;
    if (volumeRead(&master,sizeof(actual),&bytes,&actual) ||
        bytes!=sizeof(actual) || actual!=wanted) return 1001;
    pthread_mutex_lock(&gLock);
    Boolean valid=s48_last==click && !s48_native && gHost==host && !gIORunning && gLevel==actual;
    pthread_mutex_unlock(&gLock);
    return valid ? (unsigned)(actual*1000.0f+0.5f) : 1001;
}
#if defined(__arm64__) && !defined(SUMIRE_HOST_TEST)
static void
s48_listen(void)
{
    static dispatch_once_t once;
    dispatch_once(&once,^{
        uint64_t initial[2];
        if (!__kdebug_trace64 || !s48_read(initial)) {
            volumeMark(18,0);
            return;
        }
        static int token;
        uint64_t entered=mach_absolute_time();
        uint32_t err=notify_register_dispatch(S48_NAME,&token,
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0),^(int t){
            uint64_t key=0, pair[2];
            if (notify_get_state(t,&key) || (key>>1)<=entered || !s48_read(pair) ||
                pair[0]!=key || pair[1]!=1001) return;
            unsigned value=s48_step(key,pair[0],mach_absolute_time());
            if (value>1000) { volumeMark(19,1); return; }
            (void)__kdebug_trace64(0x2104b454u,0x534d3435u,20,value,key);
        });
        volumeMark(18,err ? 2 : 1);
    });
}
#endif

static OSStatus
volumeWrite(const AudioObjectPropertyAddress *a, UInt32 len, const void *in)
{
    if (!volumeSize(a)) return kAudioHardwareUnknownPropertyError;
    if (!volumeWritable(a->mSelector)) return kAudioHardwareUnsupportedOperationError;
    if (len != sizeof(Float32) || !in) return kAudioHardwareBadPropertySizeError;
    Float32 level;
    memcpy(&level, in, sizeof(level));
    if (!isfinite(level)) return kAudioHardwareIllegalOperationError;
    level = a->mSelector == kAudioLevelControlPropertyScalarValue ?
        clampVolume(level) : scalarLevel(level);
    pthread_mutex_lock(&gLock);
    s48_native=true;
    Boolean changed = level != gLevel;
    gLevel = level;
    AudioServerPlugInHostRef host = gHost;
    pthread_mutex_unlock(&gLock);
    volumeNotify(changed,level,host);
    return 0;
}

/* ---------------------------------------------------------------- format */

static AudioStreamBasicDescription
fmt(void)
{
	AudioStreamBasicDescription d = { 0 };
	d.mSampleRate = kRate;
	d.mFormatID = kAudioFormatLinearPCM;
	d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
	d.mBytesPerPacket = 4 * kChannels;
	d.mFramesPerPacket = 1;
	d.mBytesPerFrame = 4 * kChannels;
	d.mChannelsPerFrame = kChannels;
	d.mBitsPerChannel = 32;
	return d;
}

/* Sumire v56. Only aggregate counters leave the WriteMix callback.
 * All flags are sticky for the lifetime of this instance. A single exchange
 * reads both per-interval frame counts without a window between channels. */
enum {
    S56_READY=1, S56_WILL=2, S56_START=4, S56_WRITE=8, S56_STOP=16,
    S56_LAYOUT=32, S56_NONFINITE=64, S56_LEFT=128, S56_RIGHT=256,
    S56_FORMAT=512, S56_LIMIT=4096
};
_Static_assert(ATOMIC_LLONG_LOCK_FREE==2 && ATOMIC_INT_LOCK_FREE==2, "requires native atomics");
_Static_assert(sizeof(Float32)==4 && kChannels==2, "requires stereo float32");
static atomic_uint s56_flags;
static atomic_ullong s56_frames;

/* A lab consumer for the built-in output. Keep the regular HAL clock.
 * Only counts leave this function, no recordings, allocation or device I/O. */
static atomic_flag sumire_mix_busy = ATOMIC_FLAG_INIT;
static atomic_ullong sumire_pcm_converted, sumire_pcm_active, sumire_pcm_dropped;
static void
sumire_pcm_check(const void *input, UInt32 frames)
{
    if (atomic_flag_test_and_set_explicit(&sumire_mix_busy, memory_order_acquire)) {
        atomic_fetch_add_explicit(&sumire_pcm_dropped, frames, memory_order_relaxed);
        return;
    }
    UInt32 pending=sumire_pcm_write(input,frames);
    UInt32 converted=0, active=0;
    Float32 level=atomic_load_explicit(&gLevel,memory_order_relaxed);
    while (pending) {
        /* The board sink will consume at its own period. The lab discards
         * the converted frames immediately after checking for a signal. */
        uint8_t out[240][4];
        UInt32 n=pending<240 ? pending : 240;
        UInt32 used=sumire_pcm_render(out,n,level);
        for (UInt32 i=0;i<used;++i)
            active += (out[i][0]|out[i][1]|out[i][2]|out[i][3]) != 0;
        converted+=used;
        if (used!=n) break;
        pending-=n;
    }
    atomic_fetch_add_explicit(&sumire_pcm_converted,converted,memory_order_relaxed);
    atomic_fetch_add_explicit(&sumire_pcm_active,active,memory_order_relaxed);
    atomic_fetch_add_explicit(&sumire_pcm_dropped,frames-converted,memory_order_relaxed);
    atomic_flag_clear_explicit(&sumire_mix_busy, memory_order_release);
}

static void
s56_note(unsigned flags)
{
    atomic_fetch_or_explicit(&s56_flags,flags,memory_order_relaxed);
}

static void
s56_count(AudioObjectID dev, AudioObjectID stream, UInt32 frames, const void *main)
{
    if (dev!=kDevice || stream!=kStream || !main || !frames || frames>S56_LIMIT) {
        s56_note(S56_LAYOUT);
        return;
    }
    sumire_pcm_check(main,frames);
    const unsigned char *p=main;
    unsigned flags=S56_WRITE, nonzero=0;
    for (unsigned i=0;i<frames;i++,p+=8) {
        /* The ASBD is packed, native IEEE-754 stereo. Avoid unaligned
         * loads, floating-point exceptions and counting either signed zero. */
        uint32_t a,b;
        memcpy(&a,p,4);
        memcpy(&b,p+4,4);
        a&=0x7fffffffu;
        b&=0x7fffffffu;
        if (a>=0x7f800000u || b>=0x7f800000u) {
            flags|=S56_NONFINITE;
            continue;
        }
        nonzero+=(a|b)!=0;
        /* 2^-15, one step at the scale of signed 16-bit PCM. */
        if (a>=0x38000000u) flags|=S56_LEFT;
        if (b>=0x38000000u) flags|=S56_RIGHT;
    }
    s56_note(flags);
    atomic_fetch_add_explicit(&s56_frames,((uint64_t)nonzero<<32)|frames,memory_order_release);
}

struct s56_report { unsigned flags,frames,nonzero; };

static struct s56_report
s56_collect(void)
{
    uint64_t totals=atomic_exchange_explicit(&s56_frames,0,memory_order_acquire);
    return (struct s56_report){atomic_load_explicit(&s56_flags,memory_order_relaxed),
        (uint32_t)totals,(uint32_t)(totals>>32)};
}

#if defined(__arm64__) && !defined(SUMIRE_HOST_TEST)
static void
s56_observe(void)
{
    static dispatch_once_t once;
    static dispatch_source_t timer;
    dispatch_once(&once,^{
        if (!__kdebug_trace64) return;
        timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0));
        if (!timer) return;
        s56_note(S56_READY);
        dispatch_source_set_event_handler(timer,^{
            static unsigned last, silence, active, reports;
            /* Read cumulative counts outside WriteMix. Limit serial traffic. */
            static uint64_t lastConverted, lastDropped;
            uint64_t count=atomic_load_explicit(&sumire_pcm_converted,memory_order_relaxed);
            uint64_t signal=atomic_load_explicit(&sumire_pcm_active,memory_order_relaxed);
            uint64_t lost=atomic_load_explicit(&sumire_pcm_dropped,memory_order_relaxed);
            if (reports<10 && (count!=lastConverted || lost!=lastDropped) && signal<=count) {
                (void)__kdebug_trace64(0x2104b460u,0x534d3631u,count,signal,lost);
                ++reports;
                lastConverted=count;
                lastDropped=lost;
            }
            struct s56_report snap=s56_collect();
            /* Even continuous digital silence must not exhaust the budget
             * before playback. Send transitions and four windows of each kind. */
            unsigned *n=snap.nonzero ? &active : &silence;
            if (last==snap.flags && (!snap.frames || *n>=4)) return;
            if (snap.frames && *n<4) ++*n;
            last=snap.flags;
            (void)__kdebug_trace64(0x2104b458u,0x534d3536u,snap.flags,snap.frames,snap.nonzero);
        });
        dispatch_source_set_timer(timer,dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),
            2ull*NSEC_PER_SEC,NSEC_PER_SEC/4);
        dispatch_resume(timer);
    });
}
#endif

/* ---------------------------------------------------------------- COM boilerplate */

static HRESULT
QueryInterface(void *self, REFIID iid, LPVOID *out)
{
	CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, iid);
	Boolean ok = CFEqual(req, IUnknownUUID) || CFEqual(req, kAudioServerPlugInDriverInterfaceUUID);
	CFRelease(req);
	if (!ok) {
		*out = NULL;
		return E_NOINTERFACE;
	}
	atomic_fetch_add(&gRefs, 1);
	*out = self;
	return S_OK;
}

static ULONG
AddRef(void *self)
{
	(void)self;
	return atomic_fetch_add(&gRefs, 1) + 1;
}

static ULONG
Release(void *self)
{
	(void)self;
	return atomic_fetch_sub(&gRefs, 1) - 1;
}

static OSStatus
Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host)
{
	(void)d;
	pthread_mutex_lock(&gLock);
	gHost = host;
	pthread_mutex_unlock(&gLock);
	volumeMark(2, host != NULL);
#if defined(__arm64__) && !defined(SUMIRE_HOST_TEST)
    if (host) { s48_listen(); s56_observe(); }
#endif
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	Float64 hostHz = 1e9 * (Float64)tb.denom / (Float64)tb.numer;
	gHostTicksPerFrame = hostHz / kRate;
	return 0;
}

static OSStatus
CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *ci, AudioObjectID *out)
{
	(void)d; (void)desc; (void)ci; (void)out;
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID dev)
{
	(void)d; (void)dev;
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID dev, const AudioServerPlugInClientInfo *ci)
{
	if (dev == kDevice) volumeMark(12, 1);
	(void)d; (void)dev; (void)ci;
	return 0;
}

static OSStatus
RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID dev, const AudioServerPlugInClientInfo *ci)
{
	(void)d; (void)dev; (void)ci;
	return 0;
}

static OSStatus
PerformConfigChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 action, void *info)
{
	(void)d; (void)dev; (void)action; (void)info;
	return 0;
}

static OSStatus
AbortConfigChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 action, void *info)
{
	(void)d; (void)dev; (void)action; (void)info;
	return 0;
}

/* ---------------------------------------------------------------- properties */

/* Size of a property, or 0 when the object does not have it. */
static UInt32
propSize(AudioObjectID obj, const AudioObjectPropertyAddress *a)
{
	if (!a) return 0;
	AudioObjectPropertyAddress level;
	if (deviceLevel(obj, a, &level)) return volumeSize(&level);
	switch (obj) {
	case kVolume: return volumeSize(a);
	case kPlugIn:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass:
		case kAudioObjectPropertyClass:
			return sizeof(AudioClassID);
		case kAudioObjectPropertyOwner:
			return sizeof(AudioObjectID);
		case kAudioObjectPropertyManufacturer:
		case kAudioPlugInPropertyResourceBundle:
			return sizeof(CFStringRef);
		case kAudioObjectPropertyOwnedObjects:
		case kAudioPlugInPropertyDeviceList:
		case kAudioPlugInPropertyTranslateUIDToDevice:
			return sizeof(AudioObjectID);
		}
		return 0;
	case kDevice:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass:
		case kAudioObjectPropertyClass:
			return sizeof(AudioClassID);
		case kAudioObjectPropertyOwner:
		case kAudioDevicePropertyRelatedDevices:
			return sizeof(AudioObjectID);
		case kAudioObjectPropertyName:
		case kAudioObjectPropertyManufacturer:
		case kAudioDevicePropertyDeviceUID:
		case kAudioDevicePropertyModelUID:
			return sizeof(CFStringRef);
		case kAudioObjectPropertyOwnedObjects:
		case kAudioDevicePropertyStreams:
		case kAudioObjectPropertyControlList: {
			UInt32 len = 0;
			deviceList(a, 0, NULL, UINT32_MAX, &len, NULL);
			return len ? len : 1;
		}
		case kAudioDevicePropertyTransportType:
		case kAudioDevicePropertyClockDomain:
		case kAudioDevicePropertyDeviceIsAlive:
		case kAudioDevicePropertyDeviceIsRunning:
		case kAudioDevicePropertyDeviceCanBeDefaultDevice:
		case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
		case kAudioDevicePropertyLatency:
		case kAudioDevicePropertySafetyOffset:
		case kAudioDevicePropertyIsHidden:
		case kAudioDevicePropertyZeroTimeStampPeriod:
			return sizeof(UInt32);
		case kAudioDevicePropertyNominalSampleRate:
			return sizeof(Float64);
		case kAudioDevicePropertyAvailableNominalSampleRates:
			return sizeof(AudioValueRange);
		case kAudioDevicePropertyPreferredChannelsForStereo:
			return 2 * sizeof(UInt32);
		}
		return 0;
	case kStream:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass:
		case kAudioObjectPropertyClass:
			return sizeof(AudioClassID);
		case kAudioObjectPropertyOwner:
			return sizeof(AudioObjectID);
		case kAudioObjectPropertyOwnedObjects:
			return 0 + 1;   /* present, empty */
		case kAudioStreamPropertyIsActive:
		case kAudioStreamPropertyDirection:
		case kAudioStreamPropertyTerminalType:
		case kAudioStreamPropertyStartingChannel:
		case kAudioStreamPropertyLatency:
			return sizeof(UInt32);
		case kAudioStreamPropertyVirtualFormat:
		case kAudioStreamPropertyPhysicalFormat:
			return sizeof(AudioStreamBasicDescription);
		case kAudioStreamPropertyAvailableVirtualFormats:
		case kAudioStreamPropertyAvailablePhysicalFormats:
			return sizeof(AudioStreamRangedDescription);
		}
		return 0;
	}
	return 0;
}

static Boolean
HasProperty(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a)
{
	(void)d; (void)pid;
	return propSize(obj, a) != 0;
}

static OSStatus
IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
    Boolean *out)
{
	(void)d; (void)pid;
	if (propSize(obj, a) == 0)
		return kAudioHardwareUnknownPropertyError;
	/* sample rate and formats accept their only value */
	if (!out) return kAudioHardwareIllegalOperationError;
	AudioObjectPropertyAddress level;
	if (deviceLevel(obj, a, &level)) {
		*out = volumeWritable(level.mSelector);
		volumeMark(13, *out);
		return 0;
	}
	if (obj == kVolume && volumeWritable(a->mSelector)) volumeMark(14, 1);
	*out = (obj == kVolume && volumeWritable(a->mSelector)) ||
	    (obj == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) ||
	    (obj == kStream && (a->mSelector == kAudioStreamPropertyVirtualFormat ||
	    a->mSelector == kAudioStreamPropertyPhysicalFormat));
	return 0;
}

static OSStatus
GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
    UInt32 qs, const void *q, UInt32 *out)
{
	(void)d; (void)pid; (void)qs; (void)q;
	UInt32 n = propSize(obj, a);
	if (n == 0)
		return kAudioHardwareUnknownPropertyError;
	if (!out) return kAudioHardwareIllegalOperationError;
	if (obj == kDevice && (a->mSelector == kAudioObjectPropertyOwnedObjects ||
	    a->mSelector == kAudioDevicePropertyStreams || a->mSelector == kAudioObjectPropertyControlList))
		return deviceList(a, qs, q, UINT32_MAX, out, NULL);
	*out = (n == 1) ? 0 : n;   /* 1 = present but empty */
	return 0;
}

#define PUT(type, value) do { if (inSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; \
	*(type *)out = (value); *outSize = sizeof(type); return 0; } while (0)

static OSStatus
GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
    UInt32 qs, const void *q, UInt32 inSize, UInt32 *outSize, void *out)
{
	(void)d; (void)pid;
	if (propSize(obj, a) == 0)
		return kAudioHardwareUnknownPropertyError;
	if (!outSize || (!out && inSize)) return kAudioHardwareIllegalOperationError;
	AudioObjectPropertyAddress level;
	if (deviceLevel(obj, a, &level)) {
		volumeMark(16, 1);
		return volumeRead(&level, inSize, outSize, out);
	}
	switch (obj) {
	case kVolume: return volumeRead(a, inSize, outSize, out);
	case kPlugIn:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
		case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioPlugInClassID);
		case kAudioObjectPropertyOwner: PUT(AudioObjectID, kAudioObjectUnknown);
		case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR("OnePlus 2 port"));
		case kAudioPlugInPropertyResourceBundle: PUT(CFStringRef, CFSTR(""));
		case kAudioObjectPropertyOwnedObjects:
		case kAudioPlugInPropertyDeviceList: PUT(AudioObjectID, kDevice);
		case kAudioPlugInPropertyTranslateUIDToDevice: {
			CFStringRef uid = (qs == sizeof(CFStringRef) && q) ? *(const CFStringRef *)q : NULL;
			PUT(AudioObjectID, (uid && CFEqual(uid, CFSTR(kDeviceUID))) ? kDevice : kAudioObjectUnknown);
		}
		}
		break;
	case kDevice:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
		case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioDeviceClassID);
		case kAudioObjectPropertyOwner: PUT(AudioObjectID, kPlugIn);
		case kAudioObjectPropertyName: PUT(CFStringRef, CFSTR("Speaker"));
		case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR("OnePlus 2 port"));
		case kAudioDevicePropertyDeviceUID: PUT(CFStringRef, CFSTR(kDeviceUID));
		case kAudioDevicePropertyModelUID: PUT(CFStringRef, CFSTR(kModelUID));
		case kAudioDevicePropertyRelatedDevices: PUT(AudioObjectID, kDevice);
		case kAudioObjectPropertyOwnedObjects:
		case kAudioDevicePropertyStreams:
		case kAudioObjectPropertyControlList:
			return deviceList(a, qs, q, inSize, outSize, out);
		case kAudioDevicePropertyTransportType: PUT(UInt32, kAudioDeviceTransportTypeBuiltIn);
		case kAudioDevicePropertyClockDomain: PUT(UInt32, 0);
		case kAudioDevicePropertyDeviceIsAlive: PUT(UInt32, 1);
		case kAudioDevicePropertyDeviceIsRunning: {
			pthread_mutex_lock(&gLock);
			UInt32 running = gIORunning > 0;
			pthread_mutex_unlock(&gLock);
			PUT(UInt32, running);
		}
		case kAudioDevicePropertyDeviceCanBeDefaultDevice:
		case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
			volumeMark(10, a->mScope == kAudioObjectPropertyScopeOutput ? 1 :
			    a->mScope == kAudioObjectPropertyScopeInput ? 2 : 0);
			PUT(UInt32, a->mScope != kAudioObjectPropertyScopeInput);
		case kAudioDevicePropertyLatency:
		case kAudioDevicePropertySafetyOffset:
		case kAudioDevicePropertyIsHidden: PUT(UInt32, 0);
		case kAudioDevicePropertyZeroTimeStampPeriod: PUT(UInt32, kPeriod);
		case kAudioDevicePropertyNominalSampleRate: PUT(Float64, kRate);
		case kAudioDevicePropertyAvailableNominalSampleRates: {
			AudioValueRange r = { kRate, kRate };
			PUT(AudioValueRange, r);
		}
		case kAudioDevicePropertyPreferredChannelsForStereo:
			if (inSize < 2 * sizeof(UInt32))
				return kAudioHardwareBadPropertySizeError;
			((UInt32 *)out)[0] = 1;
			((UInt32 *)out)[1] = 2;
			*outSize = 2 * sizeof(UInt32);
			return 0;
		}
		break;
	case kStream:
		switch (a->mSelector) {
		case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
		case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioStreamClassID);
		case kAudioObjectPropertyOwner: PUT(AudioObjectID, kDevice);
		case kAudioObjectPropertyOwnedObjects: *outSize = 0; return 0;
		case kAudioStreamPropertyIsActive: PUT(UInt32, 1);
		case kAudioStreamPropertyDirection: PUT(UInt32, 0);   /* 0 = output */
		case kAudioStreamPropertyTerminalType: PUT(UInt32, kAudioStreamTerminalTypeSpeaker);
		case kAudioStreamPropertyStartingChannel: PUT(UInt32, 1);
		case kAudioStreamPropertyLatency: PUT(UInt32, 0);
		case kAudioStreamPropertyVirtualFormat:
		case kAudioStreamPropertyPhysicalFormat: PUT(AudioStreamBasicDescription, fmt());
		case kAudioStreamPropertyAvailableVirtualFormats:
		case kAudioStreamPropertyAvailablePhysicalFormats: {
			AudioStreamRangedDescription r;
			r.mFormat = fmt();
			r.mSampleRateRange.mMinimum = r.mSampleRateRange.mMaximum = kRate;
			PUT(AudioStreamRangedDescription, r);
		}
		}
		break;
	}
	return kAudioHardwareUnknownPropertyError;
}

static OSStatus
SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
    UInt32 qs, const void *q, UInt32 inSize, const void *in)
{
	(void)d; (void)pid; (void)qs; (void)q;
	if (!a) return kAudioHardwareUnknownPropertyError;
	if (obj == kVolume) return volumeWrite(a, inSize, in);
	AudioObjectPropertyAddress level;
	if (deviceLevel(obj, a, &level)) {
		volumeMark(17, 1);
		return volumeWrite(&level, inSize, in);
	}
	if (!in) return kAudioHardwareBadPropertySizeError;
	if (obj == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate && inSize == sizeof(Float64))
		return (*(const Float64 *)in == kRate) ? 0 : kAudioHardwareIllegalOperationError;
	if (obj == kStream && (a->mSelector == kAudioStreamPropertyVirtualFormat ||
	    a->mSelector == kAudioStreamPropertyPhysicalFormat) && inSize == sizeof(AudioStreamBasicDescription)) {
		AudioStreamBasicDescription f, expected=fmt();
		memcpy(&f,in,sizeof(f));
		if (f.mSampleRate==expected.mSampleRate && f.mFormatID==expected.mFormatID &&
		    f.mFormatFlags==expected.mFormatFlags && f.mBytesPerPacket==expected.mBytesPerPacket &&
		    f.mFramesPerPacket==expected.mFramesPerPacket && f.mBytesPerFrame==expected.mBytesPerFrame &&
		    f.mChannelsPerFrame==expected.mChannelsPerFrame && f.mBitsPerChannel==expected.mBitsPerChannel)
			return 0;
		s56_note(S56_FORMAT);
		return kAudioDeviceUnsupportedFormatError;
	}
	return kAudioHardwareUnsupportedOperationError;
}

/* ---------------------------------------------------------------- IO: keep time, drop samples */

static OSStatus
StartIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client)
{
	if (dev == kDevice) { volumeMark(11, 1); s56_note(S56_START); }
	(void)d; (void)dev; (void)client;
	pthread_mutex_lock(&gLock);
	if (gIORunning++ == 0) {
        /* First active HAL client opens one ring. */
        if (!sumire_pcm_open()) {
            --gIORunning;
            pthread_mutex_unlock(&gLock);
            return kAudioHardwareIllegalOperationError;
        }
		gAnchorHost = mach_absolute_time();
		gTimestampCount = 0;
	}
	pthread_mutex_unlock(&gLock);
	return 0;
}

static OSStatus
StopIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client)
{
	(void)d; (void)dev; (void)client;
	pthread_mutex_lock(&gLock);
	if (gIORunning > 0 && --gIORunning == 0) {
        sumire_pcm_close();
        if (dev == kDevice) s56_note(S56_STOP);
    }
	pthread_mutex_unlock(&gLock);
	return 0;
}

static OSStatus
GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, Float64 *sampleTime,
    UInt64 *hostTime, UInt64 *seed)
{
	(void)d; (void)dev; (void)client;
	pthread_mutex_lock(&gLock);
	UInt64 now = mach_absolute_time();
	Float64 ticksPerPeriod = gHostTicksPerFrame * kPeriod;
	/* advance to the latest period boundary not after now */
	while ((Float64)(now - gAnchorHost) >= ticksPerPeriod * (Float64)(gTimestampCount + 1))
		gTimestampCount++;
	*sampleTime = (Float64)gTimestampCount * kPeriod;
	*hostTime = gAnchorHost + (UInt64)(ticksPerPeriod * (Float64)gTimestampCount);
	*seed = 1;
	pthread_mutex_unlock(&gLock);
	return 0;
}

static OSStatus
WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, Boolean *will,
    Boolean *inPlace)
{
	(void)d; (void)dev; (void)client;
	*will = (op == kAudioServerPlugInIOOperationWriteMix);
	if (*will && dev == kDevice) s56_note(S56_WILL);
	*inPlace = true;
	return 0;
}

static OSStatus
BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, UInt32 frames,
    const AudioServerPlugInIOCycleInfo *ci)
{
	(void)d; (void)dev; (void)client; (void)op; (void)frames; (void)ci;
	return 0;
}

static OSStatus
DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, AudioObjectID stream, UInt32 client, UInt32 op,
    UInt32 frames, const AudioServerPlugInIOCycleInfo *ci, void *main, void *secondary)
{
	(void)d; (void)client; (void)ci; (void)secondary;
	if (op == kAudioServerPlugInIOOperationWriteMix)
		s56_count(dev,stream,frames,main);
	return 0;
}

static OSStatus
EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, UInt32 frames,
    const AudioServerPlugInIOCycleInfo *ci)
{
	(void)d; (void)dev; (void)client; (void)op; (void)frames; (void)ci;
	return 0;
}

/* ---------------------------------------------------------------- factory */

static AudioServerPlugInDriverInterface gInterface = {
	NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, AddDeviceClient,
	RemoveDeviceClient, PerformConfigChange, AbortConfigChange, HasProperty, IsPropertySettable,
	GetPropertyDataSize, GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp, WillDoIOOperation,
	BeginIOOperation, DoIOOperation, EndIOOperation
};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

__attribute__((visibility("default"))) void *
OP2NullAudio_Create(CFAllocatorRef alloc, CFUUIDRef type)
{
	(void)alloc;
	if (!CFEqual(type, kAudioServerPlugInTypeUUID))
		return NULL;
	volumeMark(1, 1);
	return &gInterfacePtr;
}

/*
 * mediaserverd is where iOS 12 decodes video for apps (remote VideoToolbox sessions), and it loads this plug-in at
 * startup: bring the software H.264 decoder along (userland/op2video, registers itself for 'avc1' when loaded).
 */
__attribute__((constructor)) static void
op2_load_video_decoders(void)
{
	const char *p = getprogname();
	if (p && strcmp(p, "mediaserverd") == 0)
		dlopen("/usr/local/lib/libop2h264.dylib", RTLD_NOW);
}
