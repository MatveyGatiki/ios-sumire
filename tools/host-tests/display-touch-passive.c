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

static void sample(unsigned connection, unsigned reply, unsigned query, unsigned *previous)
{
    struct message msg;
    check(rpc_method(connection, reply, 99, 1, query, 0, 0, 0, 11, &msg),
        "CLEARPAD_SAMPLE_RPC_ERROR=");
    if (msg.size < 132 || msg.body[3] || msg.body[4] != 11) finish(1);
    if (msg.body[25]) {
        report_errno(2, "CLEARPAD_SAMPLE_I2C_STATUS=", -(number)msg.body[25]);
        finish(1);
    }
    if (query == 4) {
        report_errno(1, "F01_CONTROL_BEFORE=", -(number)msg.body[5]);
        report_errno(1, "F01_CONTROL_AFTER=", -(number)msg.body[7]);
        report_errno(1, "F01_STATUS_AFTER=", -(number)msg.body[9]);
        if (msg.body[9] != 0)
            finish(1);
        return;
    }
    unsigned changed = previous[0] == 0xffffffffu;
    for (unsigned i = 0; i < 20; ++i)
        changed |= previous[i] != msg.body[5 + i];
    if (!changed) return;
    text(1, query == 2 ? "F01_IRQ_GPIO_RAW=" : (query == 5 ? "F12_DATA15_RAW=" : "F12_DATA1_RAW="));
    char hex[176];
    unsigned pos = 0;
    for (unsigned i = 0; i < 20; ++i) {
        unsigned value = msg.body[5 + i];
        previous[i] = value;
        for (unsigned j = 0; j < 4; ++j) {
            unsigned byte = (value >> (j*8)) & 255;
            hex[pos++] = "0123456789abcdef"[byte >> 4];
            hex[pos++] = "0123456789abcdef"[byte & 15];
        }
        if (i % 2 == 1) hex[pos++] = ' ';
    }
    hex[pos++] = '\n';
    send_bytes(1, hex, pos);
}

void probe(void)
{
    unsigned host = trap(-29, 0, 0, 0, 0, 0);
    unsigned reply = trap(-26, 0, 0, 0, 0, 0);
    if (!host || !reply) finish(1);
    unsigned master = port_request(host, reply, 205, 0, "TOUCH_HOST_ERROR=", 0);
    unsigned iterator = port_request(master, reply, 2857,
        "<dict><key>IOProviderClass</key><string>IOMobileFramebuffer</string></dict>",
        "TOUCH_MATCH_ERROR=", 0);
    unsigned service = port_request(iterator, reply, 2802, 0, "TOUCH_SERVICE_ERROR=", 0);
    unsigned task = trap(-28, 0, 0, 0, 0, 0);
    unsigned connection = port_request(service, reply, 2862, 0, "TOUCH_OPEN_ERROR=", task);
    unsigned previous[20] = {};
    unsigned irq[20] = {0xffffffffu};
    unsigned attention[20] = {0xffffffffu};
    previous[0] = 0xffffffffu;
    text(1, "TOUCH_CAPTURE_READY\n");
    for (unsigned i = 0; i < 1200; ++i) {
        sample(connection, reply, 2, irq);
        sample(connection, reply, 5, attention);
        sample(connection, reply, 0, previous);
        number pause[] = {0, 50000};
        call(93, 0, 0, 0, 0, (word)pause);
    }
    text(1, "TOUCH_CAPTURE_DONE\n");
    finish(0);
}
asm(".text\n.globl _start\n_start:\nmov x9, sp\nand x9, x9, #0xfffffffffffffff0\nmov sp, x9\nb _probe\n");












