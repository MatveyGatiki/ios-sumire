/* Системный AudioDataSourceControl для единственного выхода OP2NullAudio.
 * Ссылки на интерфейс AudioHardwareBase.h, AudioHardware.h из SDK 10.14.
 * Не публикуем вход, детектор разъёма или средства защиты динамика.
 * Формат соответствует fmt() и очереди SumirePCM. */
#include <stddef.h>
#define S71_CONTROL 5u
#define S71_SOURCE ((UInt32)kAudioStreamTerminalTypeSpeaker)
#define S71_LAYOUT (offsetof(AudioChannelLayout, mChannelDescriptions) + 2u*sizeof(AudioChannelDescription))

static UInt32
s71OutputSize(AudioObjectID obj, const AudioObjectPropertyAddress *a)
{
    if (!a || a->mElement != kAudioObjectPropertyElementMaster) return 0;
    if (obj == kDevice) {
        if (a->mScope == kAudioObjectPropertyScopeGlobal && a->mSelector == 'asrt')
            return sizeof(Float64);
        if (a->mScope != kAudioObjectPropertyScopeOutput) return 0;
        switch (a->mSelector) {
        case kAudioDevicePropertyPreferredChannelLayout: return S71_LAYOUT;
        case 'slay': return offsetof(AudioBufferList, mBuffers)+sizeof(AudioBuffer);
        case 'ssrc': case 'ssc#': return sizeof(UInt32);
        default: return 0;
        }
    }
    if (obj != S71_CONTROL || a->mScope != kAudioObjectPropertyScopeGlobal) return 0;
    switch (a->mSelector) {
    case kAudioObjectPropertyOwnedObjects: return 1; /* нет дочерних объектов */
    case kAudioObjectPropertyName:
    case kAudioSelectorControlPropertyItemName: return sizeof(CFStringRef);
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioControlPropertyScope:
    case kAudioControlPropertyElement:
    case kAudioSelectorControlPropertyCurrentItem:
    case kAudioSelectorControlPropertyAvailableItems:
    case kAudioSelectorControlPropertyItemKind: return sizeof(UInt32);
    default: return 0;
    }
}

static OSStatus
s71OutputRead(AudioObjectID obj, const AudioObjectPropertyAddress *a,
              UInt32 qs, const void *q, UInt32 capacity, UInt32 *outSize, void *out)
{
    UInt32 bytes = s71OutputSize(obj,a);
    *outSize = 0;
    if (!bytes) return kAudioHardwareUnknownPropertyError;
    if (bytes == 1) return 0;
    if (!out || capacity < bytes) return kAudioHardwareBadPropertySizeError;
    if (a->mSelector == kAudioSelectorControlPropertyItemName ||
        a->mSelector == kAudioSelectorControlPropertyItemKind) {
        UInt32 item;
        if (!q || qs != sizeof(item)) return kAudioHardwareBadPropertySizeError;
        memcpy(&item,q,sizeof(item));
        if (item != S71_SOURCE) return kAudioHardwareIllegalOperationError;
    }
    UInt32 value = 0;
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass: value = kAudioSelectorControlClassID; break;
    case kAudioObjectPropertyClass:
        volumeMark(21,1);
        value = kAudioDataSourceControlClassID;
        break;
    case kAudioObjectPropertyOwner: value = kDevice; break;
    case kAudioControlPropertyScope: value = kAudioObjectPropertyScopeOutput; break;
    case kAudioControlPropertyElement: value = kAudioObjectPropertyElementMaster; break;
    case kAudioSelectorControlPropertyCurrentItem:
    case kAudioSelectorControlPropertyAvailableItems:
        volumeMark(a->mSelector == kAudioSelectorControlPropertyCurrentItem ? 22 : 23,1);
        value = S71_SOURCE;
        break;
    case kAudioSelectorControlPropertyItemKind:
        volumeMark(24,1);
        value = 0; /* нет специального вида элемента */
        break;
    case kAudioSelectorControlPropertyItemName:
    case kAudioObjectPropertyName: {
        CFStringRef title = a->mSelector == kAudioObjectPropertyName ?
            CFSTR("Output Source") : CFSTR("Speaker");
        CFRetain(title);
        if (a->mSelector == kAudioSelectorControlPropertyItemName) volumeMark(25,1);
        memcpy(out,&title,sizeof(title));
        *outSize = sizeof(title);
        return 0;
    }
    case 'ssrc': case 'ssc#':
        volumeMark(a->mSelector == 'ssrc' ? 26 : 27,1);
        value = S71_SOURCE;
        break;
    case 'asrt': {
        Float64 rate = kRate;
        volumeMark(28,1);
        memcpy(out,&rate,sizeof(rate));
        *outSize = sizeof(rate);
        return 0;
    }
    case 'slay': {
        AudioBufferList list;
        memset(&list,0,sizeof(list));
        list.mNumberBuffers = 1;
        list.mBuffers[0].mNumberChannels = kChannels;
        volumeMark(29,1);
        memcpy(out,&list,bytes);
        *outSize = bytes;
        return 0;
    }
    case kAudioDevicePropertyPreferredChannelLayout: {
        /* AudioChannelLayout заканчивается переменным массивом.
         * Собираем две записи без индексации за концом массива [1]. */
        AudioChannelLayout layout;
        AudioChannelDescription pair[2];
        memset(&layout,0,sizeof(layout));
        memset(pair,0,sizeof(pair));
        layout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
        layout.mNumberChannelDescriptions = 2;
        pair[0].mChannelLabel = kAudioChannelLabel_Left;
        pair[1].mChannelLabel = kAudioChannelLabel_Right;
        volumeMark(30,1);
        memcpy(out,&layout,offsetof(AudioChannelLayout,mChannelDescriptions));
        memcpy((char *)out+offsetof(AudioChannelLayout,mChannelDescriptions),pair,sizeof(pair));
        *outSize = bytes;
        return 0;
    }
    default: return kAudioHardwareUnknownPropertyError;
    }
    memcpy(out,&value,sizeof(value));
    *outSize = sizeof(value);
    return 0;
}
