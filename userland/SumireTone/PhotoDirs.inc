/* Только стендовый /var. Подготовка штатных каталогов первого запуска.
 * Не перечисляем содержимое и не открываем БД, фотографии или настройки.
 * Все операции относительно закреплённого родителя без перехода по ссылкам. */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int s71Child(int parent,const char *name,uid_t owner,dev_t volume,
                    unsigned bit,unsigned *made)
{
    const int flags=O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC;
    int fd=openat(parent,name,flags);
    if (fd<0 && bit && errno==ENOENT) {
        if (!mkdirat(parent,name,0700)) *made|=bit;
        else if (errno!=EEXIST) return -1;
        fd=openat(parent,name,flags);
    }
    if (fd<0) return -1;
    struct stat st;
    if (fstat(fd,&st) || st.st_dev!=volume || st.st_uid!=owner ||
        !S_ISDIR(st.st_mode) || (st.st_mode&0002)) {
        close(fd);
        errno=EPERM;
        return -1;
    }
    return fd;
}

static int s71PhotoDirs(const char *var,uid_t owner,unsigned *made)
{
    *made=0;
    int root=open(var,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if (root<0) return errno;
    int err=0,mobile=-1,media=-1,dcim=-1,photo=-1,misc=-1;
    struct stat st;
    if (fstat(root,&st) ||
        (mobile=s71Child(root,"mobile",owner,st.st_dev,0,made))<0 ||
        (media=s71Child(mobile,"Media",owner,st.st_dev,0,made))<0 ||
        (dcim=s71Child(media,"DCIM",owner,st.st_dev,1,made))<0 ||
        (photo=s71Child(media,"PhotoData",owner,st.st_dev,2,made))<0 ||
        (misc=s71Child(photo,"MISC",owner,st.st_dev,4,made))<0)
        err=errno;
    if (misc>=0) close(misc);
    if (photo>=0) close(photo);
    if (dcim>=0) close(dcim);
    if (media>=0) close(media);
    if (mobile>=0) close(mobile);
    close(root);
    return err;
}
