/* Try concurrent producer and consumer callbacks through the real C ABI.
 * Each producer owns a distinct positive magnitude and uses opposite channels. */
#include "sumire_pcm.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { writers=4, readers=3, runs=4000, frames=48 };
static atomic_uint done, consumed, active;

static void *produce(void *arg) {
    int id=*(int *)arg;
    float data[frames][2];
    for (int k=0;k<frames;++k) {
        data[k][0]=(id+1)*0.125f;
        data[k][1]=-data[k][0];
    }
    for (unsigned i=0;i<runs;++i) {
        uint32_t n;
        do {
            n=sumire_pcm_write(data,frames);
            if (!n) sched_yield();
        } while (!n);
        assert(n==frames);
    }
    atomic_fetch_add(&done,1);
    return NULL;
}

static void *consume(void *arg) {
    (void)arg;
    for (;;) {
        uint8_t block[57][4];
        memset(block,0xcc,sizeof(block));
        uint32_t n=sumire_pcm_render(block,57,1);
        assert(n<=57);
        for (unsigned i=0;i<57;++i) {
            const uint8_t *x=block[i];
            int16_t l=(int16_t)(x[0] | (x[1]<<8)),r=(int16_t)(x[2] | (x[3]<<8));
            if (i>=n) assert(l==0 && r==0);
            else assert(l>0 && l<=16384 && l==-r);
        }
        if (n) {
            unsigned count=atomic_fetch_add(&consumed,n)+n;
            assert(count<=writers*runs*frames);
            atomic_fetch_add(&active,1);
        } else {
            if (atomic_load(&done)==writers && atomic_load(&consumed)==writers*runs*frames) break;
            sched_yield();
        }
    }
    return NULL;
}

int main(void) {
    pthread_t tx[writers],rx[readers];
    int ids[writers];
    assert(sumire_pcm_open());
    for (int i=0;i<readers;++i) assert(!pthread_create(rx+i,NULL,consume,NULL));
    for (int i=0;i<writers;++i) {
        ids[i]=i;
        assert(!pthread_create(tx+i,NULL,produce,ids+i));
    }
    for (int i=0;i<writers;++i) assert(!pthread_join(tx[i],NULL));
    for (int i=0;i<readers;++i) assert(!pthread_join(rx[i],NULL));
    assert(atomic_load(&consumed)==writers*runs*frames);
    uint8_t tail[4];
    assert(!sumire_pcm_render(tail,1,1));
    sumire_pcm_close();
    printf("C ABI concurrent callbacks: %u frames in %u successful renders\n",
        atomic_load(&consumed),atomic_load(&active));
}
