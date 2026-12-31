/* SpringBoard 16H81. Reuse native application icons before consulting
 * AppPlaceholders. All changes are confined to the disposable profile. */
@protocol S62UI <NSObject>
+ (id)sharedInstanceIfExists;
+ (id)defaultWorkspace;
- (BOOL)registerApplication:(NSURL *)url;
- (BOOL)openApplicationWithBundleID:(NSString *)key;
- (id)applicationWithBundleIdentifier:(NSString *)key;
- (id)initWithApplication:(id)application;
- (id)bundleIdentifier;
- (id)application;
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

/* Only the verified original bundles from the temporary /Applications
 * overlay may be submitted to the system registrar. Never replace an
 * installed package or a pending installation at another URL. */
static id<S62UI> s66_proxy(NSString *key)
{
    Class<S62UI> c=(Class<S62UI>)objc_getClass("LSApplicationProxy");
    if (!S48_CHECK(c,applicationProxyForIdentifier:,"@24@0:8@16")) return nil;
    id<S62UI> p=[c applicationProxyForIdentifier:key];
    if (!S48_CHECK(p,isInstalled,"B16@0:8") || !S48_CHECK(p,isPlaceholder,"B16@0:8") ||
        !S48_CHECK(p,isLaunchProhibited,"B16@0:8") || !S48_CHECK(p,bundleURL,"@16@0:8")) return nil;
    return p;
}
static id<S62UI> s66_workspace(void)
{
    Class<S62UI> c=(Class<S62UI>)objc_getClass("LSApplicationWorkspace");
    return S48_CHECK(c,defaultWorkspace,"@16@0:8") ? [c defaultWorkspace] : nil;
}
static BOOL s66_ready(id<S62UI> p,NSString *path)
{
    return [p isInstalled] && ![p isPlaceholder] && ![p isLaunchProhibited] &&
        [[(NSURL *)[p bundleURL] path] isEqual:path];
}
static NSString *s66_path(NSString *name)
{
    return [NSString stringWithFormat:@"/Applications/%@.app",name];
}
static void s66_register(void)
{
    NSArray *names=@[@"Calculator",@"Contacts",@"Stocks"];
    NSArray *keys=@[@"com.apple.calculator",@"com.apple.MobileAddressBook",@"com.apple.stocks"];
    for (unsigned i=0;i<names.count;i++) {
        unsigned stage=0;
        @try {
            NSString *path=s66_path(names[i]),*key=keys[i];
            NSBundle *b=[NSBundle bundleWithPath:path];
            if ([b.bundleIdentifier isEqual:key] && [b.bundlePath isEqual:path] &&
                [b.executablePath.stringByDeletingLastPathComponent isEqual:path] &&
                [[NSFileManager defaultManager] isExecutableFileAtPath:b.executablePath]) {
                id<S62UI> p=s66_proxy(key);
                if (s66_ready(p,path)) stage=1;
                else if ([p isInstalled] || [p isPlaceholder] || [p isLaunchProhibited] ||
                         ([p bundleURL] && ![[(NSURL *)[p bundleURL] path] isEqual:path])) stage=2;
                else {
                    id<S62UI> work=s66_workspace();
                    if (!S48_CHECK(work,registerApplication:,"B24@0:8@16")) stage=3;
                    else stage=[work registerApplication:b.bundleURL] ? 4 : 5;
                }
            }
        } @catch (__unused NSException *e) { stage=6; }
        char msg[64];
        snprintf(msg,sizeof msg,"V66 stock app=%u stage=%u",i,stage);
        kernelLog(msg);
    }
}

@interface SumireHomeSource : NSObject {
@public
    NSString *_name,*_key,*_path;
    id<S62Art> _art;
}
@end
@implementation SumireHomeSource
- (id)iconDisplayName:(id)icon forLocation:(NSInteger)location { return _name; }
- (id)localizedProductName { return _name; }
- (NSUInteger)iconPriority:(id)icon { return 1; }
/* NO here means cache cleaning in 16H81. Tap handling checks LaunchServices. */
- (BOOL)iconAllowsLaunch:(id)icon { return YES; }
- (BOOL)icon:(id)icon launchFromLocation:(NSInteger)where context:(id)context activationSettings:(id)settings actions:(id)actions
{
    @try {
        if (!_key || !s66_ready(s66_proxy(_key),_path)) return NO;
        id<S62UI> work=s66_workspace();
        BOOL accepted=S48_CHECK(work,openApplicationWithBundleID:,"B24@0:8@16") &&
            [work openApplicationWithBundleID:_key];
        kernelLog(accepted ? "V66 stock open accepted" : "V66 stock open refused");
        return accepted;
    } @catch (__unused NSException *e) { return NO; }
}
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
/* Read only the registration flags of selected stock applications.
 * The container is never opened. No URLs or user data are logged. */
static void s62_registration(void)
{
    Class<S62UI> c=(Class<S62UI>)objc_getClass("LSApplicationProxy");
    if (!S48_CHECK(c,applicationProxyForIdentifier:,"@24@0:8@16")) {
        kernelLog("V62 registration unavailable");
        return;
    }
    unsigned n=0;
    for (NSString *key in @[@"com.apple.mobileslideshow",@"com.apple.Preferences",@"com.apple.camera",@"com.apple.calculator",@"com.apple.MobileAddressBook",@"com.apple.stocks"]) {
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

static unsigned s66_place(NSString *key,id<S62UI> item,id<S62UI> ui,id<S62UI> model,id<S62UI> root,BOOL add)
{
    BOOL saved=[model allowsSaving],placed=NO;
    @try {
        [model setAllowsSaving:NO];
        if (add) [model addIcon:item];
        if ([model leafIconForIdentifier:key]==item) {
            if (![root indexPathForIcon:item])
                [ui addNewIconToDesignatedLocation:item animate:NO scrollToList:NO saveIconState:NO];
            placed=[root indexPathForIcon:item]!=nil;
        }
    } @finally {
        @try {
            if (add && !placed && [model leafIconForIdentifier:key]==item) {
                if ([root indexPathForIcon:item]) [ui removeIcon:item options:0 folderRef:NULL];
                [model removeIcon:item];
            }
        } @finally { [model setAllowsSaving:saved]; }
    }
    return placed ? 0 : 5;
}

static unsigned s66_native(NSString *key,id<S62UI> ui,id<S62UI> model,id<S62UI> root)
{
    if ([model downloadingIconForBundleIdentifier:key]) return 1;
    id<S62UI> item=[model applicationIconForBundleIdentifier:key];
    id<S62UI> leaf=[model leafIconForIdentifier:key];
    if (leaf && leaf!=item) return 1;
    if (item && [root indexPathForIcon:item]) return 1;
    BOOL add=item==nil;
    if (add) {
        Class<S62UI> cls=(Class<S62UI>)objc_getClass("SBApplicationController");
        if (!S48_CHECK(cls,sharedInstanceIfExists,"@16@0:8")) return 4;
        id<S62UI> controller=[cls sharedInstanceIfExists];
        if (!S48_CHECK(controller,applicationWithBundleIdentifier:,"@24@0:8@16")) return 4;
        id<S62UI> app=[controller applicationWithBundleIdentifier:key];
        if (!S48_CHECK(app,bundleIdentifier,"@16@0:8") || ![[app bundleIdentifier] isEqual:key]) return 4;
        item=[NSClassFromString(@"SBApplicationIcon") alloc];
        if (!S48_CHECK(item,initWithApplication:,"@24@0:8@16")) return 4;
        item=[item initWithApplication:app];
        if (!S48_CHECK(item,application,"@16@0:8") || [item application]!=app) return 4;
    }
    if (![model isIconVisible:item]) return 4;
    return s66_place(key,item,ui,model,root,add);
}

/* One transaction per icon. SpringBoard uses DesiredIconState to choose
 * dock, page and folder. Leave installed and in-flight icons alone. */
static unsigned s62_insert(NSString *name,id<S62UI> ui,id<S62UI> model,id<S62UI> root)
{
    NSString *path=[NSString stringWithFormat:@"/System/Library/AppPlaceholders/%@.app",name];
    NSBundle *b=[NSBundle bundleWithPath:path];
    NSString *key=b.bundleIdentifier;
    if (![key hasPrefix:@"com.apple."]) return 2;
    NSString *full=s66_path(name);
    BOOL installed=s66_ready(s66_proxy(key),full);
    if (installed) {
        unsigned native=s66_native(key,ui,model,root);
        char msg[64];
        snprintf(msg,sizeof msg,"V66 stock native=%u",native);
        kernelLog(msg);
        if (native!=4 || [model leafIconForIdentifier:key]) return native;
    }
    if ([model leafIconForIdentifier:key] || [model applicationIconForBundleIdentifier:key] ||
        [model downloadingIconForBundleIdentifier:key]) return 1;
    SumireHomeSource *source=[SumireHomeSource new];
    source->_key=key;
    source->_path=full;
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
    return s66_place(key,item,ui,model,root,YES);
}

/* The main queue owns cursor and the icon model. On screen blank it
 * hands one pending wakeup to the existing volume poller. */
static unsigned s64_parked;

static void s62_home(unsigned resumed)
{
    static unsigned cursor,stats[6],registered;
    @autoreleasepool {
        @try {
            uint64_t state[4];
            if (getuid()!=501 || geteuid()!=501 || !s48_read(state)) return;
            if (!resumed) {
                kernelLog("V66 home begin");
            }
            if (state[3]) {
                kernelLog("V66 home asleep");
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
                    kernelLog("V66 home unavailable");
                    return;
                }
                if (!registered) {
                    registered=1;
                    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
                        @autoreleasepool {
                            @try { s66_register(); s62_registration(); }
                            @catch (__unused NSException *e) { kernelLog("V66 stock exception"); }
                        }
                        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,450*NSEC_PER_MSEC),
                            dispatch_get_main_queue(),^{ s62_home(1); });
                    });
                    return;
                }
                if (!cursor) {
                    unsigned camera=s66_native(@"com.apple.camera",ui,model,root);
                    char msg[64];
                    snprintf(msg,sizeof msg,"V66 stock camera=%u",camera);
                    kernelLog(msg);
                }
                NSArray *names=[@"Music FaceTime MobileCal MobileMail Maps Weather MobileNotes Reminders Stocks News AppleTV MobileStore Books Home Tips Podcasts FindMyFriends Contacts Files Bridge VoiceMemos Compass Calculator Fitness" componentsSeparatedByString:@" "];
                NSString *name=names[cursor++];
                unsigned status=s62_insert(name,ui,model,root);
                ++stats[status];
                if (status>1) {
                    char msg[70];
                    snprintf(msg,sizeof msg,"V66 home slot=%u status=%u",cursor,status);
                    kernelLog(msg);
                }
                if (cursor==names.count) {
                    char msg[120];
                    snprintf(msg,sizeof msg,"V66 home placed=%u existing=%u missing=%u artwork=%u refused=%u rollback=%u",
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
            snprintf(msg,sizeof msg,"V66 home exception=%u",cursor);
            kernelLog(msg);
        }
    }
}

static void s64_homeWake(void)
{
    if (__atomic_load_n(&s64_parked,__ATOMIC_ACQUIRE) &&
        __atomic_exchange_n(&s64_parked,0u,__ATOMIC_ACQ_REL)) {
        dispatch_async(dispatch_get_main_queue(),^{
            kernelLog("V66 home awake");
            s62_home(1);
        });
    }
}
