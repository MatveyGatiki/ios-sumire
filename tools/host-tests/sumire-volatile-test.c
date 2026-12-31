/* Compile the original storage helpers and driver branches, with a deterministic
 * mock card. No device I/O. The model is a plain byte array, with no slots. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARM64_BOARD_SUMIRE 1
#define EMMC_SECTOR_SIZE 512u
#define MIN(a,b) ((a)<(b)?(a):(b))
#include "storage-host.inc"
#define MODEL_BYTES (4u*1024*1024)
#define MAX_IO 32768u
#define LBA 18710528ULL
static uint8_t card[MODEL_BYTES], model[MODEL_BYTES], op2_sector_buf[512];
static uint8_t input[MAX_IO], output[MAX_IO + 2];
static unsigned tail_calls, reads, metal, audio, flushes;
static int tail_error;
#ifdef SUMIRE_TEST_GROW
typedef uintptr_t vm_offset_t;
#define kernel_map 1
#define VM_KERN_MEMORY_BSD 3
#define KMA_NOPAGEWAIT 1
#define KMA_ZERO 2
#define KERN_SUCCESS 0
static unsigned allocation_count, fail_at;
static int kmem_alloc_flags(int map,vm_offset_t *dest,size_t size,int tag,int flags) {
    assert(map==1 && tag==3 && flags==(KMA_NOPAGEWAIT|KMA_ZERO));
    assert(size==2u*1024u*1024u);
    if (++allocation_count==fail_at) return ENOMEM;
    *dest=(uintptr_t)calloc(1,size);
    assert(*dest);
    return KERN_SUCCESS;
}
#endif
static int op2_emmc_read_retry(uint32_t lba, uint8_t *buf) {
    ++tail_calls;
    if (tail_error) return EIO;
    uint64_t pos = ((uint64_t)lba - LBA) * 512;
    if (pos >= MODEL_BYTES) memset(buf, 0x77, 512);
    else memcpy(buf, card + pos, 512);
    return 0;
}
#define printf(...) ((void)0)
#include "volatile-host.inc"
#include "write-host.inc"
#undef printf
static int op2_emmc_flush_cache(void) { ++flushes; return EIO; }
static int flush(void) {
#include "flush-volatile.inc"
    return error;
}
static void sumire_metal_read(uint64_t off, uint32_t count, void *dst) { ++metal; }
static void sumire_audio_read(uint64_t off, uint32_t count, uint8_t *dst) { ++audio; }
#ifdef SUMIRE_TEST_PAGED
static bool s70_full;
static unsigned sumire_audio_seen;
static int paged_error;
static int s70_fetch(uint64_t pos,uint32_t n,uint8_t *out) { return paged_error; }
#endif
#define buf_setresid(bp,n) (*(bp) = (n))
#ifdef minor
#undef minor
#endif
#define minor(x) (x)
static int dispatch(int dev, bool read, uint64_t off, uint32_t count, uint8_t *vaddr) {
    int error = 0;
    uint32_t residual = count, *bp = &residual;
    uint64_t first_block = LBA;
    bool root = !dev && read;
#include "dispatch-host.inc"
    assert(read && "write fell through to card");
    ++reads;
    assert(off + count <= MODEL_BYTES);
    memcpy(vaddr, card + off, count);
    residual = 0;
#include "merge-host.inc"
    assert(residual == (error ? count : 0));
    return error;
}
static uint32_t random_bits(void) {
    static uint32_t x = 0x8726081u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}
static void verify(uint64_t off, unsigned size) {
    assert(size <= MAX_IO && off + size <= MODEL_BYTES);
    memset(output, 0xcd, size+2);
    assert(!dispatch(1, true, off, size, output+1));
    assert(!memcmp(output+1, model+off, size));
    assert(output[0] == 0xcd && output[size+1] == 0xcd);
}
static void reset_store(void) {
    memset(sumire_rc_index, 0, SUMIRE_RC_PAGES*sizeof(uint16_t));
    memset(sumire_rc_valid, 0, SUMIRE_RC_PAGES);
    sumire_rc_used = sumire_rc_hwm = 0;
    sumire_rc_bytes = sumire_rc_reads = 0;
}
int main(void) {
    _Static_assert(SUMIRE_RC_SLOTS <= UINT16_MAX && SUMIRE_RC_PAGE == 512 * 8, "slot format");
    sumire_rc_mode = 2;
    assert(dispatch(1, false, 0, 1, input) == EIO);
    assert(dispatch(1, true, 0, 1, input) == EIO);
    assert(sdhc_write_single_block(0, NULL) != 0);
    sumire_rc_index = calloc(SUMIRE_RC_PAGES, sizeof(uint16_t));
    sumire_rc_valid = calloc(SUMIRE_RC_PAGES, 1);
#ifdef SUMIRE_RC_INITIAL
    size_t initial=SUMIRE_RC_INITIAL * SUMIRE_RC_PAGE;
#else
    size_t initial=SUMIRE_RC_SLOTS * SUMIRE_RC_PAGE;
#endif
    sumire_rc_pages = malloc(initial);
    assert(sumire_rc_index && sumire_rc_valid && sumire_rc_pages);
    memset(sumire_rc_pages, 0x42, initial);
#ifdef SUMIRE_RC_INITIAL
    sumire_rc_seed();
    assert(sumire_rc_reserved==4096 && allocation_count==0);
#endif
    assert(dispatch(0, false, 0, 512, input) == EROFS);
    assert(!dispatch(0, true, 0, 512, output) && metal==1 && audio==1);
    for (unsigned j=0; j<MODEL_BYTES; ++j) model[j] = card[j] = (uint8_t)random_bits();
    memset(input, 0x9d, sizeof(input));
    assert(!flush() && !flushes);
    const uint64_t bad[][2] = {{0,0},{1,1},{512,0},{SUMIRE_VAR_MAX_BYTES,1},
        {SUMIRE_VAR_MAX_BYTES-512,513},{UINT64_MAX-511,512},{512,UINT32_MAX}};
    for (unsigned i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
        assert(sumire_rc_store(bad[i][0], bad[i][1], input, LBA) == EINVAL);
        assert(!sumire_rc_fetch(bad[i][0], bad[i][1], output, false));
    }
    assert(sumire_rc_store(0, 1, NULL, LBA) == EINVAL && !sumire_rc_fetch(0,1,NULL,true));
    assert(sumire_rc_store(512, 1, input, UINT32_MAX) == EIO && !tail_calls);
    tail_error = 1;
    assert(dispatch(1, false, 0, 4097, input) == EIO && !sumire_rc_used && !sumire_rc_bytes);
    verify(0, 8192);
    tail_error = 0;
    assert(!dispatch(1, false, 3584, 519, input));
    memcpy(model+3584, input, 519);
    verify(3072, 2048);
    assert(sumire_rc_used == 2 && tail_calls == 2);
    memset(output, 0x8b, 1536);
    assert(!sumire_rc_fetch(3584, 1536, output, true));
    for (unsigned i=0; i<1536; ++i) assert(output[i] == 0x8b);
    tail_error = 1;
    input[0] ^= 0xff;
    assert(!dispatch(1, false, 4096, 1, input) && tail_calls == 2);
    model[4096] = input[0];
    assert(dispatch(1, false, 3584, 1025, input) == EIO);
    verify(0, 8192);
    tail_error = 0;
    sumire_rc_mode = 3;
    assert(!flush() && !flushes);
    unsigned writes=0;
    for (unsigned i=0; i<12000; ++i) {
        unsigned pos = 512 * (random_bits() % (MODEL_BYTES/512));
        unsigned n = MIN(MODEL_BYTES - pos, MAX_IO);
        n = 1 + random_bits() % n;
        if ((i%3) == 0) n = (n+511) & ~511u;
        if (random_bits() & 1) {
            for (unsigned j=0; j<n; ++j) input[j] = (uint8_t)random_bits();
            assert(!dispatch(1, false, pos, n, input));
            memcpy(model+pos, input, n);
            ++writes;
        }
        verify(pos, n);
    }
    for (unsigned i=0; i<MODEL_BYTES; i+=MAX_IO) verify(i, MAX_IO);
    assert(metal == 1 && audio == 1);
#ifdef SUMIRE_TEST_PAGED
    s70_full=true;
    assert(!dispatch(0,true,0,512,output) && metal==2 && audio==1 && sumire_audio_seen==1);
    paged_error=EIO;
    assert(dispatch(0,true,0,512,output)==EIO && audio==1 && sumire_audio_seen==1);
    s70_full=false;
#endif
    reset_store();
#ifdef SUMIRE_RC_INITIAL
    assert(!allocation_count);
    const uint64_t boundary=SUMIRE_RC_INITIAL*SUMIRE_RC_PAGE;
    memset(input,0xa5,MAX_IO);
    for (uint64_t pos=0;pos<boundary;pos+=MAX_IO) assert(!dispatch(1,false,pos,MAX_IO,input));
    assert(!allocation_count && sumire_rc_used==SUMIRE_RC_INITIAL);
    fail_at=1;
    memset(input,0x5a,MAX_IO);
    assert(dispatch(1,false,boundary-512,1024,input)==ENOSPC);
    assert(sumire_rc_used==SUMIRE_RC_INITIAL && sumire_rc_reserved==SUMIRE_RC_INITIAL);
    assert(!sumire_rc_lookup(boundary) && *sumire_rc_lookup(boundary-512)==0xa5);
    assert(!dispatch(1,false,boundary-512,512,input) && allocation_count==1);
    assert(!dispatch(1,false,boundary-512,1024,input) && allocation_count==2);
    assert(sumire_rc_reserved==4608 && *sumire_rc_lookup(boundary)==0x5a);
    fail_at=allocation_count+2;
    assert(!sumire_rc_reserve(SUMIRE_RC_INITIAL+3*SUMIRE_RC_CHUNK_SLOTS));
    assert(sumire_rc_reserved==5120 && sumire_rc_used==4097);
    assert(!sumire_rc_reserve(SUMIRE_RC_SLOTS+1));
    assert(*sumire_rc_lookup(boundary-512)==0x5a);
    assert(sumire_rc_reserve(SUMIRE_RC_INITIAL+3*SUMIRE_RC_CHUNK_SLOTS));
    reset_store();
#endif
#ifdef SUMIRE_RC_CONTROL_SLOTS
    /* A fresh Settings session plus uncompressed wallpaper snapshots.
     * First build a full 96 MiB baseline, then cross it by another 48 MiB.
     * Control must still reject the same extra request atomically. */
    sumire_rc_limit=SUMIRE_RC_CONTROL_SLOTS;
    const uint64_t previous_pool=96ull*1024*1024;
    const uint64_t target=previous_pool+48ull*1024*1024;
    for (uint64_t pos=0;pos<previous_pool;pos+=MAX_IO)
        assert(!dispatch(1,false,pos,MAX_IO,input));
    assert(sumire_rc_used==24576 && dispatch(1,false,previous_pool,MAX_IO,input)==ENOSPC);
    sumire_rc_limit=SUMIRE_RC_SLOTS;
    for (uint64_t pos=previous_pool;pos<target;pos+=MAX_IO) {
        input[0]=(uint8_t)(pos/MAX_IO);
        assert(!dispatch(1,false,pos,MAX_IO,input));
    }
    assert(sumire_rc_used==36864);
    for (uint64_t pos=previous_pool;pos<target;pos+=MAX_IO) {
        assert(!dispatch(1,true,pos,MAX_IO,output));
        assert(output[0]==(uint8_t)(pos/MAX_IO) && !memcmp(output+1,input+1,MAX_IO-1));
    }
    reset_store();
#endif
    uint64_t last = SUMIRE_VAR_MAX_BYTES - 512;
    assert(!dispatch(1, false, last, 511, input));
    assert(!dispatch(1, true, last, 512, output) && !memcmp(input, output, 511) && output[511] == 0x77);
    for (unsigned i=0; i<SUMIRE_RC_SLOTS-1; ++i)
        assert(!dispatch(1, false, (uint64_t)i * SUMIRE_RC_PAGE, 512, input));
    assert(sumire_rc_used == SUMIRE_RC_SLOTS);
    uint64_t start = (SUMIRE_RC_SLOTS-2)*SUMIRE_RC_PAGE, saved = sumire_rc_bytes;
    unsigned calls = tail_calls;
    input[0] ^= 0x7f;
    assert(dispatch(1, false, start, SUMIRE_RC_PAGE+1, input) == ENOSPC);
    assert(tail_calls==calls && sumire_rc_bytes == saved && sumire_rc_used == SUMIRE_RC_SLOTS);
    assert(!sumire_rc_lookup(start+SUMIRE_RC_PAGE) && !sumire_rc_lookup(start+512));
    assert(*sumire_rc_lookup(start) == (uint8_t)(input[0]^0x7f));
    assert(!dispatch(1, false, start, 1, input) && *sumire_rc_lookup(start) == input[0]);
#ifdef SUMIRE_RC_INITIAL
    assert(sumire_rc_reserved==SUMIRE_RC_SLOTS);
    for(unsigned i=SUMIRE_RC_INITIAL/SUMIRE_RC_CHUNK_SLOTS; i<sumire_rc_reserved/SUMIRE_RC_CHUNK_SLOTS; i++)
        free(sumire_rc_chunks[i]);
    puts("scratch: 16 MiB initial, 2 MiB growth, failed allocation, retry, 192 MiB bound OK");
#endif
    free(sumire_rc_pages); free(sumire_rc_valid); free(sumire_rc_index);
    printf("volatile: 12000 random checks, %u writes, %u card reads, tail EIO, end, ENOSPC, sync and CMD24 guards passed\n",
        writes, reads);
    return 0;
}
