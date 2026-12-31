/* Exercise the kernel's lock order, yield and finalization against simulated
 * block requests. No card access. Use try-locks at each lend to check which
 * operations are allowed there. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
#define ARM64_BOARD_SUMIRE 1
typedef struct { int held; } lck_mtx_t;
static lck_mtx_t var, bus, *op2_emmc_lock = &bus;
static uint64_t now;
static unsigned yields, flushes;
static int writing, op2_emmc_writable;
static uint64_t ml_get_timebase(void) {return now;}
static void lck_mtx_lock(lck_mtx_t *l){
    if(l==&var) assert(!bus.held);
    assert(!l->held);
    l->held=1;
}
static void lck_mtx_unlock(lck_mtx_t *l){
    if(l==&var) assert(!bus.held);
    assert(l->held);
    l->held=0;
}
static void lck_mtx_yield(lck_mtx_t *l){
    assert(l==&bus && writing && var.held);
    lck_mtx_unlock(l);
    /* A root read can acquire the bus, /var and flush cannot acquire var. */
    assert(var.held && !bus.held);
    lck_mtx_lock(l);
    ++yields;
    now+=7;
    lck_mtx_unlock(l);
    lck_mtx_lock(l);
}
static int op2_emmc_flush_cache(void) {
    assert(!writing && var.held && bus.held);
    ++flushes;
    return 5;
}
#define minor(dev) (dev)
#define buf_flags(bp) (bp)
#define B_READ 1
#include "queue-host.c"
static int flush(void) {
#include "flush-host.c"
}
static void request(int dev, int bp, unsigned size, int error, int on, int wanted) {
    char *vaddr = NULL; unsigned off=0, count=size;
    unsigned old = yields, waiters = sumire_root_waiters;
    uint64_t service_before = sumire_busy_ticks;
    assert(!writing && !var.held && !bus.held);
#include "enter-host.c"
    assert(bus.held && var.held==!!(dev && sumire_var_order));
    assert(sumire_root_waiters==waiters);
    writing=!read;
    uint32_t done_bytes;
    for(done_bytes=0; done_bytes<count; done_bytes+=512) {
        uint32_t chunk = count - done_bytes < 512 ? count - done_bytes : 512;
        assert(bus.held);
        if(error && done_bytes>=8192) break;
        now+=3;
#include "lend-host.c"
    }
    writing=0;
#include "leave-host.c"
    (void)vaddr; (void)off;
    assert(!var.held && !bus.held && sumire_root_waiters==waiters);
    unsigned n = dev && !bp && wanted && on && size ? (size-1)/4096 : 0;
    if(error && n>2)n=2;
    assert(yields-old==n);
    unsigned sectors=(size+511)/512;
    if(error && sectors>16)sectors=16;
    assert(sumire_busy_ticks-service_before==sectors*3);
}
int main(void) {
    unsigned count=0;
    unsigned sizes[]={1,511,512,513,4095,4096,4097,8192,8193,65536,131072,1048576};
    for(int gate=0;gate<=1;++gate)
    for(int request_priority=0;request_priority<=1;++request_priority)
    for(int wanted=0;wanted<=2;++wanted) {
        sumire_var_order=gate?&var:NULL;
        sumire_root_waiters=wanted;
        int on=gate && request_priority;
        assert(sumire_io_priority(request_priority?'R':'N')==(unsigned)on);
        assert(sumire_io_priority('M')==(unsigned)on);
        if (gate) assert(flush()==5 && !var.held && !bus.held);
        for(unsigned j=0;j<sizeof(sizes)/sizeof(*sizes);++j)
        for(int err=0;err<=1;++err) {
            request(0,1,sizes[j],err,on,wanted);
            request(1,1,sizes[j],err,on,wanted);
            request(1,0,sizes[j],err,on,wanted);
            count+=3;
        }
    }
    assert(flushes==6 && yields>0 && yields==sumire_lent_count && sumire_lent_ticks==7*yields);
    printf("PASS: %u simulated requests, %u root reads at yield, %u flushes\n", count, yields, flushes);
}
