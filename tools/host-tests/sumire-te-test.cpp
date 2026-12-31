/* Compile real v45-v47 edge sensing, launch planning and presentPending with
 * mock time, MMIO, a synthetic TE pin, and the v44 scanout harness.
 * No hardware access. Run with sumire-gpu.py --sanitize. */
#define SUMIRE_MOCK_TE 1
#include "sumire-panel-test.cpp"
using thread_t = unsigned;
using wait_result_t = unsigned;
static constexpr unsigned KERN_SUCCESS=0;
static unsigned threads, delays, sleepFor, forceMode, simulate, during;
static uint32_t mmcc[6144];
static const volatile uint32_t *s45_mmcc=mmcc;
static unsigned period=320000;
static uint64_t origin;
static int kernel_thread_start(void (*)(void *,wait_result_t),void*,thread_t *t) {
    *t=++threads; return 0;
}
static void thread_deallocate(thread_t t){assert(t==1);}
static unsigned sumire_tx_select(unsigned key){assert(!key);return forceMode;}
static unsigned sumire_timer_us(uint64_t due,uint64_t now){
    return due>now ? unsigned((due-now)*10/192)+1 : 1;
}
struct ExitWorker {};
static void IOSleep(unsigned n){assert(!locked);sleepFor=n;throw ExitWorker{};}
static void s45_invalidate(void);
static void IODelay(unsigned n){
    assert(n==2 && !locked && ++delays<=60000);
    tick+=39;
    if(simulate==4) tick+=2000;
    if(simulate==5 && delays==1033) s45_invalidate();
    if(simulate==6 && delays==36) gpio[0xa0/4]=512;
    gpio[0xa4/4]=simulate==1 ? 0 : simulate==2 ? 1 : simulate==3 ? ~0u :
        (tick-origin)%period < 600u;
}
static struct {uint32_t swap;} sumire_screen[2];
#ifdef SUMIRE_TEST_SWEEP
// Only the GPIO load is mocked. Include the cost of the read in timed loops.
static unsigned pulseWidth=82,readTicks=10;
static uint32_t host_pin_sample(){
    assert(!locked);
    ++delays;
    assert(delays<=350000);
    tick+=readTicks+(delays%5);
    if(simulate==4) tick+=2000; // scheduling gap at every edge
    if(simulate==5 && delays==1033) s45_invalidate();
    if(simulate==6 && delays==36) gpio[0xa0/4]=512;
    if(simulate==7 && (tick-origin)/period==2) return 0;
    if(simulate==8 && delays%1943==0) tick+=1600;
    if(simulate==9 && delays==700) tick-=100;
    return simulate==1 ? 0 : simulate==2 ? 1 : simulate==3 ? ~0u :
        (tick-origin)%period < pulseWidth;
}
#endif
#include "te-host.inc"
static void run_reader(unsigned pattern=0,unsigned cfg=4){
    gpio[0xa0/4]=cfg;
    gpio[0xa4/4]=0;
    origin=tick-800;
    delays=sleepFor=0;
    simulate=pattern;
    try{s45_reader(nullptr,0);}catch(const ExitWorker &){}
    assert(sleepFor && !locked);
}
static void reference(uint64_t stamp,unsigned interval=320000){
    s45_published=s45_generation;
    s45_sample=s45_reference(stamp,interval);
    assert(s45_read_sample());
}
static void setup(){
    reset();
#ifdef SUMIRE_TEST_SWEEP
    s46={};sumire_screen[0].swap=sumire_screen[1].swap=0;
#endif
    s45={}; s45_select=1; s45_requests=0; forceMode=0; s45_invalidate();
    timer45={}; s45_tick(&fb,tick);
    assert(threads==1 && s45_demand>tick);
}
static void signal(){
    setup();
    assert(s45_input(4) && s45_input(0) && !s45_input(512) && !s45_input(8) && !s45_input(~0u));
    run_reader();
    uint64_t sample=s45_read_sample();
#ifdef SUMIRE_TEST_SWEEP
    assert(s45_fresh(sample,tick) && s45_diff(sample&0xfffffu,period)<12 && sleepFor==214);
#else
    assert(s45_fresh(sample,tick) && s45_diff(sample&0xfffffu,period)<50 && sleepFor==362);
#endif
    assert(!s45_fresh(sample,tick-1));
    assert(s45_fresh(sample,tick+S45_VALID) && !s45_fresh(sample,tick+S45_VALID+1));
    assert(s45_correct(sample,tick+21*period+14) && !s45_correct(sample,tick+18*period+8000));
    assert(!s45_reference(1ULL<<44,320000) && !s45_reference(1,0));
    assert(!s45_correct(sample,tick+period) && !s45_correct(sample,tick+S45_VALID+1));
    s45_invalidate();
    assert(!s45_read_sample());
    s45_sample=sample; // Simulate worker still finishing the old iteration.
    assert(!s45_read_sample());
#ifdef SUMIRE_TEST_SWEEP
    run_reader(); assert(!delays && sleepFor==100);
    for (unsigned p=1;p<=6;++p) {
        setup();run_reader(p);
        assert(!s45_read_sample() && delays<=350000);
        if (p==5) assert(sleepFor==100 && delays==1033);
        if (p==6) assert(sleepFor==300);
    }
    setup();run_reader(7);
    assert(s45_fresh(s45_read_sample(),tick) && tick-origin>=5*period);
    setup();run_reader(9);assert(!s45_read_sample());
    for(unsigned step:{311725u,312804u,312886u,320000u,331900u}){
        period=step;
        for(unsigned width:{77u,96u,192u}) {
            pulseWidth=width;
            for(unsigned delay:{4u,9u,13u,42u}) {
                readTicks=delay;
                setup();run_reader();
                auto ref=s45_read_sample();
                assert(s45_fresh(ref,tick) && s45_diff(ref&0xfffffu,step)<20);
                uint64_t base=ref>>20;
                assert(s46_next(ref,tick)==base+4*(ref&0xfffffu));
                for(unsigned i=0;i<53;i++){
                    uint64_t now=tick+i*step;
                    uint64_t next=s46_next(ref,now);
                    assert(!next || (next>=now+ms/2 && next<=base+S45_VALID &&
                        (next-base)%(ref&0xfffffu)==0));
                }
                auto wake=tick+sleepFor*ms;
                auto next=s46_next(ref,wake);
                assert(next>wake && next-wake<=3*ms && next==base+13*(ref&0xfffffu));
                assert(s45_correct(ref,base+13*step+250));
                assert(!s45_correct(ref,base+13*step+6000));
            }
        }
    }
    period=320000; pulseWidth=82;readTicks=10;
    setup();run_reader(8);assert(s45_fresh(s45_read_sample(),tick));
    readTicks=0;setup();run_reader();assert(!s45_read_sample() && delays==350000);
    readTicks=10;
    assert(s46_backoff(1)==300*ms && s46_backoff(2)==800*ms && s46_backoff(120)==3000*ms);
#else
    run_reader(); assert(!delays && sleepFor==150);
    for (unsigned p=1;p<=6;++p) {
        setup();run_reader(p);
        assert(!s45_read_sample() && delays<=50000);
        if (p==5) assert(sleepFor==150);
        if (p==6) assert(sleepFor==300);
    }
#endif
    setup(); run_reader(0,8);assert(!delays && !s45_read_sample());
    setup(); period=210000;run_reader();assert(!s45_read_sample());period=320000;
    S45Measure m={}; uint64_t a=20*ms;
    assert(!s45_push(m,0) && !s45_push(m,a));
    assert(!s45_push(m,a+100) && !s45_push(m,a-1));
    assert(!s45_push(m,a+320000) && !s45_push(m,a+641000));
    assert(!s45_push(m,a+970000));
    assert(!s45_push(m,a+3*19200000) && m.n==1);
    assert(s45_phase(sample,tick+S45_VALID+1)==4 || tick<(sample>>20));
#ifdef SUMIRE_TEST_SWEEP
    assert(m.cycles==0);
    m={};
    assert(!s45_push(m,a) && !s45_push(m,a+2*period) && !s45_push(m,a+3*period));
    assert(m.cycles==3 && m.n==3 && s45_push(m,a+4*period));
    assert(m.n==4 && m.cycles==4);
#endif
}
static void planCases(){
    unsigned count=0;
    std::mt19937 rnd(45);
    for(unsigned step:{307200u,315567u,320000u,322333u,332800u}) {
        uint64_t base=123456789u;
        uint64_t ref=s45_reference(base,step);
        for(unsigned mode=0;mode<=6;mode++) for(unsigned j=0;j<6000;j++) {
            uint64_t now=base+(rnd()%S45_VALID);
            uint64_t last=now-rnd()%700000;
            unsigned spacing=(j&1)?300000:384000;
            S45Plan p=s45_plan(now,last,spacing,mode,ref);
            ++count;
            if(!p.mode) {
                assert(!(p.due || s45_delay(p,now,mode) || s45_aligned(p,now)));
                if(mode>0 && mode<5 && now-last>=spacing && now-base+step<=S45_VALID) assert(false);
                continue;
            }
            assert(mode>=1 && mode<=5 && p.mode==mode && p.ready==now);
            assert(p.due>=now && p.due>=last+spacing && p.due-now<=20*ms);
            assert(p.due>=p.aim && p.due-p.aim<=ms/2);
            if(mode==5) assert(p.step==S45_PERIOD && !(p.aim%S45_PERIOD));
            else assert(p.step==step && (p.aim-base)%step==(mode-1)*step/4);
            assert(!s45_delay(p,now,0) && !s45_delay(p,now-1,mode) && !s45_delay(p,p.due,mode));
            assert(s45_aligned(p,p.due) && !s45_aligned(p,p.aim+ms+1));
            if(p.due>now) {
                auto delay=s45_delay(p,now,mode);
                assert(delay && delay<=20001 && delay*192/10>=p.due-now);
            }
        }
    }
    assert(!s45_plan(100,101,0,5,0).mode);
    assert(!s45_plan(~0ULL-12,0,0,5,0).mode);
    assert(!s45_plan(100,0,384001,5,0).mode);
    assert(!s45_plan(100,0,0,1,0).mode);
    printf("TE scheduler: %u plans with jitter, bounds and fallback passed\n",count);
}
/* Synthetic client and timer. The pending/blank/SwapWait path is extracted
 * verbatim. Only the actual copy and MMIO start are substituted. */
static const unsigned OP2_FB_SWAP_REC_SIZE=0x46c;
static uint64_t op2_fb_perf_n,op2_fb_perf_sum_us,op2_fb_perf_max_us;
static unsigned op2_fb_perf_deferred,op2_fb_perf_early,op2_fb_swapwait_waits,op2_fb_swapwait_timeouts;
static void IOLockWakeup(int,void *,bool){assert(locked);}
static unsigned sumire_tx_retry(uint64_t){return 0;}
static void sumire_delivered(unsigned,uint64_t){}
static void sumire_tiles_kick(unsigned,uint64_t){}
static unsigned lastID, copied, launched;
static bool inject;
static uint64_t copyCost=5*ms;
static void submit(unsigned id){
    fb.fLastSwapEndID=id;
    memcpy(fb.fPending+0x40,&id,sizeof(id));
    fb.fDirty=true;
}
void AppleCLCD::flipAndKick(){
    assert(!locked && fFlipPending);
    assert(!op2_fb_last_kick || tick>=op2_fb_last_kick+sumire_spacing());
    assert((!fPowerOff && !fNeedBlank) || !fFlipSwap);
    fFlipPending=fShortHold=false;
    fFrontBuf=fFlipIdx; fPixels=fFlipPixels;
    op2_fb_last_kick=tick;
    ++launched;
    lastID=fFlipSwap;
#ifdef SUMIRE_TEST_SWEEP
    s44_config(pipeRegs,fBufPhys[fFrontBuf],s44_layout('E'));
    s44_real(this,fFlipSwap,tick);
#endif
    s45_sent(fFlipSwap,tick,tick+4);
#ifdef SUMIRE_TEST_SWEEP
    tick+=4;
#endif
}
void AppleCLCD::present(const uint8_t *data){
    assert(!locked && !s45.pending.mode);
    ++copied;
    uint32_t id;
    memcpy(&id,data+0x40,sizeof(id));
    tick+=copyCost;
    if (inject) {inject=false; submit(id+1);}
    fFlipIdx=fFrontBuf^1;fFlipPixels=fBufPixels[fFlipIdx];fFlipPhys=fBufPhys[fFlipIdx];
    fFlipSwap=id; fFlipPending=true;
#ifdef SUMIRE_TEST_SWEEP
    if(s46.mode) s46_label(this,fFlipIdx,fFlipPixels,id);
#endif
    if (s45_arm(this,tick,id)) fEarlyCopy=true;
    if (!fEarlyCopy) flipAndKick();
}
#include "pending-host.inc"
static void fire(){
    assert(timer45.next);
    tick+=timer45.next*192/10;
    timer45.next=0;
    fb.presentPending();
    assert(!locked);
}
static void initFrames(){
    setup();
    lastID=launched=copied=0; copyCost=5*ms;
    tick=320000*500; reference(tick);
    fb.fUserlandTookOver=true;
    op2_fb_present_count=1;
}
static void pending(){
    initFrames();
    inject=true;submit(1);fb.presentPending();
    assert(fb.fDirty && fb.fCompletedSwapID==1 && s45.pending.mode && !launched && timer45.next==1);
    fire();
    assert(fb.fDirty && copied==1 && !launched && timer45.next>11000);
    submit(3);fire();
    assert(!fb.fDirty && fb.fCompletedSwapID==3 && s45.pending.mode && lastID==1 && launched==1);
    fire();
    assert(lastID==3 && launched==2 && !fb.fFlipPending && !s45.pending.mode);
    assert(s45.planned==2 && s45.total==2 && s45.hit==2 && !s45.stopped && !s45.late);
    tick+=25*ms;submit(4);fb.presentPending();
    assert(fb.fFlipPending && s45.pending.mode);
    tick+=50*ms;
    fb.presentPending();
    assert(s45.late==1 && s45.watchdog==1 && lastID==4);
    initFrames();
    submit(5);fb.presentPending();submit(6);
    fb.fNeedBlank=true;fb.fPowerOff=true;s45_invalidate();
    fb.presentPending();
    assert(!lastID && launched==1 && !fb.fDirty && !fb.fFlipPending && fb.fCompletedSwapID==6);
    assert(!s45.pending.mode && s45.stopped==1 && !s45_read_sample());
    s45_tick(&fb,tick);
    assert(s45.asleep && !s45_demand);
    tick+=500*ms;fb.fPowerOff=false;fb.fWakeAt=tick;fb.fLightAt=tick+250*ms;
    submit(7);fb.presentPending();
    assert(lastID==7 && !s45.pending.mode);
    fb.fWakeAt=0;tick+=260*ms;s45_tick(&fb,tick);
    assert(!s45.asleep && s45_demand>tick && !s45_read_sample());
    submit(8);fb.presentPending();
    assert(lastID==8 && s45.missing==1);
    initFrames();
    submit(10);fb.presentPending();
    s45_requests='0';s45_tick(&fb,tick);
    assert(tags=='0' && s45_select==0 && !s45.pending.mode && !s45_read_sample());
    fire();assert(lastID==10);
    tick+=180*ms;
    s45_requests='5';s45_tick(&fb,tick);submit(11);fb.presentPending();
    if(fb.fFlipPending)fire();
    assert(s45_select==5 && lastID==11 && s45.hit==1);
    s45_requests='6';s45_tick(&fb,tick);assert(s45_force && !s45_read_sample());
    tick+=40*ms;submit(12);fb.presentPending();assert(lastID==12 && !s45.pending.mode);
    initFrames();
    for (unsigned k=0;k<6;++k){
        auto base=fb;
        unsigned mode=s44.mode;
        if(k==0) fb.fPresentNow=nullptr;
        if(k==1) fb.fPowerOff=true;
        if(k==2) fb.fNeedBlank=true;
        if(k==3) s44.mode='L';
        if(k==4) fb.fDoubleBuffer=false;
        if(k==5) forceMode=1;
        assert(!s45_arm(&fb,tick,99) && !s45.pending.mode);
        fb=base; s44.mode=mode; forceMode=0;
    }
    std::mt19937 rnd(8994);
    for(unsigned mode=0;mode<7;++mode) {
        initFrames();
        s45_requests='0'+mode;s45_tick(&fb,tick);
        for(unsigned id=1;id<=5000;++id) {
            tick+=rnd()%(26*ms);
            if(id%20==0) reference(tick);
            copyCost=1+rnd()%(20*ms);
            submit(id);fb.presentPending();
            assert(!locked);
            assert(!s45.pending.mode || fb.fFlipPending);
            assert(!fb.fDirty || (timer45.next && fb.fFlipPending));
        }
        for(int i=0;i<5 && (fb.fDirty || fb.fFlipPending);++i) fire();
        assert(lastID==5000 && fb.fCompletedSwapID==5000 && !fb.fDirty && !fb.fFlipPending);
        assert(s45.total==launched && s45.planned==s45.hit+s45.late+s45.stopped);
    }
    puts("TE reader: simulated pulses, no signal, scheduling stalls, invalid mux, sleep, cancellation and 35000 swaps passed");
}
#ifdef SUMIRE_TEST_SWEEP
static void beginSweep() {
    initFrames();real(1);
    s45_requests='7'; s45_tick(&fb,tick);
    assert(s46.mode==1 && s45_select==1 && !s46.shown && !s46.visible && tags=='1');
}
static void drawLabel(unsigned id){
    unsigned slot=1-fb.fFrontBuf;
    uint32_t prior=sumire_screen[slot].swap=id;
    s46_label(&fb,slot,fb.fBufPixels[1-slot],id);
    s46_label(&fb,slot,fb.fBufPixels[slot],0);
    s46_label(&fb,1-slot,fb.fBufPixels[1-slot],id);
    assert(!s46.painted && sumire_screen[slot].swap==prior);
    auto prev=standard[1-slot];
    auto before=standard[slot];
    submit(id);fb.presentPending();
    for(int i=0;i<4 && fb.fFlipPending;++i)fire();
    assert(fb.fFrontBuf==slot && !fb.fFlipPending && !fb.fDirty && lastID==id);
    assert(!sumire_screen[slot].swap && s46.shown==id && s46.visible && !s46.painted);
    assert(standard[1-slot]==prev);
    unsigned white=0;
    for(unsigned y=0;y<1920;++y) for(unsigned x=0;x<1088;++x) {
        unsigned index=y*1088+x;
        unsigned v=standard[slot][index];
        if(y>=136 && y<232 && x>=300 && x<780){
            unsigned n=(x-300)/96;
            bool inner=(x-300)%96>=16 && (x-300)%96<80 && y>=152 && y<216;
            assert(v==(inner ? (n<s46.mode ? ~0u : 0xff505050) : 0xff202020));
            white+=v==~0u;
        } else assert(v==before[index]);
    }
    assert(white==s46.mode*64*64);
}
static void sweep() {
    beginSweep();
    unsigned total=0;
    for(unsigned i=1;i<=5;++i) {
        assert(s46.mode==i && s45_select==i && !s46.visible && !s46.repeats);
        reference(tick);
        drawLabel(2*i);
        assert(s46.real==1);
        uint64_t start=s46.visible;
        auto front=fb.fFrontBuf;
        unsigned initial=starts;
        for(unsigned j=0;j<120;++j) {
            if(!(j%12))reference(tick);
            if(j==35) {
                drawLabel(2*i+1);
                front^=1;
                assert(s46.real==2 && s46.visible==start && !s46.echo.mode);
            }
            if(tick>=start+3950*ms)break;
            s45_tick(&fb,tick);
            assert(s46.mode==i);
            s46_repeat(&fb,tick);
            assert(timer45.next);
            fire();
            assert(fb.fFrontBuf==front && s46.repeats==starts-initial && !locked);
        }
        assert(s46.repeats>=50 && s46.hit==s46.repeats && !s46.miss && !s46.late);
        assert(s46.real==2 && !s46.drop && tick<start+4000*ms);
        total+=s46.repeats;
        tick=start+4000*ms;
        s46_repeat(&fb,tick);
        assert(starts==total);
        s45_tick(&fb,tick);
    }
    assert(s45_select==0 && !s46.mode && tags=='0' && !s45_read_sample());
    assert(s44.extras==total && launched==10 && s45.total==10);
    tick+=50*ms;sumire_screen[0].swap=81;
    submit(81);fb.presentPending();
    assert(lastID==81 && !s46.painted && sumire_screen[0].swap==81);
    for(unsigned k=0;k<12;++k) {
        beginSweep();drawLabel(42);
        tick+=25*ms;
        if(k==0)fb.fNeedBlank=true;
        if(k==1)fb.fPowerOff=true;
        if(k==2)fb.fFingerDown=true;
        if(k==3)++fb.fAction;
        if(k==4)s45_invalidate();
        if(k==5)fb.fWakeAt=tick;
        if(k==6)fb.fLightAt=tick+ms;
        if(k==7)pipeRegs[5]=0;
        if(k==8)s44.mode='J';
        if(k==9)tick+=26000*ms;
        if(k==10)s45_requests='6';
        if(k==11)s45_requests='7';
        s45_tick(&fb,tick);s46_repeat(&fb,tick);
        assert(!starts && !s46.mode && s45_select==(k==10?6u:0u));
    }
    beginSweep();
    tick+=1501*ms;s45_tick(&fb,tick);
    assert(!s46.mode && !s45_select);
    fb.fFingerDown=true;s45_requests='7';s45_tick(&fb,tick);
    assert(!s46.mode && !s45_select);
    beginSweep();drawLabel(90);
    tick+=25*ms;timer45={};
    dsi[2]=5;s46_repeat(&fb,tick);assert(!starts && !timer45.next);
    dsi[2]=0;fb.fDirty=true;s46_repeat(&fb,tick);assert(!starts && !timer45.next);
    fb.fDirty=false;fb.fFlipPending=true;
    s46_repeat(&fb,tick);assert(!starts && !timer45.next);
    fb.fFlipPending=false;
    s46_repeat(&fb,tick);assert(s46.echo.mode && timer45.next);
    tick+=25*ms;
    s46_repeat(&fb,tick);assert(!starts && !s46.echo.mode && s46.drop==1);
    tick+=3*ms;reference(tick-2*ms);
    s46_repeat(&fb,tick);assert(s46.echo.mode);
    submit(91);fire();if (fb.fFlipPending) fire();
    assert(!starts && !s46.echo.mode && lastID==91 && s46.real==2 && s46.shown==91);
    tick+=900*ms;timer45={};
    s46_repeat(&fb,tick);assert(!starts && !timer45.next && s46.miss);
    s46_real(92,tick);assert(!s46.shown);
    reference(tick);s46_repeat(&fb,tick);assert(!timer45.next);
    printf("Sweep: 5 labels, %u repeats isolated from 10 real swaps, preemption, late/no signal and 12 cancels passed\n",total);
}
#endif
#ifdef SUMIRE_TEST_WAKE
static void afterBlank(){
    initFrames();
    fb.fPowerOff=fb.fNeedBlank=true;
    s45_invalidate();
    fb.presentPending();
    s45_tick(&fb,tick);
    assert(launched==1 && !lastID && !fb.fNeedBlank && !s44.real);
    assert(!s45_demand && s45.asleep && !s45_read_sample());
    tick+=500*ms;
    fb.fPowerOff=false;
    s45_invalidate();
    fb.fWakeAt=tick;
    fb.fLightAt=tick+250*ms;
    tick=fb.fLightAt-1;
    s45_tick(&fb,tick);
    assert(!s45_demand && !s45.primeWake);
    ++tick;
}
static void wakeCases(){
    afterBlank();
    s45_tick(&fb,tick);
    uint64_t deadline=s45_demand;
    assert(s45.primeWake==fb.fWakeAt && s45.primeTick==tick && deadline==tick+1500*ms);
    assert(!s46_route(&fb) && s45_dark(&fb,tick));
    run_reader();
    assert(s45_fresh(s45_read_sample(),tick));
    for(unsigned i=0;i<20;++i){
        tick+=16*ms;
        s44_tick(&fb,tick);
        s45_tick(&fb,tick);
        assert(!starts && launched==1 && s45_demand==deadline && !locked);
    }
    uint64_t request=tick;
    submit(81);
    fb.presentPending();
    if(fb.fFlipPending) fire();
    assert(launched==2 && lastID==81 && s45.launchMode==1 && !s45.launchPhase);
    assert(s45.hit==1 && tick-request<=copyCost+20*ms+32);
    afterBlank();
    s45_tick(&fb,tick);
    run_reader(1);
    assert(!s45_read_sample());
    submit(82);
    fb.presentPending();
    assert(!fb.fFlipPending && lastID==82 && !s45.launchMode && s45.launchPhase==4);
    afterBlank();
    s45_tick(&fb,tick);
    run_reader();
    tick+=1600*ms;
    s45_tick(&fb,tick);
    assert(!s45_awake(tick,s45_generation));
    submit(83);
    fb.presentPending();
    assert(lastID==83 && !s45.pending.mode && !s45.launchMode && s45.launchPhase==4);
    afterBlank();
    s45_tick(&fb,tick);
    run_reader();
    fb.fPowerOff=fb.fNeedBlank=true;
    fb.fWakeAt=0;
    s45_invalidate();
    s45_tick(&fb,tick);
    assert(!s45_demand && !s45_read_sample() && !s45_arm(&fb,tick,84));
    fb.fPowerOff=fb.fNeedBlank=false;
    fb.fWakeAt=tick;
    tick+=250*ms;
    s45_tick(&fb,tick);
    assert(s45.primeWake==fb.fWakeAt && s45_demand>tick);
    for(unsigned k=0;k<15;++k){
        afterBlank();
        if(k==0)fb.fNeedBlank=true;
        if(k==1)fb.fPowerOff=true;
        if(k==2)fb.fFlipPending=true;
        if(k==3)s44.active=S44_BASE;
        if(k==4)s44.mode='L';
        if(k==5)forceMode=1;
        if(k==6)fb.fUserlandTookOver=false;
        if(k==7)pipeRegs[5]=0;
        if(k==8)pipeRegs[12]=0;
        if(k==9)fb.fPresentNow=nullptr;
        if(k>=10)s45_select=k==10?0:k-9+1;
        s45_tick(&fb,tick);
        assert(!s45_demand && !s45.primeWake && !s45_arm(&fb,tick,85));
    }
    printf("Wake: one TE request, first swap, absent/expired reference, re-sleep and 15 exclusions passed\n");
}
#endif
int main(){
    signal();planCases();pending();
#ifdef SUMIRE_TEST_WAKE
    wakeCases();
#endif
#ifdef SUMIRE_TEST_SWEEP
    sweep();
#endif
}
