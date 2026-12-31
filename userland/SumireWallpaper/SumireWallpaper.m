/* Sumire, 16H81. A Settings bundle for the real Wallpaper row. The Apple
 * album list also enumerates private photo data. This module deals only
 * with system-supplied stills and never requests photo access. */
#import "WallpaperABI.h"
#import "SumireDecode.h"
#import <objc/runtime.h>
#include <sys/sysctl.h>
#include <mach/mach.h>

static NSString *const SWDirectory=@"/Library/Wallpaper/iPhone";
static BOOL SWReady(void)
{
    uint32_t mode=0;
    size_t length=sizeof mode;
    return !sysctlbyname("kern.sumire_stills",&mode,&length,NULL,0) &&
           length==sizeof mode && mode==54;
}

/* Numeric counters via the same in-tree diagnostic service as the GPU.
 * Neither the wallpaper ID, path, image nor exception text is logged. */
extern const mach_port_t kIOMasterPortDefault;
extern CFMutableDictionaryRef IOServiceMatching(const char *);
extern mach_port_t IOServiceGetMatchingService(mach_port_t,CFDictionaryRef);
extern kern_return_t IOServiceOpen(mach_port_t,task_port_t,uint32_t,mach_port_t *);
extern kern_return_t IOObjectRelease(mach_port_t);
extern kern_return_t IOConnectCallScalarMethod(mach_port_t,uint32_t,const uint64_t *,uint32_t,uint64_t *,uint32_t *);
static void SWEvent(unsigned event,unsigned count)
{
    static dispatch_once_t once;
    static mach_port_t conn;
    dispatch_once(&once,^{
        mach_port_t s=IOServiceGetMatchingService(kIOMasterPortDefault,IOServiceMatching("OP2GPU"));
        if (s) {
            IOServiceOpen(s,mach_task_self(),0,&conn);
            IOObjectRelease(s);
        }
    });
    if (!conn) return;
    uint64_t words[16]={0};
    snprintf((char *)words,sizeof words,"V54 wallpaper event=%u value=%u",event,count);
    IOConnectCallScalarMethod(conn,0x7c,words,16,NULL,NULL);
}

static BOOL SWMethod(Class cls,SEL sel,const char *types)
{
    Method m=cls ? class_getInstanceMethod(cls,sel) : NULL;
    return m && !strcmp(method_getTypeEncoding(m),types);
}
static NSBundle *SWResources(void)
{
    return [NSBundle bundleWithPath:@"/System/Library/SumireResources/Wallpaper.bundle"];
}
static NSString *SWLabel(NSString *key,NSString *fallback)
{
    NSBundle *ui=[NSBundle bundleWithPath:@"/System/Library/PrivateFrameworks/PhotoLibrary.framework"];
    return [ui localizedStringForKey:key value:fallback table:@"PhotoLibrary"] ?: fallback;
}
static void SWError(UIViewController *host,unsigned code)
{
    SWEvent(80,code);
    if (!host.viewIfLoaded.window || host.presentedViewController) return;
    BOOL ru=[NSLocale.preferredLanguages.firstObject hasPrefix:@"ru"];
    UIAlertController *alert=[UIAlertController alertControllerWithTitle:
        [SWResources() localizedStringForKey:@"WALLPAPER" value:@"Wallpaper" table:@"Wallpaper"]
        message:ru ? @"Не удалось загрузить обои." : @"Unable to load wallpaper."
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
    [host presentViewController:alert animated:YES completion:nil];
}
static UIImage *SWImage(id<SWStill> item,BOOL small)
{
    BOOL colored=NO;
    NSString *path=small ? item.thumbnailImagePath : item.fullsizeImagePath;
    CGImageRef cg=SWDecode(SWDirectory,path,small,&colored);
    if (small && (!cg || !colored) && item.wallpaperID!=400) {
        if (cg) CGImageRelease(cg);
        cg=SWDecode(SWDirectory,item.fullsizeImagePath,YES,&colored);
    }
    SWEvent(small ? 4 : 6,cg ? (colored ? 2 : 1) : 0);
    if (!cg) return nil;
    UIImage *result=[UIImage imageWithCGImage:cg scale:small ? 3 : 1 orientation:UIImageOrientationUp];
    CGImageRelease(cg);
    return result;
}

/* Use the system wallpaper preview directly, without the surrounding
 * PLUIImageViewController that sets up Photos editing and its asset model. */
@interface SumireStillPreview : UIViewController
@property(nonatomic,strong) UIViewController<SWPreview> *preview;
@property(nonatomic) BOOL committing;
@end

@implementation SumireStillPreview
- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor=UIColor.blackColor;
    self.navigationItem.leftBarButtonItem=[[UIBarButtonItem alloc]
        initWithBarButtonSystemItem:UIBarButtonSystemItemCancel target:self action:@selector(cancel)];
    self.navigationItem.rightBarButtonItem=[[UIBarButtonItem alloc]
        initWithTitle:SWLabel(@"SET_WALLPAPER_BUTTON",@"Set") style:UIBarButtonItemStyleDone
        target:self action:@selector(choose)];
    self.navigationItem.rightBarButtonItem.enabled=NO;
    self.title=[SWResources() localizedStringForKey:@"SET_WALLPAPER_TITLE" value:@"Wallpaper Preview" table:@"Wallpaper"];
    UIViewController *child=self.preview;
    if (!child) return;
    [self addChildViewController:child];
    child.view.frame=self.view.bounds;
    child.view.autoresizingMask=UIViewAutoresizingFlexibleWidth|UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:child.view];
    [child didMoveToParentViewController:self];
    self.navigationItem.rightBarButtonItem.enabled=YES;
}
- (void)cancel
{
    if (self.committing) return;
    SWEvent(8,0);
    [self dismissViewControllerAnimated:YES completion:nil];
}
- (void)apply:(NSInteger)locations
{
    if (self.committing || locations<1 || locations>3 || !self.preview.viewIfLoaded.window ||
        self.navigationController.topViewController!=self || !SWReady() ||
        UIApplication.sharedApplication.applicationState!=UIApplicationStateActive) return;
    self.committing=YES;
    self.navigationItem.leftBarButtonItem.enabled=NO;
    self.navigationItem.rightBarButtonItem.enabled=NO;
    SWEvent(10,(unsigned)locations);
    @try {
        [self.preview setWallpaperForLocations:locations];
        /* Returning from a void method is not confirmation of a new image. */
        SWEvent(11,(unsigned)locations);
        [self dismissViewControllerAnimated:YES completion:nil];
    } @catch (__unused NSException *e) {
        self.committing=NO;
        self.navigationItem.leftBarButtonItem.enabled=YES;
        self.navigationItem.rightBarButtonItem.enabled=YES;
        SWError(self,7);
    }
}
- (void)choose
{
    if (self.committing || self.presentedViewController || !self.preview.viewIfLoaded.window) return;
    SWEvent(9,0);
    UIAlertController *sheet=[UIAlertController alertControllerWithTitle:nil message:nil
        preferredStyle:UIAlertControllerStyleActionSheet];
    NSArray *titles=@[SWLabel(@"SET_LOCK_SCREEN",@"Set Lock Screen"),
                      SWLabel(@"SET_HOME_SCREEN",@"Set Home Screen"),SWLabel(@"SET_BOTH",@"Set Both")];
    /* PL selection 2,1,0 is mapped to SBSUI mask 1,2,3 by the 16H81 grid. */
    __weak typeof(self) weakSelf=self;
    for (NSInteger mask=1;mask<=3;++mask)
        [sheet addAction:[UIAlertAction actionWithTitle:titles[mask-1] style:UIAlertActionStyleDefault
            handler:^(__unused UIAlertAction *a){ [weakSelf apply:mask]; }]];
    [sheet addAction:[UIAlertAction actionWithTitle:SWLabel(@"CANCEL",@"Cancel")
        style:UIAlertActionStyleCancel handler:nil]];
    sheet.popoverPresentationController.barButtonItem=self.navigationItem.rightBarButtonItem;
    [self presentViewController:sheet animated:YES completion:nil];
}
@end

@interface SumireStillsGrid : WallpaperGridViewController
@property(nonatomic,copy) NSArray<id<SWStill>> *stills;
@property(nonatomic,strong) NSCache *images;
@property(nonatomic) BOOL loading;
@end

@implementation SumireStillsGrid
- (UIImage *)_thumbnailForWallpaperItem:(id<SWStill>)item
{
    @try {
        if (!self.images) { self.images=[NSCache new]; self.images.countLimit=19; }
        NSNumber *key=@(item.wallpaperID);
        UIImage *thumb=[self.images objectForKey:key];
        if (!thumb) {
            thumb=SWImage(item,YES);
            if (thumb) [self.images setObject:thumb forKey:key];
        }
        return thumb;
    } @catch (__unused NSException *e) { SWEvent(80,3); return nil; }
}
- (void)collectionView:(UICollectionView *)collection didSelectItemAtIndexPath:(NSIndexPath *)index
{
    [collection deselectItemAtIndexPath:index animated:NO];
    if (index.section!=0 || (NSUInteger)index.item>=self.stills.count ||
        self.presentedViewController || self.loading || self.navigationController.topViewController!=self) return;
    id<SWStill> item=self.stills[index.item];
    Class<SWPreview> cls=(Class<SWPreview>)NSClassFromString(@"SBSUIWallpaperPreviewViewController");
    if (!SWMethod((Class)cls,@selector(initWithImage:name:),"@32@0:8@16@24") ||
        !SWMethod((Class)cls,@selector(setWallpaperForLocations:),"v24@0:8q16")) {
        SWError(self,4); return;
    }
    self.loading=YES;
    SWEvent(5,0);
    NSString *name=[NSString stringWithFormat:@"%lu.%@",(unsigned long)item.wallpaperID,item.wallpaperName];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool {
            UIImage *image=nil;
            @try { image=SWImage(item,NO); }
            @catch (__unused NSException *e) { image=nil; }
            dispatch_async(dispatch_get_main_queue(),^{
                self.loading=NO;
                if (!self.viewIfLoaded.window || self.navigationController.topViewController!=self ||
                    self.presentedViewController || UIApplication.sharedApplication.applicationState!=UIApplicationStateActive) return;
                if (!image) { SWError(self,5); return; }
                @try {
                    SumireStillPreview *screen=[SumireStillPreview new];
                    screen.preview=(UIViewController<SWPreview> *)[(id<SWPreview>)[cls alloc] initWithImage:image name:name];
                    if (!screen.preview) { SWError(self,6); return; }
                    UINavigationController *nav=[[UINavigationController alloc] initWithRootViewController:screen];
                    nav.modalPresentationStyle=UIModalPresentationFullScreen;
                    nav.navigationBar.barStyle=UIBarStyleBlack;
                    nav.navigationBar.tintColor=UIColor.whiteColor;
                    [screen loadViewIfNeeded];
                    [self presentViewController:nav animated:YES completion:^{
                        SWEvent(7,screen.preview.viewIfLoaded.window!=nil);
                    }];
                } @catch (__unused NSException *e) { SWError(self,6); }
            });
        }
    });
}
@end

@interface SumireWallpaperSettings : WallpaperController
@end

@implementation SumireWallpaperSettings
- (instancetype)init
{
    self=[super init];
    if (self) SWEvent(12,SWReady() ? 1 : 0);
    return self;
}
- (NSArray *)specifiers
{
    /* WallpaperController resolves its plist relative to the subclass.
     * Keep the original resource and use the same storage as the base.
     * setSpecifiers: would call reload inside the list's initial load. */
    if (!_specifiers) {
        NSBundle *bundle=SWResources();
        if (!SWReady() || !bundle ||
            ![self respondsToSelector:@selector(loadSpecifiersFromPlistName:target:bundle:)]) return @[];
        _specifiers=[self loadSpecifiersFromPlistName:@"Wallpaper" target:self bundle:bundle];
        SWEvent(1,(unsigned)_specifiers.count);
    }
    return _specifiers;
}
- (void)viewDidLoad
{
    [super viewDidLoad];
    NSString *title=[SWResources() localizedStringForKey:@"WALLPAPER" value:@"Wallpaper" table:@"Wallpaper"];
    self.title=title;
    self.navigationItem.backBarButtonItem=[[UIBarButtonItem alloc] initWithTitle:title
        style:UIBarButtonItemStylePlain target:nil action:nil];
}
- (void)_pushAlbumListTableViewController
{
    if (!SWReady() || ![NSThread isMainThread] || self.presentedViewController ||
        self.navigationController.topViewController!=self) return;
    SWEvent(2,0);
    @try {
        Class<SWImporter> cls=(Class<SWImporter>)NSClassFromString(@"WallpaperItemImporter");
        if (!SWMethod((Class)cls,@selector(initWithScreenReferenceSize:),"@32@0:8{CGSize=dd}16") ||
            !SWMethod((Class)cls,@selector(wallpaperItemsOfType:),"@24@0:8q16") ||
            !SWMethod(WallpaperGridViewController.class,@selector(initWithWallpaperItems:),"@24@0:8@16") ||
            ![UIScreen.mainScreen respondsToSelector:@selector(_referenceBounds)]) {
            SWError(self,1); return;
        }
        CGSize size=UIScreen.mainScreen._referenceBounds.size;
        id<SWImporter> importer=[(id<SWImporter>)[cls alloc] initWithScreenReferenceSize:size];
        NSArray *raw=[importer wallpaperItemsOfType:1];
        NSMutableArray *items=[NSMutableArray array];
        if ([raw isKindOfClass:NSArray.class] && raw.count<=128) {
            for (id<SWStill> item in raw)
                if ([item isKindOfClass:NSClassFromString(@"WallpaperStillItem")] &&
                    item.itemType==1 && item.isComplete &&
                    SWFile(SWDirectory,item.fullsizeImagePath) && SWFile(SWDirectory,item.thumbnailImagePath))
                    [items addObject:item];
        }
        SWEvent(3,(unsigned)items.count);
        if (!items.count) { SWError(self,2); return; }
        SumireStillsGrid *vc=[[SumireStillsGrid alloc] initWithWallpaperItems:items];
        vc.stills=items;
        vc.title=[SWResources() localizedStringForKey:@"CHOOSE_WALLPAPER" value:@"Choose a New Wallpaper"
            table:@"Wallpaper"];
        if (vc && self.navigationController.topViewController==self)
            [self.navigationController pushViewController:vc animated:YES];
    } @catch (__unused NSException *e) { SWError(self,2); }
}
@end
