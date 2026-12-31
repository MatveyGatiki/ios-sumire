/* Based on ios-base/userland/op2tools/op2tone.m, adapted for a single
 * mobile AudioQueue probe. Only synthesized output, no recording or files. */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include <unistd.h>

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

static void checkQueue(AudioQueueRef q,AVAudioSession *session)
{
    Float64 rate=0;
    UInt32 size=sizeof(rate);
    OSStatus st=AudioQueueGetProperty(q,kAudioQueueDeviceProperty_SampleRate,&rate,&size);
    note(22,st,size==sizeof(rate) && !st ? hzValue(rate) : 0);
    UInt32 channels=0;
    size=sizeof(channels);
    st=AudioQueueGetProperty(q,kAudioQueueDeviceProperty_NumberChannels,&channels,&size);
    note(23,st,size==sizeof(channels) && !st && channels<=128 ? channels : 0);
    note(24,0,(uint32_t)session.currentRoute.outputs.count);
    note(25,0,hzValue(session.sampleRate));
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
        /* With no published default route, ask only this disposable queue
         * to use the lab's own silent output. Never touch system defaults. */
        if (!session.currentRoute.outputs.count) {
            CFStringRef device=CFSTR("OP2NullAudio_Device");
            st=AudioQueueSetProperty(q,kAudioQueueProperty_CurrentDevice,&device,sizeof(device));
            note(21,st,!st);
        }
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
        if (st) return;
        for (unsigned n=0; n<2; n++) {
            usleep(n ? 400000 : 100000);
            AudioTimeStamp ts={0};
            st=AudioQueueGetCurrentTime(q,NULL,&ts,NULL);
            BOOL valid=!st && (ts.mFlags & kAudioTimeStampSampleTimeValid) &&
                isfinite(ts.mSampleTime) && ts.mSampleTime>=0 && ts.mSampleTime<=480000;
            note(11+n,st,valid ? (uint32_t)ts.mSampleTime : UINT32_MAX);
            if (!n) checkQueue(q,session);
        }
        note(13,0,__atomic_load_n(&returned,__ATOMIC_RELAXED));
        note(14,AudioQueueStop(q,true),0);
    } @finally {
        note(15,AudioQueueDispose(q,true),0);
    }
}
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
