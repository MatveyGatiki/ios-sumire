/* iOS 12, воспроизведение через штатный RemoteIO. Сначала тишина.
 * Пробный тон возможен только при совпадении устройства AudioUnit
 * с проверенным виртуальным выходом порта. Вход остаётся выключенным. */
static UInt32 s69Output(SumireProperty get,UInt32 *outStream)
{
    note(53,get ? 0 : -4,get!=NULL);
    if (!get) return 0;
    UInt32 dev=0,op2=0,current=0,alive=0,stream=0;
    OSStatus st=readHal(get,1,'dOut','glob',NULL,&dev,sizeof dev);
    if (!st && dev>1) st=readUID(get,dev,CFSTR("OP2NullAudio_Device"),&current,&op2);
    if (!st && dev>1 && op2==dev) st=readHal(get,dev,'livn','glob',NULL,&alive,sizeof alive);
    note(54,st,!st && alive==1);
    if (st || alive!=1) return 0;
    st=readHal(get,dev,'stm#','outp',NULL,&stream,sizeof stream);
    note(55,st,!st && stream>1 && stream!=dev);
    if (st || stream<=1 || stream==dev) return 0;
    AudioStreamBasicDescription f={0};
    st=readHal(get,stream,'sfmt','glob',NULL,&f,sizeof f);
    BOOL valid=!st && f.mSampleRate==48000 && f.mFormatID==kAudioFormatLinearPCM &&
        f.mFormatFlags==(kAudioFormatFlagIsFloat|kAudioFormatFlagsNativeEndian|kAudioFormatFlagIsPacked) &&
        f.mFramesPerPacket==1 && f.mBytesPerFrame==8 && f.mBytesPerPacket==8 &&
        f.mChannelsPerFrame==2 && f.mBitsPerChannel==32;
    note(56,st,valid);
    if (valid) *outStream=stream;
    return valid ? dev : 0;
}

typedef struct {
    unsigned calls,frames,bad,sent,armed;
    float wave[120];
} S69Output;

/* Действителен до конца процесса даже при ошибке остановки. */
static S69Output s69sink;
static OSStatus s69Render(void *ref,AudioUnitRenderActionFlags *flags,
                          const AudioTimeStamp *stamp,UInt32 bus,UInt32 n,AudioBufferList *out)
{
    (void)stamp;
    S69Output *s=ref;
    if (!s) return kAudio_ParamError;
    __atomic_fetch_add(&s->calls,1u,__ATOMIC_RELAXED);
    if (bus || !n || n>8192 || !out || out->mNumberBuffers!=1 ||
        out->mBuffers[0].mNumberChannels!=2 || !out->mBuffers[0].mData ||
        ((uintptr_t)out->mBuffers[0].mData & 3u) ||
        out->mBuffers[0].mDataByteSize!=n*8u) {
        __atomic_fetch_add(&s->bad,1u,__ATOMIC_RELAXED);
        return kAudio_ParamError;
    }
    unsigned start=__atomic_fetch_add(&s->frames,n,__ATOMIC_RELAXED);
    unsigned armed=__atomic_load_n(&s->armed,__ATOMIC_ACQUIRE);
    float *samples=out->mBuffers[0].mData;
    unsigned active=0;
    for (unsigned i=0;i<n;++i) {
        unsigned t=start+i;
        float v=0;
        if (armed && t>=960 && t<10560) {
            unsigned j=t-960;
            unsigned gain=j<480 ? j : j>9119 ? 9599-j : 480;
            v=s->wave[j%120]*((float)gain/480.f);
            active+=v!=0;
        }
        samples[2*i]=samples[2*i+1]=v;
    }
    __atomic_fetch_add(&s->sent,active,__ATOMIC_RELAXED);
    if (!active && flags) *flags|=kAudioUnitRenderAction_OutputIsSilence;
    return 0;
}
static unsigned s69Count(const unsigned *n)
{
    unsigned x=__atomic_load_n(n,__ATOMIC_RELAXED);
    return x>480000u ? 480000u : x;
}

static OSStatus s69Read(AudioUnit unit,AudioUnitPropertyID code,AudioUnitScope scope,
                        UInt32 bus,void *value,UInt32 bytes)
{
    UInt32 n=bytes;
    OSStatus st=AudioUnitGetProperty(unit,code,scope,bus,value,&n);
    return st ? st : n==bytes ? 0 : kAudio_ParamError;
}
/* Состояние виртуального выхода вне потока рендера. sact означает,
 * что поток доступен, а не то, что в нём уже есть данные. */
static void s70State(SumireProperty get,UInt32 dev,UInt32 stream,AudioUnit unit,unsigned step)
{
    const UInt32 selector[3]={'goin','gone','sact'};
    for (unsigned i=0;i<3;++i) {
        UInt32 flag=0;
        OSStatus st=readHal(get,i==2?stream:dev,selector[i],'glob',NULL,&flag,sizeof flag);
        note(step+i,st,!st && flag!=0);
    }
    UInt32 running=0;
    OSStatus st=s69Read(unit,kAudioOutputUnitProperty_IsRunning,kAudioUnitScope_Global,0,
                        &running,sizeof running);
    note(step+3,st,!st && running!=0);
    AudioStreamBasicDescription f={0};
    st=s69Read(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Output,0,&f,sizeof f);
    note(step+4,st,!st && isfinite(f.mSampleRate) && f.mSampleRate>0 && f.mSampleRate<=384000
        ? (unsigned)f.mSampleRate : 0);
    note(step+5,st,!st && f.mChannelsPerFrame<=128 ? f.mChannelsPerFrame : 0);
}
/* После остановки пробы сверяем доступные клиенту свойства. Метка 106
 * отделяет наши чтения от ранних обращений CoreAudio к драйверу. */
static void s71Endpoint(SumireProperty get,UInt32 dev)
{
    note(106,0,1);
    UInt32 source=0;
    OSStatus rc=readHal(get,dev,'ssrc','outp',NULL,&source,sizeof source);
    note(107,rc,!rc && source=='spkr');
    UInt32 items=0;
    rc=readHal(get,dev,'ssc#','outp',NULL,&items,sizeof items);
    note(108,rc,!rc && items=='spkr');
    AudioBufferList b={0};
    rc=readHal(get,dev,'slay','outp',NULL,&b,sizeof b);
    note(109,rc,!rc && b.mNumberBuffers==1 && b.mBuffers[0].mNumberChannels==2);
    struct {
        UInt32 tag,bitmap,count;
        AudioChannelDescription channels[2];
    } layout={0};
    rc=readHal(get,dev,'srnd','outp',NULL,&layout,sizeof layout);
    note(110,rc,!rc && layout.tag==kAudioChannelLayoutTag_UseChannelDescriptions &&
        layout.count==2 && layout.channels[0].mChannelLabel==kAudioChannelLabel_Left &&
        layout.channels[1].mChannelLabel==kAudioChannelLabel_Right);
    Float64 rate=0;
    rc=readHal(get,dev,'asrt','glob',NULL,&rate,sizeof rate);
    note(111,rc,!rc && rate==48000);
}

static void s69Remote(SumireProperty get,void (*waitForIO)(void))
{
    UInt32 stream=0,dev=s69Output(get,&stream);
    if (!dev) return;
    AudioComponentDescription desc={kAudioUnitType_Output,kAudioUnitSubType_RemoteIO,
                                    kAudioUnitManufacturer_Apple,0,0};
    AudioComponent comp=AudioComponentFindNext(NULL,&desc);
    note(66,0,comp!=NULL);
    if (!comp) return;
    AudioUnit unit=NULL;
    OSStatus st=AudioComponentInstanceNew(comp,&unit);
    note(67,st,!st && unit!=NULL);
    if (st || !unit) return;
    S69Output *s=&s69sink;
    UInt32 enabled=1,input=1,target=0,active=0;
    AudioStreamBasicDescription f={48000,kAudioFormatLinearPCM,
        kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked,8,1,8,2,32,0};
    AURenderCallbackStruct cb={s69Render,s};
    BOOL initialized=NO;
    st=s69Read(unit,kAudioOutputUnitProperty_EnableIO,kAudioUnitScope_Input,1,&input,sizeof input);
    note(68,st,!st && !input);
    if (st || input) goto out;
    st=AudioUnitSetProperty(unit,kAudioOutputUnitProperty_EnableIO,kAudioUnitScope_Output,0,
                            &enabled,sizeof enabled);
    note(69,st,!st);
    if (st) goto out;
    st=AudioUnitSetProperty(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Input,0,&f,sizeof f);
    note(70,st,!st);
    if (st) goto out;
    st=AudioUnitSetProperty(unit,kAudioUnitProperty_SetRenderCallback,kAudioUnitScope_Input,0,&cb,sizeof cb);
    note(71,st,!st);
    if (st) goto out;
    st=AudioUnitInitialize(unit);
    note(72,st,!st);
    if (st) goto out;
    initialized=YES;
    AudioStreamBasicDescription readback={0};
    st=s69Read(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Input,0,&readback,sizeof readback);
    BOOL valid=!st && !memcmp(&f,&readback,offsetof(AudioStreamBasicDescription,mReserved));
    note(73,st,valid);
    if (!valid) goto out;
    st=s69Read(unit,kAudioOutputUnitProperty_CurrentDevice,kAudioUnitScope_Global,0,&target,sizeof target);
    note(74,st,!st && target==dev);
    BOOL matches=!st && target==dev;
    if (!st && target && !matches) goto out;
    st=readHal(get,1,'dOut','glob',NULL,&active,sizeof active);
    note(75,st,!st && active==dev);
    if (st || active!=dev) goto out;
    for (unsigned i=0;i<120;++i) s->wave[i]=0.004f*sinf(2.f*(float)M_PI*i/120.f);
    s70State(get,dev,stream,unit,84);
    __atomic_store_n(&s->armed,(unsigned)matches,__ATOMIC_RELEASE);
    st=AudioOutputUnitStart(unit);
    note(76,st,!st);
    if (!st) {
        waitForIO();
        s70State(get,dev,stream,unit,90);
        __atomic_store_n(&s->armed,0u,__ATOMIC_RELEASE);
        note(77,AudioOutputUnitStop(unit),0);
        s70State(get,dev,stream,unit,96);
    }
out:
    __atomic_store_n(&s->armed,0u,__ATOMIC_RELEASE);
    if (initialized) note(78,AudioUnitUninitialize(unit),0);
    note(79,AudioComponentInstanceDispose(unit),0);
    note(80,0,s69Count(&s->calls));
    note(81,0,s69Count(&s->frames));
    note(82,0,s69Count(&s->bad));
    note(83,0,s69Count(&s->sent));
    if (initialized && active==dev) s71Endpoint(get,dev);
}
