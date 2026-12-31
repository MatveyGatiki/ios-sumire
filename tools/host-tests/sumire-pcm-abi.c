/* Host only. The same public C ABI used by OP2NullAudio. */
#include "sumire_pcm.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int16_t sample(const uint8_t *p) {
    return (int16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static void expect_silence(const uint8_t *p, unsigned n) {
    for (unsigned i=0; i<n; ++i) assert(!p[i]);
}

static void test_tone(void) {
    enum { perBlock = 2400, blocks = 6, period = 240 };
    uint8_t in[perBlock*8+2], out[period*4+2];
    memset(in, 0xad, sizeof(in));
    memset(out, 0xdb, sizeof(out));
    unsigned peaks=0, nonzero=0, crossings=0, frames=0;
    int last=0;
    assert(sumire_pcm_open());
    assert(!sumire_pcm_open());
    for (unsigned i=0; i<blocks; ++i) {
        for (unsigned j=0; j<perBlock; ++j) {
            unsigned n=i*perBlock+j;
            double fade=fmin(480.0, fmin(n, blocks*perBlock-1-n)) / 480.0;
            float x=(float)(fade*0.004*sin(6.283185307179586*440.0*n/48000.0));
            float stereo[2]={x,-x};
            memcpy(in+1+j*8, stereo, sizeof(stereo));
        }
        assert(sumire_pcm_write(in+1, perBlock)==perBlock);
        assert(!sumire_pcm_write(in+1, perBlock));
        for (unsigned j=0; j<perBlock/period; ++j) {
            assert(sumire_pcm_render(out+1,period,1.0f)==period);
            for (unsigned n=0; n<period; ++n) {
                int l=sample(out+1+4*n), r=sample(out+3+4*n);
                assert(l==-r && l>=-131 && l<=131);
                nonzero+=(l!=0);
                peaks+=(l==131);
                if (l>0 && last<=0) ++crossings;
                if (l) last=l;
                ++frames;
            }
        }
    }
    assert(in[0]==0xad && in[sizeof(in)-1]==0xad);
    assert(out[0]==0xdb && out[sizeof(out)-1]==0xdb);
    assert(nonzero>14000 && peaks>100 && crossings==132);
    assert(!sumire_pcm_render(out+1,period,1.0f));
    expect_silence(out+1,period*4);
    sumire_pcm_close();
    printf("C ABI: %u frames, %u nonzero, %u positive crossings in 300 ms\n",frames,nonzero,crossings);
}

static void test_restart(void) {
    static float block[SUMIRE_PCM_MAX_FRAMES][2];
    uint8_t out[1024];
    memset(out,0x7e,sizeof(out));
    for (unsigned i=0; i<SUMIRE_PCM_MAX_FRAMES; ++i) {
        block[i][0]=1.f;
        block[i][1]=-1.f;
    }
    assert(!sumire_pcm_write(block,1));
    assert(!sumire_pcm_render(out,256,1.0f));
    expect_silence(out,sizeof(out));
    for (unsigned cycle=0;cycle<120;++cycle) {
        assert(sumire_pcm_open());
        assert(!sumire_pcm_render(out,256,1.f));
        expect_silence(out,sizeof(out));
        assert(!sumire_pcm_write(NULL,1));
        assert(!sumire_pcm_write(block,0));
        assert(!sumire_pcm_write(block,UINT32_MAX));
        assert(!sumire_pcm_render(NULL,1,1.f));
        assert(!sumire_pcm_render(out,UINT32_MAX,1.f));
        assert(sumire_pcm_write(block,SUMIRE_PCM_MAX_FRAMES)==SUMIRE_PCM_MAX_FRAMES);
        assert(!sumire_pcm_write(block,1));
        assert(sumire_pcm_render(out,256,1.f)==256);
        assert(sample(out)==137 && sample(out+2)==-137);
        assert(sample(out+1020)==32767 && sample(out+1022)==-32768);
        assert(sumire_pcm_render(out,256,0.f)==256);
        expect_silence(out,sizeof(out));
        sumire_pcm_close();
    }
    puts("C ABI: bounds, silence, ramp, full queue, 120 restarts OK");
}

int main(void) {
    test_tone();
    test_restart();
    return 0;
}
