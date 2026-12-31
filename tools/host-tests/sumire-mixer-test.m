/* Стенд macOS. Системный микшер заменён явной передачей готового блока
 * в WriteMix. Код клиента, HAL и статическая библиотека PCM настоящие.
 * Установки плагина, воспроизведения и доступа к аппаратуре нет. */
#define main route_suite_main
#include "sumire-route-test.m"
#undef main
#define SUMIRE_HOST_TEST 1
#include "OP2NullAudio.c"

static unsigned linked, attached, bytesPerBlock;
static unsigned long long measured, delivered;

static OSStatus mixerProperty(UInt32 obj, const SumireAddress *a, UInt32 n,
                              const void *q, UInt32 *size, void *out)
{
    assert(!n && !q && !a->element);
    if (obj == 1) {
        assert(a->selector=='dOut' && a->scope=='glob' && *size==4);
        *(UInt32 *)out=kDefault;
        return 0;
    }
    assert(obj==kDefault || obj==kStream);
    if (stopped && attached) {
        assert(!StopIO(NULL,kDevice,1));
        attached=0;
    }
    if (a->selector=='gone') {
        /* Состояние всех клиентов сообщает системный микшер. */
        assert(obj==kDefault && *size==4);
        *(UInt32 *)out=attached;
        return 0;
    }
    unsigned local=obj==kDefault ? kDevice : kStream;
    AudioObjectPropertyAddress addr={a->selector,a->scope,a->element};
    UInt32 bytes=0;
    OSStatus rc=GetPropertyDataSize(NULL,local,0,&addr,n,q,&bytes);
    if (rc) return rc;
    assert(bytes==*size);
    return GetPropertyData(NULL,local,0,&addr,n,q,bytes,size,out);
}

static void feedMixer(void)
{
    assert(started && !waited++ && !attached);
    if (linked) {
        Boolean can=0, inPlace=0;
        assert(!WillDoIOOperation(NULL,kDevice,1,kAudioServerPlugInIOOperationWriteMix,&can,&inPlace));
        assert(can && inPlace && !StartIO(NULL,kDevice,1));
        attached=1;
    }
    AudioStreamBasicDescription expected=fmt();
    assert(!memcmp(&format,&expected,sizeof expected));
    Float32 b[8194];
    unsigned left=13824;
    while (left) {
        unsigned count=bytesPerBlock/8;
        if (count>left) count=left;
        assert(count && count<=4096);
        for (unsigned i=0;i<2*count+2;i++) b[i]=1;
        AudioBufferList out={1,{{2,count*8,b+1}}};
        AudioUnitRenderActionFlags flags=0;
        assert(!hook.inputProc(hook.inputProcRefCon,&flags,&stamp,0,count,&out));
        assert(b[0]==1 && b[2*count+1]==1);
        for (unsigned i=0;i<count;i++) {
            float sample=b[1+2*i];
            assert(isfinite(sample) && sample==b[2+2*i] && fabsf(sample)<=0.004f);
            measured+=sample!=0;
        }
        if (linked) {
            assert(!DoIOOperation(NULL,kDevice,kStream,1,kAudioServerPlugInIOOperationWriteMix,
                                  count,NULL,b+1,NULL));
            delivered+=count;
        }
        left-=count;
    }
}

static unsigned long long exercise(unsigned test, unsigned connect, unsigned frames, float level)
{
    assert(!gIORunning && !attached);
    scenario=test;
    linked=connect;
    bytesPerBlock=frames*8;
    opened=started=stopped=closed=waited=initialized=cleaned=readouts=0;
    measured=delivered=0;
    memset(events,0,sizeof events);
    memset(&s69sink,0,sizeof s69sink);
    AudioObjectPropertyAddress gain={kAudioLevelControlPropertyScalarValue,kAudioObjectPropertyScopeGlobal,0};
    assert(!SetPropertyData(NULL,kVolume,0,&gain,0,NULL,sizeof(level),&level));
    unsigned long long base=atomic_load(&sumire_pcm_converted);
    unsigned long long active=atomic_load(&sumire_pcm_active);
    unsigned long long lost=atomic_load(&sumire_pcm_dropped);
    (void)s56_collect();
    s69Remote(mixerProperty,feedMixer);
    assert(!gIORunning && !attached && stopped && waited && cleaned && closed);
    expect(74,test==29?kFail:test==30?kAudio_ParamError:0,test==0);
    expect(80,0,(13824+frames-1)/frames);
    expect(81,0,13824);
    expect(82,0,0);
    expect(83,0,(unsigned)measured);
    for (unsigned i=84;i<=96;i+=6) {
        expect(i,0,linked && i==90);
        expect(i+1,0,linked && i==90);
        expect(i+2,0,1);
        expect(i+3,0,i==90);
        expect(i+4,0,48000);
        expect(i+5,0,2);
    }
    for (unsigned i=106;i<=111;i++) expect(i,0,1);
    struct s56_report r=s56_collect();
    assert(r.frames==delivered && r.nonzero==(linked ? measured : 0));
    assert(atomic_load(&sumire_pcm_converted)-base==delivered);
    assert(atomic_load(&sumire_pcm_dropped)==lost);
    active=atomic_load(&sumire_pcm_active)-active;
    if (!test) assert(measured>9200 && measured<9600);
    else assert(!measured);
    if (test || !linked || level<=0.4375f) assert(!active);
    else if (level==0.5f) assert(active>0 && active<measured);
    else if (level==1) assert(active>9000 && active<=measured);
    return active;
}

int main(void)
{
    @autoreleasepool {
        unsigned sizes[]={1,63,127,240,479,512,961,1024,2048,4096};
        float levels[]={0,0.4375f,0.5f,0.75f,1};
        unsigned modes[]={0,28,29,30};
        unsigned cases=0;
        for (unsigned m=0;m<sizeof(modes)/sizeof(*modes);m++)
        for (unsigned c=0;c<2;c++)
        for (unsigned v=0;v<sizeof(levels)/sizeof(*levels);v++) {
            unsigned long long first=0;
            for (unsigned j=0;j<sizeof(sizes)/sizeof(*sizes);j++) {
                unsigned long long actual=exercise(modes[m],c,sizes[j],levels[v]);
                if (!j) first=actual;
                assert(actual==first);
                cases++;
            }
            if (m==0 && c==1)
                printf("level=%.4f input=%llu active_s16=%llu\n",levels[v],measured,first);
        }
        printf("RemoteIO test mixer -> WriteMix -> Rust PCM: %u cases, no device IO\n",cases);
    }
    return 0;
}
