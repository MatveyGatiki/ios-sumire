/* SpringBoard 16H81. No launch proxy or status is manufactured for a
 * missing executable. The stock leaf asks this source only for artwork
 * and text. All sources are confined to the disposable audio profile. */
@protocol S62UI <NSObject>
+ (id)sharedInstanceIfExists;
+ (id)applicationProxyForIdentifier:(id)identifier;
- (BOOL)isInstalled;
- (BOOL)isPlaceholder;
- (BOOL)isLaunchProhibited;
- (id)dataContainerURL;
- (id)bundleURL;
- (id)model;
- (BOOL)isEditing;
- (BOOL)hasRestrictedEnforcedLayout;
- (BOOL)hasOpenFolder;
- (BOOL)hasAnimatingFolder;
- (BOOL)isIconDragging;
- (BOOL)isRootFolderScrolling;
- (id)rootFolder;
- (id)indexPathForIcon:(id)icon;
- (void)removeIcon:(id)icon options:(NSUInteger)options folderRef:(id *)ref;
- (BOOL)allowsSaving;
- (void)setAllowsSaving:(BOOL)flag;
- (id)leafIconForIdentifier:(id)key;
- (id)applicationIconForBundleIdentifier:(id)key;
- (id)downloadingIconForBundleIdentifier:(id)key;
- (id)initWithLeafIdentifier:(id)key applicationBundleID:(id)app;
- (void)addIconDataSource:(id)source;
- (id)activeDataSource;
- (void)addIcon:(id)icon;
- (void)removeIcon:(id)icon;
- (BOOL)isIconVisible:(id)icon;
- (void)addNewIconToDesignatedLocation:(id)icon animate:(BOOL)animate scrollToList:(BOOL)scroll saveIconState:(BOOL)save;
@end

@protocol S62Art <NSObject>
+ (id)imageWithContentsOfFile:(id)path;
+ (id)imageWithCGImage:(CGImageRef)image scale:(CGFloat)scale orientation:(NSInteger)orientation;
+ (id)iconImageWithDate:(id)date calendar:(id)calendar format:(int)format;
- (id)_applicationIconImageForFormat:(int)format precomposed:(BOOL)precomposed;
- (id)initWithURL:(id)url error:(NSError **)error;
- (id)iconImageWithName:(id)name scaleFactor:(double)scale deviceIdiom:(NSInteger)idiom
    deviceSubtype:(NSUInteger)subtype displayGamut:(NSInteger)gamut layoutDirection:(NSInteger)direction
    sizeClassHorizontal:(NSInteger)h sizeClassVertical:(NSInteger)v desiredSize:(CGSize)size;
- (CGImageRef)image;
@end

@interface SumireHomeSource : NSObject {
@public
    NSString *_name;
    id<S62Art> _art;
}
@end
@implementation SumireHomeSource
- (id)iconDisplayName:(id)icon forLocation:(NSInteger)location { return _name; }
- (id)localizedProductName { return _name; }
- (NSUInteger)iconPriority:(id)icon { return 1; }
/* NO here means cache cleaning in 16H81. Handle the tap locally. */
- (BOOL)iconAllowsLaunch:(id)icon { return YES; }
- (BOOL)icon:(id)icon launchFromLocation:(NSInteger)where context:(id)context activationSettings:(id)settings actions:(id)actions { return YES; }
- (BOOL)iconSupportsUninstall:(id)icon { return NO; }
- (BOOL)iconCompleteUninstall:(id)icon { return NO; }
- (BOOL)iconCanTightenLabel:(id)icon { return YES; }
- (BOOL)iconCanEllipsizeLabel:(id)icon { return YES; }
- (NSInteger)iconProgressState:(id)icon { return 0; }
- (double)iconProgressPercent:(id)icon { return 0; }
- (BOOL)iconProgressIsPaused:(id)icon { return NO; }
- (NSInteger)iconAccessoryType:(id)icon { return 0; }
- (NSInteger)iconLabelAccessoryType:(id)icon { return 0; }
- (id)iconBadgeNumberOrString:(id)icon { return nil; }
- (id)iconFormattedAccessoryString:(id)icon { return nil; }
- (id)icon:(id)icon imageWithFormat:(int)fmt
{
    @try {
        if (!_art) {
            Class<S62Art> c=(Class<S62Art>)objc_getClass("CUIKCalendarApplicationIcon");
            if (S48_CHECK(c,iconImageWithDate:calendar:format:,"@36@0:8@16@24i32"))
                return [c iconImageWithDate:[NSDate date] calendar:[NSCalendar currentCalendar] format:fmt];
        } else if (S48_CHECK(_art,_applicationIconImageForFormat:precomposed:,"@24@0:8i16B20")) {
            return [_art _applicationIconImageForFormat:fmt precomposed:YES] ?: _art;
        }
    } @catch (__unused NSException *e) {}
    return _art;
}
- (id)icon:(id)icon defaultImageWithFormat:(int)fmt { return [self icon:icon imageWithFormat:fmt]; }
@end

static id s62_art(NSBundle *bundle)
{
    Class<S62Art> ui=(Class<S62Art>)objc_getClass("UIImage");
    id png=[ui imageWithContentsOfFile:[bundle.bundlePath stringByAppendingPathComponent:@"AppIcon60x60@2x.png"]];
    if (png) return png;
    NSString *name=bundle.infoDictionary[@"CFBundleIcons"][@"CFBundlePrimaryIcon"][@"CFBundleIconName"];
    id<S62Art> cat=[NSClassFromString(@"CUICatalog") alloc];
    if (!name || !S48_CHECK(cat,initWithURL:error:,"@32@0:8@16^@24")) return nil;
    cat=[cat initWithURL:[bundle.bundleURL URLByAppendingPathComponent:@"Assets.car"] error:NULL];
    if (!S48_CHECK(cat,iconImageWithName:scaleFactor:deviceIdiom:deviceSubtype:displayGamut:layoutDirection:sizeClassHorizontal:sizeClassVertical:desiredSize:,
        "@96@0:8@16d24q32Q40q48q56q64q72{CGSize=dd}80")) return nil;
    BOOL rtl=[NSLocale characterDirectionForLanguage:NSLocale.preferredLanguages.firstObject]==NSLocaleLanguageDirectionRightToLeft;
    for (int pass=0;pass<=1;++pass) {
        id<S62Art> rend=[cat iconImageWithName:name scaleFactor:3 deviceIdiom:1 deviceSubtype:0
            displayGamut:0 layoutDirection:pass ? 0 : (rtl ? 2 : 1) sizeClassHorizontal:0
            sizeClassVertical:0 desiredSize:CGSizeMake(60,60)];
        if (S48_CHECK(rend,image,"^{CGImage=}16@0:8")) {
            CGImageRef ref=[rend image];
            if (ref && CGImageGetWidth(ref)==180 && CGImageGetHeight(ref)==180)
                return [ui imageWithCGImage:ref scale:3 orientation:0];
        }
    }
    return nil;
}
/* Read only the registration flags of three specific stock applications.
 * The container is never opened. No URLs or user data are logged. */
static void s62_registration(void)
{
    Class<S62UI> c=(Class<S62UI>)objc_getClass("LSApplicationProxy");
    if (!S48_CHECK(c,applicationProxyForIdentifier:,"@24@0:8@16")) {
        kernelLog("V62 registration unavailable");
        return;
    }
    unsigned n=0;
    for (NSString *key in @[@"com.apple.mobileslideshow",@"com.apple.Preferences",@"com.apple.camera"]) {
        @try {
            id<S62UI> p=[c applicationProxyForIdentifier:key];
            BOOL abi=S48_CHECK(p,isInstalled,"B16@0:8") && S48_CHECK(p,isPlaceholder,"B16@0:8") &&
                S48_CHECK(p,isLaunchProhibited,"B16@0:8") && S48_CHECK(p,bundleURL,"@16@0:8") &&
                S48_CHECK(p,dataContainerURL,"@16@0:8");
            char msg[120];
            snprintf(msg,sizeof msg,"V62 registration app=%u found=%u abi=%u installed=%u placeholder=%u prohibited=%u bundle=%u container=%u",
                n,p!=nil,abi,abi && [p isInstalled],abi && [p isPlaceholder],abi && [p isLaunchProhibited],
                abi && [p bundleURL]!=nil,abi && [p dataContainerURL]!=nil);
            kernelLog(msg);
        } @catch (__unused NSException *e) { kernelLog("V62 registration exception"); }
        ++n;
    }
}

static BOOL s62_ready(id<S62UI> ui,id<S62UI> model,id<S62UI> root)
{
    return S48_CHECK(ui,addNewIconToDesignatedLocation:animate:scrollToList:saveIconState:,"v36@0:8@16B24B28B32") &&
        S48_CHECK(ui,removeIcon:options:folderRef:,"v40@0:8@16Q24^@32") &&
        S48_CHECK(model,leafIconForIdentifier:,"@24@0:8@16") &&
        S48_CHECK(model,applicationIconForBundleIdentifier:,"@24@0:8@16") &&
        S48_CHECK(model,downloadingIconForBundleIdentifier:,"@24@0:8@16") &&
        S48_CHECK(model,addIcon:,"v24@0:8@16") &&
        S48_CHECK(model,removeIcon:,"v24@0:8@16") &&
        S48_CHECK(model,isIconVisible:,"B24@0:8@16") &&
        S48_CHECK(model,allowsSaving,"B16@0:8") &&
        S48_CHECK(model,setAllowsSaving:,"v20@0:8B16") &&
        S48_CHECK(root,indexPathForIcon:,"@24@0:8@16");
}

/* One transaction per icon. SpringBoard uses DesiredIconState to choose
 * dock, page and folder. Leave installed and in-flight icons alone. */
static unsigned s62_insert(NSString *name,id<S62UI> ui,id<S62UI> model,id<S62UI> root)
{
    NSString *path=[NSString stringWithFormat:@"/System/Library/AppPlaceholders/%@.app",name];
    NSBundle *b=[NSBundle bundleWithPath:path];
    NSString *key=b.bundleIdentifier;
    if (![key hasPrefix:@"com.apple."]) return 2;
    if ([model leafIconForIdentifier:key] || [model applicationIconForBundleIdentifier:key] ||
        [model downloadingIconForBundleIdentifier:key]) return 1;
    SumireHomeSource *source=[SumireHomeSource new];
    source->_name=[b objectForInfoDictionaryKey:@"CFBundleDisplayName"] ?: [b objectForInfoDictionaryKey:@"CFBundleName"];
    if (![source->_name length]) return 2;
    if ([key isEqual:@"com.apple.mobilecal"]) {
        if (!S48_CHECK(NSClassFromString(@"CUIKCalendarApplicationIcon"),iconImageWithDate:calendar:format:,"@36@0:8@16@24i32"))
            return 3;
    } else {
        source->_art=s62_art(b);
        if (!source->_art) return 3;
    }
    id<S62UI> item=[NSClassFromString(@"SBLeafIcon") alloc];
    if (!S48_CHECK(item,initWithLeafIdentifier:applicationBundleID:,"@32@0:8@16@24")) return 4;
    item=[item initWithLeafIdentifier:key applicationBundleID:key];
    if (!S48_CHECK(item,addIconDataSource:,"v24@0:8@16") ||
        !S48_CHECK(item,activeDataSource,"@16@0:8")) return 4;
    [item addIconDataSource:source];
    if ([item activeDataSource]!=source || ![model isIconVisible:item]) return 4;
    BOOL saved=[model allowsSaving],placed=NO;
    @try {
        [model setAllowsSaving:NO];
        [model addIcon:item];
        if ([model leafIconForIdentifier:key]==item) {
            if (![root indexPathForIcon:item])
                [ui addNewIconToDesignatedLocation:item animate:NO scrollToList:NO saveIconState:NO];
            placed=[root indexPathForIcon:item]!=nil;
        }
    } @finally {
        @try {
            if (!placed && [model leafIconForIdentifier:key]==item) {
                if ([root indexPathForIcon:item]) [ui removeIcon:item options:0 folderRef:NULL];
                [model removeIcon:item];
            }
        } @finally { [model setAllowsSaving:saved]; }
    }
    return placed ? 0 : 5;
}

/* The main queue owns cursor and the icon model. On screen blank it
 * hands one pending wakeup to the existing volume poller. */
static unsigned s64_parked;

static void s62_home(unsigned resumed)
{
    static unsigned cursor,stats[6];
    @autoreleasepool {
        @try {
            uint64_t state[4];
            if (getuid()!=501 || geteuid()!=501 || !s48_read(state)) return;
            if (!resumed) {
                kernelLog("V64 home begin");
                dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
                    @autoreleasepool { s62_registration(); }
                });
            }
            if (state[3]) {
                kernelLog("V64 home asleep");
                __atomic_store_n(&s64_parked,1u,__ATOMIC_RELEASE);
                return;
            }
            Class<S62UI> cls=(Class<S62UI>)objc_getClass("SBIconController");
            id<S62UI> ui=[cls sharedInstanceIfExists],model=[ui model],root=[model rootFolder];
            id<S49Center> sb=[(Class<S49Center>)objc_getClass("SpringBoard") sharedApplication];
            id<S49Center> lock=[(Class<S49Center>)objc_getClass("SBLockScreenManager") sharedInstance];
            BOOL active=root && lock && ![lock isUILocked] && [sb isShowingHomescreen] &&
                ![ui isEditing] && ![ui hasOpenFolder] && ![ui hasAnimatingFolder] &&
                ![ui isIconDragging] && ![ui isRootFolderScrolling];
            if (active) {
                if ([ui hasRestrictedEnforcedLayout] || !s62_ready(ui,model,root)) {
                    kernelLog("V64 home unavailable");
                    return;
                }
                NSArray *names=[@"Music FaceTime MobileCal MobileMail Maps Weather MobileNotes Reminders Stocks News AppleTV MobileStore Books Home Tips Podcasts FindMyFriends Contacts Files Bridge VoiceMemos Compass Calculator Fitness" componentsSeparatedByString:@" "];
                NSString *name=names[cursor++];
                unsigned status=s62_insert(name,ui,model,root);
                ++stats[status];
                if (status>1) {
                    char msg[70];
                    snprintf(msg,sizeof msg,"V64 home slot=%u status=%u",cursor,status);
                    kernelLog(msg);
                }
                if (cursor==names.count) {
                    char msg[120];
                    snprintf(msg,sizeof msg,"V64 home placed=%u existing=%u missing=%u artwork=%u refused=%u rollback=%u",
                        stats[0],stats[1],stats[2],stats[3],stats[4],stats[5]);
                    kernelLog(msg);
                    return;
                }
            }
            unsigned ms=active ? 75 : 500;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW,ms*NSEC_PER_MSEC),
                dispatch_get_main_queue(),^{ s62_home(1); });
        } @catch (__unused NSException *e) {
            char msg[70];
            snprintf(msg,sizeof msg,"V64 home exception=%u",cursor);
            kernelLog(msg);
        }
    }
}

static void s64_homeWake(void)
{
    if (__atomic_load_n(&s64_parked,__ATOMIC_ACQUIRE) &&
        __atomic_exchange_n(&s64_parked,0u,__ATOMIC_ACQ_REL)) {
        dispatch_async(dispatch_get_main_queue(),^{
            kernelLog("V64 home awake");
            s62_home(1);
        });
    }
}
