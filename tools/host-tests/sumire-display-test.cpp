/* Host tests use no pixel data from real screens and no IOKit calls. */
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define IOLog(...) ((void)0)
static uint64_t mach_absolute_time(void){return 10000000;}
#include "pixels-host.inc"
static unsigned fCompletedSwapID=0;
static bool fLab=true, fDoubleBuffer=true, fPowerOff=false;
static bool inGate, timeout;
static unsigned sleeps=0;
struct WL {bool inGate() const{return ::inGate;}} wl,*fWorkLoop=&wl;
static bool fLock=false;
static void IOLockLock(bool &l) {assert(!l);l=true;}
static void IOLockUnlock(bool &l) {assert(l);l=false;}
#define kMillisecondScale 1000
#define THREAD_UNINT 0
#define THREAD_TIMED_OUT 1
static void clock_interval_to_deadline(unsigned t, unsigned scale, uint64_t *deadline) {
    assert(t==18 && scale==1000);*deadline=t*scale;
}
static int IOLockSleepDeadline(bool l, unsigned *addr, uint64_t limit, int) {
    assert(l && addr==&fCompletedSwapID && limit==18000);
    ++sleeps;
    if(timeout)return THREAD_TIMED_OUT;
    ++*addr;
    return 0;
}
static void waitFor(uint32_t id) {
#include "wait-host.inc"
}
static uint64_t lamp(uint64_t fLightAt, uint64_t now) {
#include "wake-host.inc"
    return fLightAt;
}
int main() {
    const uint32_t pitch=5120;
    auto buf = new uint32_t[pitch / 4 * 2208]();
    uint32_t rows[1920];
    for (int i=0;i<1920;++i)rows[i]=(i*2208+1104)/1920;
    for(uint32_t i=1;i<=6;++i) {
        memset(buf,i==2||i==5?255:0,pitch*2208);
        sumire_grid((uintptr_t)buf,pitch,rows,i,5+(i%2),false);
        if(i==4) memset(buf,255,pitch*2208);
        sumire_grid((uintptr_t)buf,pitch,rows,i,5+(i%2),true);
        if(i==3) {
            assert(sumire_returns==0);
            sumire_delivered(i, i*500000);
            assert(sumire_returns==1);
        } else {
            sumire_delivered(i, i*500000+(i>=6?19200000:0));
        }
    }
    assert(sumire_returns==1 && sumire_checked==6 && sumire_changed==1);
    sumire_delivered(0,50000000);
    assert(!sumire_prev.swap && !sumire_prev2.swap);
    delete[] buf;
    waitFor(1);assert(!sleeps);
    sumire_barrier=1;
    waitFor(0);assert(!sleeps);
    fPowerOff=true;waitFor(1);assert(!sleeps);
    fPowerOff=false;inGate=true;waitFor(1);assert(!sleeps);
    inGate=false;waitFor(1);assert(sleeps==1 && !sumire_late_wait);
    waitFor(1);assert(sleeps==1);
    timeout=true;waitFor(2);assert(sleeps==2 && sumire_late_wait==1 && !fLock);
    assert(lamp(250*19200ULL,1473*19200ULL)==250*19200ULL);
    assert(lamp(250*19200ULL,41*19200ULL)==59*19200ULL);
    assert(lamp(250*19200ULL,245*19200ULL)==250*19200ULL);
    puts("PASS: wake deadline, bounded wait, synthetic ABA, changed surface, blank reset");
}
