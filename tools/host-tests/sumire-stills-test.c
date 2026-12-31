/* Compile on the build Mac with -framework CoreGraphics and
 * s52_layout_begin..s52_layout_end from the actual OP2Metal.m in
 * stills-layout.inc. Verify the allocation independently with CoreGraphics. */
#include <CoreGraphics/CoreGraphics.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#ifndef MIN
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
#endif
#include "stills-layout.inc"

static unsigned validated, hit[3];
static int verify(const struct s52_layout *g, CGRect window, int expected)
{
    CGRect out=CGRectZero;
    int slot=s52_place(g,window,&out);
    assert(slot>=0 && slot<3);
    if (expected>=0) assert(slot==expected);
    if (slot) {
        assert(CGRectContainsRect(window,out));
        assert(out.size.width>=100 && out.size.height>=44 && out.origin.y>=72);
        for (unsigned i=0;i<g->count;++i)
            assert(!CGRectIntersectsRect(CGRectInset(out,-3.95,-3.95),g->frames[i]));
    }
    ++validated; ++hit[slot]; return slot;
}
static uint32_t step=42;
static unsigned pick(unsigned n)
{
    step=step*1664525u+1013904223u;
    return (step>>8)%n;
}
int main(void)
{
    CGRect win=CGRectMake(0,0,414,736);
    struct s52_layout sample={0};
    s52_record(&sample,CGRectMake(33,335,166,166));
    s52_record(&sample,CGRectMake(214,335,76,76));
    s52_record(&sample,CGRectMake(304,335,76,76));
    s52_record(&sample,CGRectMake(214,426,76,166));
    s52_record(&sample,CGRectMake(304,426,76,166));
    s52_record(&sample,CGRectMake(33,516,166,76));
    s52_record(&sample,CGRectMake(33,607,76,76));
    s52_record(&sample,CGRectMake(123,607,76,76));
    verify(&sample,win,1);
    CGRect tile;
    assert(s52_place(&sample,win,&tile)==1);
    assert(CGRectEqualToRect(tile,CGRectMake(214,607,166,76)));
    s52_record(&sample,tile);
    verify(&sample,win,2);
    s52_record(&sample,CGRectMake(33,91,347,176));
    verify(&sample,win,0);
    verify(&sample,CGRectMake(0,0,736,414),0);
    verify(&sample,CGRectMake(0,0,NAN,736),0);
    for (int i=0;i<50;++i) s52_record(&sample,tile);
    assert(sample.count==25);
    verify(&sample,win,0);
    for (unsigned j=0;j<100000;++j) {
        struct s52_layout layout={0};
        unsigned n=pick(27);
        for (unsigned i=0;i<n;++i)
            s52_record(&layout,CGRectMake(10+pick(230),70+pick(490),36+pick(138),36+pick(136)));
        verify(&layout,win,n>24 || n<2 ? 0:-1);
        if (n>0 && n<25) {
            layout.frames[pick(n)].origin.y=j%2 ? INFINITY : NAN;
            verify(&layout,win,0);
        }
    }
    assert(hit[0]>0 && hit[1]>0 && hit[2]>0);
    printf("stills layout checks=%u hidden=%u lastRow=%u above=%u\n",validated,hit[0],hit[1],hit[2]);
    return 0;
}
