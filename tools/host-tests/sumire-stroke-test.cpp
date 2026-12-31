// Run with an extracted copy of the kernel edge classifier, no device.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "stroke-host.inc"
static constexpr uint64_t ms=19200;
static uint64_t run(unsigned y0,unsigned y1,unsigned span,unsigned dx,
                    unsigned moves,bool blank=false)
{
    uint64_t t=4800000000ULL;
    s49_motion(true,false,1000,y0,t,true);
    assert(!sumire_bottom_stroke());
    for(unsigned i=1;i<=moves;i++) {
        s49_motion(true,true,1000+dx*i/moves,y0-(y0-y1)*i/moves,
                   t+ms*span*i/(moves+1),!blank || i!=1);
        assert(!sumire_bottom_stroke());
    }
    s49_motion(false,true,1000+dx,y1,t+ms*span,true);
    return sumire_bottom_stroke();
}
int main()
{
    for (unsigned start=0;start<=65535;start++) {
        bool result=run(start,start>20000?start-20000:0,220,1000,9);
        assert(result==(start>=64224));
    }
    assert(!run(65535,61000,130,0,8));
    assert(!run(65535,40000,48,0,6));
    assert(!run(65535,40000,801,0,12));
    assert(!run(65535,40000,200,31000,7));
    assert(!run(65535,40000,220,0,1));
    assert(!run(65535,40000,200,0,8,true));
    s49_motion(true,false,1000,65535,1,true);
    s49_motion(true,true,1000,20000,90*ms,true);
    s49_motion(true,true,1000,35000,140*ms,true);
    s49_motion(false,true,1000,43000,180*ms,true);
    assert(!sumire_bottom_stroke());
    assert(run(65535,40500,220,10,8)==4800000000ULL+220*ms);
    s49_motion(false,false,0,0,0,false);
    assert(!sumire_bottom_stroke());
    puts("Stroke: 65536 starts, short, slow, diagonal, return, sleep, stale and normal OK");
}
