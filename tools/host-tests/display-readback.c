#include "abi-readback.h"

struct message {
    unsigned bits, size, remote, local, voucher, id;
    unsigned body[144];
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

static void readback(unsigned connection, unsigned reply)
{
    const word length = 4352ul*1920;
    // Darwin mmap: anonymous private read/write userspace buffer.
    number pixels = call(197, 0, length, 3, 0x1002, -1).value;
    if (pixels < 0) {
        report_errno(2, "PANEL_MMAP_ERRNO=", pixels);
        finish(1);
    }
    struct message msg;
    msg.bits = 19 | (21 << 8);
    msg.size = 84;
    msg.remote = connection;
    msg.local = reply;
    msg.voucher = 0;
    msg.id = 2865;
    for (unsigned i = 0; i < 15; ++i) msg.body[i] = 0;
    msg.body[1] = 1;
    msg.body[2] = 96;
    msg.body[10] = 2;
    msg.body[11] = (unsigned)pixels;
    msg.body[12] = (word)pixels >> 32;
    msg.body[13] = length;
    unsigned result = trap(-31, (word)&msg, 0x103, msg.size, sizeof(msg), reply);
    if (result || msg.id != 2965 || msg.size < 68 || msg.body[2] ||
        msg.body[3] || msg.body[4] != 2) {
        report_errno(2, "PANEL_COPY_STATUS=", -(number)(result ? result : msg.body[2]));
        finish(1);
    }
    unsigned width=msg.body[5], stride=msg.body[7];
    report_errno(1, "PANEL_COPY_WIDTH=", -(number)width);
    report_errno(1, "PANEL_COPY_STRIDE=", -(number)stride);
    if (width != 1080 || stride != 4352) finish(1);
    unsigned matches=0;
    unsigned expected=0;
    for (unsigned y=40; y<1920; y+=37) {
        const unsigned *row=(const unsigned *)((word)pixels+(word)y*stride);
        unsigned level=y<640 ? 0x00ffffff : (y<1280 ? 0x00606060 : 0);
        for (unsigned x=40; x<1080; x+=31) {
            unsigned want=(x>=528 && x<552) ? (level^0x00ffffff) : level;
            matches+=(row[x]&0x00ffffff)==want;
            ++expected;
        }
    }
    report_errno(1, "PANEL_SAMPLES_MATCH=", -(number)matches);
    report_errno(1, "PANEL_SAMPLES_TOTAL=", -(number)expected);
}
void probe(void)
{
    unsigned host = trap(-29, 0, 0, 0, 0, 0);
    unsigned reply = trap(-26, 0, 0, 0, 0, 0);
    if (!host || !reply) {
        text(2, "DISPLAY_NO_HOST_OR_REPLY_PORT\n");
        finish(1);
    }
    unsigned master = port_request(host, reply, 205, 0, "DISPLAY_HOST_RPC_ERROR=", 0);
    text(1, "DISPLAY_IOKIT_MASTER_OK\n");
    unsigned iterator = port_request(master, reply, 2857,
        "<dict><key>IOProviderClass</key><string>IOMobileFramebuffer</string></dict>",
        "DISPLAY_MATCH_RPC_ERROR=", 0);
    text(1, "DISPLAY_MATCH_ITERATOR_OK\n");
    unsigned service = port_request(iterator, reply, 2802, 0, "DISPLAY_ITERATOR_RPC_ERROR=", 0);
    text(1, "DISPLAY_SERVICE_OK\n");
    unsigned task = trap(-28, 0, 0, 0, 0, 0);
    if (!task) finish(1);
    unsigned connection = port_request(service, reply, 2862, 0, "DISPLAY_OPEN_RPC_ERROR=", task);
    text(1, "DISPLAY_OPEN_OK\n");
    readback(connection, reply);
    finish(0);
}

asm(".text\n.globl _start\n_start:\nmov x9, sp\nand x9, x9, #0xfffffffffffffff0\nmov sp, x9\nb _probe\n");



