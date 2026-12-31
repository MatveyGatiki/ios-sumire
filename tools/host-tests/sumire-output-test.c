/* Стенд драйвера вывода. Никаких вызовов системной службы и устройства. */
#define SUMIRE_HOST_TEST 1
#include "OP2NullAudio.c"
#include <assert.h>
#include <stdio.h>

static unsigned checks;
static UInt32 fetch(UInt32 id, UInt32 prop, UInt32 scope, UInt32 qualSize, void *qual,
                    UInt32 expected, void *result)
{
    AudioObjectPropertyAddress a={prop,scope,0};
    Boolean editable=1;
    assert(HasProperty(NULL,id,0,&a));
    assert(!IsPropertySettable(NULL,id,0,&a,&editable) && !editable);
    UInt32 size=0;
    assert(!GetPropertyDataSize(NULL,id,0,&a,qualSize,qual,&size));
    assert(size==expected && size<70);
    for (unsigned n=0;n<=expected+1;n++) {
        unsigned char buf[80];
        memset(buf,0xbb,sizeof(buf));
        UInt32 written=100;
        OSStatus rc=GetPropertyData(NULL,id,0,&a,qualSize,qual,n,&written,n?buf+1:NULL);
        if (n<expected) {
            assert(rc==kAudioHardwareBadPropertySizeError && !written);
        } else {
            assert(!rc && written==expected);
            if (written) memcpy(result,buf+1,written);
            if ((prop==kAudioSelectorControlPropertyItemName || prop==kAudioObjectPropertyName) && n==expected) {
                CFStringRef title;
                memcpy(&title,buf+1,sizeof(title));
                assert(CFStringGetLength(title));
                CFRelease(title);
            }
        }
        assert(buf[0]==0xbb);
        for (unsigned j=written+1;j<sizeof(buf);j++) assert(buf[j]==0xbb);
        ++checks;
    }
    a.mElement=1;
    assert(!HasProperty(NULL,id,0,&a));
    a.mElement=0;
    a.mScope=kAudioObjectPropertyScopeInput;
    assert(!HasProperty(NULL,id,0,&a));
    return size;
}

int main(void)
{
    UInt32 out=kAudioObjectPropertyScopeOutput,glob=kAudioObjectPropertyScopeGlobal;
    UInt32 prop[][2]={
        {kAudioObjectPropertyBaseClass,kAudioSelectorControlClassID},
        {kAudioObjectPropertyClass,kAudioDataSourceControlClassID},
        {kAudioObjectPropertyOwner,kDevice},
        {kAudioControlPropertyScope,out}, {kAudioControlPropertyElement,0},
        {kAudioSelectorControlPropertyCurrentItem,S71_SOURCE},
        {kAudioSelectorControlPropertyAvailableItems,S71_SOURCE},
    };
    UInt32 item=0;
    for(unsigned i=0;i<sizeof(prop)/sizeof(*prop);i++) {
        fetch(S71_CONTROL,prop[i][0],glob,0,NULL,4,&item);
        assert(item==prop[i][1]);
    }
    fetch(S71_CONTROL,kAudioObjectPropertyOwnedObjects,glob,0,NULL,0,NULL);
    CFStringRef text=NULL;
    fetch(S71_CONTROL,kAudioObjectPropertyName,glob,0,NULL,sizeof(text),&text);
    assert(CFEqual(text,CFSTR("Output Source")));
    CFRelease(text);
    UInt32 q=S71_SOURCE;
    fetch(S71_CONTROL,kAudioSelectorControlPropertyItemName,glob,4,&q,sizeof(text),&text);
    assert(CFEqual(text,CFSTR("Speaker")));
    CFRelease(text);
    fetch(S71_CONTROL,kAudioSelectorControlPropertyItemKind,glob,4,&q,4,&item);
    assert(!item);
    for(unsigned i=0;i<2;i++) {
        AudioObjectPropertyAddress a={i?kAudioSelectorControlPropertyItemKind:kAudioSelectorControlPropertyItemName,glob,0};
        for (unsigned len=0;len<=8;len++) {
            UInt32 bad=0,bytes=7;
            uint64_t untouched=73;
            OSStatus rc=GetPropertyData(NULL,S71_CONTROL,0,&a,len,&bad,sizeof(untouched),&bytes,&untouched);
            assert(rc==(len==4?kAudioHardwareIllegalOperationError:kAudioHardwareBadPropertySizeError));
            assert(!bytes && untouched==73);
            assert(GetPropertyData(NULL,S71_CONTROL,0,&a,len,NULL,sizeof(untouched),&bytes,&untouched));
        }
    }
    fetch(kDevice,'ssrc',out,0,NULL,4,&item);
    assert(item==S71_SOURCE);
    fetch(kDevice,'ssc#',out,0,NULL,4,&item);
    assert(item==S71_SOURCE);
    Float64 hz=0;
    fetch(kDevice,'asrt',glob,0,NULL,sizeof(hz),&hz);
    assert(hz==48000);
    AudioBufferList list;
    fetch(kDevice,'slay',out,0,NULL,sizeof(list),&list);
    assert(list.mNumberBuffers==1 && list.mBuffers[0].mNumberChannels==2);
    assert(!list.mBuffers[0].mData && !list.mBuffers[0].mDataByteSize);
    unsigned char raw[S71_LAYOUT];
    fetch(kDevice,kAudioDevicePropertyPreferredChannelLayout,out,0,NULL,sizeof(raw),raw);
    AudioChannelLayout layout;
    AudioChannelDescription pair[2];
    memcpy(&layout,raw,sizeof(layout));
    memcpy(pair,raw+offsetof(AudioChannelLayout,mChannelDescriptions),sizeof(pair));
    assert(layout.mNumberChannelDescriptions==2 && !layout.mChannelBitmap);
    assert(layout.mChannelLayoutTag==kAudioChannelLayoutTag_UseChannelDescriptions);
    assert(pair[0].mChannelLabel==kAudioChannelLabel_Left && pair[1].mChannelLabel==kAudioChannelLabel_Right);
    printf("Output selector, layout, source, bounds and canaries: %u OK\n",checks);
    return 0;
}
