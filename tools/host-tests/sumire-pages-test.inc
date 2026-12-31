/* Проверка копии всех 24 приложений, чтения через кольцо фрагментов
 * и отказов до публикации. Только обычные файлы, открытые на чтение. */
static void test_pages(const char *path,const char *image)
{
    uint8_t *payload=malloc(S70_BYTES);
    FILE *input=fopen(path,"rb"), *dest=fopen(image,"rb");
    assert(payload && input && dest);
    assert(fread(payload,1,S70_BYTES,input)==S70_BYTES && fgetc(input)==EOF);
    fclose(input);
    assert(!s70_full && s70_check(NULL,0)==EINVAL && s70_check(payload,S70_BYTES-1)==EINVAL);
    unsigned mutations[]={0,12,1257,1260,1260+44*(S70_N-1),S70_DIR,S70_PAYLOAD,S70_BYTES-1};
    for (unsigned i=0;i<sizeof mutations/sizeof *mutations;i++) {
        payload[mutations[i]]^=0x80;
        assert(s70_check(payload,S70_BYTES)==EINVAL);
        payload[mutations[i]]^=0x80;
    }
    assert(s70_inflate(payload,S70_GROUPS,0)==EINVAL && s70_inflate(payload,0,S70_SLOTS)==EINVAL);
    for (unsigned k=0;k<5;k++) {
        sumire_rc_mode=3;
        rx_begin(payload,S70_BYTES,k==0 ? 3 : 0,8192);
        calls=0;
        if (k==1) payload[1]^=1;
        if (k==2) fail_block=1;
        if (k==3) bad_block=1;
        if (k==4) no_large=1;
        assert(!sumire_rc_init() && !s70_full && sumire_rc_mode==3);
        assert(sumire_audio_data && !memcmp(sumire_audio_data,expanded,expanded_bytes));
        if (k==1) payload[1]^=1;
        if (k==4) assert(!rx_tick);
        fail_block=bad_block=no_large=0;
        release_pool();
    }
    sumire_rc_mode=3;
    calls=0;
    rx_begin(payload,S70_BYTES,0,8192);
    assert(!sumire_rc_init() && s70_full && sumire_rc_mode==3);
    assert(s70_count==S70_BYTES && rx_offset==S70_BYTES && !s70_destination);
    assert(calls>0 && calls<=S70_N && !memcmp(s70_profile+20,expanded+20,1225));
    assert(!memcmp(s70_full,payload,S70_BYTES));
    assert(sumire_audio_data==s70_profile && sumire_rc_reserved==4096);
    uint8_t *expected=malloc(65536),*result=malloc(65538);
    assert(expected && result);
    assert(s70_fetch(0,1,NULL)==EINVAL && s70_fetch(6442450944ULL-1,2,result)==EINVAL);
    assert(s70_fetch(UINT64_MAX-63,64,result)==EINVAL && !s70_fetch(0,0,result));
    unsigned comparisons=0;
    const unsigned sizes[]={1,511,512,2047,2048,2049,4095,4096,8192,12345,65536};
    for (unsigned i=0;i<S70_N;++i) {
        uint64_t at=(uint64_t)s70_u32(s70_record(payload,i))*4096;
        for (unsigned pass=0;pass<2;pass++) {
            unsigned n=pass ? sizes[i%11] : 4096;
            unsigned delta=(i*7919u)%6144;
            uint64_t begin=pass && at>=delta ? at-delta : at;
            if (begin+n>6442450944ULL) n=(unsigned)(6442450944ULL-begin);
            memset(result,0xce,n+2);
            read_at(raw,begin,result+1,n);
            read_at(dest,begin,expected,n);
            assert(!s70_fetch(begin,n,result+1));
            assert(result[0]==0xce && result[n+1]==0xce && !memcmp(expected,result+1,n));
            comparisons++;
        }
    }
    assert(s70_hits && s70_misses && s70_misses>=S70_GROUPS);
    uint8_t *record=s70_full+S70_INDEX;
    uint64_t at=(uint64_t)s70_u32(record)*4096;
    unsigned group=s70_u32(record+36)/32,slot=group&(S70_SLOTS-1u);
    unsigned z=s70_u32(s70_full+S70_DIR+40*group);
    s70_tags[slot]=0;
    s70_full[z]^=0xf0;
    assert(s70_fetch(at,4096,result)==EIO && !s70_tags[slot]);
    s70_full[z]^=0xf0;
    assert(!s70_fetch(at,4096,result));
    s70_tags[slot]=0;
    s70_full[S70_DIR+40*group+8]^=1;
    assert(s70_fetch(at,4096,result)==EIO && !s70_tags[slot]);
    s70_full[S70_DIR+40*group+8]^=1;
    record[39]^=0x80;
    assert(s70_fetch(at,2048,result)==EIO);
    record[39]^=0x80;
    assert(!s70_fetch(at,4096,result));
    printf("paged: %u pages, %u base commands, %u reads, %u hits, %u misses, 5 fallbacks, 8 mutations OK\n",
           S70_N,calls,comparisons,s70_hits,s70_misses);
    s70_full=NULL;
    release_pool();
    fclose(dest);
    free(payload); free(expected); free(result);
}
