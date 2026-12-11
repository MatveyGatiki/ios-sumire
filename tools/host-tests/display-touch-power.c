#include "abi-readback.h"

struct message {
    unsigned bits, size, remote, local, voucher, id;
    unsigned body[1100];
};

static word trap(long n, word a, word b, word c, word d, word e)
{
    register word x0 asm("x0") = a;
    register word x1 asm("x1") = b;
    register word x2 asm("x2") = c;
    register word x3 asm("x3") = d;
    register word x4 asm("x4") = e;
    register word x5 asm("x5") = 2000;
    register word x6 asm("x6") = 0;
    register word x16 asm("x16") = n;
    asm volatile("svc #0x80" : "+r"(x0)
                 : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x16)
                 : "cc", "memory");
    return x0;
}

static unsigned port_request(unsigned remote, unsigned reply, unsigned id,
                             const char *matching, const char *error, unsigned task)
{
    struct message msg;
    msg.bits = 19 | (21 << 8); // COPY_SEND, MAKE_SEND_ONCE
    msg.size = 24;
    msg.remote = remote;
    msg.local = reply;
    msg.voucher = 0;
    msg.id = id;
    if (matching) {
        word address = (word)matching;
        unsigned count = 1;
        while (matching[count-1]) ++count;
        msg.bits |= 0x80000000u;
        msg.size = 56;
        msg.body[0] = 1;
        msg.body[1] = (unsigned)address;
        msg.body[2] = (unsigned)(address >> 32);
        // OOL descriptor flags: deallocate=0, physical copy=0, type=1.
        msg.body[3] = 1u << 24;
        msg.body[4] = count;
        msg.body[5] = 0;
        msg.body[6] = 1; // NDR little endian
        msg.body[7] = count;
    }
    if (task) {
        msg.bits |= 0x80000000u;
        msg.size = 80;
        for (unsigned i = 0; i < 14; ++i) msg.body[i] = 0;
        msg.body[0] = 2;
        msg.body[1] = task;
        msg.body[3] = 19u << 16; // COPY_SEND port descriptor
        msg.body[6] = 1u << 24;  // empty OOL properties
        msg.body[9] = 1;
        msg.body[12] = 1;
    }
    unsigned result = trap(-31, (word)&msg, 0x103, msg.size, sizeof(msg), reply);
    if (result) {
        report_errno(2, error, -(number)result);
        finish(1);
    }
    if (msg.id != id + 100 || msg.size < 36 || !(msg.bits & 0x80000000u) ||
        msg.body[0] != 1 || msg.size < 40) {
        if (msg.id == id + 100 && msg.size >= 36 && !(msg.bits & 0x80000000u))
            report_errno(2, error, -(number)(unsigned)msg.body[2]);
        else text(2, "DISPLAY_UNEXPECTED_MACH_REPLY\n");
        finish(1);
    }
    if (matching || task) {
        if (msg.size < 52) {
            text(2, "DISPLAY_SHORT_MATCH_REPLY\n");
            finish(1);
        }
        if (msg.body[6]) {
            report_errno(2, task ? "DISPLAY_OPEN_RESULT=" : "DISPLAY_MATCH_RESULT=", -(number)msg.body[6]);
            finish(1);
        }
    }
    if (!msg.body[1]) { text(2, "DISPLAY_NO_MATCHING_OBJECT\n"); finish(1); }
    return msg.body[1];
}

static unsigned rpc_method(unsigned connection, unsigned reply, unsigned selector,
                           unsigned input_count, word input, const unsigned *structure,
                           unsigned size, unsigned output_size, unsigned scalar_count,
                           struct message *msg)
{
    msg->bits = 19 | (21 << 8);
    msg->size = 84 + 8*input_count + size;
    msg->remote = connection;
    msg->local = reply;
    msg->voucher = 0;
    msg->id = 2865;
    unsigned *out = msg->body;
    *out++ = 0;
    *out++ = 1;
    *out++ = selector;
    *out++ = input_count;
    if (input_count) {
        *out++ = (unsigned)input;
        *out++ = input >> 32;
    }
    *out++ = size;
    for (unsigned i = 0; i < size/4; ++i) *out++ = structure[i];
    for (unsigned i = 0; i < 4; ++i) *out++ = 0;
    *out++ = output_size;
    *out++ = scalar_count;
    for (unsigned i = 0; i < 4; ++i) *out++ = 0;
    unsigned result = trap(-31, (word)msg, 0x103, msg->size, sizeof(*msg), reply);
    if (result) return result;
    if (msg->id != 2965 || msg->size < 36) return 0xffffffffu;
    return msg->body[2];
}

static void check(unsigned error, const char *label)
{
    if (error) {
        report_errno(2, label, -(number)error);
        finish(1);
    }
}

static void property(unsigned service, unsigned reply, const char *name)
{
    struct message msg;
    char *key = (char *)&msg.body[4];
    unsigned count = 0;
    do { key[count] = name[count]; } while (name[count++]);
    unsigned padded = (count+3)&~3u;
    for (unsigned i=count; i<padded; ++i) key[i]=0;
    msg.bits=19 | (21<<8);
    msg.size=44+padded;
    msg.remote=service;
    msg.local=reply;
    msg.voucher=0;
    msg.id=2812;
    msg.body[0]=0;
    msg.body[1]=1;
    msg.body[2]=0;
    msg.body[3]=count;
    msg.body[4+padded/4]=8;
    unsigned err=trap(-31,(word)&msg,0x103,msg.size,sizeof(msg),reply);
    text(1,name);
    if (err || msg.id!=2912 || msg.size<40 || msg.body[2] ||
        (msg.body[3]!=4 && msg.body[3]!=8) || msg.size<40+msg.body[3]) {
        report_errno(1,"_ERROR=", -(number)(err ? err : msg.body[2]));
        return;
    }
    word value=msg.body[4];
    if (msg.body[3]==8) value|=(word)msg.body[5]<<32;
    report_errno(1,"=", -(number)value);
}

void probe(void)
{
    unsigned host = trap(-29, 0, 0, 0, 0, 0);
    unsigned reply = trap(-26, 0, 0, 0, 0, 0);
    if (!host || !reply) finish(1);
    unsigned master = port_request(host, reply, 205, 0, "TOUCH_HOST_ERROR=", 0);
    unsigned iterator = port_request(master, reply, 2857,
        "<dict><key>IOProviderClass</key><string>OP2I2C</string></dict>",
        "TOUCH_MATCH_ERROR=", 0);
    unsigned service = port_request(iterator, reply, 2802, 0, "TOUCH_SERVICE_ERROR=", 0);
    property(service, reply, "ClearPadProbeStatus");
    property(service, reply, "ClearPadClockConfig");
    property(service, reply, "ClearPadResetLevel");
    property(service, reply, "ClearPadIRQLevel");
    property(service, reply, "ClearPadF01Query");
    property(service, reply, "ClearPadF01Data");
    property(service, reply, "ClearPadF12Query");
    property(service, reply, "ClearPadF12Control");
    property(service, reply, "ClearPadF12Data");
    property(service, reply, "ClearPadF12IRQFirst");
    property(service, reply, "ClearPadF12IRQCount");
    property(service, reply, "ClearPadIRQ1Owner");
    property(service, reply, "ClearPadIRQ6Owner");
    property(service, reply, "ClearPadControl23Status");
    property(service, reply, "ClearPadControl23Address");
    property(service, reply, "ClearPadControl23Objects");
    property(service, reply, "ClearPadControl23Slots");
    property(service, reply, "ClearPadReportBefore");
    property(service, reply, "ClearPadReportAfter");
    property(service, reply, "ClearPadReportStatus");
    property(service, reply, "ClearPadSpmiVersion");
    property(service, reply, "ClearPadL22Control");
    property(service, reply, "ClearPadL22ReadStatus");
    property(service, reply, "ClearPadS4Control");
    property(service, reply, "ClearPadS4ReadStatus");
    property(service, reply, "ClearPadLoadVoteAck");
    property(service, reply, "ClearPadSoftResetStatus");
    property(service, reply, "ClearPadCalibrationStatus");
    text(1, "CLEARPAD_PROBE_DONE\n");
    finish(0);
}
asm(".text\n.globl _start\n_start:\nmov x9, sp\nand x9, x9, #0xfffffffffffffff0\nmov sp, x9\nb _probe\n");













