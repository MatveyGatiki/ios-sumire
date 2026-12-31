/* Host-only execution of the launcher in the project OP2Metal source.
 * Virtual time and an isolated fake child. No system process is spawned. */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <errno.h>
#include <sys/wait.h>
#include <spawn.h>
#include <dispatch/dispatch.h>
#include <Block.h>
#include <string.h>
static void (^nextCall)(void);
static unsigned count, now, starts, reaps, stop, fail, mobile, state, missing;
static void later(void (^cb)(void))
{
    assert(!nextCall);
    nextCall=Block_copy(cb);
}
static int statusForProbe(const char *name,void *value,size_t *size)
{
    assert(strcmp(name,"kern.sumire_tone")==0 && *size==sizeof(uint32_t));
    ++count;
    if (missing) return -1;
    *(uint32_t *)value=now<stop ? 0 : state;
    return 0;
}
static int startProbe(pid_t *pid,const char *path,const posix_spawnattr_t *attrs,
    char *const argv[],char *const env[])
{
    short flags=0;
    assert(!posix_spawnattr_getflags(attrs,&flags) && (flags&POSIX_SPAWN_CLOEXEC_DEFAULT));
    assert(!strcmp(path,"/usr/local/bin/sumiretone") && !strcmp(argv[0],path) && !argv[1]);
    assert(!strcmp(env[0],"HOME=/var/mobile"));
    assert(++starts==1 && mobile && now>=stop && state==58);
    *pid=88;
    return fail ? EACCES : 0;
}
static pid_t reap(pid_t child,int *status)
{
    assert(!fail && starts==1 && ++reaps==1);
    *status=0;
    return child;
}
static void kernelLog(const char *s){ assert(strlen(s)<80); }
#define dispatch_after(t,q,cb) later(cb)
#define sysctlbyname(n,v,s,ptr,size) statusForProbe(n,v,s)
#define posix_spawn(c,path,actions,attrs,argv,env) startProbe(c,path,attrs,argv,env)
#define waitpid(p,s,o) reap(p,s)
#define getuid() (mobile ? 501 : 0)
#define geteuid() getuid()
#include "probe-host.inc"
int main(void)
{
    unsigned trials=0;
    for(mobile=0;mobile<=1;++mobile)
    for(missing=0;missing<=1;++missing)
    for(fail=0;fail<=1;++fail)
    for(stop=0;stop<=95;++stop)
    for(unsigned i=0;i<3;++i) {
        state=(unsigned[]){58,1,9}[i];
        now=starts=reaps=count=0;
        s60_audio_child(0);
        while (nextCall) {
            void (^cb)(void)=nextCall;
            nextCall=NULL;
            assert(++now<=90);
            cb();
            Block_release(cb);
        }
        unsigned wanted=mobile && !missing && stop<=90 && state==58;
        assert(starts==wanted && reaps==(wanted && !fail));
        assert(count<=91);
        ++trials;
    }
    printf("%u cases, delayed readiness, prior launch, wrong identity, timeout and spawn errors OK\n",trials);
    return 0;
}
