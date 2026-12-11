#include <stdint.h>

struct ClearPadFunction {
    uint16_t query, command, control, data;
    uint8_t interruptSources;
};

struct ClearPadFunctions {
    ClearPadFunction f01, f12;
};

using ClearPadTransfer = int (*)(uint8_t address, const uint8_t *write,
    uint32_t writeLength, uint8_t *read, uint32_t readLength);

// RMI4 page selection is a separate write. Each PDT read sends only
// the low register byte, followed by a repeated-start read.
int clearpad_scan(ClearPadTransfer transfer, uint8_t pageCount, ClearPadFunctions &out)
{
    constexpr uint8_t address = 0x2c;
    out = {};
    if (transfer == nullptr || pageCount == 0)
        return -1;

    ClearPadFunctions found = {};
    bool haveF01 = false, haveF12 = false;
    int result = 0;
    for (unsigned page = 0; page < pageCount && !(haveF01 && haveF12); ++page) {
        const uint8_t select[] = {0xff, static_cast<uint8_t>(page)};
        result = transfer(address, select, sizeof(select), nullptr, 0);
        if (result != 0)
            break;
        for (int offset = 0xe9; offset >= 0x05; offset -= 6) {
            const uint8_t reg = static_cast<uint8_t>(offset);
            uint8_t entry[6] = {};
            result = transfer(address, &reg, 1, entry, sizeof(entry));
            if (result != 0 || entry[5] == 0)
                break;
            const uint16_t base = static_cast<uint16_t>(page << 8);
            const ClearPadFunction function = {
                static_cast<uint16_t>(base | entry[0]),
                static_cast<uint16_t>(base | entry[1]),
                static_cast<uint16_t>(base | entry[2]),
                static_cast<uint16_t>(base | entry[3]),
                static_cast<uint8_t>(entry[4] & 7u)
            };
            if (entry[5] == 0x01 && !haveF01) {
                found.f01 = function;
                haveF01 = true;
            }
            if (entry[5] == 0x12 && !haveF12) {
                found.f12 = function;
                haveF12 = true;
            }
        }
        if (result != 0)
            break;
    }
    const uint8_t pageZero[] = {0xff, 0};
    const int restore = transfer(address, pageZero, sizeof(pageZero), nullptr, 0);
    if (result != 0)
        return result;
    if (restore != 0)
        return restore;
    if (!haveF01 || !haveF12)
        return -1;
    out = found;
    return 0;
}
