/* Методы из PHPhotoLibrary.h и CNContactStore.h (iOS 12).
 * Только штатный ответ самого приложения. Эта проверка не запрашивает
 * разрешение, не создаёт медиатеку и не открывает адресную книгу. */
@protocol S70Authorization
+ (NSInteger)authorizationStatus;
+ (NSInteger)authorizationStatusForEntityType:(NSInteger)type;
@end

static unsigned s70AccessTarget(const char *name)
{
    if (!name) return 0;
    if (!strcmp(name,"Contacts")) return 1;
    if (!strcmp(name,"MobileSlideShow")) return 2;
    if (!strcmp(name,"PhotosWidget")) return 3;
    return 0;
}

static unsigned s70AccessRead(unsigned target,Class<S70Authorization> api)
{
    if (!api || !target || target>3) return 4;
    @try {
        NSInteger code;
        if (target==1) {
            if (!S48_CHECK(api,authorizationStatusForEntityType:,"q24@0:8q16")) return 5;
            code=[api authorizationStatusForEntityType:0];
        } else {
            if (!S48_CHECK(api,authorizationStatus,"q16@0:8")) return 5;
            code=[api authorizationStatus];
        }
        return code>=0 && code<=3 ? (unsigned)code : 6;
    } @catch (__unused NSException *ignored) { return 7; }
}
static void s70AccessObserve(void)
{
    unsigned target=s70AccessTarget(getprogname());
    if (!target) return;
    char line[56];
    snprintf(line,sizeof line,"V70 access app=%u begin",target);
    kernelLog(line);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool {
            Class api=objc_lookUpClass(target==1 ? "CNContactStore" : "PHPhotoLibrary");
            unsigned state=s70AccessRead(target,(Class<S70Authorization>)api);
            char result[56];
            snprintf(result,sizeof result,"V70 access app=%u state=%u",target,state);
            kernelLog(result);
        }
    });
}
