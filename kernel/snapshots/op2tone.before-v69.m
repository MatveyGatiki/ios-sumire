/* Based on ios-base/userland/op2tools/op2tone.m, adapted for a single
 * mobile output check. No recording. Empty media schema only in RAM. */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <errno.h>
#include <dlfcn.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "Media.inc"

extern int __kdebug_trace64(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t)
    __attribute__((weak_import));
static unsigned returned;
static void note(unsigned step, int32_t status, uint32_t count)
{
    (void)__kdebug_trace64(0x2104b45cu,0x534d3538u,step,(uint32_t)status,count);
}
static void done(void *ctx, AudioQueueRef queue, AudioQueueBufferRef buffer)
{
    (void)ctx; (void)queue; (void)buffer;
    __atomic_fetch_add(&returned,1u,__ATOMIC_RELAXED);
}
static int32_t result(BOOL ok, NSError *error)
{
    return ok ? 0 : error ? (int32_t)error.code : -1;
}
static uint32_t hzValue(double hz)
{
    return isfinite(hz) && hz>0 && hz<=384000 ? (uint32_t)hz : 0;
}

/* CoreAudio on 16H81 exports the property reader, but the iPhone SDK
 * omits its declaration. Read only output properties, never log IDs.
 * Selectors follow AudioHardware.h and AudioHardwareBase.h (10.14). */
typedef struct { UInt32 selector,scope,element; } SumireAddress;
typedef OSStatus (*SumireProperty)(UInt32,const SumireAddress *,UInt32,const void *,UInt32 *,void *);
static OSStatus readHal(SumireProperty get,UInt32 obj,UInt32 sel,UInt32 scope,
                        CFStringRef uid,void *out,UInt32 expected)
{
    SumireAddress a={sel,scope,0};
    UInt32 size=expected;
    OSStatus err=get(obj,&a,uid ? sizeof(uid) : 0,uid ? &uid : NULL,&size,out);
    return err ? err : size==expected ? 0 : kAudio_ParamError;
}

/* В 16H81 dOut работает даже при отсутствии uidd. Сравниваем строки
 * внутри процесса. В журнал попадают только классы, счётчики и ошибки. */
typedef OSStatus (*SumirePropertySize)(UInt32,const SumireAddress *,UInt32,const void *,UInt32 *);
static OSStatus readUID(SumireProperty get,UInt32 obj,CFStringRef queue,
                        UInt32 *current,UInt32 *op2)
{
    CFStringRef ident=NULL;
    OSStatus err=readHal(get,obj,'uid ','glob',NULL,&ident,sizeof ident);
    if (err) return err;
    if (!ident) return kAudio_ParamError;
    if (CFGetTypeID(ident)!=CFStringGetTypeID() || !CFStringGetLength(ident)) err=kAudio_ParamError;
    else {
        if (CFEqual(ident,queue)) *current=obj;
        if (CFEqual(ident,CFSTR("OP2NullAudio_Device"))) *op2=obj;
    }
    CFRelease(ident);
    return err;
}

static void describeRoute(SumireProperty get,UInt32 obj,unsigned step)
{
    UInt32 transport=0,owner=0;
    OSStatus err=readHal(get,obj,'tran','glob',NULL,&transport,sizeof transport);
    note(step,err,err || !transport ? 0 : transport=='bltn' ? 1 : transport=='virt' ? 2 : 3);
    err=readHal(get,obj,'stdv','glob',NULL,&owner,sizeof owner);
    unsigned tag=0;
    if (!err && owner) {
        CFStringRef bundle=NULL;
        err=readHal(get,owner,'piid','glob',NULL,&bundle,sizeof bundle);
        if (!err && bundle) {
            if (CFGetTypeID(bundle)==CFStringGetTypeID() && CFStringGetLength(bundle))
                tag=CFEqual(bundle,CFSTR("com.apple.audio.CoreAudio.VirtualAudio")) ? 1 : 2;
            CFRelease(bundle);
        }
    }
    note(step+1,err,tag);
}

static void routeProbe(SumireProperty get,SumirePropertySize getSize,CFStringRef uid)
{
    if (!get) { note(37,-4,0); return; }
    UInt32 current=0,system=0,op2=0;
    OSStatus err=readHal(get,1,'dOut','glob',NULL,&system,sizeof system);
    if (err) system=0;
    note(38,err,system!=0);
    BOOL systemUID=NO;
    if (system) {
        err=readUID(get,system,uid,&current,&op2);
        systemUID=!err;
        note(48,err,!err);
        describeRoute(get,system,50);
    }
    SumireAddress list={'dev#','glob',0};
    UInt32 devices[32]={0},size=0,bad=0;
    err=getSize ? getSize(1,&list,0,NULL,&size) : -4;
    if (!err && (size>sizeof devices || size%sizeof(UInt32))) err=kAudio_ParamError;
    if (!err && size) err=readHal(get,1,'dev#','glob',NULL,devices,size);
    note(49,err,err ? 0 : size/sizeof(UInt32));
    if (!err) {
        for (unsigned k=0;k<size/sizeof(UInt32);k++) {
            UInt32 obj=devices[k];
            if (obj==system && obj && systemUID) continue;
            if (obj<=1 || readUID(get,obj,uid,&current,&op2)) ++bad;
        }
        note(52,0,bad);
    }
    note(37,current ? 0 : err,current!=0);
    note(39,op2 ? 0 : err,op2!=0);
    if (current && system) note(40,0,current==system);
    if (current && op2) note(41,0,current==op2);
    if (system && op2) note(42,0,system==op2);
    if (current && current!=system) describeRoute(get,current,43);
    if (op2) {
        UInt32 flag=0;
        err=readHal(get,op2,'livn','glob',NULL,&flag,sizeof flag);
        note(45,err,!err && flag!=0);
        flag=0;
        err=readHal(get,op2,'dflt','outp',NULL,&flag,sizeof flag);
        note(46,err,!err && flag!=0);
        flag=0;
        err=readHal(get,op2,'goin','glob',NULL,&flag,sizeof flag);
        note(47,err,!err && flag!=0);
    }
}

/* AudioHardware.h 10.14. Только виртуальный выход проекта, идентификатор
 * и формат проверяются ещё раз перед созданием клиента. Данные входа
 * не читаются. Тест не меняет устройство по умолчанию. */
typedef OSStatus (*S68Proc)(UInt32,const AudioTimeStamp *,const AudioBufferList *,
                           const AudioTimeStamp *,AudioBufferList *,const AudioTimeStamp *,void *);
typedef OSStatus (*S68Create)(UInt32,S68Proc,void *,S68Proc *);
typedef OSStatus (*S68Control)(UInt32,S68Proc);
typedef struct {
    UInt32 device;
    unsigned calls,frames,bad,sent;
    float wave[120];
} S68Output;

/* Живёт до завершения процесса даже при ошибке Stop или Destroy. */
static S68Output s68sink;
static OSStatus s68Fill(UInt32 dev,const AudioTimeStamp *now,const AudioBufferList *in,
                        const AudioTimeStamp *it,AudioBufferList *out,const AudioTimeStamp *ot,
                        void *user)
{
    (void)now; (void)in; (void)it; (void)ot;
    S68Output *s=user;
    if (!s) return 0;
    __atomic_fetch_add(&s->calls,1u,__ATOMIC_RELAXED);
    if (dev!=s->device || !out || out->mNumberBuffers!=1 ||
        out->mBuffers[0].mNumberChannels!=2 || !out->mBuffers[0].mData ||
        ((uintptr_t)out->mBuffers[0].mData & 3u) ||
        !out->mBuffers[0].mDataByteSize || out->mBuffers[0].mDataByteSize>8192u*8u ||
        out->mBuffers[0].mDataByteSize%8u) {
        __atomic_fetch_add(&s->bad,1u,__ATOMIC_RELAXED);
        return 0;
    }
    unsigned n=out->mBuffers[0].mDataByteSize/8u;
    unsigned start=__atomic_fetch_add(&s->frames,n,__ATOMIC_RELAXED);
    float *samples=out->mBuffers[0].mData;
    unsigned active=0;
    for (unsigned i=0;i<n;++i) {
        unsigned t=start+i;
        float v=0;
        if (t>=960 && t<10560) {
            unsigned j=t-960;
            unsigned gain=j<480 ? j : j>9119 ? 9599-j : 480;
            v=s->wave[j%120]*((float)gain/480.f);
            active+=v!=0;
        }
        samples[2*i]=samples[2*i+1]=v;
    }
    __atomic_fetch_add(&s->sent,active,__ATOMIC_RELAXED);
    return 0;
}
static unsigned s68Count(const unsigned *n)
{
    unsigned x=__atomic_load_n(n,__ATOMIC_RELAXED);
    return x>480000u ? 480000u : x;
}
static void s68Direct(SumireProperty get,S68Create create,S68Control start,
                      S68Control stop,S68Control destroy,void (*waitForIO)(void))
{
    if (!get || !create || !start || !stop || !destroy) { note(53,-4,0); return; }
    note(53,0,1);
    UInt32 dev=0,op2=0,current=0,alive=0,stream=0;
    OSStatus st=readHal(get,1,'dOut','glob',NULL,&dev,sizeof dev);
    if (!st && dev>1) st=readUID(get,dev,CFSTR("OP2NullAudio_Device"),&current,&op2);
    if (!st && dev>1 && op2==dev) st=readHal(get,dev,'livn','glob',NULL,&alive,sizeof alive);
    note(54,st,!st && alive==1);
    if (st || alive!=1) return;
    st=readHal(get,dev,'stm#','outp',NULL,&stream,sizeof stream);
    note(55,st,!st && stream>1 && stream!=dev);
    if (st || stream<=1 || stream==dev) return;
    AudioStreamBasicDescription f={0};
    st=readHal(get,stream,'sfmt','glob',NULL,&f,sizeof f);
    BOOL valid=!st && f.mSampleRate==48000 && f.mFormatID==kAudioFormatLinearPCM &&
        f.mFormatFlags==(kAudioFormatFlagIsFloat|kAudioFormatFlagsNativeEndian|kAudioFormatFlagIsPacked) &&
        f.mFramesPerPacket==1 && f.mBytesPerFrame==8 && f.mBytesPerPacket==8 &&
        f.mChannelsPerFrame==2 && f.mBitsPerChannel==32;
    note(56,st,valid);
    if (!valid) return;
    S68Output *s=&s68sink;
    s->device=dev;
    for (unsigned i=0;i<120;++i) s->wave[i]=0.004f*sinf(2.f*(float)M_PI*i/120.f);
    S68Proc proc=NULL;
    st=create(dev,s68Fill,s,&proc);
    note(57,st,!st && proc!=NULL);
    if (st || !proc) return;
    st=start(dev,proc);
    note(58,st,!st);
    if (!st) {
        waitForIO();
        note(62,stop(dev,proc),0);
    }
    note(63,destroy(dev,proc),0);
    note(59,0,s68Count(&s->calls));
    note(60,0,s68Count(&s->frames));
    note(61,0,s68Count(&s->bad));
    note(64,0,s68Count(&s->sent));
}

static void checkQueue(AudioQueueRef q,AVAudioSession *session,unsigned step)
{
    Float64 rate=0;
    UInt32 size=sizeof(rate);
    OSStatus st=AudioQueueGetProperty(q,kAudioQueueDeviceProperty_SampleRate,&rate,&size);
    note(step+0,st,size==sizeof(rate) && !st ? hzValue(rate) : 0);
    UInt32 channels=0;
    size=sizeof(channels);
    st=AudioQueueGetProperty(q,kAudioQueueDeviceProperty_NumberChannels,&channels,&size);
    note(step+1,st,size==sizeof(channels) && !st && channels<=128 ? channels : 0);
    note(step+2,0,(uint32_t)session.currentRoute.outputs.count);
    note(step+3,0,hzValue(session.sampleRate));
    /* Only classify the queue's current device. Never print the UID. */
    CFStringRef device=NULL;
    size=sizeof(device);
    OSStatus route=AudioQueueGetProperty(q,kAudioQueueProperty_CurrentDevice,&device,&size);
    unsigned kind=0;
    if (!route && size==sizeof(device) && device && CFGetTypeID(device)==CFStringGetTypeID()) {
        if (CFEqual(device,CFSTR("OP2NullAudio_Device"))) kind=1;
        else if (CFStringHasPrefix(device,CFSTR("VirtualAudio"))) kind=2;
        else if (CFStringGetLength(device)) kind=3;
        if (kind && (step==22 || step==30))
            routeProbe((SumireProperty)dlsym(RTLD_DEFAULT,"AudioObjectGetPropertyData"),
                       (SumirePropertySize)dlsym(RTLD_DEFAULT,"AudioObjectGetPropertyDataSize"),device);
        CFRelease(device);
    }
    note(step==26 ? 34 : step==22 ? 35 : 36,route,kind);
}

static void play(AVAudioSession *session)
{
    AudioStreamBasicDescription fmt = {48000,kAudioFormatLinearPCM,
        kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked,8,1,8,2,32,0};
    AudioQueueRef q = NULL;
    OSStatus st = AudioQueueNewOutput(&fmt,done,NULL,NULL,NULL,0,&q);
    note(7,st,q!=NULL);
    if (st || !q) return;
    @try {
        /* Let iOS select the route. Keep a baseline even when start fails. */
        checkQueue(q,session,26);
        /* Six fixed 50 ms buffers, 440 Hz at -48 dBFS, 10 ms fade. */
        for (unsigned i=0; i<6; i++) {
            AudioQueueBufferRef b = NULL;
            st=AudioQueueAllocateBuffer(q,2400*8,&b);
            if (st || !b || !b->mAudioData || b->mAudioDataBytesCapacity < 2400*8) {
                note(8,st ? st : -1,i);
                return;
            }
            float *out=b->mAudioData;
            for (unsigned j=0; j<2400; j++) {
                unsigned k=i*2400+j;
                float gain=fminf(480.f,fminf((float)k,(float)(14399-k)))/480.f;
                float x=0.004f*gain*sinf(2.f*(float)M_PI*440.f*(float)k/48000.f);
                out[2*j]=out[2*j+1]=x;
            }
            b->mAudioDataByteSize=2400*8;
            st=AudioQueueEnqueueBuffer(q,b,0,NULL);
            if (st) { note(9,st,i); return; }
        }
        note(9,0,6);
        st=AudioQueueStart(q,NULL);
        note(10,st,0);
        if (st) {
            checkQueue(q,session,30);
            return;
        }
        for (unsigned n=0; n<2; n++) {
            usleep(n ? 400000 : 100000);
            AudioTimeStamp ts={0};
            st=AudioQueueGetCurrentTime(q,NULL,&ts,NULL);
            BOOL valid=!st && (ts.mFlags & kAudioTimeStampSampleTimeValid) &&
                isfinite(ts.mSampleTime) && ts.mSampleTime>=0 && ts.mSampleTime<=480000;
            note(11+n,st,valid ? (uint32_t)ts.mSampleTime : UINT32_MAX);
            if (!n) checkQueue(q,session,22);
        }
        note(13,0,__atomic_load_n(&returned,__ATOMIC_RELAXED));
        note(14,AudioQueueStop(q,true),0);
    } @finally {
        note(15,AudioQueueDispose(q,true),0);
    }
}
static void waitForDirectOutput(void) { usleep(340000); }
static void probe(void)
{
    AVAudioSession *session=[AVAudioSession sharedInstance];
    NSError *error=nil;
    BOOL ok=[session setCategory:AVAudioSessionCategoryPlayback error:&error];
    note(2,result(ok,error),ok);
    if (!ok) return;
    error=nil;
    ok=[session setPreferredSampleRate:48000 error:&error];
    note(20,result(ok,error),ok);
    error=nil;
    ok=[session setActive:YES error:&error];
    note(3,result(ok,error),ok);
    if (!ok) return;
    @try {
        note(4,0,(uint32_t)session.currentRoute.outputs.count);
        note(5,0,hzValue(session.sampleRate));
        note(6,0,(uint32_t)session.outputNumberOfChannels);
        play(session);
        s68Direct((SumireProperty)dlsym(RTLD_DEFAULT,"AudioObjectGetPropertyData"),
            (S68Create)dlsym(RTLD_DEFAULT,"AudioDeviceCreateIOProcID"),
            (S68Control)dlsym(RTLD_DEFAULT,"AudioDeviceStart"),
            (S68Control)dlsym(RTLD_DEFAULT,"AudioDeviceStop"),
            (S68Control)dlsym(RTLD_DEFAULT,"AudioDeviceDestroyIOProcID"),waitForDirectOutput);
    } @finally {
        error=nil;
        ok=[session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&error];
        note(16,result(ok,error),ok);
    }
}
int main(void)
{
    if (getuid()!=501 || geteuid()!=501 || !__kdebug_trace64) return 1;
    note(1,0,0);
    for (unsigned i=0; i<300; i++) {
        uint32_t ready=0;
        size_t size=sizeof(ready);
        if (sysctlbyname("kern.sumire_tone",&ready,&size,NULL,0) || size!=sizeof(ready)) {
            note(18,errno,0);
            return 1;
        }
        if (ready==58) {
            signal(SIGALRM,SIG_DFL);
            alarm(10);
            @autoreleasepool {
                int media=s68Media("/private/var",501);
                note(65,media,media==SQLITE_OK);
                @try { probe(); }
                @catch (NSException *e) { (void)e; note(17,-1,0); }
            }
            alarm(0);
            note(19,0,0);
            return 0;
        }
        sleep(1);
    }
    note(18,ETIMEDOUT,0);
    return 1;
}
