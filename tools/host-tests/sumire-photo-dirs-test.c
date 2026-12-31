/* Только синтетическая структура каталогов в собственной временной папке. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "PhotoDirs.inc"

int main(void)
{
    assert(getuid() && getuid()==geteuid());
    uid_t who=getuid();
    char name[]="photo-test.XXXXXX";
    assert(mkdtemp(name) && !chdir(name));
    unsigned added=99;
    assert(s71PhotoDirs(".",who,&added)==ENOENT && !added);
    assert(!mkdir("mobile",0700));
    assert(s71PhotoDirs(".",who,&added)==ENOENT && !added);
    assert(!mkdir("mobile/Media",0750));
    assert(s71PhotoDirs(".",who+1,&added)==EPERM && !added);
    const char *misc="mobile/Media/PhotoData/MISC",*dir="mobile/Media/PhotoData";
    const char *dcim="mobile/Media/DCIM";
    assert(!mkdir("trap",0700));
    assert(!symlink("../../trap",dir));
    assert(s71PhotoDirs(".",who,&added) && added==1);
    assert(access("trap/MISC",F_OK) && errno==ENOENT);
    assert(!unlink(dir));
    assert(!s71PhotoDirs(".",who,&added) && added==6);
    assert(!s71PhotoDirs(".",who,&added) && !added);
    struct stat st;
    assert(!stat(misc,&st) && S_ISDIR(st.st_mode) && (st.st_mode&0777)==0700);
    const char *sentinel="mobile/Media/PhotoData/Photos.sqlite";
    int fd=open(sentinel,O_CREAT|O_EXCL|O_WRONLY,0600);
    assert(fd>=0 && write(fd,"sentinel",8)==8 && !close(fd));
    assert(!s71PhotoDirs(".",who,&added) && !added);
    assert(!stat(sentinel,&st) && st.st_size==8);
    assert(!rmdir(misc));
    assert(!symlink("../../../trap",misc));
    assert(s71PhotoDirs(".",who,&added) && !added);
    assert(!unlink(misc));
    fd=open(misc,O_CREAT|O_EXCL|O_WRONLY,0600);
    assert(fd>=0 && !close(fd));
    assert(s71PhotoDirs(".",who,&added)==ENOTDIR && !added);
    assert(!unlink(misc));
    assert(!chmod(dir,0777));
    assert(s71PhotoDirs(".",who,&added)==EPERM && !added);
    assert(!chmod(dir,0750));
    assert(!s71PhotoDirs(".",who,&added) && added==4);
    assert(!stat(dir,&st) && (st.st_mode&0777)==0750);
    assert(!unlink(sentinel) && !rmdir(misc) && !rmdir(dir) && !rmdir(dcim));
    assert(!s71PhotoDirs(".",who,&added) && added==7);
    for(unsigned i=0;i<4096;i++) assert(!s71PhotoDirs(".",who,&added) && !added);
    assert(!rmdir(misc) && !rmdir(dir) && !rmdir(dcim) && !rmdir("trap"));
    assert(!rmdir("mobile/Media") && !rmdir("mobile") && !chdir("..") && !rmdir(name));
    puts("Photo dirs: 4096 repeats, new and existing directories, wrong UID, unsafe mode, links, file collision and sentinel OK");
}
