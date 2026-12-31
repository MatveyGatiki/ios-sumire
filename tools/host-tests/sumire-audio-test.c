/* Link the v41 overlay and mount callback to a mock DT, read-only DMGs,
 * CommonCrypto SHA-256 and an in-memory vnode. Never opens a live volume. */
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <stdarg.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#ifdef SUMIRE_TEST_ZLIB
#include <zlib.h>
#endif

#define SHA256_CTX CC_SHA256_CTX
#define SHA256_Init CC_SHA256_Init
#define SHA256_Update CC_SHA256_Update
#define SHA256_Final CC_SHA256_Final
#define EMMC_SECTOR_SIZE 512u
#define MIN(a,b) ((a)<(b)?(a):(b))
#define kSuccess 1
typedef void *DTEntry;
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
#define KMA_ZERO 1
#define KMA_NOPAGEWAIT 2
#define KERN_SUCCESS 0
#define VM_KERN_MEMORY_BSD 3
#define kernel_map 1
#define round_page(n) (((n)+4095) & ~(size_t)4095)
#include "storage-host.inc"
static int root_arg, mode_arg, lab=4, op2_emmc_writable, op2_emmc_lock=1;
#ifdef SUMIRE_TEST_PAGED
static unsigned no_large;
#endif
static int no_memory, no_node, fail_block, bad_block, calls;
static bool sumire_var_ready=true, sumire_metal_active=true;
static uint64_t sumire_var_blocks=SUMIRE_VAR_MAX_BYTES/512;
static struct {uint64_t first_block,nblocks; int bmajor;} op2_emmc={1933312,SUMIRE_VAR_START_BLOCK,9};
static FILE *raw, *clone;
static uint8_t *bundle_buf, op2_sector_buf[512];
static unsigned bundle_bytes, expanded_bytes;
static uint8_t *expanded;
static int op2_emmc_read_retry(uint32_t n,void *out){abort();}
#ifdef SUMIRE_TEST_GROW
static unsigned expected_mib=16;
#else
static unsigned expected_mib=96;
#endif
#ifdef SUMIRE_TEST_PAGED
#include "sumire-receive-test.inc"
#endif
static int kmem_alloc_flags(int map, vm_offset_t *dest, vm_size_t n, int tag, int flags) {
    assert(map==kernel_map && tag==VM_KERN_MEMORY_BSD && flags==(KMA_ZERO|KMA_NOPAGEWAIT));
#ifdef SUMIRE_TEST_PAGED
    if (n>100u*1024u*1024u) {
        assert(!(n%4096) && n<=184u*1024u*1024u);
        if (no_large || !s70_dedicated) return ENOMEM;
    } else
#endif
    assert(!(n%4096) && n>expected_mib*1024*1024 && n<(expected_mib+2u)*1024*1024+expanded_bytes);
    if(no_memory) return ENOMEM;
    *dest=(uintptr_t)calloc(1,n);
    assert(*dest);
    return 0;
}
#ifdef SUMIRE_TEST_ZLIB
static void kmem_free(int map, vm_offset_t base, vm_size_t n) {
    assert(map==kernel_map && base && n>expanded_bytes);
    free((void *)base);
}
#endif
static void PE_parse_boot_argn(const char *key,int *res,unsigned size) {
    assert(size==sizeof(int));
    if(!strcmp(key,"sumire_stack")) *res=lab;
    else if(!strcmp(key,"sumire_var")) *res=mode_arg;
    else if(!strcmp(key,"rootrw")) *res=root_arg;
    else abort();
}
#ifdef SUMIRE_TEST_APPS
static struct {void *deviceTreeHead;} PE_state;
static unsigned malformed;
static vm_offset_t ml_static_ptovirt(vm_offset_t phys) {
    assert(phys>=0x80d66000 && phys<=0x80d66000+round_page(bundle_bytes+1));
    return (vm_offset_t)bundle_buf+(phys-0x80d66000)+(malformed==9 && phys>0x80d66000);
}
#endif
static int DTLookupEntry(void *a,const char *name,DTEntry *n) {
#ifdef SUMIRE_TEST_APPS
    if (!strcmp(name,"/chosen/memory-map")) {
        *n=bundle_buf+1;
        return malformed==1 ? 0 : kSuccess;
    }
#endif
    assert(!a && !strcmp(name,"/chosen"));
    *n=bundle_buf;
    return no_node ? 0 : kSuccess;
}
static int DTGetProperty(DTEntry n,const char *key,void **prop,unsigned *len) {
#ifdef SUMIRE_TEST_APPS
    static uint64_t pair[2];
    *prop=pair; *len=sizeof(pair);
    if(n==bundle_buf+1) {
        assert(!strcmp(key,"RAMDisk"));
        if (malformed==2) *len=15;
        pair[0]=malformed==3 ? UINT64_MAX : 0x80c66000;
        pair[1]=malformed==4 ? 1048575 : 1048576;
    } else {
        assert(n==bundle_buf && !strcmp(key,"sumire-apps-lab"));
        if (malformed==5) return 0;
        if (malformed==6) *len=17;
        pair[0]=malformed==7 ? 0x80d65000 : 0x80d66000;
        pair[1]=malformed==8 ? 0 : bundle_bytes;
    }
#else
    assert(n==bundle_buf && !strcmp(key,"sumire-audio-lab"));
    *prop=bundle_buf; *len=bundle_bytes;
#endif
    return kSuccess;
}
static void read_at(FILE *f,uint64_t pos,void *out,size_t n) {
    assert(fseek(f,(long)pos,SEEK_SET)==0 && fread(out,1,n,f)==n);
}
static int sdhc_read_multi_block(uint32_t lba,uint8_t *out,unsigned n) {
    assert(n && n<=128 && !(n%8) && lba>=op2_emmc.first_block && (lba-op2_emmc.first_block)%8==0);
    if(++calls==fail_block) return EIO;
    read_at(raw,(lba-op2_emmc.first_block)*512,out,n*512);
    if(calls==bad_block) out[4095]^=1;
    return 0;
}
static unsigned outcome, mismatch, component;
static int note(const char *fmt, ...) {
    if(strstr(fmt,"Sumire profile step=")){
        va_list a;
        va_start(a,fmt);
        component=va_arg(a,unsigned);
        mismatch=va_arg(a,unsigned);
        va_end(a);
    }
    if(strstr(fmt,"profile stage=")){
        va_list a;
        va_start(a,fmt);
        outcome=va_arg(a,unsigned);
        va_end(a);
    }
    return 0;
}
#define printf note
#include "volatile-host.inc"
#include "audio-host.inc"
static int check_args(const char *want,int rw) {
#include "args-host.inc"
    return 0;
}

typedef struct {struct {const char *f_fstypename,*f_mntonname;} mnt_vfsstat; unsigned flags;} *mount_t;
typedef struct {dev_t rdev; mount_t mount; int regular;} *vnode_t;
typedef int vfs_context_t;
#include "profile-kind.inc"
struct vnode_attr {uint64_t va_parentid,va_uid,va_gid,va_nlink,va_mode,va_data_size,va_fileid;};
static struct vnode_attr attrs;
static struct {uint8_t data[1115]; unsigned reads,writes,gets,puts;} file;
static unsigned before_size=611,after_size=614;
#if SUMIRE_TEST_JOBS
#include "jobs.inc"
static int refuse_alloc;
static void *kalloc(size_t n) {assert(n==2230); return refuse_alloc ? NULL : malloc(n);}
static void kfree(uint8_t *p,size_t n) {
    assert(n==2230);
    for(unsigned i=0;i<n;++i)assert(p[i]==0);
    free(p);
}
#endif
static int fail_io,short_io,fail_get,fail_attr,incomplete,corrupt;
static struct {int unused;} dummy;
static vnode_t filevp;
#define MNT_RDONLY 1
#define MNT_IGNORE_OWNERSHIP 2
#define UIO_SYSSPACE 1
#define UIO_READ 0
#define UIO_WRITE 1
#define IO_UNIT 1
#define IO_SYNC 2
#define vnode_specrdev(v) ((v)->rdev)
#define vfs_flags(mp) ((mp)->flags)
#define vfs_context_kernel() 42
#define VATTR_INIT(v) memset(v,0,sizeof(*(v)))
#define VATTR_WANTED(v,f) ((void)0)
#define VATTR_ALL_SUPPORTED(v) (!incomplete || (((v)->va_mode & 0170000)==0040000))
#define vnode_mount(v) ((v)->mount)
#define vnode_isreg(v) ((v)->regular)
#define vfs_context_ucred(ctx) (ctx)
#define current_proc() (&dummy)
#ifndef bzero
#define bzero(dst,n) memset(dst,0,n)
#endif
static int VFS_VGET(mount_t mp,int id,vnode_t *vp,int ctx) {
    assert(id==18673 && ctx==42);
    if(fail_get) return ENOENT;
    *vp=filevp; ++file.gets; return 0;
}
#if SUMIRE_TEST_PATH
/* The three lookups all use a held input vnode, never follow a symlink,
 * and return a separate reference to the leaf. */
static vnode_t dirs[3];
static int fail_step, bad_owner, bad_fileid, bad_perm;
static unsigned lookups,done_count;
enum {LOOKUP=1,OP_LOOKUP=2,USEDVP=4,NOCROSSMOUNT=8,NOFOLLOW=16};
struct nameidata {vnode_t ni_dvp,ni_vp; const char *part;};
#define vnode_isdir(v) ((v)->regular==2)
#ifndef CAST_USER_ADDR_T
#define CAST_USER_ADDR_T(n) ((uintptr_t)(n))
#endif
#define NDINIT(nd,a,b,c,d,e,f) do { \
    assert((a)==LOOKUP && (b)==OP_LOOKUP && (c)==(USEDVP|NOCROSSMOUNT|NOFOLLOW)); \
    assert((d)==UIO_SYSSPACE && (f)==42); \
    *(nd)=(struct nameidata){.part=(const char *)(uintptr_t)(e)}; \
} while(0)
static int VFS_ROOT(mount_t mp,vnode_t *vp,int ctx) {
    assert(ctx==42);
    if(fail_get) return ENOENT;
    *vp=dirs[0]; ++file.gets; return 0;
}
static int namei(struct nameidata *nd) {
    const char *parts[]={"db","com.apple.xpc.launchd","disabled.plist"};
    assert(lookups<3 && nd->ni_dvp==dirs[lookups] && !strcmp(nd->part,parts[lookups]));
    ++lookups;
    if(lookups==fail_step) return ENOENT;
    nd->ni_vp=lookups==3 ? filevp : dirs[lookups];
    ++file.gets;
    return 0;
}
static void nameidone(struct nameidata *nd) {
    assert(nd->ni_vp && done_count+1==lookups);
    ++done_count;
}
#endif
static int vnode_getattr(vnode_t vp,struct vnode_attr *v,int ctx) {
#if SUMIRE_TEST_PATH
    if(vp!=filevp){
        assert((vp==dirs[1] || vp==dirs[2]) && ctx==42);
        int i=vp==dirs[1] ? 1:2;
        v->va_fileid=(i==1 ? 29:33)+(bad_fileid==i);
        v->va_mode=040755+(bad_perm==i);
        v->va_uid=(bad_owner==i);
        return 0;
    }
#endif
    assert(vp==filevp && ctx==42);
    *v=attrs; return fail_attr ? EIO : 0;
}
static void vnode_put(vnode_t vp) {
#if SUMIRE_TEST_PATH
    assert(vp==filevp || vp==dirs[0] || vp==dirs[1] || vp==dirs[2]);
#else
    assert(vp==filevp);
#endif
    assert(++file.puts<=file.gets);
}
static int vn_rdwr(int op,vnode_t vp,char *data,size_t n,int pos,int space,int flags,int ctx,int *resid,void *proc) {
    assert(vp==filevp && pos==0 && space==UIO_SYSSPACE && ctx==42 && proc==current_proc());
    unsigned step=file.reads+file.writes+1;
    if(op==UIO_WRITE) {
        assert(step==2 && n==after_size && flags==(IO_SYNC|IO_UNIT));
        ++file.writes;
    } else {
        assert(op==UIO_READ && !flags && n==(step==1 ? before_size : after_size));
        ++file.reads;
    }
    if(fail_io==step) return EIO;
    *resid=short_io==step;
    if(op==UIO_WRITE) memcpy(file.data,data,n-*resid);
    else {
        memcpy(data,file.data,n-*resid);
        if(corrupt==step) data[n-1]^=1;
    }
    return 0;
}
#ifdef SUMIRE_TEST_CATALOG
static unsigned saved_catalog;
static void s68_catalog(mount_t mp,vnode_t dev) {
    assert(mp==filevp->mount && dev && dev->rdev==makedev(9,1) && !mp->flags);
    assert(sumire_rc_mode==3 && outcome==6 && file.reads==2 && file.writes==1);
    ++saved_catalog;
}
#endif
#include "profile-host.inc"
#undef printf
static void release_pool(void) {
    free(sumire_rc_index);
    sumire_rc_index=NULL; sumire_rc_valid=NULL; sumire_rc_pages=NULL; sumire_audio_data=NULL;
    sumire_rc_used=0; sumire_audio_seen=0;
}
static void fallback(void) {
    sumire_rc_mode=3; calls=0;
    assert(!sumire_rc_init() && sumire_rc_mode==2 && sumire_rc_pages && !sumire_audio_data);
    release_pool();
}
static unsigned compare_reads(void) {
    uint8_t work[65538], expected[65536];
    const uint64_t size=6442450944ULL;
    unsigned checks=0;
    static const struct {int delta;unsigned size;} limits[]={
        {-4097,4097},{-4095,4096},{-512,65536},{-1,2},{0,1},{0,512},{0,4096},{17,9091},
        {511,311},{4095,1},{4095,2},{4096,4133},{7680,65536}};
    for(unsigned i=0;i<SUMIRE_AUDIO_COUNT;i++) {
        const uint8_t *rec=expanded+SUMIRE_AUDIO_START+i*SUMIRE_AUDIO_ENTRY;
        uint64_t off=(uint64_t)sumire_audio_u32(rec)*4096;
        for(unsigned j=0;j<sizeof(limits)/sizeof(*limits);j++){
            int64_t pos=(int64_t)off+limits[j].delta;
            if(pos<0 || pos>=size) continue;
            unsigned n=(unsigned)MIN(size-pos,limits[j].size);
            work[0]=work[n+1]=0x93;
            read_at(raw,pos,work+1,n);
            read_at(clone,pos,expected,n);
            sumire_audio_read(pos,n,work+1);
            assert(work[0]==0x93 && work[n+1]==0x93 && !memcmp(work+1,expected,n));
            ++checks;
        }
    }
    assert(sumire_audio_seen>=SUMIRE_AUDIO_COUNT);
    sumire_audio_read(size,1,NULL);
    sumire_audio_read(UINT64_MAX,UINT32_MAX,NULL);
    sumire_audio_read(0,0,NULL);
    return checks;
}
static unsigned profile_cases(void) {
    mount_t mp=calloc(1,sizeof(*mp));
    vnode_t dev=calloc(1,sizeof(*dev));
    filevp=calloc(1,sizeof(*filevp));
    assert(mp && dev && filevp);
    const uint8_t *base=expanded+20, *trial=base+611;
    unsigned cases=0;
    unsigned last=26;
#if SUMIRE_TEST_PATH
    for(int i=0;i<3;++i){dirs[i]=calloc(1,sizeof(*dirs[i])); assert(dirs[i]);}
    last=43;
#if SUMIRE_TEST_JOBS
    const unsigned count=sizeof(jobs)/sizeof(jobs[0]);
    last+=count+10;
#endif
#endif
    for(unsigned i=0;i<=last;++i) {
        mp->mnt_vfsstat.f_mntonname="/private/var"; mp->mnt_vfsstat.f_fstypename="hfs"; mp->flags=0;
        dev->rdev=makedev(9,1); filevp->mount=mp; filevp->regular=1;
        attrs=(struct vnode_attr){33,0,0,1,0100644,611,18673};
        memset(&file,0,sizeof(file)); memcpy(file.data,base,611);
        fail_io=short_io=fail_get=fail_attr=incomplete=corrupt=0;
        sumire_rc_mode=3; outcome=0;
#if SUMIRE_TEST_PATH
        for(int j=0;j<3;++j){dirs[j]->mount=mp;dirs[j]->regular=2;}
        component=mismatch=lookups=done_count=0;
        fail_step=bad_owner=bad_fileid=bad_perm=0;
#endif
        unsigned expected=0;
        const uint8_t *result=trial;
#if SUMIRE_TEST_JOBS
        if (i>43) {
            unsigned index=i-44;
            unsigned sample=index<count ? index : 2;
            attrs.va_data_size=before_size=1112;
            memcpy(file.data,jobs[sample].before,before_size);
            after_size=jobs[sample].len;
            result=jobs[sample].after;
            expected=after_size ? 6 : 3;
            refuse_alloc=0;
            if(index>=count) switch(index-count){
                case 0: attrs.va_fileid++; expected=2; break;
                case 1: refuse_alloc=1; expected=3; break;
                case 2: case 3: case 4: fail_io=index-count-1; expected=fail_io+2; break;
                case 5: case 6: case 7: short_io=index-count-4; expected=short_io+2; break;
                case 8: corrupt=3; expected=5; break;
                case 9: sumire_rc_mode=2; expected=0; break;
            }
        }
#endif
        switch(i){
        case 0: sumire_rc_mode=2; break;
        case 1: dev->rdev=makedev(9,0); break;
        case 2: mp->flags=MNT_RDONLY; break;
        case 3: mp->flags=MNT_IGNORE_OWNERSHIP; break;
        case 4: mp->mnt_vfsstat.f_mntonname="/var"; break;
        case 5: mp->mnt_vfsstat.f_fstypename="apfs"; break;
        case 6: fail_get=1; expected=1; break;
        case 7: fail_attr=1; expected=2; break;
        case 8: filevp->mount=NULL; expected=2; break;
        case 9: filevp->regular=0; expected=2; break;
        case 10: incomplete=1; expected=2; break;
        case 11: attrs.va_parentid++; expected=2; break;
        case 12: attrs.va_uid++; expected=2; break;
        case 13: attrs.va_gid++; expected=2; break;
        case 14: attrs.va_mode|=04000; expected=2; break;
        case 15: attrs.va_nlink++; expected=2; break;
        case 16: attrs.va_data_size++; expected=2; break;
        case 17: fail_io=1; expected=3; break;
        case 18: short_io=1; expected=3; break;
        case 19: file.data[610]^=1; expected=3; break;
        case 20: fail_io=2; expected=4; break;
        case 21: short_io=2; expected=4; break;
        case 22: fail_io=3; expected=5; break;
        case 23: short_io=3; expected=5; break;
        case 24: corrupt=3; expected=5; break;
        case 25: expected=6; break;
        case 26: break;
#if SUMIRE_TEST_PATH
        case 27: case 28: case 29: fail_step=i-26; expected=1; break;
        case 30: case 31: case 32: dirs[i-30]->mount=NULL; expected=1; break;
        case 33: case 34: case 35: dirs[i-33]->regular=0; expected=1; break;
        case 36: case 37: bad_owner=i-35; expected=1; break;
        case 38: case 39: bad_fileid=i-37; expected=1; break;
        case 40: case 41: bad_perm=i-39; expected=1; break;
        case 42: attrs.va_fileid=23199; expected=6; break;
        case 43: attrs.va_fileid=23199; file.data[0]^=1; expected=3; break;
#endif
        }
#ifdef SUMIRE_TEST_CATALOG
        saved_catalog=0;
#endif
        sumire_audio_profile(mp,i==26 ? NULL : dev);
#ifdef SUMIRE_TEST_CATALOG
        assert(saved_catalog==(expected==6));
#endif
        assert(outcome==expected && file.gets==file.puts);
        assert(file.writes==(expected>=4));
        if(expected<3)assert(!file.reads);
#if SUMIRE_TEST_PATH
        assert(lookups==done_count+(fail_step ? 1 : 0));
        if(expected>=2)assert(component==3 && lookups==3);
        const unsigned masks[]={4,1,2,8,16,32,64,128,256,512};
        assert(mismatch==((i>=7 && i<=16) ? masks[i-7] : (i>43 && expected==2 ? 1024u : 0u)));
#endif
        if(expected==6) assert(file.reads==2 && !memcmp(file.data,result,after_size));
        ++cases;
    }
#if SUMIRE_TEST_PATH
    for(int i=0;i<3;++i)free(dirs[i]);
#endif
    free(mp); free(dev); free(filevp);
    return cases;
}
#ifdef SUMIRE_ENCODED_BYTES
static void reference_cases(void)
{
    const unsigned n=SUMIRE_ENCODED_BYTES;
    uint8_t *mem=calloc(1,n+32);
    assert(mem && n==SUMIRE_AUDIO_BYTES+SUMIRE_AUDIO_COUNT*4);
    uint8_t *data=mem+16,*table=data+SUMIRE_AUDIO_BYTES;
    memset(mem,0xa5,16);
    memset(data+n,0x5a,16);
    assert(!s69_restore(data));
    table[0]=1;
    assert(s69_restore(data)==EINVAL);
    table[0]=0; table[2]=2;
    assert(s69_restore(data)==EINVAL);
    table[2]=1; table[4]=2;
    assert(s69_restore(data)==EINVAL);
    table[2]=0; table[4]=0;
    table[3]=255;
    assert(s69_restore(data)==EINVAL);
    table[3]=0; table[2]=1;
    memset(s69_fragment(data,0),0x72,2048);
    s69_fragment(data,1)[2047]=1;
    assert(s69_restore(data)==EINVAL);
    s69_fragment(data,1)[2047]=0;
    unsigned last=2*SUMIRE_AUDIO_COUNT-1;
    table[2*last]=(uint8_t)last;
    table[2*last+1]=(uint8_t)(last>>8);
    memset(s69_fragment(data,last-1),0x1e,2048);
    assert(!s69_restore(data));
    for (unsigned i=0;i<2048;++i) {
        assert(s69_fragment(data,1)[i]==0x72);
        assert(s69_fragment(data,last)[i]==0x1e);
    }
    for (unsigned i=0;i<4*SUMIRE_AUDIO_COUNT;++i) assert(!table[i]);
    for (unsigned i=0;i<16;++i) assert(mem[i]==0xa5 && data[n+i]==0x5a);
    free(mem);
    puts("references: zero, first, last, self, forward, chain, invalid offset and padding OK");
}
#endif
#ifdef SUMIRE_TEST_PAGED
#include "sumire-pages-test.inc"
#endif
int main(int argc,char **argv) {
#ifdef SUMIRE_TEST_PAGED
    rx_test();
#endif
#ifdef SUMIRE_ENCODED_BYTES
    reference_cases();
#endif
#ifdef SUMIRE_TEST_ZLIB
#ifdef SUMIRE_TEST_PAGED
    assert(argc==5 || argc==7);
#else
    assert(argc==5);
#endif
    bundle_bytes=SUMIRE_WIRE_BYTES;
#else
    assert(argc==4);
    bundle_bytes=SUMIRE_AUDIO_BYTES;
#endif
    expanded_bytes=SUMIRE_AUDIO_BYTES;
    FILE *in=fopen(argv[1],"rb");raw=fopen(argv[2],"rb");clone=fopen(argv[3],"rb");
    bundle_buf=malloc(bundle_bytes);
    assert(in && raw && clone && bundle_buf && fread(bundle_buf,1,bundle_bytes,in)==bundle_bytes && fgetc(in)==EOF);
    fclose(in);
#ifdef SUMIRE_TEST_ZLIB
    in=fopen(argv[4],"rb");
    expanded=malloc(expanded_bytes);
    assert(expanded && in && fread(expanded,1,expanded_bytes,in)==expanded_bytes && fgetc(in)==EOF);
    fclose(in);
    uint8_t scratch[SUMIRE_Z_ARENA];
    struct s68_zip z={scratch,0};
    assert(!s68_zalloc(&z,0,5) && !s68_zalloc(&z,UINT32_MAX,UINT32_MAX));
    assert(s68_zalloc(&z,1,3)==scratch && z.used==16);
    assert(s68_zalloc(&z,1,SUMIRE_Z_ARENA-16)==scratch+16 && !s68_zalloc(&z,1,1));
    assert(s68_unpack(scratch,expanded,NULL,0)==EINVAL);
#else
    expanded=bundle_buf;
#endif
    for(int i=0;i<=4;i++){
        mode_arg=i;
        assert(check_args("userdata",0)==(i==2 || i==3 ? 0 : EROFS));
        assert(check_args("system",0)==EROFS && check_args("userdata",1)==EROFS);
        root_arg=1; assert(check_args("userdata",0)==EROFS); root_arg=0;
    }
    mode_arg=3; assert(!check_args("userdata",0));
    lab=2; assert(sumire_rc_init()==EINVAL); lab=4;
    op2_emmc_writable=1; assert(sumire_rc_init()==EINVAL); op2_emmc_writable=0;
    op2_emmc_lock=0; assert(sumire_rc_init()==EINVAL); op2_emmc_lock=1;
    --sumire_var_blocks; assert(sumire_rc_init()==EINVAL); ++sumire_var_blocks;
    --op2_emmc.nblocks; assert(sumire_rc_init()==EINVAL); ++op2_emmc.nblocks;
    sumire_var_ready=false; assert(sumire_rc_init()==EINVAL); sumire_var_ready=true;
    sumire_rc_mode=2; no_memory=1; assert(sumire_rc_init()==ENOMEM && !sumire_rc_pages); no_memory=0;
    assert(!sumire_rc_init() && sumire_rc_pages && !sumire_audio_data && !calls); release_pool();
    sumire_metal_active=false; fallback(); sumire_metal_active=true;
    no_node=1; fallback(); no_node=0;
#ifdef SUMIRE_TEST_APPS
    fallback();
    PE_state.deviceTreeHead=(void *)((uintptr_t)bundle_buf+round_page(bundle_bytes)+1);
    fallback();
    PE_state.deviceTreeHead=(void *)((uintptr_t)bundle_buf+round_page(bundle_bytes));
    for (malformed=1;malformed<=9;malformed++) fallback();
    malformed=0;
#endif
    --bundle_bytes; fallback(); ++bundle_bytes;
    bundle_buf[bundle_bytes-1]^=1; fallback(); bundle_buf[bundle_bytes-1]^=1;
    assert(!calls && sumire_audio_prepare(NULL,bundle_bytes)==EINVAL);
    const int positions[]={1,(SUMIRE_AUDIO_COUNT+1)/2,SUMIRE_AUDIO_COUNT};
    for(unsigned n=0;n<3;n++) {
        int i=positions[n];
        fail_block=i; fallback(); assert(calls==i); fail_block=0;
        bad_block=i; fallback(); assert(calls==i); bad_block=0;
    }
#ifdef SUMIRE_RC_CONTROL_SLOTS
#ifndef SUMIRE_RC_INITIAL
    expected_mib=192;
#endif
    sumire_rc_mode=3; no_memory=1; calls=0;
    assert(sumire_rc_init()==ENOMEM && !sumire_rc_pages && !sumire_audio_data);
    no_memory=0;
#endif
    sumire_rc_mode=3; calls=0;
    assert(!sumire_rc_init() && calls==(int)SUMIRE_AUDIO_COUNT && sumire_audio_data && sumire_audio_data!=bundle_buf);
#ifdef SUMIRE_RC_CONTROL_SLOTS
    assert(sumire_rc_limit==192u*256u);
#ifdef SUMIRE_RC_INITIAL
    assert(sumire_rc_reserved==4096 && sumire_audio_data==sumire_rc_pages+16u*1024u*1024u);
#endif
#endif
    assert(sumire_rc_pages && !sumire_rc_lookup(0) && !sumire_rc_lookup(SUMIRE_VAR_MAX_BYTES-512));
    assert(!memcmp(sumire_audio_data,expanded,expanded_bytes));
#ifdef SUMIRE_TEST_ZLIB
    for(unsigned i=0;i<SUMIRE_Z_ARENA;++i) assert(!sumire_rc_pages[i]);
#ifdef SUMIRE_ENCODED_BYTES
    for(unsigned i=SUMIRE_AUDIO_BYTES;i<SUMIRE_ENCODED_BYTES;++i) assert(!sumire_audio_data[i]);
#endif
#endif
    unsigned checks=compare_reads(), profiles=profile_cases();
    release_pool();
#ifdef SUMIRE_TEST_PAGED
    if (argc==7) test_pages(argv[5],argv[6]);
#endif
    if (expanded!=bundle_buf) free(expanded);
    free(bundle_buf); fclose(raw); fclose(clone);
    printf("audio: %u base blocks, %u reads vs clone, %u profile cases, boot/allocator/fallback guards passed\n",
        SUMIRE_AUDIO_COUNT,checks,profiles);
    return 0;
}
