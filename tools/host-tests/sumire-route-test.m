/* Тест macOS для свойств звукового выхода 16H81. Подставляется только
 * код от typedef SumireAddress до checkQueue из op2tone.m. */
#import <Foundation/Foundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { kDefault = 1111, kOther = 2222, kPlugin = 3333, kFail = 'who?' };
struct Sample { int seen; int32_t status; uint32_t value; };
static struct Sample events[112];
static unsigned scenario, reads;
static void note(unsigned step,int32_t status,uint32_t count) {
    assert(step>=37 && step<=111 && !events[step].seen);
    assert(count<=(step>52 ? 480000u : 32u) && (!status || !count));
    events[step]=(struct Sample){1,status,count};
}

static unsigned opened,started,stopped,closed,waited,initialized,cleaned,readouts;
static AURenderCallbackStruct hook;
static AudioStreamBasicDescription format;
static AudioComponent const component=(AudioComponent)(uintptr_t)0x1000;
static AudioUnit const au=(AudioUnit)(uintptr_t)0x2000;
#define kAudioUnitSubType_RemoteIO 'rioc'
static AudioComponent findUnit(AudioComponent p,const AudioComponentDescription *desc)
{
    assert(!p && desc->componentType==kAudioUnitType_Output &&
      desc->componentSubType=='rioc' && desc->componentManufacturer==kAudioUnitManufacturer_Apple &&
      !desc->componentFlags && !desc->componentFlagsMask);
    return scenario==14 ? NULL : component;
}
static OSStatus createUnit(AudioComponent p, AudioUnit *dst)
{
    assert(p==component && !*dst && !opened++);
    if (scenario==15) return kFail;
    if (scenario!=16) *dst=au;
    return 0;
}
static OSStatus writeUnit(AudioUnit u,AudioUnitPropertyID prop,AudioUnitScope scope,
                          UInt32 bus,const void *src,UInt32 n)
{
    assert(u==au && !closed && !bus && !initialized && !started);
    if (prop==kAudioOutputUnitProperty_EnableIO) {
        assert(scope==kAudioUnitScope_Output && n==sizeof(UInt32) && *(const UInt32 *)src==1);
        return scenario==20 ? kFail : 0;
    }
    assert(scope==kAudioUnitScope_Input);
    if (prop==kAudioUnitProperty_StreamFormat) {
        assert(n==sizeof format);
        format=*(const AudioStreamBasicDescription *)src;
        assert(format.mSampleRate==48000 && format.mChannelsPerFrame==2 &&
               format.mFormatID==kAudioFormatLinearPCM && format.mBytesPerFrame==8 &&
               format.mFormatFlags==(kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked));
        return scenario==21 ? kFail : 0;
    }
    assert(prop==kAudioUnitProperty_SetRenderCallback && n==sizeof hook);
    hook=*(const AURenderCallbackStruct *)src;
    assert(hook.inputProc && hook.inputProcRefCon);
    return scenario==22 ? kFail : 0;
}
static OSStatus readUnit(AudioUnit u,AudioUnitPropertyID prop,AudioUnitScope scope,
                         UInt32 bus,void *dst,UInt32 *n)
{
    assert(u==au && !closed);
    if (prop==kAudioOutputUnitProperty_IsRunning) {
        assert(!bus && *n==4 && initialized && scope==kAudioUnitScope_Global);
        *(UInt32 *)dst=started && !stopped;
        if (scenario==42) *n=1;
        return scenario==41 ? kFail : 0;
    }
    if (prop==kAudioUnitProperty_StreamFormat && scope==kAudioUnitScope_Output) {
        assert(!bus && *n==sizeof format && initialized);
        AudioStreamBasicDescription f=format;
        if (scenario==43) f.mSampleRate=NAN;
        if (scenario==44) f.mChannelsPerFrame=129;
        if (scenario==45) *n=4;
        if (scenario==46) f.mSampleRate=44100;
        if (scenario==47) f.mSampleRate=INFINITY;
        *(AudioStreamBasicDescription *)dst=f;
        return scenario==48 ? kFail : 0;
    }
    assert(!started);
    if (prop==kAudioOutputUnitProperty_EnableIO) {
        assert(!initialized && bus==1 && scope==kAudioUnitScope_Input && *n==4);
        *(UInt32 *)dst=scenario==18;
        if (scenario==19) *n=3;
        return scenario==17 ? kFail : 0;
    }
    assert(!bus && initialized);
    if (prop==kAudioUnitProperty_StreamFormat) {
        assert(scope==kAudioUnitScope_Input && *n==sizeof format);
        if (scenario==25) format.mChannelsPerFrame=1;
        if (scenario==26) *n-=4;
        if (scenario==40) format.mFormatFlags|=kAudioFormatFlagIsNonInterleaved;
        *(AudioStreamBasicDescription *)dst=format;
        return scenario==24 ? kFail : 0;
    }
    assert(prop==kAudioOutputUnitProperty_CurrentDevice && scope==kAudioUnitScope_Global && *n==4);
    *(UInt32 *)dst=scenario==27 ? kOther : scenario==28 ? 0 : kDefault;
    if (scenario==30) *n=2;
    return scenario==29 ? kFail : 0;
}
static OSStatus initUnit(AudioUnit u)
{
    assert(u==au && opened && !initialized++ && !closed);
    return scenario==23 ? kFail : 0;
}
static OSStatus startUnit(AudioUnit u)
{
    assert(u==au && initialized && !started++ && !closed);
    return scenario==33 ? kFail : 0;
}
static OSStatus stopUnit(AudioUnit u)
{
    assert(u==au && started && waited && !stopped++ && !closed);
    return scenario==34 ? kFail : 0;
}
static OSStatus cleanUnit(AudioUnit u)
{
    assert(u==au && initialized && scenario!=23 && !cleaned++ && !closed);
    return scenario==35 ? kFail : 0;
}
static OSStatus disposeUnit(AudioUnit u)
{
    assert(u==au && opened && !closed++ && (!initialized || scenario==23 || cleaned));
    return scenario==36 ? kFail : 0;
}
#define AudioComponentFindNext findUnit
#define AudioComponentInstanceNew createUnit
#define AudioUnitGetProperty readUnit
#define AudioUnitSetProperty writeUnit
#define AudioUnitInitialize initUnit
#define AudioUnitUninitialize cleanUnit
#define AudioOutputUnitStart startUnit
#define AudioOutputUnitStop stopUnit
#define AudioComponentInstanceDispose disposeUnit

#include "sumire-route.inc"

static OSStatus deviceSize(UInt32 obj,const SumireAddress *a,UInt32 n,const void *q,UInt32 *size) {
    assert(obj==1 && a->selector=='dev#' && a->scope=='glob' && !a->element && !q && !n);
    if (scenario==2) return kFail;
    *size=scenario==3 ? 33*4 : scenario==4 ? 7 : scenario==5 ? 0 : scenario==9 ? 128 : 8;
    return 0;
}
static OSStatus property(UInt32 obj,const SumireAddress *a,UInt32 n,const void *q,UInt32 *size,void *out) {
    assert(!q && !n && !a->element && a->selector!='uidd');
    assert(a->scope==(a->selector=='dflt' ? 'outp' : 'glob'));
    if (a->selector=='dev#') {
        assert(obj==1 && (scenario==9 ? *size==128 : *size==8));
        if (scenario==6) { *size=4; return 0; }
        UInt32 *ids=out;
        ids[0]=kDefault;
        ids[1]=kOther;
        return 0;
    }
    if (a->selector=='uid ' || a->selector=='piid') {
        assert(*size==sizeof(CFStringRef));
        CFTypeRef result;
        if (a->selector=='uid ') {
            assert(obj==kDefault || obj==kOther);
            reads++;
            if (scenario==7 && obj==kDefault) return kFail;
            result=obj==kDefault ? CFSTR("Queue") : CFSTR("OP2NullAudio_Device");
            if (scenario==1 && obj==kDefault) result=CFSTR("OP2NullAudio_Device");
            if (scenario==1 && obj==kOther) result=CFSTR("Other");
            if (scenario==8) result=kCFBooleanFalse;
            if (scenario==10 && obj==kOther) result=CFSTR("Unrelated");
        } else {
            assert(obj==kPlugin);
            result=CFSTR("com.apple.audio.CoreAudio.VirtualAudio");
        }
        *(CFTypeRef *)out=CFRetain(result);
        return 0;
    }
    assert(*size==4);
    UInt32 *r=out;
    switch (a->selector) {
    case 'dOut':
        assert(obj==1);
        if (scenario==11) return kFail;
        *r=kDefault; break;
    case 'tran': *r=(obj==kDefault && scenario!=1) ? 'virt' : 'bltn'; break;
    case 'stdv':
        if (scenario==12) return kFail;
        *r=kPlugin; break;
    case 'livn': case 'dflt': *r=1; break;
    case 'goin': *r=0; break;
    default: assert(0);
    }
    return 0;
}
static void expect(unsigned i,int32_t code,unsigned v) {
    assert(events[i].seen && events[i].status==code && events[i].value==v);
}

static OSStatus ioProperty(UInt32 obj,const SumireAddress *a,UInt32 n,const void *q,UInt32 *size,void *out)
{
    if (events[106].seen) {
        assert(obj==kDefault && !q && !n && !a->element);
        assert(a->scope==(a->selector=='asrt' ? 'glob' : 'outp'));
        if (scenario==50) return kFail;
        if (scenario==51) { *size=0;return 0; }
        BOOL correct=scenario!=49;
        if (a->selector=='ssrc' || a->selector=='ssc#') {
            assert(*size==4);
            *(UInt32 *)out=correct ? 'spkr' : 'othr';
        } else if (a->selector=='slay') {
            assert(*size==sizeof(AudioBufferList));
            AudioBufferList *b=out;
            b->mNumberBuffers=1;
            b->mBuffers[0].mNumberChannels=correct?2:1;
        } else if (a->selector=='srnd') {
            assert(*size==12+2*sizeof(AudioChannelDescription));
            UInt32 count=2;
            memcpy((char *)out+8,&count,4);
            AudioChannelDescription pair[2];
            memset(pair,0,sizeof(pair));
            pair[0].mChannelLabel=correct ? kAudioChannelLabel_Left : kAudioChannelLabel_Right;
            pair[1].mChannelLabel=kAudioChannelLabel_Right;
            memcpy((char *)out+12,pair,sizeof pair);
        } else {
            assert(a->selector=='asrt' && *size==8);
            *(Float64 *)out=correct ? 48000 : 44100;
        }
        return 0;
    }
    assert(!q && !n && !a->element && a->scope==(a->selector=='stm#' ? 'outp' : 'glob'));
    if (a->selector=='dOut') {
        assert(obj==1 && *size==4);
        if (scenario==1 || (readouts && scenario==31)) return kFail;
        if (readouts++ && scenario==32) { *(UInt32 *)out=kOther; return 0; }
        *(UInt32 *)out=scenario==2 ? 0 : kDefault;
    } else if (a->selector=='uid ') {
        assert(obj==kDefault && *size==sizeof(CFStringRef));
        if (scenario==3) return kFail;
        *(CFTypeRef *)out=CFRetain(scenario==4 ? CFSTR("Different") : CFSTR("OP2NullAudio_Device"));
    } else if (a->selector=='livn') {
        assert(obj==kDefault && *size==4);
        *(UInt32 *)out=scenario!=5;
    } else if (a->selector=='goin' || a->selector=='gone' || a->selector=='sact') {
        assert(obj==(a->selector=='sact'?kOther:kDefault) && *size==4);
        *(UInt32 *)out=(a->selector=='sact' || (scenario!=49 && started && !stopped));
        if (scenario==51) *size=1;
        return scenario==50 ? kFail : 0;
    } else if (a->selector=='stm#') {
        assert(obj==kDefault && *size==4);
        if (scenario==6) return kFail;
        if (scenario==7) *size=8;
        *(UInt32 *)out=scenario==8 ? 0 : kOther;
    } else {
        assert(a->selector=='sfmt' && obj==kOther && *size==sizeof(AudioStreamBasicDescription));
        AudioStreamBasicDescription *f=out;
        *f=(AudioStreamBasicDescription){48000,kAudioFormatLinearPCM,
                kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked,8,1,8,2,32,0};
        if (scenario==9) f->mSampleRate=44100;
        if (scenario==10) f->mFormatFlags|=kAudioFormatFlagIsNonInterleaved;
        if (scenario==11) f->mChannelsPerFrame=1;
        if (scenario==12) f->mBytesPerFrame=4;
        if (scenario==13) return kFail;
    }
    return 0;
}
static AudioTimeStamp stamp;
static void ioTestWait(void)
{
    assert(started && !waited++);
    if (scenario==37) return;
    BOOL silence=scenario==28 || scenario==29 || scenario==30;
    float v[2*512+2];
    AudioBufferList out={1,{{2,4096,v+1}}};
    unsigned valid=0;
    for (unsigned k=0;k<26;k++) {
        for (unsigned i=0;i<1026;i++) v[i]=1;
        AudioUnitRenderActionFlags flags=0;
        assert(!hook.inputProc(hook.inputProcRefCon,&flags,&stamp,0,512,&out));
        assert(v[0]==1 && v[1025]==1);
        unsigned before=valid;
        for (int j=0;j<512;j++) {
            unsigned f=512*k+j;
            float y=v[1+2*j];
            assert(isfinite(y) && fabsf(y)<=0.004f && y==v[2+2*j]);
            if (silence || f<=960 || f>=10559) assert(!y);
            if (f>=960 && f<1440) assert(fabsf(y)<=0.004f*(f-960)/480.f+1e-8f);
            if (f>=10080 && f<10560) assert(fabsf(y)<=0.004f*(10559-f)/480.f+1e-8f);
            valid+=y!=0;
        }
        assert(flags==(before==valid ? kAudioUnitRenderAction_OutputIsSilence : 0));
    }
    assert(silence ? !valid : (valid>9200 && valid<9600));
    assert(valid==s69sink.sent);
    for (int i=0;i<12;i++) {
        AudioBufferList bad=out;
        if(i==0) bad.mNumberBuffers=2;
        if(i==1) bad.mBuffers[0].mNumberChannels=1;
        if(i==2) bad.mBuffers[0].mData=NULL;
        if(i==3) bad.mBuffers[0].mDataByteSize=9;
        if(i==4) bad.mBuffers[0].mDataByteSize=0;
        if(i==5) bad.mBuffers[0].mDataByteSize=8193*8;
        if(i==6) bad.mBuffers[0].mData=(char *)v+1;
        if(i==7) bad.mBuffers[0].mDataByteSize=4096+8;
        assert(s69Render(hook.inputProcRefCon,NULL,NULL,i==8,i==9?0:i==10?8193:512,i==11?NULL:&bad)==kAudio_ParamError);
        assert(v[0]==1 && v[1025]==1);
    }
    assert(s69Render(NULL,NULL,NULL,0,512,&out)==kAudio_ParamError);
    assert(s69sink.calls==38 && s69sink.bad==12 && s69sink.frames==13312);
}
static void testRemote(void)
{
    for (scenario=0;scenario<52;scenario++) {
        opened=started=stopped=closed=waited=initialized=cleaned=readouts=0;
        memset(events,0,sizeof events);
        memset(&s69sink,0,sizeof s69sink);
        s69Remote(scenario==38 ? NULL : ioProperty,ioTestWait);
        if (events[106].seen) {
            expect(106,0,1);
            int st=scenario==50?kFail:scenario==51?kAudio_ParamError:0;
            for(unsigned j=107;j<=111;j++) expect(j,st,!st && scenario!=49);
        } else assert(!started);
        if (scenario==38) expect(53,-4,0);
        if ((scenario>0 && scenario<15) || scenario==38) assert(!opened);
        else if (scenario==15 || scenario==16) assert(opened && !started && !closed);
        else {
            assert(opened && closed && !s69sink.armed);
            if ((scenario>=17 && scenario<=27) || scenario==31 || scenario==32 || scenario==40)
                assert(!started && !waited && !stopped);
            else if (scenario==33) assert(started && !waited && !stopped);
            else {
                assert(stopped && waited && cleaned);
                expect(77,scenario==34 ? kFail : 0,0);
                expect(78,scenario==35 ? kFail : 0,0);
                expect(79,scenario==36 ? kFail : 0,0);
                expect(81,0,scenario==37 ? 0 : 13312);
                expect(82,0,scenario==37 ? 0 : 12);
                expect(83,0,s69sink.sent);
                for (unsigned step=84;step<=96;step+=6) {
                    for(unsigned k=0;k<3;k++) {
                        int e=scenario==50 ? kFail : scenario==51 ? kAudio_ParamError : 0;
                        expect(step+k,e,!e && (k==2 || (scenario!=49 && step==90)));
                    }
                    int err=scenario==41 ? kFail : scenario==42 ? kAudio_ParamError : 0;
                    expect(step+3,err,!err && step==90);
                    err=scenario==48 ? kFail : scenario==45 ? kAudio_ParamError : 0;
                    expect(step+4,err,err || scenario==43 || scenario==47 ? 0 : scenario==46 ? 44100 : 48000);
                    expect(step+5,err,err || scenario==44 ? 0 : 2);
                }
                if (scenario==39) {
                    float block[2]={1,1};
                    AudioBufferList out={1,{{2,8,block}}};
                    s69sink.frames=1000;
                    AudioUnitRenderActionFlags flags=0;
                    assert(!hook.inputProc(hook.inputProcRefCon,&flags,&stamp,0,1,&out));
                    assert(flags==kAudioUnitRenderAction_OutputIsSilence);
                    assert(!block[0] && !block[1]);
                }
            }
        }
    }
    puts("RemoteIO: 52 cases, stream activity and device status, output only, UID, ASBD, silence, fade, bounds, teardown OK");
}

int main(void) {
    @autoreleasepool {
        for (scenario=0;scenario<=12;scenario++) {
            memset(events,0,sizeof(events)); reads=0;
            routeProbe(property,deviceSize,scenario==1 || scenario==7 ? CFSTR("OP2NullAudio_Device") : CFSTR("Queue"));
            if (scenario!=11) { expect(38,0,1); expect(50,0,scenario==1 ? 1 : 2); }
            switch (scenario) {
            case 0:
                expect(37,0,1); expect(39,0,1); expect(40,0,1); expect(41,0,0); expect(42,0,0);
                expect(45,0,1); expect(46,0,1); expect(47,0,0); expect(48,0,1); expect(49,0,2);
                expect(51,0,1); expect(52,0,0); assert(reads==2); break;
            case 1: expect(41,0,1); expect(42,0,1); break;
            case 2: expect(49,kFail,0); expect(40,0,1); break;
            case 3: case 4: case 6: expect(49,kAudio_ParamError,0); assert(reads==1); break;
            case 5: expect(49,0,0); assert(reads==1); break;
            case 7: expect(48,kFail,0); expect(52,0,1); expect(43,0,1); expect(44,0,1); break;
            case 8: expect(48,kAudio_ParamError,0); expect(52,0,2); assert(!events[40].seen); break;
            case 9: expect(49,0,32); expect(52,0,30); assert(reads==2); break;
            case 10: expect(39,0,0); assert(!events[45].seen); break;
            case 11: expect(38,kFail,0); expect(43,0,2); assert(!events[48].seen); break;
            case 12: expect(51,kFail,0); break;
            }
        }
        memset(events,0,sizeof(events));
        routeProbe(NULL,deviceSize,CFSTR("Queue")); expect(37,-4,0);
        memset(events,0,sizeof(events));
        routeProbe(property,NULL,CFSTR("Queue")); expect(49,-4,0);
        testRemote();
        puts("CoreAudio route: 15 cases, bounded enumeration, default and queue, no UID lookup passed");
    }
    return 0;
}
