/* Exercise the actual v44 workloop with synthetic MMIO and scanout slots.
 * No live display, activity data, device nodes, or real clock required. */
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <vector>
#include <random>

static uint64_t tick, op2_fb_last_kick, op2_fb_present_count;
static uint32_t mdss[2048], intf[1024], lm[1024], pipeRegs[1024], ctl[1024], pp[1024], dsi[1024];
static unsigned starts, orders, releases, tags;
static unsigned allocation, freeCount;
static bool locked;
static std::vector<uint32_t> standard[2], aux;
static constexpr unsigned bytes=12*1024*1024;
static constexpr uint64_t ms=19200;
static constexpr unsigned OP2_CARVEOUT_BASE=0x03400000, OP2_CARVEOUT_SIZE=34u<<20;
static constexpr unsigned kIODirectionInOut=1, kIOMapWriteCombineCache=2;
static constexpr unsigned SUMIRE_DSI_STATUS=2,SUMIRE_DSI_FIFO=3,SUMIRE_DSI_TIMEOUT=0xc0/4;
static uint64_t mach_absolute_time(){return tick;}
static void host_barrier(){++orders;}
static void IOLog(const char*,...){}
static void IOLockLock(int){assert(!locked);locked=true;}
static void IOLockUnlock(int){assert(locked);locked=false;}
static uint64_t sumire_spacing(){return 300000;}
static bool sumire_tx_busy(uint32_t v){return v!=~0u && (v&4);}
static void sumire_emit_mark(unsigned key){tags=key;}
#ifdef SUMIRE_MOCK_TE
static uint32_t gpio[1024];
#endif
static uint32_t *ml_io_map(uint64_t pa,unsigned len){
#ifdef SUMIRE_MOCK_TE
    if(pa==0xfd511000 && len==0x1000)return gpio;
#endif
    if(pa==0xfd900000 && len==0x2000)return mdss;
    if(pa==0xfd945000 && len==0x1000)return lm;
    if(pa==0xfd96b000 && len==0x1000)return intf;
    abort();
}
static unsigned op2_carveout_alloc_slot(unsigned n){assert(n==bytes);return allocation;}
static void op2_carveout_free_slot(unsigned pa){assert(pa==allocation);++freeCount;}
static unsigned descriptorFailure;
struct IOMemoryMap {
    unsigned getLength(){return bytes-(descriptorFailure==3);}
    uintptr_t getVirtualAddress(){return descriptorFailure==4 ? 0:(uintptr_t)aux.data();}
};
struct IOMemoryDescriptor {
    static IOMemoryDescriptor *withPhysicalAddress(uint64_t pa,unsigned n,unsigned dir){
        assert(pa==0x04800000 && n==bytes && dir==1);
        static IOMemoryDescriptor m;
        return descriptorFailure==1 ? nullptr:&m;
    }
    IOMemoryMap *map(unsigned flags){
        assert(flags==2);static IOMemoryMap m;return descriptorFailure==2 ? nullptr:&m;
    }
};
#define OSSafeReleaseNULL(x) do { if(x) ++releases; x=nullptr; } while(0)
#ifdef SUMIRE_MOCK_TE
struct TestTimer {
    unsigned next=0;
    void setTimeoutUS(unsigned us){assert(us>0 && us<=32000); next=us;}
};
static TestTimer timer45;
#endif
struct AppleCLCD {
#ifdef SUMIRE_MOCK_TE
    TestTimer *fPresentNow=&timer45;
    bool fFingerDown=false;
    unsigned fAction=0;
    uint32_t fCompletedSwapID=0,fLastSwapEndID=0,fFlipSwap=0,fFlipIdx=0;
    uint64_t fHoldUntil=0,fFlipPhys=0;
    uintptr_t fFlipPixels=0;
    bool fLab=true,fGoodBottom=false,fShortHold=false,fEarlyRejected=false,fEarlyCopy=false;
    uint8_t fPresentRecord[0x46c]={}, fPending[0x46c]={};
    void present(const uint8_t *data);
    void flipAndKick();
    void presentPending();
#endif
    bool fDoubleBuffer=true, fDirty=false, fFlipPending=false, fNeedBlank=false, fPowerOff=false;
    bool fUserlandTookOver=false;
    int fLock=1;
    uint32_t fWidth=1080,fHeight=1920,fRowBytes=4352,fFrontBuf=0,fLastProgressPct=100;
    uint32_t fPipeFlushBit=8;
    uint64_t fWakeAt=0,fLightAt=0,fBootStartMachTime=100;
    volatile uint32_t *fDsi0=dsi,*fActivePipe=pipeRegs,*fMdpCtl=ctl,*fMdpPP=pp;
    uint64_t fBufPhys[2]={0x03400000,0x03c00000};
    uintptr_t fBufPixels[2],fPixels;
};
static AppleCLCD *op2_fb_instance;
static void op2_fb_kick_panel(volatile uint32_t *c,unsigned bit) {
    auto *f=op2_fb_instance;
    assert(locked && c==ctl && bit==8 && !f->fPowerOff && !f->fNeedBlank && !f->fWakeAt);
    assert(!f->fDirty && !f->fFlipPending && tick>=op2_fb_last_kick+20*ms);
    assert(!(dsi[2]&5u) && pipeRegs[12]==0x236ff && pipeRegs[9]==4352);
    assert(pipeRegs[5]==f->fBufPhys[f->fFrontBuf] || pipeRegs[5]==0x04800000);
    ++starts;
    op2_fb_last_kick=tick;
    for (uint32_t *m:{lm+0x380/4,intf+0x980/4})if(m[0]==0x101){
        m[0]=0x301;
        m[1]=0xabcd;
    }
}
#include "panel-host.inc"

static AppleCLCD fb;
static void reset(){
    fb=AppleCLCD{};
    op2_fb_instance=&fb;
    std::fill_n(mdss,2048,0);
    for(uint32_t *p:{intf,lm,ctl,pipeRegs,dsi,pp})std::fill_n(p,1024,0);
    for(unsigned i=0;i<2;++i) {
        standard[i].assign(S44_ROW*S44_H/4,0x1122aabbu+i);
        fb.fBufPixels[i]=(uintptr_t)standard[i].data();
    }
    aux.assign(bytes/4,0);
    fb.fPixels=fb.fBufPixels[0];
    pipeRegs[0]=(1920u<<16)|1080u;
    s44_config(pipeRegs,fb.fBufPhys[0],s44_layout('E'));
    mdss[0]=mdss[1024]=0x10090000;
    mdss[1025]=0x100;ctl[5]=0x20020;dsi[1]=0x1f5;
    tick=5000*ms;
    op2_fb_last_kick=1;
    op2_fb_present_count=starts=orders=releases=tags=descriptorFailure=freeCount=0;
    allocation=S44_BASE;
    s44={};s44_request=0;
    s44_tick(&fb,tick);
    assert(s44.eligible && s44.mode=='E');
}
static void advance(unsigned delta=34,unsigned req=0){
    tick+=ms*delta;
    s44_request=req;
    s44_tick(&fb,tick);
    assert(!locked);
}
static void real(unsigned swap,unsigned slot=0){
    ++op2_fb_present_count;
    fb.fUserlandTookOver=true;
    fb.fFrontBuf=slot;
    fb.fPixels=fb.fBufPixels[slot];
    s44_config(pipeRegs,fb.fBufPhys[slot],s44_layout('E'));
    s44_real(&fb,swap,tick);
    op2_fb_last_kick=tick;
}
static void probes(){
    assert(s44_route(0x10090000,0x100,0x20020,0x1f5));
    assert(!s44_route(0x10050000,0x100,0x20020,0x1f5));
    assert(!s44_route(0x10090000,0x10000,0x20020,0x1f5));
    assert(!s44_route(0x10090000,0x100,0x20030,0x1f5));
    assert(!s44_route(0x10090000,0x100,0x20,0x1f5));
    assert(!s44_route(0x10090000,0x100,0x20020,0x1f3));
    assert(!s44_eligible(1080,1920,4352,0x03400000u,0x03c00000u,2,0x03400000u));
    assert(!s44_eligible(1080,1920,4352,0x03400000u,0x03c00000u,1,0x03400000u));
    for(unsigned mask=0;mask<32;++mask)for(unsigned delay=0;delay<42;++delay)
        for(unsigned stat:{0u,1u,4u,5u,0xffffffffu}) {
            bool observed=s44_can_repeat(1000+delay*ms,1000,300000,stat,mask&1,mask&2,mask&4,mask&8,mask&16);
            assert(observed==(!mask && delay>=20 && !stat));
        }
    S44Signature s={};
    uint32_t reg[2]={0,0};
    s.control=reg;
    s44_arm(s);s44_collect(s,false);assert(s.armed && !s.seen);
    s44_collect(s,true);assert(!s.armed && s.missing==1 && !reg[0]);
    s44_arm(s);reg[0]=0x301;reg[1]=0x8888;
    s44_collect(s,false);assert(s.valid && s.seen==1 && !s.pairs);
    s44_arm(s);reg[0]=0x200;reg[1]^=1;
    s44_collect(s,false);assert(s.pairs==1 && s.changed==1);
    s44_new_input(s);assert(!s.valid);
    reg[0]=0x101;s44_arm(s);assert(s.blocked && !s.armed && reg[0]==0x101);
    s={};s.control=reg;reg[0]=0;s44_arm(s);reg[0]=~0u;
    s44_collect(s,true);assert(!s.armed && s.blocked && reg[0]==~0u);
    reset();
    allocation=0;assert(!s44_reserve() && !freeCount);
    allocation=0x03c00000;assert(!s44_reserve() && freeCount==1);
    allocation=S44_BASE;
    for(descriptorFailure=1;descriptorFailure<=4;++descriptorFailure)
        assert(!s44_reserve() && !s44.aux && !s44.map && !s44.mem);
    assert(freeCount==5 && releases==5);
    descriptorFailure=0;
    assert(s44_reserve() && s44.aux==(uintptr_t)aux.data());
}
static void replay(){
    reset();
    advance(18100);assert(s44.mode=='H' && starts==1);
    for(unsigned i=0;i<90;++i)advance();
    assert(s44.mixer.pairs==89 && !s44.mixer.changed);
    assert(s44.output.pairs==89 && !s44.output.changed);
    assert(!s44.alt && s44.extras==starts);
    unsigned old=starts;
    advance(1000);
    assert(s44.mode=='E' && starts==old);
    advance(1000);
    assert(s44.mode=='J' && s44.cloned && s44.clones==1 && starts==old);
    assert(!memcmp(aux.data(),standard[0].data(),S44_H*S44_ROW));
    for(unsigned i=0;i<85;++i) {
        advance();
        assert(s44.active==((i&1)?0u:(unsigned)S44_BASE));
    }
    assert(s44.alt==43 && s44.clones==1);
    advance(1800);assert(s44.mode=='E' && !s44.active && pipeRegs[5]==fb.fBufPhys[0]);
    assert(starts==old+86 && starts==s44.extras);
    advance(400);
    assert(!s44.aux && !s44.map && !s44.mem && freeCount==1);
    assert(std::all_of(aux.begin(),aux.end(),[](unsigned x){return !x;}));
    reset();advance(19000);real(1);advance(1600);
    assert(s44.mode=='E' && !s44.mixer.armed && s44.boot==2);
    old=starts;
    for(unsigned i=0;i<8;++i)advance();
    assert(starts==old);
    advance(34,'H');assert(tags=='H' && starts==old+1);
    old=starts;
    dsi[2]=5;pp[11]=909;dsi[3]=0x80;mdss[1024+5]=0x04000000;
    advance();assert(s44.irq==0x4000000 && s44.fifo==0x80 && s44.lines==1);
    dsi[2]=0;fb.fDirty=true;advance();
    fb.fDirty=false;fb.fFlipPending=true;advance();
    fb.fFlipPending=false;advance(34,'E');
    assert(starts==old && !s44.mixer.armed && !s44.output.armed);
    advance(34,'J');advance();assert(s44.active==S44_BASE);
    fb.fNeedBlank=true;old=starts;advance();
    assert(starts==old && s44.mode=='E');
    real(0,1);fb.fNeedBlank=false;fb.fPowerOff=true;advance(50,'J');assert(starts==old);
    fb.fPowerOff=false;fb.fWakeAt=tick;advance(40,'H');
    fb.fWakeAt=0;advance();
    assert(starts==old && !s44.active && !s44.real && s44.mode=='E');
    reset();real(1);advance(150,'J');advance();
    assert(s44.active==S44_BASE);
    advance(40,'K');
    assert(s44.queued=='K' && s44.mode=='E' && !s44.active);
    advance();
    assert(!s44.queued && s44.mode=='K' && tags=='K');
    advance(40,'E');
    advance(200,'J');advance();
    assert(s44.active==S44_BASE);
    dsi[2]=5;advance(40,'K');advance(1200);
    assert(!s44.queued && s44.mode=='E' && s44.active==S44_BASE);
    dsi[2]=0;advance();assert(!s44.active);
    advance(40,'E');
    advance(200,'J');advance();
    dsi[2]=5;advance(40,'L');fb.fNeedBlank=true;advance();
    assert(!s44.queued && s44.mode=='E');
    reset();real(10);mdss[0]=0x10050000;advance(100,'H');
    assert(!starts && s44.mode=='E' && !lm[0x380/4]);
}
static void packed(){
    std::mt19937 rnd(44);
    std::vector<uint32_t> line(1242);
    for(unsigned mode:{'K','L','Z'}) {
        reset();
        real(3);
        advance(30,mode);
        assert(s44.mode==mode && s44.aux && !starts);
        assert(!s44_copy_begin(&fb,0,4) && !s44_copy_begin(&fb,1,0));
        assert(s44_copy_begin(&fb,1,4)==mode);
        unsigned row=s44_layout(mode).stride;
        assert(row==(mode=='L'?2176:3264));
        std::fill(aux.begin(),aux.end(),0xdddddddd);
        uintptr_t dest=fb.fBufPixels[1],scratch=s44.aux+S44_PAGE;
        for(unsigned y=0;y<1920;++y) {
            for(auto &x:line)x=rnd();
            auto *out=(uint32_t *)(scratch+y*row);
            auto *normal=(uint32_t *)(dest+y*4352);
            s44_convert(mode,line.data(),normal,out,y);
            for(unsigned x=0;x<1080;++x) {
                unsigned j=x%20;
                unsigned src=(x/20)*23+j+(j>=7)+(j>=14);
                unsigned v=line[src];
                assert(v==normal[x]);
                auto *q=(const uint8_t *)out;
                if (mode=='L') {
                    unsigned b=(v&255)/8,g=(v>>8&255)/4,r=(v>>16&255)/8;
                    assert((q[2*x]+q[2*x+1]*256u)==(r*2048+g*32+b));
                } else {
                    if(mode=='Z' && x>=880 && x<1020) v=s44_mark(y);
                    for(unsigned z=0;z<3;++z) assert(q[3*x+z]==((v>>(8*z))&255));
                }
            }
            for(unsigned k=1080;k<1088;++k)assert(normal[k]==0x1122aabcu);
            for(unsigned k=(mode=='L'?2160:3240)/4;k<row/4;++k)assert(out[k]==0xddddddddu);
        }
        assert(std::all_of(aux.begin(),aux.begin()+S44_PAGE/4,[](unsigned x){return x==0xdddddddd;}));
        assert(std::all_of(aux.begin()+(S44_PAGE+1920*row)/4,aux.end(),[](unsigned x){return x==0xdddddddd;}));
        s44_copy_done(mode,1,4,dest,tick-4*ms);
        assert(!s44.wrong && s44.checked==1 && s44.staged==mode);
        real(4,1);
        assert(s44.active==S44_BASE+S44_PAGE && s44.frames==1);
        assert(pipeRegs[5]==s44.active && pipeRegs[9]==row && pipeRegs[13]==0x20001);
        assert(pipeRegs[12]==(mode=='L'?0x22216u:0x2243fu));
        assert(!s44_copy_begin(&fb,1,5) && s44_copy_begin(&fb,0,5)==mode);
        advance(36000);
        assert(s44.mode=='E' && !s44.active && starts==1 && pipeRegs[9]==4352);
        assert(pipeRegs[12]==0x236ffu && pipeRegs[13]==0x3020001u);
        advance(34,mode);
        s44_copy_done(mode,1,4,dest,tick-4*ms);
        real(5,1);
        assert(!s44.active && s44.miss==1);
        ((uint8_t *)scratch)[4*row+16*(mode=='L'?2:3)]^=1;
        s44_copy_done(mode,1,4,dest,tick-4*ms);
        assert(s44.wrong==1 && s44.mode=='E' && !s44.staged);
    }
}
#ifndef SUMIRE_MOCK_TE
int main(){
    probes();replay();packed();
    puts("Panel: 6720 scheduling cases, MISR, sleep, slots, cancel, 6220800 RGB pixels and rollback passed");
}
#endif
