/* Synthetic registers, surfaces, pixels and clock. No device I/O. */
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
static uint64_t nowTick;
static unsigned naps, completeAt, moveAt;
static uint32_t regs[0x124/4];
static void IOLog(const char *,...) {}
static uint64_t mach_absolute_time() {return nowTick;}
static void IOSleep(unsigned);
#include "link-host.inc"
static void IOSleep(unsigned ms)
{
    assert(ms==1);
    ++naps;
    nowTick+=19200;
    if(naps==completeAt) regs[SUMIRE_DSI_STATUS]=0;
    if(naps==moveAt) __atomic_store_n(&sumire_tx_start,nowTick,__ATOMIC_RELEASE);
}
static void link_cases()
{
#if SUMIRE_TEST_PANEL
    assert(sumire_tx_select(0)==0 && !sumire_tx_base);
    assert(sumire_tx_select('G')==1);
#else
    assert(sumire_tx_select(0)==1 && !sumire_tx_base);
#endif
    sumire_tx_before_submit();
    assert(!naps && !sumire_tx_retry(nowTick));
    for(uint32_t control: {0u,1u,3u,7u,~0u}){
        regs[1]=control;
        sumire_tx_observe(regs,100,1,false);
        assert(!sumire_tx_start);
    }
    regs[1]=0x1f5;
    regs[2]=~0u;
    sumire_tx_observe(regs,100,1,false);
    assert(!sumire_tx_start);
    regs[2]=0x14; regs[3]=0x11110080;
    regs[0xc0/4]=0x110; regs[0x110/4]=0x1010100; regs[0x120/4]=0x10000;
    uint32_t saved[sizeof(regs)/4];
    memcpy(saved,regs,sizeof(regs));
    nowTick=1000;
    sumire_tx_observe(regs,nowTick,2,true);
    sumire_tx_observe(regs,nowTick,2,false);
    assert(sumire_tx.fifo==0x80 && sumire_tx.irq==0x1010100);
    assert(sumire_tx.timeout==0x110 && sumire_tx.clk==0x10000 && sumire_tx.armed==1);
    assert(sumire_tx_retry(nowTick)==1001);
    assert(!sumire_tx_retry(nowTick-1) && !sumire_tx_retry(nowTick+sumire_tx_cap));
    assert(!memcmp(saved,regs,sizeof(regs)));
    for(unsigned s=0;s<32;++s){
        for(unsigned m=0;m<3;++m){
            for(unsigned i=0;i<=21;++i){
                bool want=i<20 && ((m && (s&4)) || (m==2 && i<17));
                assert(sumire_tx_block(m,i*19200ULL,s)==want);
            }
        }
    }
    assert(!sumire_tx_block(2,0,~0u));
    sumire_tx_select('F');
    sumire_tx_before_submit();
    assert(!naps && sumire_tx.overlap==1 && !sumire_tx.waits && !sumire_tx_retry(nowTick));
    sumire_tx_select('G');
    completeAt=4;
    sumire_tx_before_submit();
    assert(naps==4 && sumire_tx.waits==1 && sumire_tx.slept_us==4000 && !sumire_tx.timeouts);
    assert(!sumire_tx_retry(nowTick));
    sumire_tx_select('P');
    sumire_tx_before_submit();
    assert(naps==17 && sumire_tx.waits==2 && !sumire_tx.timeouts);
    assert(sumire_tx.max_us==13000);
    regs[2]=4;
    sumire_tx_before_submit();
    assert(naps==20 && sumire_tx.timeouts==1 && !sumire_tx_retry(nowTick));
    sumire_tx_observe(regs,nowTick,3,true);
    assert(sumire_tx.capped==1);
    sumire_tx_observe(regs,nowTick,3,false);
    naps=completeAt=0;
    sumire_tx_before_submit();
    assert(naps==20 && sumire_tx.timeouts==2);
    naps=0; moveAt=2;
    sumire_tx_observe(regs,nowTick,4,false);
    sumire_tx_before_submit();
    assert(naps==2 && sumire_tx.changed==1);
    sumire_tx_observe(regs,nowTick,0,false);
    sumire_tx_before_submit();
    assert(!sumire_tx_start && naps==2);
    sumire_tx_report(nowTick);
    puts("DSI: read-only register map, modes F/G/P, 2112 busy/age combinations, timeout, blank and handoff passed");
}

static void screen_cases()
{
    constexpr unsigned pitch=1280,stride=1088;
    std::vector<uint32_t> input(2208*pitch,0x11001122), out(1920*stride,0xaa001122);
    const uintptr_t a=(uintptr_t)input.data(),b=(uintptr_t)out.data();
    uint32_t sy[1920];
    for(unsigned y=0;y<1920;++y)sy[y]=(y*2208+1104)/1920;
    for(unsigned id=0;id<280;++id) {
        uint32_t key=id==0 ? UINT32_MAX : id;
        for(unsigned i=0;i<SUMIRE_BITS_N;++i) {
            unsigned y=sumire_probe_y(i,key),x=sumire_probe_b(i,key);
            assert(y<1920 && x<54 && sy[y]<2208);
            for(unsigned j=0;j<4;++j) {
                uint32_t c=((id*911+y*23+x*17+j)&0x00ffffffu);
                input[sy[y]*pitch+x*23+j]=c;
                out[y*stride+x*20+j]=c|0xff000000;
            }
        }
        sumire_check_copy(id%2,b,stride*4,a,pitch*4,sy,key);
        sumire_check_old(id%2,b,stride*4);
        sumire_check_old(id%2,b,stride*4);
    }
    assert(sumire_probes.tested==280 && sumire_probes.later==280);
    assert(!sumire_probes.mismatch && !sumire_probes.altered);
    std::fill(input.begin(),input.end(),0u);
    std::fill(out.begin(),out.end(),0u);
    unsigned x=sumire_probe_b(239,283),y=sumire_probe_y(239,283);
    out[y*stride+x*20+3]=0x44;
    sumire_check_copy(1,b,stride*4,a,pitch*4,sy,283);
    assert(sumire_probes.mismatch==1 && sumire_probes.different==1);
    out[y*stride+x*20+3]=0;
    sumire_check_old(1,b,stride*4);
    assert(sumire_probes.altered==1 && sumire_probes.drift==1);
    for(unsigned i=0;i<input.size();i+=2)input[i]=0x00ff0000;
    sumire_check_copy(0,b,stride*4,a,pitch*4,sy,284);
    assert(sumire_probes.peak==240 && sumire_probes.rough==1);
    sumire_probe_mode('Y');
    sumire_check_old(0,b,stride*4);
    sumire_check_copy(0,b,stride*4,a,pitch*4,sy,285);
    assert(!sumire_screen[0].swap && sumire_probes.tested==282);
    sumire_probe_mode('X');
    sumire_check_copy(2,b,stride*4,a,pitch*4,sy,286);
    sumire_check_copy(0,b,4200,a,pitch*4,sy,286);
    sumire_check_copy(0,b,stride*4,a,4096,sy,286);
    std::fill(std::begin(sy),std::end(sy),2208u);
    sumire_check_copy(0,b,stride*4,a,pitch*4,sy,286);
    assert(!sumire_screen[0].swap && sumire_probes.tested==282);
    sumire_probe_report(nowTick);
    puts("Panel RAM: two slots, 280 layouts, single-pixel copy error, late drift, texture, invalid dimensions, X/Y passed");
}

using SInt32=int32_t;
using IOReturn=int;
enum {kIOReturnSuccess,kIOReturnNotFound,kIOReturnBadArgument,kIOReturnNotReady,
      kIOSurfaceLockReadOnly=1,OP2_SURFACE_MAX_ID=32};
static std::mutex gate;
static std::mutex *op2_surface_lock=&gate;
static void IOLockLock(std::mutex *m){m->lock();}
static void IOLockUnlock(std::mutex *m){m->unlock();}
struct Page {
    uint32_t words[1024];
    void *getBytesNoCopy(){return words;}
};
struct OP2Surface { Page *state; volatile SInt32 useCount; };
static OP2Surface *op2_surface_table[OP2_SURFACE_MAX_ID];
#include "use-host.inc"
static void usage_cases()
{
    Page page;
    std::fill(std::begin(page.words),std::end(page.words),0xdecafbad);
    page.words[5]=0;
    OP2Surface surface={&page,0};
    op2_surface_table[1]=&surface;
    unsigned a=0,b=0;
    assert(sumire_usage_select(0)==1);
    assert(!sumire_usage_update(&surface,&a,1,false) && page.words[5]==1);
    assert(!sumire_usage_update(&surface,&b,1,true) && page.words[5]==2);
    assert(!sumire_usage_update(&surface,&a,-1,true) && page.words[5]==1);
    assert(sumire_usage_update(&surface,&a,-1,false)==kIOReturnBadArgument && page.words[5]==1);
    assert(sumire_usage_update(nullptr,nullptr,1,false)==kIOReturnNotFound);
    assert(!sumire_usage_select('O') && page.words[5]==0 && surface.useCount==1);
    sumire_note_writer(&surface,0); sumire_note_writer(&surface,1);
    assert(sumire_use.busy_write==1);
    assert(!sumire_usage_update(&surface,&a,1,false) && page.words[5]==0);
    assert(sumire_usage_select('I') && page.words[5]==2);
    assert(!sumire_usage_update(&surface,&a,0,false) && page.words[5]==1);
    assert(!sumire_usage_update(&surface,&b,-1,false) && !page.words[5]);
    std::vector<std::thread> workers;
    for(unsigned i=0;i<6;++i) workers.emplace_back([&surface]{
        unsigned balance=0;
        for(unsigned j=0;j<5000;++j){
            assert(!sumire_usage_update(&surface,&balance,1,j%2));
            assert(!sumire_usage_update(&surface,&balance,-1,j%2));
        }
        assert(!balance);
    });
    for(unsigned i=0;i<500;++i) sumire_usage_select(i%2 ? 'O':'I');
    for(auto &w:workers) w.join();
    assert(sumire_usage_select('I') && !surface.useCount && !page.words[5]);
    assert(sumire_use.inc==30003 && sumire_use.dec==30002 && sumire_use.cleanup==1);
    assert(!sumire_use.live && sumire_use.orphan==1 && sumire_use.unbalanced==1);
    for(unsigned i=0;i<1024;++i)if(i!=5)assert(page.words[i]==0xdecafbad);
    sumire_usage_report(nowTick);
    op2_surface_table[1]=nullptr;
    puts("IOSurface: use count +0x14, close, foreign decrement, I/O during 30000 concurrent claim pairs passed");
}
int main(){link_cases();screen_cases();usage_cases();}
