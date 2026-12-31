/* Exercise the actual HAL entry points under Address, UndefinedBehavior and Thread Sanitizers. */
#define SUMIRE_HOST_TEST 1
#include "OP2NullAudio.c"
#include <assert.h>
#include <stdio.h>

static void writeMix(unsigned dev, unsigned stream, unsigned n, void *buf)
{
    assert(DoIOOperation(NULL,dev,stream,0,kAudioServerPlugInIOOperationWriteMix,n,NULL,buf,NULL)==0);
}

static atomic_uint completed;
enum { nWorkers=4, iterations=20000 };
static void *send_frames(void *arg)
{
    (void)arg;
    Float32 b[]={0,0,0.25f,-0.25f,0,0,-0.5f,0};
    for (unsigned i=0;i<iterations;++i) writeMix(kDevice,kStream,4,b);
    atomic_fetch_add_explicit(&completed,1,memory_order_release);
    return NULL;
}

static void test_mix(void)
{
    s56_note(S56_READY);
    Boolean yes=1, inPlace=0;
    assert(!WillDoIOOperation(NULL,kDevice,1,kAudioServerPlugInIOOperationReadInput,&yes,&inPlace));
    assert(!yes);
    assert(!DoIOOperation(NULL,kDevice,kStream,1,kAudioServerPlugInIOOperationReadInput,5000,NULL,NULL,NULL));
    struct s56_report r=s56_collect();
    assert(r.flags==S56_READY && !r.frames && !r.nonzero);
    assert(!WillDoIOOperation(NULL,kDevice,1,kAudioServerPlugInIOOperationWriteMix,&yes,&inPlace));
    assert(yes && inPlace);
    assert(!StartIO(NULL,kDevice,1) && !StartIO(NULL,kDevice,2));
    Float32 silent[]={0,-0.0f};
    writeMix(kDevice,kStream,1,silent);
    r=s56_collect();
    assert(r.flags==(S56_READY|S56_WILL|S56_START|S56_WRITE) && r.frames==1 && !r.nonzero);
    Float32 special[]={0,-0x1p-16f,0,-0x1p-15f,0,INFINITY,NAN,1,0,0};
    unsigned char buf[sizeof(special)+1];
    memcpy(buf+1,special,sizeof(special));
    writeMix(kDevice,kStream,5,buf+1);
    assert(!memcmp(buf+1,special,sizeof(special)));
    r=s56_collect();
    assert(r.frames==5 && r.nonzero==2 && (r.flags&S56_RIGHT) && !(r.flags&S56_LEFT));
    assert(r.flags&S56_NONFINITE);
    assert(!StopIO(NULL,kDevice,1));
    assert(!(s56_collect().flags&S56_STOP));
    Float32 *big=calloc(2*S56_LIMIT,sizeof(Float32));
    assert(big);
    big[2*S56_LIMIT-2]=-1;
    writeMix(kDevice,kStream,S56_LIMIT,big);
    free(big);
    assert(!StopIO(NULL,kDevice,2));
    r=s56_collect();
    assert(r.frames==S56_LIMIT && r.nonzero==1 && (r.flags&S56_LEFT) && (r.flags&S56_STOP));
    writeMix(kDevice,kStream,S56_LIMIT+1,silent);
    writeMix(kDevice,kStream,0,silent);
    writeMix(kDevice,kStream,1,NULL);
    writeMix(kDevice,1,1024,silent);
    writeMix(1,kStream,1024,silent);
    r=s56_collect();
    assert(!r.frames && !r.nonzero && (r.flags&S56_LAYOUT));
}

static void test_format(void)
{
    AudioObjectPropertyAddress a={kAudioStreamPropertyPhysicalFormat,kAudioObjectPropertyScopeGlobal,0};
    AudioStreamBasicDescription f=fmt();
    assert(!SetPropertyData(NULL,kStream,0,&a,0,NULL,sizeof(f),&f));
    f.mFormatFlags|=kAudioFormatFlagIsNonInterleaved;
    assert(SetPropertyData(NULL,kStream,0,&a,0,NULL,sizeof(f),&f)==kAudioDeviceUnsupportedFormatError);
    a.mSelector=kAudioStreamPropertyVirtualFormat;
    f=fmt();
    f.mBytesPerFrame=4;
    assert(SetPropertyData(NULL,kStream,0,&a,0,NULL,sizeof(f),&f)==kAudioDeviceUnsupportedFormatError);
    assert(s56_collect().flags&S56_FORMAT);
}

int main(void)
{
    test_mix();
    test_format();
    pthread_t worker[nWorkers];
    for(unsigned i=0;i<nWorkers;++i) assert(!pthread_create(&worker[i],NULL,send_frames,NULL));
    uint64_t n=0;
    for(;;) {
        unsigned done=atomic_load_explicit(&completed,memory_order_acquire);
        struct s56_report r=s56_collect();
        assert(r.nonzero*2==r.frames);
        n+=r.frames;
        if(done==nWorkers) break;
    }
    for(unsigned i=0;i<nWorkers;++i) assert(!pthread_join(worker[i],NULL));
    assert(n==4*nWorkers*iterations);
    printf("WriteMix: silence, single channels, float edge cases, byte order, bounds, ASBD, %llu concurrent frames OK\n",
        (unsigned long long)n);
    return 0;
}
