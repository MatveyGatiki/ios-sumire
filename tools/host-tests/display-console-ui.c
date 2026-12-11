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

static void stats(unsigned service, unsigned reply)
{
    property(service, reply, "OP2SwapCount");
    property(service, reply, "OP2PresentCount");
    property(service, reply, "OP2LastShown");
}

static unsigned pattern(unsigned x, unsigned y, unsigned frame)
{
    if (frame == 2) {
        static const unsigned bars[] = {0xffffff, 0xe2c93f, 0x3dc8ce, 0x43ba6b, 0xbf64c8, 0xd95757, 0x4879d9, 0x161d28};
        if (y < 1280)
            return bars[x * 8 / 1080];
        const unsigned shade = x * 255 / 1079;
        return shade * 0x010101u;
    }
    const unsigned sky = 22 + y / 64;
    unsigned color = (sky << 16) | ((sky + 9) << 8) | (sky + 32);
    if (y < 92)
        return (x >= 920 && x < 1010 && y >= 35 && y < 58) ? 0xffffffu : 0x131d30u;
    if (x >= 84 && x < 996 && y >= 178 && y < 480) {
        if (x >= 134 && x < 366 && y >= 233 && y < 256) return 0xf1f6ffu;
        if (x >= 134 && x < 572 && y >= 293 && y < 312) return 0x8cb3d8u;
        if (x >= 134 && x < 330 && y >= 375 && y < 420)
            return 0x458cd2u;
        return 0x29456au;
    }

    unsigned tileY = y;
    const int dock = y >= 1640 && y < 1840;
    if (dock) {
        if (x >= 64 && x < 1016) color = 0x344669u;
        tileY = 560 + y - 1640;
    }
    if (x >= 96 && x < 984 && tileY >= 560 && tileY < 1260) {
        const unsigned column = (x - 96) / 232, row = (tileY - 560) / 244;
        const unsigned u = (x - 96) % 232, v = (tileY - 560) % 244;
        static const unsigned colors[] = {0x429ed8, 0x55b99c, 0xc584d4, 0xe4a26b};
        if (u < 168 && v < 158 && ((u >= 20 && u < 148) || (v >= 20 && v < 138))) {
            color = colors[(column + row) % 4];
            if ((u >= 56 && u < 112 && v >= 54 && v < 104) ||
                (u >= 74 && u < 94 && v >= 38 && v < 120))
                color = 0xf3f8ffu;
        }
    }
    if (y >= 1877 && y < 1889 && x >= 412 && x < 668) color = 0xeaf0ffu;
    return color;
}
static void draw(unsigned master, unsigned task, unsigned fb, unsigned reply, unsigned sequence)
{
    struct message msg;
    unsigned iterator = port_request(master, reply, 2857,
        "<dict><key>IOProviderClass</key><string>IOCoreSurfaceRoot</string></dict>",
        "SURFACE_MATCH_RPC_ERROR=", 0);
    unsigned service = port_request(iterator, reply, 2802, 0, "SURFACE_ITERATOR_RPC_ERROR=", 0);
    unsigned client = port_request(service, reply, 2862, 0, "SURFACE_OPEN_RPC_ERROR=", task);
    text(1, "SURFACE_CLIENT_OK\n");
    const char xml[] =
        "<dict><key>IOSurfaceWidth</key><integer>1080</integer>"
        "<key>IOSurfaceHeight</key><integer>1920</integer>"
        "<key>IOSurfaceBytesPerElement</key><integer>4</integer>"
        "<key>IOSurfaceBytesPerRow</key><integer>4352</integer>"
        "<key>IOSurfacePixelFormat</key><integer>1111970369</integer>"
        "</dict>";
    unsigned properties[(sizeof(xml)+3)/4];
    char *bytes=(char *)properties;
    for (unsigned i=0; i<sizeof(properties); ++i) bytes[i]=i<sizeof(xml) ? xml[i] : 0;
    check(rpc_method(client, reply, 0, 0, 0, properties, sizeof(properties), 0xa68, 0, &msg),
          "SURFACE_CREATE_ERROR=");
    if (msg.body[3] < 0x34 || msg.body[3] > 0xa68 || msg.size < 40+msg.body[3]) finish(1);
    unsigned *props = &msg.body[4];
    word address = props[0] | ((word)props[1] << 32);
    unsigned id=props[6], allocated=props[7], width=props[8], height=props[9];
    report_errno(1, "SURFACE_SUBMITTED_ID=", -(number)id);
    unsigned stride=props[10], offset=props[11], format=props[12];
    report_errno(1, "SURFACE_WIDTH=", -(number)width);
    report_errno(1, "SURFACE_HEIGHT=", -(number)height);
    report_errno(1, "SURFACE_STRIDE=", -(number)stride);
    if (!address || address >= (1ul<<39) || id < 2 || width != 1080 || height != 1920 ||
        stride < width*4 || stride > 8192 || format != 0x42475241 ||
        (word)offset + (word)stride*height > allocated || ((address+offset)&3)) {
        text(2, "SURFACE_LAYOUT_REJECTED\n");
        finish(1);
    }
    for (unsigned y=0; y<height; ++y) {
        volatile unsigned *row=(volatile unsigned *)(address+offset+(word)y*stride);
        for (unsigned x=0; x<width; ++x) {
            row[x] = 0xff000000u | pattern(x, y, sequence);
        }
    }
    asm volatile("dmb ishst" ::: "memory");
    text(1, "DISPLAY_PATTERN_WRITTEN\n");
    check(rpc_method(fb, reply, 4, 0, 0, 0, 0, 0, 1, &msg), "DISPLAY_SWAP_BEGIN_ERROR=");
    if (msg.size < 52 || msg.body[3] || msg.body[4] != 1) finish(1);
    unsigned swap=msg.body[5];
    unsigned frame[0x46c/4];
    for (unsigned i=0; i<sizeof(frame)/4; ++i) frame[i]=0;
    frame[0x40/4]=swap;
    frame[0x44/4]=id;
    frame[0x58/4]=width;
    frame[0x5c/4]=height;
    frame[0x6c/4]=frame[0xcc/4]=width;
    frame[0x70/4]=frame[0xd0/4]=height;
    frame[0xc8/4]=1;
    check(rpc_method(fb, reply, 5, 0, 0, frame, sizeof(frame), 0, 0, &msg), "DISPLAY_SWAP_END_ERROR=");
    text(1, "DISPLAY_HOME_FRAME_SUBMITTED\n");
    check(rpc_method(fb, reply, 6, 1, swap, 0, 0, 0, 0, &msg), "DISPLAY_SWAP_WAIT_ERROR=");
    text(1, "DISPLAY_SWAP_WAIT_RETURNED\n");
    number pause[] = {1, 0};
    call(93, 0, 0, 0, 0, (word)pause);
}
static void scanout(unsigned connection, unsigned reply)
{
    struct message msg;
    unsigned err=rpc_method(connection, reply, 97, 0, 0, 0, 0, 0, 8, &msg);
    check(err, "SCANOUT_RPC_ERROR=");
    if (msg.size < 108 || msg.body[3] || msg.body[4] != 8) {
        text(2, "SCANOUT_INVALID_REPLY\n");
        finish(1);
    }
#define FIELD(i, label) report_errno(1, label, -(number)(msg.body[5+2*(i)] | ((word)msg.body[6+2*(i)]<<32)))
    FIELD(0, "MDP_SOURCE_PHYS=");
    FIELD(1, "MDP_STRIDE=");
    FIELD(2, "MDP_FORMAT=");
    FIELD(3, "MDP_UNPACK=");
    FIELD(4, "READBACK_PHYS=");
    FIELD(5, "READBACK_STRIDE=");
    FIELD(6, "FRONT_INDEX=");
    FIELD(7, "COMPLETED_SWAP=");
#undef FIELD
    text(1, msg.body[5]==msg.body[13] && msg.body[6]==msg.body[14] ?
        "SCANOUT_ADDRESS_MATCH\n" : "SCANOUT_ADDRESS_DIFFERS\n");
}
static void readback(unsigned connection, unsigned reply, unsigned sequence)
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
    unsigned previous=0;
    unsigned expected=0;
    for (unsigned y=40; y<1920; y+=37) {
        const unsigned *row=(const unsigned *)((word)pixels+(word)y*stride);
        for (unsigned x=40; x<1080; x+=31) {
            unsigned actual = row[x] & 0x00ffffffu;
            matches += actual == pattern(x, y, sequence);
            previous += actual == pattern(x, y, 3 - sequence);
            ++expected;
        }
    }
    report_errno(1, "PANEL_SAMPLES_MATCH=", -(number)matches);
    report_errno(1, "PANEL_SAMPLES_OTHER_PATTERN=", -(number)previous);
    report_errno(1, "PANEL_SAMPLES_TOTAL=", -(number)expected);
    for (unsigned y=160; y<1920; y+=320) {
        const unsigned *row=(const unsigned *)((word)pixels+(word)y*stride);
        report_errno(1, "PANEL_PIXEL_X100=", -(number)(row[100]&0xffffff));
        report_errno(1, "PANEL_PIXEL_X540=", -(number)(row[540]&0xffffff));
    }
    call(73, pixels, length, 0, 0, 0);
}
void probe(const word *stack)
{
    unsigned sequence = 1;
    if (stack[0] > 2 || (stack[0] == 2 &&
        !same((const char *)stack[2], "home") && !same((const char *)stack[2], "test"))) {
        text(2, "Usage: display [home|test]\n");
        finish(2);
    }
    if (stack[0] == 2 && same((const char *)stack[2], "test"))
        sequence = 2;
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
    text(1, "DISPLAY_BEFORE\n");
    stats(service, reply);
    {
        report_errno(1, "FRAME=", -(number)sequence);
        draw(master, task, connection, reply, sequence);
        stats(service, reply);
        scanout(connection, reply);
        readback(connection, reply, sequence);
        scanout(connection, reply);
    }
    finish(0);
}

asm(".text\n.globl _start\n_start:\nmov x0, sp\nmov x9, sp\nand x9, x9, #0xfffffffffffffff0\nmov sp, x9\nb _probe\n");
