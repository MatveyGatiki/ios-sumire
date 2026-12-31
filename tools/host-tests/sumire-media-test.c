/* Стенд для временных синтетических баз. Входных путей нет. */
#include <errno.h>
#include <unistd.h>
#include <assert.h>
#include <stdlib.h>
#include "Media.inc"

static void success(sqlite3 *db,const char *sql)
{
    assert(sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK);
}
static int number(sqlite3 *db,const char *sql)
{
    sqlite3_stmt *s=NULL;
    assert(!sqlite3_prepare_v2(db,sql,-1,&s,NULL));
    assert(sqlite3_step(s)==SQLITE_ROW);
    int n=sqlite3_column_int(s,0);
    assert(sqlite3_step(s)==SQLITE_DONE);
    assert(!sqlite3_finalize(s));
    return n;
}
static int rejectJoin(void *ctx,int what,const char *a,const char *b,const char *c,const char *d)
{
    (void)ctx; (void)b; (void)c; (void)d;
    return what==SQLITE_CREATE_TABLE && !strcmp(a,"item_store") ? SQLITE_DENY : SQLITE_OK;
}
int main(void)
{
    assert(getuid()!=0 && getuid()==geteuid());
    char root[]="media-test.XXXXXX";
    assert(mkdtemp(root) && !chdir(root));
    uid_t mobile=getuid();
    const char *file="mobile/Media/iTunes_Control/iTunes/MediaLibrary.sqlitedb";
    assert(s68Media(".",mobile)==SQLITE_CANTOPEN);
    assert(!mkdir("mobile",0755) && !mkdir("mobile/Media",0750));
    assert(s68Media(".",mobile+1)==SQLITE_PERM);
    assert(!mkdir("empty",0755) && !symlink("../../empty","mobile/Media/iTunes_Control"));
    assert(s68Media(".",mobile)==SQLITE_PERM);
    assert(!unlink("mobile/Media/iTunes_Control") && !rmdir("empty"));
    assert(!s68Media(".",mobile));
    assert(s68Media(".",mobile)==SQLITE_NOTFOUND);
    sqlite3 *db=NULL,*second=NULL;
    assert(!sqlite3_open(file,&db));
    assert(number(db,"SELECT count(*) FROM sqlite_master WHERE type='table'")==3);
    assert(number(db,"SELECT count(*) FROM item_store")==0);
    assert(number(db,"SELECT count(*) FROM item")==0);
    assert(number(db,"SELECT count(*) FROM _MLDatabaseProperties")==0);
    assert(number(db,"PRAGMA user_version")==0);
    assert(number(db,"SELECT count(*) FROM pragma_quick_check WHERE quick_check='ok'")==1);
    success(db,"INSERT INTO item VALUES(1234,1)");
    assert(s68Media(".",mobile)==SQLITE_NOTFOUND);
    assert(number(db,"SELECT sum(item_pid) FROM item")==1234);
    assert(!sqlite3_open_v2(file,&second,SQLITE_OPEN_READONLY,NULL));
    int code=s68Seed(second);
    assert(code==SQLITE_READONLY || code==SQLITE_NOTFOUND);
    assert(!sqlite3_close(second));
    success(db,"BEGIN IMMEDIATE");
    assert(s68Media(".",mobile)==SQLITE_BUSY);
    success(db,"ROLLBACK");
    assert(!sqlite3_close(db));
    assert(!link(file,"link") && s68Media(".",mobile)==SQLITE_PERM && !unlink("link"));
    assert(!symlink("missing","mobile/Media/iTunes_Control/iTunes/MediaLibrary.sqlitedb-wal"));
    assert(s68Media(".",mobile)==SQLITE_PERM);
    assert(!unlink("mobile/Media/iTunes_Control/iTunes/MediaLibrary.sqlitedb-wal"));
    assert(!unlink(file) && !symlink("missing",file) && s68Media(".",mobile)==SQLITE_PERM);
    assert(!unlink(file));
    assert(!sqlite3_open(file,&db));
    success(db,"PRAGMA journal_mode=WAL");
    assert(s68Media(".",mobile)==SQLITE_OK);
    assert(number(db,"SELECT count(*) FROM item")==0 && !sqlite3_close(db));
    for (int i=0;i<5;++i) {
        assert(!sqlite3_open(":memory:",&db));
        if (i==0) success(db,"PRAGMA user_version=3");
        if (i==1) success(db,"PRAGMA application_id=555");
        if (i==2) success(db,"CREATE TABLE t(a); DROP TABLE t");
        if (i==3) assert(!sqlite3_set_authorizer(db,rejectJoin,NULL));
        if (i==4) success(db,"CREATE TABLE music(id PRIMARY KEY); INSERT INTO music VALUES(77)");
        assert(s68Seed(db)==(i==3 ? SQLITE_AUTH : SQLITE_NOTFOUND));
        assert(sqlite3_get_autocommit(db));
        assert(number(db,"SELECT count(*) FROM sqlite_master WHERE name='item'")==0);
        if (i==4) assert(number(db,"SELECT id FROM music")==77);
        assert(!sqlite3_close(db));
    }
    printf("SQLite %s: empty / WAL, existing data, version, identity, busy, read-only, links and rollback OK\n",
           sqlite3_libversion());
    return 0;
}
