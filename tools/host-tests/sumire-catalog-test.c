/* Стенд VFS. Синтетические узлы, ни одного вызова реального переименования. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
typedef struct volume {
    struct {const char *f_fstypename,*f_mntonname;} mnt_vfsstat;
    unsigned flags;
} *mount_t;
typedef struct node {mount_t mp; int kind,held;} *vnode_t;
typedef int vfs_context_t;
struct vnode_attr {unsigned va_fileid,va_parentid,va_mode,va_uid,va_nlink,va_data_size;};
struct nameidata {vnode_t ni_dvp,ni_vp; int ni_cnd; const char *name;};
enum {MNT_RDONLY=1,MNT_IGNORE_OWNERSHIP=2,USEDVP=4,NOFOLLOW=8,NOCROSSMOUNT=16,NOCACHE=32,
      OP_UNLINK=1,OP_RENAME=2,DELETE=3,RENAME=4,VFS_RENAME_EXCL=5,UIO_SYSSPACE=6};
static int bad,allocations,looked,finished,attempts,saved,error,step;
static struct node dir,file,other;
static struct volume vol;
#define vfs_flags(mp) ((mp)->flags)
#define vnode_specrdev(d) ((d)->kind)
#define vnode_mount(p) ((p)->mp)
#define vnode_isdir(p) ((p)->kind==1)
#define vnode_isreg(p) ((p)->kind==2)
#define vfs_context_kernel() 88
#ifndef CAST_USER_ADDR_T
#define CAST_USER_ADDR_T(n) (n)
#endif
#define VATTR_INIT(a) ((void)0)
#define VATTR_WANTED(a,b) ((void)0)
#define VATTR_ALL_SUPPORTED(a) ((a)->va_mode!=99)
#ifndef bzero
#define bzero(p,n) memset(p,0,n)
#endif
#define NDINIT(p,a,b,c,d,e,f) do {\
    assert(((a)==DELETE && (b)==OP_UNLINK) || ((a)==RENAME && (b)==OP_RENAME));\
    assert((c)==(USEDVP|NOFOLLOW|NOCROSSMOUNT|NOCACHE) && (d)==UIO_SYSSPACE && (f)==88);\
    (p)->ni_cnd=(b); (p)->name=(const char *)(uintptr_t)(e);\
} while(0)
static bool sumire_volatile_profiles(int device,const uint8_t **a,const uint8_t **b)
{
    static const uint8_t token=1;
    *a=&token;
    *b=bad==8 ? NULL : &token;
    return device==77 && bad!=2;
}
static int VFS_VGET(mount_t mp,int n,vnode_t *p,int ctx)
{
    assert(mp==&vol && ctx==88 && n==19901);
    if (bad==9) return EIO;
    *p=&dir;
    ++dir.held;
    return 0;
}
static int vnode_getattr(vnode_t p,struct vnode_attr *a,int ctx)
{
    assert(p->held==1 && ctx==88);
    if (p==&dir) {
        if (bad==12) return EIO;
        a->va_parentid=19900+(bad==13);
        a->va_fileid=19901+(bad==14);
        if (bad==15) a->va_mode=99;
    } else {
        assert(p==&file);
        if (bad==21) return EIO;
        a->va_parentid=19901+(bad==22);
        a->va_uid=501+(bad==23);
        a->va_nlink=1+(bad==24);
        a->va_mode=bad==25 ? 99 : bad==26 ? 0100661 : bad==33 ? 0100666 : 0100660;
        a->va_data_size=bad==27 ? 0 : bad==28 ? 33554433 : 1500352;
    }
    return 0;
}
static void *kalloc(size_t n)
{
    assert(n==2*sizeof(struct nameidata));
    if (bad==16) return NULL;
    ++allocations;
    return malloc(n);
}
static void kfree(void *p,size_t n)
{
    assert(p && allocations--==1 && n==2*sizeof(struct nameidata));
    free(p);
}
static int namei(struct nameidata *n)
{
    assert(n->ni_dvp==&dir && dir.held==1 && allocations==1);
    assert(n->ni_cnd==looked+1);
    if (!looked) {
        assert(!strcmp(n->name,"com.apple.LaunchServices-231-v2.csstore"));
        if (bad==17) return ENOENT;
        if (bad!=18) {n->ni_vp=&file; ++file.held;}
    } else {
        assert(!strcmp(n->name,".sumire-v68-previous.csstore.saved"));
        if (bad==29) return EIO;
        if (bad==30) {n->ni_vp=&other; ++other.held;}
    }
    ++looked;
    return 0;
}
static void nameidone(struct nameidata *n){assert(n->ni_cnd==looked-finished); ++finished;}
static void vnode_put(vnode_t p){assert(p->held--==1);}
static int vn_rename(vnode_t d,vnode_t *f,int *op,void *a,vnode_t e,vnode_t *t,
    int *newop,void *b,int flags,int ctx)
{
    assert(d==&dir && e==d && *f==&file && !*t && !a && !b && ctx==88);
    assert(*op==OP_UNLINK && *newop==OP_RENAME && flags==VFS_RENAME_EXCL);
    assert(looked==2 && !finished && dir.held && file.held);
    ++attempts;
    return bad==31 ? EEXIST : bad==32 ? ENOSPC : 0;
}
static void catalogTrace(const char *fmt,int a,int b,int c)
{
    assert(strstr(fmt,"Sumire catalog step="));
    step=a; error=b; saved=c;
}
#define printf catalogTrace
#include "catalog-host.inc"
#undef printf
int main(void)
{
    for (bad=0;bad<=33;bad++) {
        vol=(struct volume){{bad==6 ? "apfs" : "hfs",bad==7 ? "/var" : "/private/var"},
                                 bad==4 ? MNT_RDONLY : bad==5 ? MNT_IGNORE_OWNERSHIP : 0};
        struct node dev={&vol,bad==3 ? 76 : 77,0};
        dir=(struct node){bad==10 ? NULL : &vol,bad==11 ? 2 : 1,0};
        file=(struct node){bad==19 ? NULL : &vol,bad==20 ? 3 : 2,0};
        other=(struct node){&vol,2,0};
        step=error=attempts=saved=finished=looked=0;
        s68_catalog(&vol,bad==1 ? NULL : &dev);
        assert(!allocations && !dir.held && !file.held && !other.held && !dev.held && looked==finished);
        assert(attempts==(bad==0 || bad==31 || bad==32));
        assert(saved==(bad==0) && (step==7)==saved);
        if (bad>0 && bad<=8) assert(!step && !looked && !error);
        if (bad>=9) assert(error && step>0);
    }
    puts("catalog: 34 cases, volatile mount, name, type, owner, links, allocation, race, rollback, references OK");
}
