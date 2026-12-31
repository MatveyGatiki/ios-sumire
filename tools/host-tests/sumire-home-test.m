/* Host-only checks of SumireHome. Use real flat iOS bundles read-only.
 * The model and UIKit stand-ins run only on the host. Use the real CoreUI. */
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#include <assert.h>
#include <stdio.h>

static NSString *testVolume;
static unsigned nPng, nCar, nCalendar, problem;
static BOOL s48_ok(id obj,SEL sel,const char *type)
{
    Method m=class_getInstanceMethod(object_getClass(obj),sel);
    const char *t=m ? method_getTypeEncoding(m) : NULL;
    return t && (!strcmp(type,t) || (*type=='B' && *t=='c' && !strcmp(type+1,t+1)));
}
#define S48_CHECK(t,sel,enc) s48_ok((id)(t),@selector(sel),enc)
static void kernelLog(const char *line);
@interface UIImage : NSObject @end
@implementation UIImage
+ (id)imageWithContentsOfFile:(NSString *)path {
    if (problem==7 || ![[NSFileManager defaultManager] fileExistsAtPath:path]) return nil;
    ++nPng;
    return [self new];
}
+ (id)imageWithCGImage:(CGImageRef)image scale:(double)scale orientation:(NSInteger)orientation {
    if (problem==7) return nil;
    assert(image && scale>=2 && orientation==0);
    assert(CGImageGetWidth(image)==180 && CGImageGetHeight(image)==180);
    ++nCar;
    return [self new];
}
- (id)_applicationIconImageForFormat:(int)format precomposed:(_Bool)flag {assert(flag); return self;}
@end
@interface CUIKCalendarApplicationIcon : NSObject @end
@implementation CUIKCalendarApplicationIcon
+ (id)iconImageWithDate:(id)d calendar:(id)c format:(int)fmt {
    assert(d && c);
    ++nCalendar;
    return [UIImage new];
}
@end
@interface SBLeafIcon : NSObject
@property (copy) NSString *key;
@property (strong) id activeDataSource;
@end
@implementation SBLeafIcon
- (id)initWithLeafIdentifier:(id)key applicationBundleID:(id)app {
    assert([key isEqual:app]);
    if ((self=[super init])) self.key=key;
    return self;
}
- (void)addIconDataSource:(id)source { if (problem!=4) self.activeDataSource=source; }
@end
/* Host doubles never invoke the Mac application registry. */
static NSMutableDictionary *stockProxies;
static unsigned unavailable,opens,nativeIcons,expectedCount,lateMode,pendingCatalog;
static NSArray *testNames;
static BOOL forbidLaunch,useNative;
@interface SumireTestProxy : NSObject
@property (copy) NSString *bundleIdentifier;
@property (strong) NSURL *bundleURL;
@property _Bool isPlaceholder;
@end
@implementation SumireTestProxy
+ (id)applicationProxyForIdentifier:(NSString *)key {return stockProxies[key] ?: [self new];}
- (BOOL)isInstalled {return self.bundleURL!=nil;}
- (BOOL)isLaunchProhibited {return forbidLaunch;}
- (id)dataContainerURL {return nil;}
@end
@interface SumireTestWorkspace : NSObject @end
@implementation SumireTestWorkspace
+ (id)defaultWorkspace {return [self new];}
+ (void)loadTestCatalog {
    for (NSString *name in testNames) {
        NSString *dir=[testVolume stringByAppendingPathComponent:@"Applications"];
        NSBundle *bundle=[NSBundle bundleWithPath:[dir stringByAppendingPathComponent:[name stringByAppendingString:@".app"]]];
        if (!bundle) continue;
        assert([bundle.bundlePath hasPrefix:[dir stringByAppendingString:@"/"]]);
        if (stockProxies[bundle.bundleIdentifier]) continue;
        SumireTestProxy *p=[SumireTestProxy new];
        p.bundleURL=bundle.bundleURL;
        p.bundleIdentifier=bundle.bundleIdentifier;
        assert(p.bundleIdentifier);
        stockProxies[p.bundleIdentifier]=p;
    }
}
- (BOOL)openApplicationWithBundleID:(NSString *)key {
    assert(!forbidLaunch && ![stockProxies[key] isPlaceholder] && stockProxies[key]);
    assert([key isEqual:@"com.apple.calculator"]);
    opens++;
    return YES;
}
@end
@interface SBApplicationController : NSObject @end
@implementation SBApplicationController
+ (id)sharedInstanceIfExists {return useNative ? [self new] : nil;}
- (id)applicationWithBundleIdentifier:(id)key {return stockProxies[key];}
@end
@interface SBApplicationIcon : SBLeafIcon
@property (strong) SumireTestProxy *application;
@end
@implementation SBApplicationIcon
- (id)initWithApplication:(SumireTestProxy *)app {
    if ((self=[super initWithLeafIdentifier:app.bundleIdentifier applicationBundleID:app.bundleIdentifier])) {
        self.application=app;
        nativeIcons++;
    }
    return self;
}
@end
/* Drive the actual scheduler with a deterministic one-element main queue.
 * The independent registration probe runs inline in this test. */
@protocol S49Center
+ (id)sharedInstance;
+ (id)sharedApplication;
- (BOOL)isUILocked;
- (BOOL)isShowingHomescreen;
@end
static BOOL blank,locked,away,editing,dragging,scrolling,folder,animating;
static unsigned starts,asleep,awake,finished;
static void kernelLog(const char *line) {
    assert(strlen(line)<127);
    unavailable+=!strcmp(line,"V71 stock open unavailable");
    pendingCatalog+=!strcmp(line,"V71 stock pending");
    starts+=!strcmp(line,"V71 home begin");
    asleep+=!strcmp(line,"V71 home asleep");
    awake+=!strcmp(line,"V71 home awake");
    finished+=!strcmp(line,"V71 home placed=24 existing=0 missing=0 artwork=0 refused=0 rollback=0");
}
static void (^scheduled)(void),(^delayedWorker)(void);
static int s48_read(uint64_t pair[4]) {pair[3]=blank; return 1;}
static void scheduleTestBlock(dispatch_queue_t q,dispatch_block_t task) {
    if (q!=dispatch_get_main_queue()) {
        if (lateMode) { assert(!delayedWorker); delayedWorker=[task copy]; }
        else task();
        return;
    }
    assert(!scheduled);
    scheduled=[task copy];
}
static void advanceTest(void) {
    assert(scheduled);
    dispatch_block_t pending=scheduled;
    scheduled=nil;
    pending();
}
#define getuid() 501
#define geteuid() 501
#define dispatch_async(q,...) scheduleTestBlock(q,__VA_ARGS__)
#define dispatch_after(t,q,...) ((void)(t),scheduleTestBlock(q,__VA_ARGS__))
static unsigned probeCount;
static void s71AfterUnlock(void) {
    assert(!locked && !blank && !away && !editing && !dragging && !scrolling && !folder && !animating);
    assert(!probeCount++);
}
#include "home-host.inc"
#undef dispatch_after
#undef dispatch_async
#undef getuid
#undef geteuid
@interface SumireTestBoard : NSObject
@property (strong) NSMutableDictionary *items;
@property (strong) NSMutableSet *placed;
@property _Bool allowsSaving;
@end
@implementation SumireTestBoard
- (id)model {return self;}
- (id)rootFolder {return self;}
- (BOOL)isUILocked {return locked;}
- (BOOL)isShowingHomescreen {return !away;}
- (BOOL)isEditing {return editing;}
- (BOOL)hasOpenFolder {return folder;}
- (BOOL)hasAnimatingFolder {return animating;}
- (BOOL)isIconDragging {return dragging;}
- (BOOL)isRootFolderScrolling {return scrolling;}
- (BOOL)hasRestrictedEnforcedLayout {return NO;}
- (id)leafIconForIdentifier:(id)key {return _items[key];}
- (id)applicationIconForBundleIdentifier:(id)key {return problem==1 ? self : nil;}
- (id)downloadingIconForBundleIdentifier:(id)key {return problem==2 ? self : nil;}
- (BOOL)isIconVisible:(id)icon {return problem!=3;}
- (void)addIcon:(SBLeafIcon *)icon {
    assert(!_allowsSaving && !_items[icon.key]);
    _items[icon.key]=icon;
    if (problem==8) [_placed addObject:icon];
}
- (void)removeIcon:(SBLeafIcon *)icon {
    assert(!_allowsSaving && _items[icon.key]==icon);
    [_items removeObjectForKey:icon.key];
}
- (id)indexPathForIcon:(id)icon {return [_placed containsObject:icon] ? self : nil;}
- (void)removeIcon:(id)icon options:(NSUInteger)n folderRef:(id *)ref {[_placed removeObject:icon];}
- (void)addNewIconToDesignatedLocation:(id)icon animate:(_Bool)a scrollToList:(_Bool)s saveIconState:(_Bool)save {
    assert(!_allowsSaving && !a && !s && !save && ![_placed containsObject:icon]);
    if (problem!=5) [_placed addObject:icon];
    if (problem==6) [NSException raise:@"placement" format:@"simulated rejection"];
}
@end
static SumireTestBoard *boardUnderTest;
@interface SBIconController : NSObject @end
@implementation SBIconController
+ (id)sharedInstanceIfExists {return boardUnderTest;}
@end
@interface SpringBoard : NSObject @end
@implementation SpringBoard
+ (id)sharedApplication {return boardUnderTest;}
@end
@interface SBLockScreenManager : NSObject @end
@implementation SBLockScreenManager
+ (id)sharedInstance {return boardUnderTest;}
@end
static void testWake(SumireTestBoard *board) {
    boardUnderTest=board;
    [board.items removeAllObjects];
    [board.placed removeAllObjects];
    blank=locked=YES;
    s62_home(0);
    assert(asleep==1 && starts==1 && !scheduled);
    blank=NO;
    for (unsigned n=0;n<40;n++) s64_homeWake();
    for (unsigned n=0;n<900;n++) advanceTest();
    assert(!board.items.count && awake==1 && !probeCount);
    locked=NO;
    BOOL *guards[]={&away,&editing,&dragging,&scrolling,&folder,&animating};
    for (unsigned i=0;i<sizeof(guards)/sizeof(*guards);i++) {
        *guards[i]=YES;
        advanceTest();
        assert(!board.items.count);
        *guards[i]=NO;
    }
    advanceTest();
    assert(!board.items.count);
    if (lateMode) {
        assert(!stockProxies.count && delayedWorker);
        for (unsigned n=0;n<12;n++) advanceTest();
        assert(!board.items.count && !pendingCatalog);
    } else assert(stockProxies.count==expectedCount);
    for (unsigned n=0;n<7;n++) advanceTest();
    assert(board.placed.count==7);
    blank=YES;
    advanceTest();
    assert(!scheduled && asleep==2);
    /* Display blanked again between the wake event and main queue turn. */
    blank=NO;
    s64_homeWake(); s64_homeWake();
    blank=YES;
    advanceTest();
    assert(!scheduled && asleep==3 && board.placed.count==7);
    blank=NO;
    s64_homeWake();
    for (unsigned n=7;n<24;n++) advanceTest();
    s64_homeWake();
    assert(awake==3 && starts==1 && finished==1 && !scheduled && probeCount==1);
    assert(board.items.count==24 && board.placed.count==24 && board.allowsSaving);
    assert(nativeIcons==(lateMode ? 0 : expectedCount) && !opens);
    assert(pendingCatalog==lateMode);
    if (lateMode) {
        [SumireTestWorkspace loadTestCatalog];
        delayedWorker(); delayedWorker=nil;
        assert(!scheduled && stockProxies.count==expectedCount);
        assert(board.items.count==24 && board.placed.count==24);
        puts("slow catalog completed without blocking the home screen or adding duplicates");
        return;
    }
    for (NSString *key in stockProxies) {
        SBApplicationIcon *item=board.items[key];
        assert([item isKindOfClass:[SBApplicationIcon class]] && item.application==stockProxies[key]);
    }
    puts("late unlock 900 polls, six busy states, 3 blank/wake cycles, 24 placed once OK");
}
int main(int argc,const char **argv) {
    @autoreleasepool {
        assert(argc==5);
        expectedCount=atoi(argv[3]); lateMode=atoi(argv[4]);
        assert(expectedCount>=3 && expectedCount<=24 && lateMode<=1);
        assert(dlopen("/System/Library/PrivateFrameworks/CoreUI.framework/CoreUI",RTLD_LAZY|RTLD_LOCAL));
        stockProxies=[NSMutableDictionary dictionary];
        testVolume=[NSString stringWithUTF8String:argv[1]];
        NSArray *names=[[NSString stringWithUTF8String:argv[2]] componentsSeparatedByString:@" "];
        testNames=names;
        assert([s67_names() isEqual:names]);
        assert(names.count==24 && [NSSet setWithArray:names].count==24);
        SumireTestBoard *board=[SumireTestBoard new];
        board.items=[NSMutableDictionary dictionary]; board.placed=[NSMutableSet set];
        id<S62UI> b=(id)board;
        assert(s62_ready(b,b,b));
        for (int writable=0;writable<2;writable++) {
            board.allowsSaving=writable;
            for (problem=1;problem<=7;++problem) {
                @try {
                    unsigned result=s62_insert(@"Calculator",b,b,b);
                    assert(result==((unsigned[]){0,1,1,4,4,5,99,3})[problem]);
                } @catch (NSException *e) {
                    if (problem!=6 || ![e.name isEqual:@"placement"]) @throw;
                }
                assert(!board.items.count && !board.placed.count && board.allowsSaving==writable);
            }
        }
        assert(s62_insert(@"DoesNotExist",b,b,b)==2);
        problem=8;
        assert(s62_insert(@"Calculator",b,b,b)==0 && board.placed.count==1);
        [board.items removeAllObjects]; [board.placed removeAllObjects];
        nPng=nCar=nCalendar=problem=0;
        for (NSString *name in names) {
            unsigned code=s62_insert(name,b,b,b);
            if (code) fprintf(stderr,"stock %s failed %u\n",name.UTF8String,code);
            assert(!code && s62_insert(name,b,b,b)==1 && board.allowsSaving);
        }
        for (SBLeafIcon *icon in board.placed) {
            SumireHomeSource *s=icon.activeDataSource;
            assert([[s localizedProductName] length] && [s icon:icon imageWithFormat:2]);
            assert([s iconAllowsLaunch:icon] && ![s iconSupportsUninstall:icon]);
            assert(![s icon:icon launchFromLocation:0 context:nil activationSettings:nil actions:nil]);
        }
        assert(nPng==20 && nCar==3 && nCalendar==1 && board.items.count==24 && board.placed.count==24);
        printf("stock resources 24, png %u, catalog %u, calendar %u, duplicates 24, fault cases 14, preplaced 1 OK\n",nPng,nCar,nCalendar);
        assert(unavailable==24);
        s68_inventory();
        assert(!stockProxies.count && !opens);
        assert(s67_catalog==0x80000000u);
        s67_catalog=0;
        if (!lateMode) [SumireTestWorkspace loadTestCatalog];
        useNative=YES;
        testWake(board);
        s68_inventory();
        assert(s67_status(@"Calculator")==1 && !s67_status(@"NoSuchPackage"));
        useNative=NO;
        [board.items removeAllObjects]; [board.placed removeAllObjects];
        assert(!s62_insert(@"Calculator",b,b,b) && board.placed.count==1);
        SBLeafIcon *leaf=board.items[@"com.apple.calculator"];
        SumireHomeSource *tap=leaf.activeDataSource;
        assert([tap icon:leaf launchFromLocation:0 context:nil activationSettings:nil actions:nil]);
        forbidLaunch=YES;
        assert(s67_status(@"Calculator")==2);
        assert(![tap icon:leaf launchFromLocation:0 context:nil activationSettings:nil actions:nil]);
        forbidLaunch=NO;
        SumireTestProxy *proxy=stockProxies[leaf.key];
        proxy.isPlaceholder=YES;
        assert(s67_status(@"Calculator")==2);
        assert(![tap icon:leaf launchFromLocation:0 context:nil activationSettings:nil actions:nil]);
        proxy.isPlaceholder=NO;
        proxy.bundleURL=[NSURL fileURLWithPath:@"/not/the/app"];
        assert(s67_status(@"Calculator")==2);
        s68_inventory();
        assert(![tap icon:leaf launchFromLocation:0 context:nil activationSettings:nil actions:nil]);
        assert(opens==1 && unavailable==25 && nativeIcons==(lateMode ? 0 : expectedCount));
        printf("stock bundles %u, registered tap, unavailable logged once, prohibited, placeholder and URL mismatch OK\n",expectedCount);
    }
}
