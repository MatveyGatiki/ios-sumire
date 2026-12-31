/* Run against the real plug-in source and its supplied AudioServerPlugIn headers.
 * clang -std=c11 -fsanitize=address,undefined -I<op2audio>/include -I<op2audio>
 *     -framework CoreFoundation sumire-volume-test.c -o volume-test
 */
#define SUMIRE_HOST_TEST 1
#include "OP2NullAudio.c"
#include <stdio.h>
#include <assert.h>

static atomic_uint calls, deviceCalls;
static const UInt32 global = kAudioObjectPropertyScopeGlobal;
static const UInt32 output = kAudioObjectPropertyScopeOutput;
static const UInt32 input = kAudioObjectPropertyScopeInput;
static AudioObjectPropertyAddress attr(UInt32 sel, UInt32 scope)
{
    return (AudioObjectPropertyAddress){sel,scope,0};
}
static Float32 value(UInt32 sel)
{
    AudioObjectPropertyAddress a=attr(sel,global);
    UInt32 bytes=0;
    Float32 out=55;
    assert(!GetPropertyData(NULL,4,0,&a,0,NULL,sizeof(out),&bytes,&out));
    assert(bytes==4 && isfinite(out));
    return out;
}
static OSStatus changed(AudioServerPlugInHostRef host, AudioObjectID dev, UInt32 n,
    const AudioObjectPropertyAddress *a)
{
    assert(host && n==2);
    if (dev==2) {
        assert(a[0].mSelector=='volm' && a[1].mSelector=='vold');
        for (unsigned i=0;i<n;i++) {
            assert(a[i].mScope==output && !a[i].mElement);
            Float32 q;
            UInt32 bytes;
            assert(!GetPropertyData(NULL,2,0,&a[i],0,NULL,4,&bytes,&q));
            assert(bytes==4 && isfinite(q));
        }
        atomic_fetch_add(&deviceCalls,1u);
        return 0;
    }
    assert(dev==4);
    assert(a[0].mSelector==kAudioLevelControlPropertyScalarValue);
    assert(a[1].mSelector==kAudioLevelControlPropertyDecibelValue);
    for (unsigned i=0;i<n;++i) assert(a[i].mScope==global && !a[i].mElement);
    /* This immediately re-enters the driver's read side. */
    Float32 s=value(a[0].mSelector), d=value(a[1].mSelector);
    assert(s>=0 && s<=1 && d>=OP2_MIN_DB && d<=0);
    atomic_fetch_add(&calls,1u);
    return 0;
}
static void list(unsigned selector,unsigned scope,unsigned qs,const void *q,unsigned expected)
{
    AudioObjectPropertyAddress a=attr(selector,scope);
    assert(HasProperty(NULL,2,0,&a));
    UInt32 n=0xba;
    assert(!GetPropertyDataSize(NULL,2,0,&a,qs,q,&n));
    unsigned len=((expected&1u)!=0)+((expected&2u)!=0)+((expected&4u)!=0);
    assert(n==4*len);
    for (unsigned b=0;b<=12;++b) {
        unsigned char buf[16];
        memset(buf,0xa5,sizeof(buf));
        UInt32 actual=15;
        assert(!GetPropertyData(NULL,2,0,&a,qs,q,b,&actual,b?buf+1:NULL));
        assert(actual==(n<=b ? n : b/4*4));
        assert(buf[0]==0xa5);
        for (unsigned j=actual+1;j<sizeof(buf);j++) assert(buf[j]==0xa5);
        UInt32 ids[3]={};
        memcpy(ids,buf+1,actual);
        unsigned i=0;
        for (unsigned j=0;j<3 && i<actual/4;j++)
            if (expected&(1u<<j)) { assert(ids[i]==3+j); ++i; }
        assert(i==actual/4);
    }
}
static void checkObjects(void)
{
#ifdef S71_CONTROL
    const unsigned source=4;
#else
    const unsigned source=0;
#endif
    AudioClassID classes[]={kAudioStreamClassID,kAudioControlClassID,kAudioLevelControlClassID,
        kAudioVolumeControlClassID,kAudioObjectClassID,kAudioDeviceClassID};
    for (unsigned i=0;i<3;++i) {
        unsigned scope=i==2 ? input : i==1 ? output : global;
        list(kAudioDevicePropertyStreams,scope,0,NULL,i<2?1:0);
        list(kAudioObjectPropertyControlList,scope,0,NULL,i<2?2|source:0);
        list(kAudioObjectPropertyOwnedObjects,scope,0,NULL,i<2?3|source:0);
    }
    unsigned masks[]={1,2|source,2,2,3|source,0};
    for(unsigned i=0;i<6;i++) list(kAudioObjectPropertyOwnedObjects,global,4,classes+i,masks[i]);
    list(kAudioObjectPropertyOwnedObjects,output,16,classes,3|source);
#ifdef S71_CONTROL
    AudioClassID src[]={kAudioDataSourceControlClassID,kAudioSelectorControlClassID};
    list(kAudioObjectPropertyOwnedObjects,output,4,src,source);
    list(kAudioObjectPropertyOwnedObjects,global,4,src+1,source);
    list(kAudioObjectPropertyOwnedObjects,global,8,src,source);
#endif
    UInt32 bytes=0;
    AudioObjectPropertyAddress a=attr(kAudioObjectPropertyOwnedObjects,global);
    assert(GetPropertyDataSize(NULL,2,0,&a,3,classes,&bytes)==kAudioHardwareBadPropertySizeError);
    assert(GetPropertyDataSize(NULL,2,0,&a,4,NULL,&bytes)==kAudioHardwareBadPropertySizeError);
    assert(!GetPropertyDataSize(NULL,4,0,&a,0,NULL,&bytes) && bytes==0);
    assert(!GetPropertyData(NULL,4,0,&a,0,NULL,0,&bytes,NULL) && !bytes);
    unsigned meta[][2]={{kAudioObjectPropertyBaseClass,kAudioLevelControlClassID},
        {kAudioObjectPropertyClass,kAudioVolumeControlClassID},{kAudioObjectPropertyOwner,2},
        {kAudioControlPropertyScope,output},{kAudioControlPropertyElement,0}};
    for (unsigned i=0;i<5;i++) {
        a=attr(meta[i][0],global);
        Boolean ok=1;
        assert(!IsPropertySettable(NULL,4,0,&a,&ok) && !ok);
        UInt32 id=999;
        assert(!GetPropertyData(NULL,4,0,&a,0,NULL,4,&bytes,&id) && bytes==4 && id==meta[i][1]);
        assert(SetPropertyData(NULL,4,0,&a,0,NULL,4,&id)==kAudioHardwareUnsupportedOperationError);
        a.mElement=1;
        assert(!HasProperty(NULL,4,0,&a));
        a=attr(meta[i][0],output);
        assert(!HasProperty(NULL,4,0,&a));
    }
    AudioValueRange r;
    a=attr(kAudioLevelControlPropertyDecibelRange,global);
    assert(!GetPropertyData(NULL,4,0,&a,0,NULL,sizeof(r),&bytes,&r));
    assert(bytes==sizeof(r) && r.mMinimum==OP2_MIN_DB && r.mMaximum==0);
    assert(!HasProperty(NULL,5,0,&a));
    assert(!HasProperty(NULL,4,0,NULL));
}
static void *work(void *ctx)
{
    AudioObjectPropertyAddress a=attr(kAudioLevelControlPropertyScalarValue,global);
    for(unsigned i=0;i<2000;i++) {
        Float32 input=((i+(uintptr_t)ctx)%103)/102.0f;
        assert(!SetPropertyData(NULL,4,0,&a,0,NULL,sizeof(input),&input));
        Float32 v=value(a.mSelector);
        assert(v>=0 && v<=1);
    }
    return NULL;
}
#ifdef S48_NAME
static uint64_t sameClick;
static void *repeatClick(void *unused)
{
    (void)unused;
    unsigned v=s48_step(sameClick,sameClick,(sameClick>>1)+480*19200ULL);
    return (void *)(uintptr_t)v;
}
static void click_test(void)
{
    uint64_t t=4000000000ULL;
    sameClick=2*t+1;
    assert(s48_step(sameClick,sameClick+1,t+400*19200ULL)==1001);
    assert(s48_step(sameClick,sameClick,t-1)==1001);
    unsigned early=strstr(S48_NAME,".v49") ? 54 : 299;
    unsigned late=strstr(S48_NAME,".v49") ? 651 : 1201;
    assert(s48_step(sameClick,sameClick,t+early*19200ULL)==1001);
    assert(s48_step(sameClick,sameClick,t+late*19200ULL)==1001);
    assert(!StartIO(NULL,2,1));
    assert(s48_step(sameClick,sameClick,t+480*19200ULL)==1001);
    assert(!StopIO(NULL,2,1));
    assert(calls==0);
    pthread_t posts[12];
    unsigned accepted=0;
    for(unsigned i=0;i<12;i++) assert(!pthread_create(posts+i,NULL,repeatClick,NULL));
    for(unsigned i=0;i<12;i++) {
        void *v;
        assert(!pthread_join(posts[i],&v));
        assert((uintptr_t)v==1001 || (uintptr_t)v==563);
        accepted+=(uintptr_t)v==563;
    }
    assert(accepted==1 && calls==1);
    assert(value(kAudioLevelControlPropertyScalarValue)==0.5625f);
    for(unsigned i=0;i<40;i++) {
        t+=19200000ULL;
        uint64_t click=2*t+(i<9 || i>=32);
        unsigned result=s48_step(click,click,t+450*19200ULL);
        assert(result<=1000 && (i<6 || i>8 || result==1000));
        assert(i<24 || i>=32 || result==0);
        assert(s48_step(click,click,t+500*19200ULL)==1001);
    }
    assert(value(kAudioLevelControlPropertyScalarValue)==0.5f);
    assert(calls==32);
    calls=0;
    puts("HAL clicks: short press, clock bounds, active IO, 12 duplicates, both limits and reversal OK");
}
#endif
int main(void)
{
    AudioServerPlugInHostInterface host={.PropertiesChanged=changed};
    assert(OP2NullAudio_Create(NULL,kAudioServerPlugInTypeUUID)!=NULL);
    assert(!Initialize(NULL,&host));
#ifdef S48_NAME
    click_test();
#endif
    checkObjects();
    AudioObjectPropertyAddress s=attr(kAudioLevelControlPropertyScalarValue,global);
    AudioObjectPropertyAddress db=attr(kAudioLevelControlPropertyDecibelValue,global);
    AudioObjectPropertyAddress cv=attr(kAudioLevelControlPropertyConvertScalarToDecibels,global);
    AudioObjectPropertyAddress inv=attr(kAudioLevelControlPropertyConvertDecibelsToScalar,global);
    UInt32 bytes=0;
    Boolean ok=0;
    assert(!IsPropertySettable(NULL,4,0,&s,&ok) && ok);
    assert(!IsPropertySettable(NULL,4,0,&db,&ok) && ok);
    assert(!IsPropertySettable(NULL,4,0,&cv,&ok) && !ok);
    assert(value(s.mSelector)==0.5f);
    Float32 x=0.5f;
    assert(!SetPropertyData(NULL,4,0,&s,0,NULL,4,&x) && calls==0);
#ifdef S48_NAME
    uint64_t next=s48_last+38400000ULL;
    assert(s48_step(next,next,(next>>1)+450*19200ULL)==1001);
    assert(value(s.mSelector)==0.5f && !calls);
    puts("HAL clicks: native writes take precedence even when unchanged OK");
#endif
    for(unsigned n=0;n<8;n++) if(n!=4) {
        assert(SetPropertyData(NULL,4,0,&s,0,NULL,n,&x)==kAudioHardwareBadPropertySizeError);
        if(n<4) assert(GetPropertyData(NULL,4,0,&cv,0,NULL,n,&bytes,&x)==kAudioHardwareBadPropertySizeError);
    }
    assert(SetPropertyData(NULL,4,0,&db,0,NULL,4,NULL)==kAudioHardwareBadPropertySizeError);
    Float32 bad[]={NAN,INFINITY,-INFINITY};
    for(unsigned i=0;i<3;i++) {
        assert(SetPropertyData(NULL,4,0,&s,0,NULL,4,bad+i)==kAudioHardwareIllegalOperationError);
        assert(GetPropertyData(NULL,4,0,&inv,0,NULL,4,&bytes,bad+i)==kAudioHardwareIllegalOperationError);
    }
    assert(calls==0);
    for(int i=-16;i<=4112;i++) {
        Float32 f=i/4096.0f;
        Float32 c=f<0?0:f>1?1:f;
        assert(!SetPropertyData(NULL,4,0,&s,0,NULL,4,&f));
        assert(value(s.mSelector)==c);
        assert(!GetPropertyData(NULL,4,0,&cv,0,NULL,4,&bytes,&f) && bytes==4);
        assert(f==value(db.mSelector));
        assert(!SetPropertyData(NULL,4,0,&db,0,NULL,4,&f));
        assert(!GetPropertyData(NULL,4,0,&inv,0,NULL,4,&bytes,&f));
        assert(fabsf(f-c)<1e-6f);
    }
    assert(calls==4097);
    Float32 quiet=-110;
    assert(!SetPropertyData(NULL,4,0,&db,0,NULL,4,&quiet) && value(s.mSelector)==0 && calls==4098);
    assert(!StartIO(NULL,2,1));
    pthread_t threads[4];
    for(unsigned i=0;i<4;i++) assert(!pthread_create(&threads[i],NULL,work,(void *)(uintptr_t)i));
    for(unsigned i=0;i<4;i++) assert(!pthread_join(threads[i],NULL));
    assert(!StopIO(NULL,2,1));
    assert(!deviceCalls);
    AudioObjectPropertyAddress legacy=attr('volm',output);
    if (HasProperty(NULL,2,0,&legacy)) {
        assert(!IsPropertySettable(NULL,2,0,&legacy,&ok) && ok);
        unsigned origin=atomic_load(&calls);
        for (unsigned i=0;i<3;i++) {
            AudioObjectPropertyAddress wrong=attr('volm',i==1?input:global);
            if (i==2) {wrong.mScope=output; wrong.mElement=1;}
            assert(!HasProperty(NULL,2,0,&wrong));
            assert(SetPropertyData(NULL,2,0,&wrong,0,NULL,4,&x)!=0);
        }
        unsigned selectors[]={'volm','vold','vdb#','v2db','db2v'};
        for(unsigned i=0;i<5;i++) {
            legacy.mSelector=selectors[i];
            assert(HasProperty(NULL,2,0,&legacy));
            assert(!IsPropertySettable(NULL,2,0,&legacy,&ok) && ok==(i<2));
            assert(!GetPropertyDataSize(NULL,2,0,&legacy,0,NULL,&bytes));
            assert(bytes==(i==2 ? sizeof(AudioValueRange):sizeof(Float32)));
        }
        Float32 v=0.25f;
        legacy.mSelector='v2db';
        assert(!GetPropertyData(NULL,2,0,&legacy,0,NULL,4,&bytes,&v) && v==-72);
        legacy.mSelector='db2v';
        assert(!GetPropertyData(NULL,2,0,&legacy,0,NULL,4,&bytes,&v) && v==0.25f);
        legacy.mSelector='volm';
        v=0.3333f;
        assert(!SetPropertyData(NULL,2,0,&legacy,0,NULL,4,&v) && value(s.mSelector)==v);
        legacy.mSelector='vold';
        v=-24.0f;
        assert(!SetPropertyData(NULL,2,0,&legacy,0,NULL,4,&v) && value(s.mSelector)==0.75f);
        assert(!SetPropertyData(NULL,2,0,&legacy,0,NULL,4,&v));
        assert(calls==origin+2 && deviceCalls==2);
        assert(SetPropertyData(NULL,2,0,&legacy,0,NULL,4,bad)==kAudioHardwareIllegalOperationError);
        assert(SetPropertyData(NULL,2,0,&legacy,0,NULL,3,&v)==kAudioHardwareBadPropertySizeError);
        legacy=attr(kAudioDevicePropertyDeviceCanBeDefaultDevice,input);
        UInt32 allowed=1;
        assert(!GetPropertyData(NULL,2,0,&legacy,0,NULL,4,&bytes,&allowed) && !allowed);
        legacy.mScope=output;
        assert(!GetPropertyData(NULL,2,0,&legacy,0,NULL,4,&bytes,&allowed) && allowed);
        puts("HAL device selectors: shared master, output only, bounds, dual notifications OK");
    }
    printf("HAL master: lists, bounds, 4129 conversions, reentrant notifications, 8000 concurrent writes OK\n");
}
