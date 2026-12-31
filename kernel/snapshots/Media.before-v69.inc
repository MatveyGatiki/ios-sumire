/* Схема трёх пустых таблиц по ios-base/tools/mkop2root.py,
 * tweak_medialibrary. Только в одноразовом /private/var, от имени mobile.
 * Не открываем медиаданные, не меняем файлы с готовой схемой. */
#include <sqlite3.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <string.h>
#include <stdio.h>

static int s68Seed(sqlite3 *db)
{
    static const char ddl[]=
        "CREATE TABLE _MLDatabaseProperties (key TEXT PRIMARY KEY, value BLOB);"
        "CREATE TABLE item (item_pid INTEGER PRIMARY KEY, in_my_library INTEGER);"
        "CREATE TABLE item_store (item_pid INTEGER PRIMARY KEY, "
        "store_item_id INTEGER NOT NULL DEFAULT 0, "
        "store_artist_id INTEGER NOT NULL DEFAULT 0, "
        "store_composer_id INTEGER NOT NULL DEFAULT 0, "
        "store_genre_id INTEGER NOT NULL DEFAULT 0, "
        "store_playlist_id INTEGER NOT NULL DEFAULT 0, "
        "storefront_id INTEGER NOT NULL DEFAULT 0, "
        "redownload_action_params TEXT, "
        "store_saga_id INTEGER NOT NULL DEFAULT 0, "
        "purchase_history_id INTEGER NOT NULL DEFAULT 0, "
        "purchase_history_token INTEGER NOT NULL DEFAULT 0, "
        "is_ota_purchased INTEGER NOT NULL DEFAULT 0, "
        "store_kind INTEGER NOT NULL DEFAULT 0, "
        "account_id INTEGER NOT NULL DEFAULT 0, "
        "key_versions INTEGER NOT NULL DEFAULT 0, "
        "key_platform_id INTEGER NOT NULL DEFAULT 0, "
        "key_id INTEGER NOT NULL DEFAULT 0, "
        "key_id_2 INTEGER NOT NULL DEFAULT 0, "
        "date_purchased INTEGER NOT NULL DEFAULT 0, "
        "date_released INTEGER NOT NULL DEFAULT 0, "
        "external_guid TEXT, "
        "feed_url TEXT, "
        "artwork_url TEXT, "
        "store_xid TEXT, "
        "store_flavor TEXT, "
        "store_matched_status INTEGER NOT NULL DEFAULT 0, "
        "store_redownloaded_status INTEGER NOT NULL DEFAULT 0, "
        "cloud_status INTEGER NOT NULL DEFAULT 0);";
    int rc=sqlite3_exec(db,"BEGIN IMMEDIATE",NULL,NULL,NULL);
    if (rc) return rc;
    sqlite3_stmt *stmt=NULL;
    rc=sqlite3_prepare_v2(db,
        "SELECT 1 WHERE NOT EXISTS(SELECT 1 FROM sqlite_master) "
        "AND (SELECT user_version FROM pragma_user_version)=0 "
        "AND (SELECT application_id FROM pragma_application_id)=0 "
        "AND (SELECT schema_version FROM pragma_schema_version)=0 "
        "AND (SELECT page_count FROM pragma_page_count)<=1 "
        "AND (SELECT freelist_count FROM pragma_freelist_count)=0",-1,&stmt,NULL);
    if (!rc) {
        int row=sqlite3_step(stmt);
        if (row!=SQLITE_ROW) rc=row==SQLITE_DONE ? SQLITE_NOTFOUND : row;
    }
    sqlite3_finalize(stmt);
    if (!rc) rc=sqlite3_exec(db,ddl,NULL,NULL,NULL);
    if (!rc) rc=sqlite3_exec(db,
        "SELECT value FROM _MLDatabaseProperties WHERE key='MLCloudDatabasePreferredVideoQuality';"
        "SELECT 1 FROM item JOIN item_store USING(item_pid) "
        "WHERE in_my_library AND cloud_status=0 LIMIT 1;",NULL,NULL,NULL);
    if (!rc) rc=sqlite3_exec(db,"COMMIT",NULL,NULL,NULL);
    if (rc) sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
    return rc;
}

/* Проверки относятся и к пустому журналу, который iOS могла создать
 * до запуска пробы. Отказ не мешает проверке звука. */
static int s68Media(const char *volume,uid_t mobile)
{
    static const char *const part[]={"/mobile","/Media","/iTunes_Control","/iTunes",
                                     "/MediaLibrary.sqlitedb"};
    char path[1024];
    struct stat info;
    if (strlcpy(path,volume,sizeof path)>=sizeof path || lstat(path,&info) || !S_ISDIR(info.st_mode))
        return SQLITE_CANTOPEN;
    dev_t dev=info.st_dev;
    for (unsigned i=0;i<5;++i) {
        if (strlcat(path,part[i],sizeof path)>=sizeof path) return SQLITE_CANTOPEN;
        if (lstat(path,&info)) {
            if (errno!=ENOENT || i<2) return SQLITE_CANTOPEN;
            if (i<4) {
                if (mkdir(path,0755) && errno!=EEXIST) return SQLITE_CANTOPEN;
            } else {
                int fd=open(path,O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW,0644);
                if (fd<0) return SQLITE_CANTOPEN;
                if (close(fd)) return SQLITE_IOERR;
            }
            if (lstat(path,&info)) return SQLITE_CANTOPEN;
        }
        if (info.st_dev!=dev || info.st_uid!=mobile || (info.st_mode & 0002) ||
            (i<4 ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode) || info.st_nlink!=1))
            return SQLITE_PERM;
    }
    if (info.st_size>65536) return SQLITE_NOTFOUND;
    static const char *const ends[]={"-wal","-shm","-journal"};
    for (unsigned j=0;j<3;++j) {
        char next[1040];
        struct stat aux;
        snprintf(next,sizeof next,"%s%s",path,ends[j]);
        if (!lstat(next,&aux)) {
            if (!S_ISREG(aux.st_mode) || aux.st_nlink!=1 || aux.st_dev!=dev ||
                aux.st_uid!=mobile || (aux.st_mode & 0002)) return SQLITE_PERM;
        } else if (errno!=ENOENT) return SQLITE_CANTOPEN;
    }
    sqlite3 *db=NULL;
    int rc=sqlite3_open_v2(path,&db,SQLITE_OPEN_READWRITE,NULL);
    if (!rc) {
        struct stat check;
        if (lstat(path,&check) || check.st_dev!=dev || check.st_ino!=info.st_ino ||
            check.st_nlink!=1 || sqlite3_db_readonly(db,"main")!=0) rc=SQLITE_READONLY;
        else rc=s68Seed(db);
    }
    int end=sqlite3_close(db);
    return rc ? rc : end;
}
