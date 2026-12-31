/* No GPU, driver connection or screen access. Exercise the actual patched
 * allocator against a granule ownership map. All image samples are synthetic. */
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
static void IOLog(const char *, ...) {}
typedef uint64_t IOByteCount;
typedef size_t vm_size_t;
typedef uintptr_t vm_offset_t;
typedef int32_t SInt32;
static uint64_t ticks;
static uint64_t mach_absolute_time() { return ++ticks; }
enum { kernel_task=1, kIODirectionInOut=2, kIOMemoryKernelUserShared=4, kIOMemoryPhysicallyContiguous=8 };
static bool badRange, noContig;
static unsigned ordinary;
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { assert(l && !l->held); l->held=true; }
static void IOLockUnlock(IOLock *l) { assert(l && l->held); l->held=false; }
struct IOMemoryDescriptor {};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, int, size_t, uint64_t) {
        ++ordinary;
        static IOBufferMemoryDescriptor d;
        return noContig ? nullptr : &d;
    }
    void *getBytesNoCopy() {return this;}
    uint64_t getPhysicalAddress() {return 0x1000;}
};
struct IOSubMemoryDescriptor : IOMemoryDescriptor {
    static IOSubMemoryDescriptor *withSubRange(IOMemoryDescriptor *p, IOByteCount off, IOByteCount len, int dir) {
        static IOSubMemoryDescriptor d;
        assert(p && len && !(off % 65536) && !(len % 65536) && off+len<=512ull*1024*1024);
        return badRange ? nullptr : &d;
    }
};
#include "pool-host.inc"
struct Range {uint64_t off, len;};
static Range obtain(uint64_t aligned_size) {
#include "alloc-host.inc"
    sumire_gem_result(aligned_size,pool_len,desc!=nullptr,allocTick);
    if (pool_len) {
        assert(desc && (uint8_t *)kaddr==gPoolKaddr+pool_off && phys==gPoolPhys+pool_off);
        assert(pool_len>=aligned_size+OP2_GPU_GUARD && pool_len<aligned_size+OP2_GPU_GUARD+OP2_GPU_POOL_GRANULE);
    } else assert(desc ? (phys==0x1000 && kaddr) : (!phys && !kaddr));
    return {pool_off,pool_len};
}
static uint32_t random_bits() {
    static uint32_t x=0xf2010042;
    x^=x<<13; x^=x>>17; x^=x<<5;
    return x;
}
static void invariant(const std::vector<Range> &live) {
    uint8_t map[OP2_GPU_POOL_BYTES3 / OP2_GPU_POOL_GRANULE]={};
    auto visit=[&](uint64_t off,uint64_t len) {
        assert(len && off+len<=gPoolBytes && !(off%65536) && !(len%65536));
        for(unsigned i=off/65536;i<(off+len)/65536;++i) assert(++map[i]==1);
    };
    assert(gPoolNFree<=OP2_GPU_POOL_EXTENTS);
    for(unsigned i=0;i<gPoolNFree;++i) {
        if(i) assert(gPoolFree[i-1].off+gPoolFree[i-1].len<gPoolFree[i].off);
        visit(gPoolFree[i].off,gPoolFree[i].len);
    }
    for(auto r:live) visit(r.off,r.len);
    for(unsigned i=0;i<sizeof(map);++i) assert(map[i]==(i<gPoolBytes/65536));
    assert(!gPoolLock->held);
}
static void pool_cases(int mode) {
    IOBufferMemoryDescriptor ram;
    IOLock lock={};
    gPoolBytes=sumire_pool_budget(3,mode); gPoolPhys=0x10000000;
    assert(gPoolBytes==((mode==1 ? 512ULL : 412ULL)<<20));
    assert(sumire_pool_budget(2,mode)==(192ULL<<20));
    sumire_medium_ok=sumire_medium_miss=sumire_rescued=sumire_gpu_refused=sumire_gpu_slow=ordinary=0;
    gPoolKaddr=(uint8_t *)malloc(gPoolBytes);
    assert(gPoolKaddr);
    gPoolLock=&lock;
    gPool=&ram;
    gPoolNFree=1; gPoolFree[0]={0,gPoolBytes};
    noContig=true;
    std::vector<Range> live;
    for(uint64_t size:{786432,917504,1835008,524288,2093056,2097152,67108864}) {
        auto r=obtain(size); assert(r.len);
        if(size<2097152) assert(r.off>=SUMIRE_POOL_KEEP);
        live.push_back(r);
        invariant(live);
    }
    assert(sumire_medium_ok==5 && !sumire_medium_miss && !ordinary);
    auto release=[&](unsigned i) {
        auto r=live[i]; op2_pool_free(r.off,r.len); live[i]=live.back(); live.pop_back();
    };
    while(!live.empty()) release(0);
    invariant(live);
    noContig=false;
    assert(!obtain(4096).len && ordinary==1);
    noContig=true;
    auto rescue=obtain(4096); assert(rescue.len && sumire_rescued==1);
    op2_pool_free(rescue.off,rescue.len);
    badRange=true;
    assert(!obtain(1835008).len && sumire_gpu_refused==1);
    invariant(live);
    assert(!obtain(2097152).len && sumire_gpu_refused==2);
    badRange=false;
    uint64_t unused=0;
    assert(!sumire_pool_tail(0,&unused) && !sumire_pool_tail(1,&unused));
    assert(sumire_pool_tail(gPoolBytes-SUMIRE_POOL_KEEP,&unused) && unused==SUMIRE_POOL_KEEP);
    assert(!sumire_pool_tail(65536,&unused) && !obtain(917504).len);
    auto full=obtain(67108864); assert(full.len && full.off==0);
    op2_pool_free(full.off,full.len);
    op2_pool_free(SUMIRE_POOL_KEEP,gPoolBytes-SUMIRE_POOL_KEEP);
    invariant(live);
    const unsigned granules=gPoolBytes/65536;
    for(unsigned i=0;i<granules;++i) {
        uint64_t off=0;
        assert(op2_pool_alloc(65536,&off) && off==uint64_t(i)*65536);
    }
    for(unsigned i=0;i<granules;i+=2) op2_pool_free(uint64_t(i)*65536,65536);
    assert(gPoolNFree==granules/2);
    for(unsigned i=1;i<granules;i+=2) op2_pool_free(uint64_t(i)*65536,65536);
    invariant(live);
    for(unsigned i=0;i<30000;++i) {
        if(live.size() && random_bits()%100<47) release(random_bits()%live.size());
        else {
            uint64_t n=(1+random_bits()%1024)*4096;
            auto r=obtain(n);
            if(r.len) live.push_back(r);
        }
        if(!(i%31)) invariant(live);
    }
    while(!live.empty()) release(random_bits()%live.size());
    invariant(live);
    free(gPoolKaddr);
    gPoolKaddr=nullptr; gPool=nullptr; gPoolLock=nullptr;
    noContig=false;
    assert(!obtain(1835008).len);
    printf("GPU pool mode %d: 3 historical sizes, guard, fallback, %u holes and 30000 mixed operations passed\n",mode,granules/2);
}
static uint8_t pixels[32];
struct OP2Surface {void *kernelBuffer; unsigned mapCache,allocSize; uint32_t seed;};
enum {kIOSurfaceLockReadOnly=1,kIOMapDefaultCache=2};
static bool gpu=true;
static bool op2_gpu_renders() {return gpu;}
static unsigned cleans, nextClean;
static void op2_civac(vm_offset_t a,vm_size_t n) {
    assert(a==(vm_offset_t)pixels && n==sizeof(pixels)); ++cleans;
}
static uint32_t *op2_surface_seed(OP2Surface *s){return &s->seed;}
static int OSIncrementAtomic(volatile SInt32 *p){assert(cleans==nextClean);return (*p)++;}
#include "surface-host.inc"
static void surface_cases() {
    OP2Surface s={pixels,kIOMapDefaultCache,sizeof(pixels),1};
    nextClean=1; assert(sumire_surface_written(&s,false)==2);
    nextClean=2; assert(sumire_surface_written(&s,true)==3);
    assert(sumire_unlocks==1 && sumire_fast_unlocks==1);
    sumire_surface_read(&s,1); assert(cleans==2);
    assert(sumire_surface_mode('U')==1);
    sumire_surface_read(&s,0); assert(cleans==2);
    sumire_surface_read(&s,1); assert(cleans==3 && s.seed==3);
    s.mapCache=0; sumire_surface_read(&s,1); assert(cleans==3);
    assert(sumire_surface_mode('W')==0);
    gpu=false;
    nextClean=3; assert(sumire_surface_written(&s,true)==4);
    gpu=true; s.kernelBuffer=nullptr;
    assert(sumire_surface_written(&s,false)==5 && cleans==3);
    puts("IOSurface: CPU writes cleaned before seed, regular/trap, read/U/W and missing map passed");
}
#include "tile-host.inc"
static unsigned tag, accepted;
static void sumire_ui_mode(unsigned c){tag=c; ++accepted;}
#include "tag-host.inc"
static void tile_cases() {
    static const unsigned pitch=5120;
    std::vector<uint32_t> screen(2208*pitch/4);
    uint32_t rows[1920];
    for(unsigned i=0;i<1920;++i) rows[i]=(i*2208+1104)/1920;
    auto frame=[&](uint32_t id,unsigned w,unsigned h,uint64_t tick,bool deliver=true){
        std::fill(screen.begin(),screen.end(),0x11000000);
        for(unsigned y=0;y<h;++y)
            for(unsigned x=0;x<w;++x) screen[rows[10+y*20]*pitch/4+x*23+11]=0xff0000;
        sumire_tiles_sample((uintptr_t)screen.data(),pitch,rows,id,5+(id&1));
        if(deliver)sumire_tiles_kick(id,tick);
    };
    frame(1,0,0,500000);frame(2,3,3,800000);frame(3,0,0,1200000);
    assert(sumire_local_back==1 && sumire_quiet_back==1 && sumire_alt_back==1 && sumire_biggest==1);
    assert(sumire_min_gap==300000 && sumire_under60==1 && sumire_short==0);
    frame(4,54,96,1600000,false);frame(5,0,0,2000000);
    assert(sumire_equal==1 && sumire_local_back==1);
    frame(6,54,96,2400000);frame(7,0,0,2800000);
    assert(sumire_local_back==2 && sumire_quiet_back==1 && sumire_biggest==576);
    // Frames 6/7/8 also form a return, confined to the first 3x3 group.
    frame(8,3,3,3200000);
    assert(sumire_local_back==3 && sumire_quiet_back==2);
    frame(9,0,0,9000000);
    assert(sumire_local_back==3);  // 7/8/9 exceed the 250 ms window
    sumire_tiles_kick(0,10000000);
    assert(!sumire_older->swap && !sumire_last->swap);
    frame(10,3,3,11000000,false);sumire_tiles_kick(11,11000000);
    assert(!sumire_last->swap);
    assert(sumire_spacing()==300000 && sumire_pace_mode('T')==1 && sumire_spacing()==384000);
    assert(sumire_timer_us(384100,100)==20001 && sumire_timer_us(50,100)==1);
    assert(!sumire_pace_mode('V') && sumire_spacing()==300000);
#ifdef SUMIRE_TEST_SWEEP
    const char *valid_tags="ABMQSRNCDTVUWGFPXYIOHJKLEZ01234567";
#elif defined(SUMIRE_TEST_TE)
    const char *valid_tags="ABMQSRNCDTVUWGFPXYIOHJKLEZ0123456";
#elif defined(SUMIRE_TEST_PANEL)
    const char *valid_tags="ABMQSRNCDTVUWGFPXYIOHJKLEZ";
#elif defined(SUMIRE_TEST_LINK)
    const char *valid_tags="ABMQSRNCDTVUWGFPXYIO";
#else
    const char *valid_tags="ABMQSRNCDTVUW";
#endif
    for(unsigned i=0;i<256;++i){
        for(char c:"@Z39") if(c)sumire_ui_byte(c);
        unsigned prev=accepted;
        sumire_ui_byte(i);
        bool valid=i && strchr(valid_tags,i);
        assert(valid ? (prev+1==accepted && tag==i) : prev==accepted);
    }
    assert(accepted==strlen(valid_tags));
    puts("Display: local/full return, overwritten copy, time gap, blank, cadence and 256 USB tag bytes passed");
}
int main(){for(int i=1;i<=3;++i)pool_cases(i);surface_cases();tile_cases();}
