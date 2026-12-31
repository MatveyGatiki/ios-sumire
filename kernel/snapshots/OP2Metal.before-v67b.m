/*
 * OP2Metal: Apple Metal Driver Bundle implementation for OnePlus 2 (Snapdragon 810 / Adreno 430).
 *
 * Provides userspace Metal driver interface compliant with Apple's Metal.framework
 * and IOAccelerator.framework architecture on iOS 12.5.7 (16H81).
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <spawn.h>
#include <sys/wait.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <errno.h>
#include <IOSurface/IOSurfaceRef.h>
#include <execinfo.h>
#include <signal.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include "op2_metallib.h"
#include "op2mtl.h"   /* userland/op2mtl: the GPU driver core this shim maps Metal onto (G5b) */

#ifndef MTLHazardTrackingModeDefault
#define MTLHazardTrackingModeDefault 0
#endif

#define OP2_RETURNS_RETAINED __attribute__((ns_returns_retained))
#define OP2_INIT_METHOD __attribute__((ns_returns_retained))

/* IOKit Declarations */
typedef mach_port_t io_object_t;
typedef io_object_t io_service_t;
typedef io_object_t io_connect_t;
extern const mach_port_t kIOMasterPortDefault;
CFMutableDictionaryRef IOServiceMatching(const char *name);
io_service_t IOServiceGetMatchingService(mach_port_t masterPort, CFDictionaryRef matching);
kern_return_t IOServiceOpen(io_service_t service, task_port_t owningTask, uint32_t type, io_connect_t *connect);
kern_return_t IOServiceClose(io_connect_t connect);
kern_return_t IOObjectRelease(io_object_t object);
kern_return_t IOConnectCallScalarMethod(io_connect_t connect, uint32_t selector,
    const uint64_t *input, uint32_t inputCnt,
    uint64_t *output, uint32_t *outputCnt);

static Class gBaseDevice;
static unsigned int gAcceleratorPort;
static id gDeviceInstance;
static BOOL gDeviceAdded = NO;

static void kernelLog(const char *line);


/* OP2 diagnostics for the fixed-size lab bundle. Keep op2_trace and
 * per-stage counters. Avoid building NSStrings in draw paths. */
#define op2_log(...) ((void)0)

/*
 * G5b trace lines whose numbers matter (pipeline descriptors, bindings, constant buffer bytes): only an exact
 * repeat is dropped, at most 700 lines per process (backboardd's 119 pipelines used up 360 in round g5b-6).
 */
static void
op2_trace(const char *fmt, ...)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static uint32_t seen[700];
	static unsigned n;
	char line[128];
	int k = snprintf(line, sizeof line, "M %s: ", getprogname());
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line + k, sizeof line - (size_t)k, fmt, ap);
	va_end(ap);
	uint32_t h = 2166136261u;
	for (const char *c = line; *c; c++)
		h = (h ^ (uint8_t)*c) * 16777619u;
	pthread_mutex_lock(&lock);
	BOOL fresh = n < 700;
	for (unsigned i = 0; fresh && i < n; i++)
		if (seen[i] == h)
			fresh = NO;
	if (fresh)
		seen[n++] = h;
	pthread_mutex_unlock(&lock);
	if (fresh)
		kernelLog(line);
}

/*
 * ---- G5b: the GPU behind the shim ----
 * /usr/local/lib/op2mtl.dylib (Mesa fd4 + the AIR front end behind a C API, userland/op2mtl) is dlopened the
 * first time a process makes a Metal object. If it is absent (its rootfs slot is all zeros), of another API
 * version, or the GPU does not open, gMtl stays NULL and every object below is today's CPU stub.
 */
#define OP2MTL_CALLS(X) \
	X(unsigned, version, (void)) \
	X(const char *, last_error, (void)) \
	X(void, set_log, (void (*)(const char *))) \
	X(op2mtl_device *, device_open, (void)) \
	X(const char *, device_name, (op2mtl_device *)) \
	X(op2mtl_library *, library_new, (op2mtl_device *, const void *, size_t)) \
	X(void, library_free, (op2mtl_library *)) \
	X(op2mtl_pipeline *, pipeline_new, (op2mtl_device *, const struct op2mtl_pipeline_desc *)) \
	X(void, pipeline_free, (op2mtl_pipeline *)) \
	X(op2mtl_buffer *, buffer_new, (op2mtl_device *, size_t)) \
	X(void *, buffer_contents, (op2mtl_buffer *)) \
	X(void, buffer_free, (op2mtl_buffer *)) \
	X(op2mtl_texture *, texture_new, (op2mtl_device *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)) \
	X(op2mtl_texture *, texture_from_iosurface, (op2mtl_device *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)) \
	X(bool, texture_replace, (op2mtl_texture *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const void *, size_t)) \
	X(bool, texture_read, (op2mtl_texture *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *, size_t)) \
	X(void, texture_free, (op2mtl_texture *)) \
	X(op2mtl_sampler *, sampler_new, (op2mtl_device *, const struct op2mtl_sampler_desc *)) \
	X(void, sampler_free, (op2mtl_sampler *)) \
	X(bool, pass_begin, (op2mtl_device *, const struct op2mtl_pass_attachment *)) \
	X(void, set_pipeline, (op2mtl_device *, op2mtl_pipeline *)) \
	X(void, set_viewport, (op2mtl_device *, double, double, double, double, double, double)) \
	X(void, set_scissor, (op2mtl_device *, uint32_t, uint32_t, uint32_t, uint32_t)) \
	X(void, set_buffer, (op2mtl_device *, unsigned, unsigned, op2mtl_buffer *, size_t)) \
	X(void, set_buffer_offset, (op2mtl_device *, unsigned, unsigned, size_t)) \
	X(void, set_bytes, (op2mtl_device *, unsigned, unsigned, const void *, size_t)) \
	X(void, set_texture, (op2mtl_device *, unsigned, unsigned, op2mtl_texture *)) \
	X(void, set_sampler, (op2mtl_device *, unsigned, unsigned, op2mtl_sampler *)) \
	X(bool, draw, (op2mtl_device *, uint32_t, uint32_t, uint32_t, uint32_t)) \
	X(bool, draw_indexed, (op2mtl_device *, uint32_t, uint32_t, uint32_t, op2mtl_buffer *, size_t, uint32_t)) \
	X(void, pass_end, (op2mtl_device *)) \
	X(uint64_t, commit, (op2mtl_device *)) \
	X(bool, wait, (op2mtl_device *, uint64_t, uint64_t))

#define X(ret, name, args) ret (*name) args;
static struct { OP2MTL_CALLS(X) } M;
#undef X
static op2mtl_device *gMtl;   /* NULL: no GPU, the CPU stubs */
/*
 * op2mtl encodes straight into one Gallium context: a render pass must not interleave with another thread's
 * pass, nor a commit land in the middle of one. Held from renderCommandEncoder to endEncoding, and around
 * commit + wait. The draw and commit counters below are kept under it too.
 */
static pthread_mutex_t gPassLock;
static void __attribute__((constructor)) initPassLock(void)
{
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&gPassLock, &attr);
	pthread_mutexattr_destroy(&attr);
}
static void gpuCommit(void);
#include <sys/sysctl.h>
#include <notify.h>
#include <dispatch/dispatch.h>
#define S48_NAME "org.oneios.sumire.nullvolume.v49"
static int
s48_read(uint64_t pair[4])
{
    size_t n=4*sizeof(uint64_t);
    return !sysctlbyname("kern.sumire_click",pair,&n,NULL,0) && n==4*sizeof(uint64_t);
}
/* Sumire v54, only in SpringBoard, short keys from a verified audio lab.
 * Resolve selectors by encoding, with no IMP replacements. All AV calls
 * run on one worker, all SpringBoard UI calls on its main queue. */
@protocol S48UI
+ (id)sharedVolumeControl;
+ (id)sharedHUDController;
- (BOOL)_HUDIsDisplayableForCategory:(id)name;
- (BOOL)_isVolumeHUDVisibleOrFading;
- (id)visibleHUDView;
- (void)setMode:(int)mode;
- (void)setProgress:(float)value;
- (void)setShowsProgress:(BOOL)visible;
- (void)presentHUDView:(id)view autoDismissWithDelay:(double)seconds;
@end
@protocol S48AV
+ (id)sharedAVSystemController;
- (BOOL)currentRouteHasVolumeControl;
- (BOOL)getVolume:(float *)level forCategory:(id)category;
- (BOOL)getActiveCategoryVolume:(float *)level andName:(id *)name;
@end
static BOOL
s48_ok(id target, SEL selector, const char *type)
{
    Method m=class_getInstanceMethod(object_getClass(target),selector);
    const char *t=m ? method_getTypeEncoding(m) : NULL;
    return t && (!strcmp(t,type) || (*type=='B' && *t=='c' && !strcmp(t+1,type+1)));
}
#define S48_CHECK(t,sel,encoding) s48_ok((id)(t),@selector(sel),encoding)
static unsigned
s48_level(float v)
{
    return v>=0.0f && v<=1.0f ? (unsigned)(v*1000.0f+0.5f) : 1001;
}
static uint64_t s48_notice;
static int s48_token=-1;
static BOOL
s48_current(uint64_t key,unsigned expected)
{
    uint64_t pair[4];
    return key && s48_read(pair) && pair[0]==key && pair[1]==expected &&
        __atomic_load_n(&s48_notice,__ATOMIC_ACQUIRE)<(key>>1);
}
static void
s48_log(uint64_t key,unsigned kind,unsigned level,unsigned code)
{
    char out[120];
    snprintf(out,sizeof out,"V54 hud tick=%llu key=%llu kind=%u level=%u code=%u",
        mach_absolute_time(),key>>1,kind,level,code);
    kernelLog(out);
}
static unsigned
s48_display(uint64_t key,unsigned kind,unsigned level)
{
    /* kind 1 and 2 are system categories, 3 requests the silent master,
     * 4 is a readback of that exact click. Never guess a progress value. */
    unsigned expected=kind==4 ? level : 1001;
    if (!s48_current(key,expected)) return 1;
    Class<S48UI> vc=(Class<S48UI>)NSClassFromString(@"VolumeControl");
    Class<S48UI> hc=(Class<S48UI>)NSClassFromString(@"SBHUDController");
    Class view=NSClassFromString(@"SBVolumeHUDView");
    if (!S48_CHECK(vc,sharedVolumeControl,"@16@0:8") ||
        !S48_CHECK(hc,sharedHUDController,"@16@0:8") || !view) return 2;
    id<S48UI> control=[vc sharedVolumeControl], manager=[hc sharedHUDController];
    if (!S48_CHECK(control,_HUDIsDisplayableForCategory:,"B24@0:8@16") ||
        !S48_CHECK(control,_isVolumeHUDVisibleOrFading,"B16@0:8") ||
        !S48_CHECK(manager,visibleHUDView,"@16@0:8") ||
        !S48_CHECK(manager,presentHUDView:autoDismissWithDelay:,"v32@0:8@16d24")) return 3;
    NSString *category=kind==1 ? @"Ringtone" : @"Audio/Video";
    if (![control _HUDIsDisplayableForCategory:category]) return 4;
    static id owned;
    static uint64_t shown;
    id visible=[manager visibleHUDView];
    if (visible && visible!=owned) return 5;
    if (!visible && [control _isVolumeHUDVisibleOrFading] &&
        (!owned || mach_absolute_time()-shown>2300*19200ULL)) return 5;
    id<S48UI> v=visible ?: [[view alloc] init];
    if (!S48_CHECK(v,setMode:,"v20@0:8i16") ||
        !S48_CHECK(v,setProgress:,"v20@0:8f16") ||
        !S48_CHECK(v,setShowsProgress:,"v20@0:8B16")) return 6;
    if (!s48_current(key,expected)) return 1;
    if (kind==3) {
        uint64_t age=mach_absolute_time()-(key>>1);
        if (age>600*19200ULL || age<55*19200ULL) return 7;
        if (s48_token<0 || notify_set_state(s48_token,key) || notify_post(S48_NAME)) return 8;
        return 9;
    }
    if (level>1000 || (kind!=1 && kind!=2 && kind!=4)) return 10;
    /* 16H81 uses mode 0 for Ringtone, 1 for Audio/Video. */
    [v setMode:kind==1 ? 0 : 1];
    [v setShowsProgress:YES];
    [v setProgress:level/1000.0f];
    [manager presentHUDView:v autoDismissWithDelay:1.5];
    owned=v; shown=mach_absolute_time();
    return [manager visibleHUDView]==v ? 11 : 12;
}
static void
s48_show(uint64_t key,unsigned kind,unsigned level)
{
    dispatch_async(dispatch_get_main_queue(),^{
        unsigned code=13;
        @try { code=s48_display(key,kind,level); }
        @catch (__unused NSException *e) {}
        s48_log(key,kind,level,code);
    });
}
/* Present only when SpringBoard itself allows a system gesture, on the
 * unlocked Home screen. Give the standard edge recognizer the first turn. */
@protocol S49Center
+ (id)sharedInstanceIfExists;
+ (id)sharedInstance;
+ (id)sharedApplication;
- (BOOL)isUILocked;
- (BOOL)isShowingHomescreen;
- (BOOL)isPresentedOrDismissing;
- (BOOL)isVisible;
- (BOOL)allowShowTransitionSystemGesture;
- (BOOL)_shouldAllowControlCenterGesture;
- (NSUInteger)presentingEdge;
- (void)presentAnimated:(BOOL)animated;
@end
/* Only inside the current, unlocked Control Center. Reuse UIKit's own
 * slider clip, so its height follows the real value and hit testing stays
 * with the existing controls. No process-wide accessibility preference. */
#import <CoreGraphics/CoreGraphics.h>
@protocol S51Layer <NSObject>
+ (id)layer;
@property(nonatomic) CGFloat cornerRadius;
@property(nonatomic) CGRect frame;
@property(nonatomic) CGFloat contentsScale;
@property(nonatomic) id contents;
- (void)insertSublayer:(id)layer atIndex:(unsigned)index;
@end
@protocol S50View <NSObject>
@property(nonatomic,readonly) id<S51Layer> layer;
@property(nonatomic,readonly) NSArray *subviews;
@property(nonatomic,readonly) id window;
@property(nonatomic,readonly,getter=isHidden) BOOL hidden;
@property(nonatomic,readonly) CGRect bounds;
- (BOOL)isDescendantOfView:(id)parent;
@end
@protocol S50Panel
+ (id)sharedApplication;
- (NSArray *)windows;
- (id<S50View>)normalStateBackgroundView;
- (id<S50View>)_continuousValueClippingView;
@end

/* Use an ordinary premultiplied image instead of a composited corner
 * mask. The slider's existing full-height child moves inside its clip. */
static BOOL
s51_paint(id<S50View> target,unsigned kind)
{
    CGRect b=target.bounds;
    double w=b.size.width,h=b.size.height;
    if (!(w>=8 && w<=360 && h>=8 && h<=360)) return NO;
    id<S51Layer> layer=objc_getAssociatedObject(target,&s51_paint);
    if (layer && CGSizeEqualToSize(layer.frame.size,b.size)) return YES;
    size_t width=(size_t)(w*3+0.5),height=(size_t)(h*3+0.5);
    CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
    if (!space) return NO;
    CGContextRef ctx=CGBitmapContextCreate(NULL,width,height,8,0,space,
        kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!ctx) return NO;
    CGFloat radius=MIN(48,MIN(width,height)/2);
    CGPathRef path=CGPathCreateWithRoundedRect(CGRectMake(0,0,width,height),
        kind==2 ? width/2. : radius,kind==2 ? height/2. : radius,NULL);
    if (!path) { CGContextRelease(ctx); return NO; }
    CGFloat tone=kind==0 ? 0.065 : 1;
    CGContextSetRGBFillColor(ctx,tone,tone,tone,kind==0 ? 0.69 : kind==1 ? 0.93 : 0.23);
    CGContextAddPath(ctx,path);
    CGContextFillPath(ctx);
    CGPathRelease(path);
    CGImageRef img=CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    if (!img) return NO;
    if (!layer) {
        layer=[(Class<S51Layer>)objc_getClass("CALayer") layer];
        if (!layer) { CGImageRelease(img); return NO; }
        [target.layer insertSublayer:layer atIndex:0];
        objc_setAssociatedObject(target,&s51_paint,layer,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    layer.frame=b;
    layer.contentsScale=3;
    layer.contents=(__bridge id)img;
    CGImageRelease(img);
    return YES;
}

struct s50_tiles {
    Class module, slider, button;
    unsigned seen, tiles, bars, fills, dots;
};
static void
s50_visit(id<S50View> v, struct s50_tiles *s, unsigned depth, BOOL inside)
{
    if (!v || depth>30 || s->seen>=1600) return;
    ++s->seen;
    if ([v isKindOfClass:s->module]) {
        inside=YES;
        if (s51_paint(v,0)) ++s->tiles;
    } else if (inside && [v isKindOfClass:s->slider]) {
        ++s->bars;
        if (S48_CHECK(v,_continuousValueClippingView,"@16@0:8")) {
            id<S50View> clip=[(id<S50Panel>)v _continuousValueClippingView];
            if (clip && clip!=v && [clip isDescendantOfView:v]) {
                id<S50View> full=clip.subviews.firstObject;
                if (full && [full isDescendantOfView:clip] &&
                    CGSizeEqualToSize(full.bounds.size,v.bounds.size) && s51_paint(full,1))
                    ++s->fills;
            }
        }
    } else if (inside && [v isKindOfClass:s->button] &&
               S48_CHECK(v,normalStateBackgroundView,"@16@0:8")) {
        id<S50View> dot=[(id<S50Panel>)v normalStateBackgroundView];
        if (dot && dot!=v && [dot isDescendantOfView:v]) {
            CGSize d=dot.bounds.size;
            if (d.width>0 && d.width<=100 && d.height==d.width) {
                if (s51_paint(dot,2)) ++s->dots;
            }
        }
    }
    for (id<S50View> child in v.subviews) s50_visit(child,s,depth+1,inside);
}

static void
s50_after(id<S49Center> cc,id<S49Center> guard,uint64_t stroke)
{
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,260*NSEC_PER_MSEC),
        dispatch_get_main_queue(),^{
        unsigned path=0;
        struct s50_tiles s={objc_getClass("CCUIContentModuleContainerView"),
            objc_getClass("CCUIModuleSliderView"),objc_getClass("CCUIRoundButton"),0,0,0,0,0};
        @try {
            if ([guard isUILocked] || ![cc isVisible] || !s.module ||
                mach_absolute_time()-stroke>2400*19200ULL) path=4;
            else {
                Class<S50Panel> cls=(Class<S50Panel>)objc_getClass("UIApplication");
                id<S50Panel> ui=[cls sharedApplication];
                Class window=objc_getClass("SBControlCenterWindow");
                for (id<S50View> w in [ui windows]) {
                    if (w.hidden || ![w isKindOfClass:window]) continue;
                    path=2;
                    s50_visit(w,&s,0,NO);
                }
            }
        } @catch (__unused NSException *e) { path=3; }
        char line[128];
        snprintf(line,sizeof line,"V54 panel end=%llu path=%u views=%u tiles=%u bars=%u fills=%u dots=%u",
            stroke,path,s.seen,s.tiles,s.bars,s.fills,s.dots);
        kernelLog(line);
    });
}

static unsigned
s49_open(uint64_t stroke,unsigned *flags,unsigned *edge)
{
    Class<S49Center> cls=(Class<S49Center>)NSClassFromString(@"SBControlCenterController");
    Class<S49Center> lock=(Class<S49Center>)NSClassFromString(@"SBLockScreenManager");
    Class<S49Center> sb=(Class<S49Center>)NSClassFromString(@"SpringBoard");
    if (!S48_CHECK(cls,sharedInstanceIfExists,"@16@0:8") ||
        !S48_CHECK(lock,sharedInstance,"@16@0:8") ||
        !S48_CHECK(sb,sharedApplication,"@16@0:8")) return 1;
    id<S49Center> cc=[cls sharedInstanceIfExists],ui=[sb sharedApplication],guard=[lock sharedInstance];
    if (!cc || !S48_CHECK(guard,isUILocked,"B16@0:8") ||
        !S48_CHECK(ui,isShowingHomescreen,"B16@0:8")) return 2;
    if (!S48_CHECK(cc,isPresentedOrDismissing,"B16@0:8") ||
        !S48_CHECK(cc,isVisible,"B16@0:8") ||
        !S48_CHECK(cc,allowShowTransitionSystemGesture,"B16@0:8") ||
        !S48_CHECK(cc,_shouldAllowControlCenterGesture,"B16@0:8") ||
        !S48_CHECK(cc,presentingEdge,"Q16@0:8") ||
        !S48_CHECK(cc,presentAnimated:,"v20@0:8B16")) return 3;
    *edge=(unsigned)[cc presentingEdge];
    if ([guard isUILocked]) return 4;
    *flags=1;
    if (![ui isShowingHomescreen]) return 5;
    *flags|=2;
    if ([cc isPresentedOrDismissing] || [cc isVisible]) return 6;
    *flags|=4;
    if (![cc allowShowTransitionSystemGesture]) return 7;
    *flags|=8;
    if (![cc _shouldAllowControlCenterGesture]) return 8;
    *flags|=16;
    uint64_t pair[4];
    if (!s48_read(pair) || pair[2]!=stroke || [guard isUILocked] ||
        ![ui isShowingHomescreen] || [cc isPresentedOrDismissing]) return 9;
    [cc presentAnimated:YES];
    s50_after(cc,guard,stroke);
    return [cc isVisible] || [cc isPresentedOrDismissing] ? 10 : 11;
}
static void
s49_checkStroke(uint64_t stroke,uint64_t now)
{
    static uint64_t seen;
    if (stroke<=seen || now<stroke || now-stroke<90*19200ULL) return;
    seen=stroke;
    dispatch_async(dispatch_get_main_queue(),^{
        unsigned code=12,flags=0,edge=0;
        @try { code=s49_open(stroke,&flags,&edge); }
        @catch (__unused NSException *e) {}
        char line[112];
        snprintf(line,sizeof line,"V54 center tick=%llu end=%llu edge=%u flags=%u code=%u",
            mach_absolute_time(),stroke,edge,flags,code);
        kernelLog(line);
    });
}
/* Read the two named categories and the active category, once at start
 * and once for each short key. Unknown ABI and foreign categories stop
 * fallback. A reply that arrives after the click expires is diagnostic. */
static BOOL
s48_probe(uint64_t key)
{
    static int previous=-1;
    static unsigned lastRing,lastMedia,lastCat,lastCurrent;
    uint64_t begin=mach_absolute_time();
    Class<S48AV> cls=(Class<S48AV>)NSClassFromString(@"AVSystemController");
    id<S48AV> av=S48_CHECK(cls,sharedAVSystemController,"@16@0:8") ?
        [cls sharedAVSystemController] : nil;
    unsigned route=2, ring=1001, media=1001, current=1001, cat=0;
    BOOL get=S48_CHECK(av,getVolume:forCategory:,"B32@0:8^f16@24");
    BOOL active=S48_CHECK(av,getActiveCategoryVolume:andName:,"B32@0:8^f16^@24");
    if (S48_CHECK(av,currentRouteHasVolumeControl,"B16@0:8"))
        route=[av currentRouteHasVolumeControl] ? 1 : 0;
    if (get) {
        float value=-1;
        if ([av getVolume:&value forCategory:@"Ringtone"]) ring=s48_level(value);
        value=-1;
        if ([av getVolume:&value forCategory:@"Audio/Video"]) media=s48_level(value);
    }
    if (active) {
        float value=-1;
        id name=nil;
        if ([av getActiveCategoryVolume:&value andName:&name]) {
            current=s48_level(value);
            cat=[name isEqual:@"Ringtone"] ? 1 : [name isEqual:@"Audio/Video"] ? 2 : 3;
        }
    }
    char line[128];
    snprintf(line,sizeof line,"V54 av key=%llu route=%u abi=%u ring=%u media=%u cat=%u now=%u us=%llu",
        key>>1,route,get+2u*active,ring,media,cat,current,(mach_absolute_time()-begin)*10/192);
    kernelLog(line);
    BOOL same=previous==0 && !route && lastRing==ring && lastMedia==media &&
        lastCat==cat && lastCurrent==current;
    previous=route; lastRing=ring; lastMedia=media;
    lastCat=cat; lastCurrent=current;
    if (!key) return NO;
    if (route==1 && (cat==1 || cat==2) && current<=1000)
        s48_show(key,cat,current);
    else if (same && get && active && cat!=3 && s48_token>=0) {
        s48_show(key,3,1001);
        return YES;
    } else s48_log(key,0,1001,14);
    return NO;
}
static void s64_homeWake(void);
static void
s48_next(void)
{
    static uint64_t last,start,done;
    uint64_t pair[4], now=mach_absolute_time();
    if (!s48_read(pair)) { kernelLog("V54 click unavailable"); return; }
    if (!pair[3]) s64_homeWake();
    if (start && pair[2]>start) s49_checkStroke(pair[2],now);
    if (!start) {
        start=now;
        int t=-1;
        if (notify_register_check(S48_NAME,&t)==0) s48_token=t;
        kernelLog(s48_token>=0 ? "V54 click ready" : "V54 click notify_error");
        (void)[[NSNotificationCenter defaultCenter] addObserverForName:
            @"AVSystemController_SystemVolumeDidChangeNotification"
            object:nil queue:nil usingBlock:^(__unused NSNotification *note) {
                __atomic_store_n(&s48_notice,mach_absolute_time(),__ATOMIC_RELEASE);
            }];
        s48_probe(0);
    } else if (pair[0] && (pair[0]>>1)>start) {
        uint64_t key=pair[0],age=now-(key>>1);
        if (key!=last && age>=60*19200ULL && age<=520*19200ULL) {
            last=key;
            if (!s48_probe(key)) done=key;
        } else if (key==last && key!=done && pair[1]<=1000) {
            done=key;
            s48_show(key,4,(unsigned)pair[1]);
        } else if (key==last && key!=done && age>690*19200ULL) {
            done=key;
            s48_log(key,0,1001,15);
        }
    }
    /* Single rescheduling chain per SpringBoard. Recheck sooner when the
     * silent driver's readback is pending. Back off with the screen blank. */
    unsigned delay=pair[3] ? 250 : last && last!=done && pair[0]==last ? 8 : 24;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,delay*NSEC_PER_MSEC),
        dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
        @autoreleasepool {
            @try { s48_next(); }
            @catch (__unused NSException *e) { kernelLog("V54 click exception"); }
        }
    });
}
/* One mobile child on the audio test image only. The system launch cache
 * may not list the new job. Do not start a second probe if launchd did. */
static void
s60_audio_child(unsigned attempt)
{
    char message[80];
    uint32_t ready=0;
    size_t bytes=sizeof(ready);
    if (sysctlbyname("kern.sumire_tone",&ready,&bytes,NULL,0) || bytes!=sizeof(ready))
        return;
    /* The v59 check preceded even the first UI presentation. Keep
     * a single delayed chain and recheck only a still-pending gate. */
    if (ready==0 && getuid()==501 && geteuid()==501 && attempt<90) {
        if (attempt==0) kernelLog("V60 tone waiting");
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
                s60_audio_child(attempt+1);
            });
        return;
    }
    if (getuid()!=501 || geteuid()!=501 || ready!=58) {
        snprintf(message,sizeof(message),"V60 tone gate=%u mobile=%d",
                 ready,getuid()==501 && geteuid()==501);
        kernelLog(message);
        return;
    }
    posix_spawnattr_t attr;
    int err=posix_spawnattr_init(&attr);
    pid_t child=0;
    if (!err) {
        err=posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT);
        char *argv[]={"/usr/local/bin/sumiretone",NULL};
        char *env[]={"HOME=/var/mobile","USER=mobile","LOGNAME=mobile","PATH=/usr/bin:/bin",NULL};
        if (!err) err=posix_spawn(&child,argv[0],NULL,&attr,argv,env);
        posix_spawnattr_destroy(&attr);
    }
    snprintf(message,sizeof(message),"V60 tone spawn=%d",err);
    kernelLog(message);
    if (err) return;
    int status=0;
    pid_t got;
    do { got=waitpid(child,&status,0); } while (got<0 && errno==EINTR);
    int code=got<0 ? -errno : WIFEXITED(status) ? WEXITSTATUS(status) :
             WIFSIGNALED(status) ? 128+WTERMSIG(status) : -1;
    snprintf(message,sizeof(message),"V60 tone exit=%d",code);
    kernelLog(message);
}
/* SpringBoard 16H81. Reuse native application icons before consulting
 * AppPlaceholders. All changes are confined to the disposable profile. */
@protocol S62UI <NSObject>
+ (id)sharedInstanceIfExists;
+ (id)defaultWorkspace;
- (BOOL)_LSPrivateRebuildApplicationDatabasesForSystemApps:(BOOL)system internal:(BOOL)internal user:(BOOL)user;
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
/* Обновляем только каталог системных программ, без удаления старой базы
 * и без изменения прав. Бит 31 публикуется после проверки всех 24 путей.
 * Главная очередь не обращается к lsd во время обновления. */
static unsigned s67_catalog;

static NSArray *s67_names(void)
{
    static NSArray *names;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        names=[@"Music FaceTime MobileCal MobileMail Maps Weather MobileNotes Reminders Stocks News AppleTV MobileStore Books Home Tips Podcasts FindMyFriends Contacts Files Bridge VoiceMemos Compass Calculator Fitness" componentsSeparatedByString:@" "];
    });
    return names;
}

static NSString *s67_stub(NSString *name)
{
    return [NSString stringWithFormat:@"/System/Library/AppPlaceholders/%@.app",name];
}

static unsigned s67_status(NSString *name)
{
    @try {
        NSString *path=s66_path(name);
        NSBundle *b=[NSBundle bundleWithPath:path];
        if (!b) return 0;
        NSString *key=[NSBundle bundleWithPath:s67_stub(name)].bundleIdentifier;
        if (![key hasPrefix:@"com.apple."] || ![b.bundleIdentifier isEqual:key] ||
            ![b.bundlePath isEqual:path] || ![b.executablePath.stringByDeletingLastPathComponent isEqual:path] ||
            ![[NSFileManager defaultManager] isExecutableFileAtPath:b.executablePath]) return 3;
        id<S62UI> p=s66_proxy(key);
        if (!p) return 5;
        if (s66_ready(p,path)) return 1;
        if ([p isInstalled] || [p isPlaceholder] || [p isLaunchProhibited] ||
            ([p bundleURL] && ![[(NSURL *)[p bundleURL] path] isEqual:path])) return 2;
        return 4;
    } @catch (__unused NSException *e) { return 6; }
}

static unsigned s67_refresh(void)
{
    id<S62UI> work=s66_workspace();
    if (!S48_CHECK(work,_LSPrivateRebuildApplicationDatabasesForSystemApps:internal:user:,"B28@0:8B16B20B24")) return 3;
    kernelLog("V67 stock refresh begin");
    return [work _LSPrivateRebuildApplicationDatabasesForSystemApps:YES internal:NO user:NO] ? 1 : 2;
}

static void s67_register(void)
{
    unsigned before[24]={0},needed=0,result=0,ready=0;
    NSArray *names=s67_names();
    if (names.count!=24) return;
    for (unsigned i=0;i<24;i++) {
        before[i]=s67_status(names[i]);
        if (before[i]==4) ++needed;
    }
    @try {
        if (needed) result=s67_refresh();
    } @catch (__unused NSException *e) { result=4; }
    char msg[80];
    snprintf(msg,sizeof msg,"V67 stock refresh=%u needed=%u",result,needed);
    kernelLog(msg);
    for (unsigned i=0;i<24;i++) {
        if (!before[i]) continue;
        unsigned after=needed ? s67_status(names[i]) : before[i];
        if (after==1) ready|=1u<<i;
        snprintf(msg,sizeof msg,"V67 stock slot=%u before=%u after=%u",i+1,before[i],after);
        kernelLog(msg);
    }
    __atomic_store_n(&s67_catalog,0x80000000u | ready,__ATOMIC_RELEASE);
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
        if (!_key || !s66_ready(s66_proxy(_key),_path)) {
            kernelLog("V67 stock open unavailable");
            return NO;
        }
        id<S62UI> work=s66_workspace();
        BOOL accepted=S48_CHECK(work,openApplicationWithBundleID:,"B24@0:8@16") &&
            [work openApplicationWithBundleID:_key];
        kernelLog(accepted ? "V67 stock open accepted" : "V67 stock open refused");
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
    NSString *path=s67_stub(name);
    NSBundle *b=[NSBundle bundleWithPath:path];
    NSString *key=b.bundleIdentifier;
    if (![key hasPrefix:@"com.apple."]) return 2;
    NSString *full=s66_path(name);
    NSUInteger slot=[s67_names() indexOfObject:name];
    BOOL installed=slot<24 && (__atomic_load_n(&s67_catalog,__ATOMIC_ACQUIRE) & (1u<<slot));
    if (installed) {
        unsigned native=s66_native(key,ui,model,root);
        char msg[64];
        snprintf(msg,sizeof msg,"V67 stock native=%u slot=%u",native,(unsigned)slot+1);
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
    static unsigned cursor,stats[6],registered,waiting;
    @autoreleasepool {
        @try {
            uint64_t state[4];
            if (getuid()!=501 || geteuid()!=501 || !s48_read(state)) return;
            if (cursor>=24) return;
            if (!resumed) {
                kernelLog("V67 home begin");
            }
            if (state[3]) {
                kernelLog("V67 home asleep");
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
                    kernelLog("V67 home unavailable");
                    return;
                }
                if (!registered) {
                    registered=1;
                    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
                        @autoreleasepool {
                            @try { s67_register(); s62_registration(); }
                            @catch (__unused NSException *e) { kernelLog("V67 stock exception"); }
                        }
                    });
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,500*NSEC_PER_MSEC),
                        dispatch_get_main_queue(),^{ s62_home(1); });
                    return;
                }
                if (!cursor && !(__atomic_load_n(&s67_catalog,__ATOMIC_ACQUIRE)&0x80000000u)) {
                    if (waiting<12) {
                        ++waiting;
                        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,500*NSEC_PER_MSEC),
                            dispatch_get_main_queue(),^{ s62_home(1); });
                        return;
                    }
                    kernelLog("V67 stock pending");
                }
                if (!cursor) {
                    unsigned camera=4;
                    @try { camera=s66_native(@"com.apple.camera",ui,model,root); }
                    @catch (__unused NSException *e) { camera=5; }
                    char msg[64];
                    snprintf(msg,sizeof msg,"V67 stock camera=%u",camera);
                    kernelLog(msg);
                }
                NSArray *names=s67_names();
                NSString *name=names[cursor++];
                unsigned status;
                @try { status=s62_insert(name,ui,model,root); }
                @catch (__unused NSException *e) { status=5; }
                ++stats[status];
                if (status>1) {
                    char msg[70];
                    snprintf(msg,sizeof msg,"V67 home slot=%u status=%u",cursor,status);
                    kernelLog(msg);
                }
                if (cursor==names.count) {
                    char msg[120];
                    snprintf(msg,sizeof msg,"V67 home placed=%u existing=%u missing=%u artwork=%u refused=%u rollback=%u",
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
            snprintf(msg,sizeof msg,"V67 home exception=%u",cursor);
            kernelLog(msg);
        }
    }
}

static void s64_homeWake(void)
{
    if (__atomic_load_n(&s64_parked,__ATOMIC_ACQUIRE) &&
        __atomic_exchange_n(&s64_parked,0u,__ATOMIC_ACQ_REL)) {
        dispatch_async(dispatch_get_main_queue(),^{
            kernelLog("V67 home awake");
            s62_home(1);
        });
    }
}

static void
sumireAudioSchedule(void)
{
    const char *prog=getprogname();
    if (!prog || strcmp(prog,"SpringBoard")) return;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,12*NSEC_PER_SEC),
            dispatch_get_main_queue(),^{ s62_home(0); });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,16*NSEC_PER_SEC),
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
                s60_audio_child(0);
            });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC),
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW,0),^{
            @autoreleasepool {
                @try { s48_next(); }
                @catch (__unused NSException *e) { kernelLog("V54 click exception"); }
            }
        });
    });
}

static void
mtlLogSink(const char *line)
{
	op2_trace("L %.100s", line);
}

static void
mtlOpen(void)
{
	void *h = dlopen("/usr/local/lib/op2mtl.dylib", RTLD_NOW | RTLD_LOCAL);
	if (!h) {
		const char *e = dlerror();
		op2_trace("G op2mtl not loaded (CPU stubs): %.80s", e ? e : "?");
		return;
	}
#define X(ret, name, args) \
	M.name = (ret (*) args)dlsym(h, "op2mtl_" #name); \
	if (!M.name) { op2_trace("G op2mtl lacks op2mtl_%s (CPU stubs)", #name); return; }
	OP2MTL_CALLS(X)
#undef X
	if (M.version() != OP2MTL_VERSION) {
		op2_trace("G op2mtl API %u, this shim wants %u (CPU stubs)", M.version(), OP2MTL_VERSION);
		return;
	}
	M.set_log(mtlLogSink);
	op2mtl_device *d = M.device_open();
	if (!d) {
		op2_trace("G op2mtl device: %.90s (CPU stubs)", M.last_error());
		return;
	}
	gMtl = d;
	op2_trace("G GPU rendering through op2mtl (%.60s)", M.device_name(d));
    char version[112];
    snprintf(version, sizeof version, "V67 plugin=44 %.24s capture=off pso=64", getprogname());
    kernelLog(version);
    sumireAudioSchedule();

}

/* the GPU device, opened on first use; NULL when this process renders with the CPU stubs */
static op2mtl_device *
mtl(void)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{ mtlOpen(); });
	return gMtl;
}

/* Absolute mach ticks use the same clock as the framebuffer sampler.
 * Sum completed calls, including fast waits. A slow call also gets its own span. */
enum SumireStage { SumirePipeline, SumireSubmit, SumireWait };
static void
sumireTiming(enum SumireStage stage, uint64_t begin, uint64_t end)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t window, ticks[3];
    static unsigned calls[3];
    char summary[128] = {0};
    pthread_mutex_lock(&lock);
    if (!window) window = begin;
    ticks[stage] += end - begin;
    ++calls[stage];
    if (end >= window && end - window >= 19200000) {
        snprintf(summary, sizeof(summary), "V16 t=%llu:%llu p=%u/%llu s=%u/%llu w=%u/%llu",
            window, end, calls[0], ticks[0]/19200, calls[1], ticks[1]/19200, calls[2], ticks[2]/19200);
        size_t used = strlen(summary);
        snprintf(summary + used, sizeof(summary) - used, " %.16s", getprogname());
        memset(calls, 0, sizeof(calls));
        memset(ticks, 0, sizeof(ticks));
        window = end;
    }
    pthread_mutex_unlock(&lock);
    if (summary[0]) kernelLog(summary);
    if (end - begin >= (stage == SumirePipeline ? 80 : 50) * 19200ULL) {
        char line[100];
        snprintf(line, sizeof(line), "V16 span %c %llu %llu %.16s", "psw"[stage], begin, end, getprogname());
        kernelLog(line);
    }
}

static double
msSince(uint64_t t0)
{
	static mach_timebase_info_data_t tb;
	if (!tb.denom)
		mach_timebase_info(&tb);
	return (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
}

/* Structs and architectures */
struct MTLTargetDeviceArch {
	uint64_t target;
	uint32_t version;
	const char *name;
};

static struct MTLTargetDeviceArch gTargetArch = {
	.target = 0,
	.version = 0,
	.name = "Adreno430"
};

static const struct MTLTargetDeviceArch *
deviceTargetDeviceInfo(__unused id self, __unused SEL _cmd)
{
	return &gTargetArch;
}

/* Protocol registration and dynamic selector forwarding */
static Protocol *gProtocols[128];
static unsigned gProtocolCount = 0;

static id
deviceMethodSignature(id self, SEL _cmd, SEL selector)
{
	(void)self;
	(void)_cmd;
	for (unsigned i = 0; i < gProtocolCount; i++) {
		struct objc_method_description desc = protocol_getMethodDescription(gProtocols[i], selector, NO, YES);
		if (desc.name == NULL) {
			desc = protocol_getMethodDescription(gProtocols[i], selector, YES, YES);
		}
		if (desc.name != NULL && desc.types != NULL) {
			return [NSMethodSignature signatureWithObjCTypes:desc.types];
		}
	}
	return [NSMethodSignature signatureWithObjCTypes:"v@:"];
}

static void
deviceForwardInvocation(id self, SEL _cmd, NSInvocation *invocation)
{
	NSMethodSignature *sig = [invocation methodSignature];
	NSUInteger retLen = [sig methodReturnLength];


	if (retLen > 0) {
		void *zeroBuffer = calloc(1, retLen);
		[invocation setReturnValue:zeroBuffer];
		free(zeroBuffer);
	}
}

/* Forward declarations */
static Class gQueueClass;
static Class gBufferClass;
static Class gLibraryClass;
static Class gFunctionClass;
static Class gCommandBufferClass;
static Class gBlitEncoderClass;
static Class gRenderEncoderClass;
static Class gTextureClass;
static Class gPipelineClass;

/* Internal ivar access */
static void **
stateOf(__unsafe_unretained id self)
{
	Ivar ivar = class_getInstanceVariable(object_getClass(self), "_op2State");
	if (ivar == NULL) {
		return NULL;
	}
	return (void **)((uint8_t *)(__bridge void *)self + ivar_getOffset(ivar));
}

static void
deallocWith(__unsafe_unretained id self, SEL _cmd, __unused Class cls, void (*freeCb)(void *))
{
	void **slot = stateOf(self);
	if (slot != NULL && *slot != NULL) {
		if (freeCb) {
			freeCb(*slot);
		}
		*slot = NULL;
	}
	struct objc_super sup = { self, objc_getClass("NSObject") };
	void (*send)(struct objc_super *, SEL) = (void (*)(struct objc_super *, SEL))objc_msgSendSuper;
	send(&sup, _cmd);
}

static id
objectDevice(__unused id self, __unused SEL _cmd)
{
	return gDeviceInstance;
}

/* ---- Buffers ---- */
struct op2_buffer {
	void *bytes;
	NSUInteger length;
	NSUInteger options;
	void (^deallocator)(void *, NSUInteger);
	NSString *label;
	uint64_t gpuAddress;
	uint32_t purgeableState;
	op2mtl_buffer *gpu;   /* G5b: the GPU buffer whose CPU mapping `bytes` is; NULL = plain memory */
};

static void
bufferFree(void *state)
{
	struct op2_buffer *b = (struct op2_buffer *)state;
	if (b->gpu) {
		M.buffer_free(b->gpu);
	} else if (b->deallocator) {
		b->deallocator(b->bytes, b->length);
	} else if (b->bytes) {
		free(b->bytes);
	}
	b->label = nil;
	free(b);
}

static void
bufferDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gBufferClass, bufferFree);
}

static struct op2_buffer *
bufferOf(id self)
{
	void **slot = stateOf(self);
	return slot != NULL ? (struct op2_buffer *)*slot : NULL;
}

static void *
bufferContents(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? b->bytes : NULL;
}

static NSUInteger
bufferLength(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? b->length : 0;
}

static NSUInteger
bufferOptions(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? b->options : 0;
}

static NSUInteger
bufferStorageMode(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? ((b->options >> MTLResourceStorageModeShift) & 0xf) : MTLStorageModeShared;
}

static NSUInteger
bufferCacheMode(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? ((b->options >> MTLResourceCPUCacheModeShift) & 0xf) : MTLCPUCacheModeDefaultCache;
}

static NSUInteger
bufferHazardMode(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? ((b->options >> MTLResourceHazardTrackingModeShift) & 0x3) : MTLHazardTrackingModeDefault;
}

static NSUInteger
bufferAllocatedSize(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? b->length : 0;
}

static void
bufferDidModify(__unused id self, __unused SEL _cmd, __unused NSRange range)
{
}

static uint64_t
bufferGPUAddress(id self, __unused SEL _cmd)
{
	struct op2_buffer *b = bufferOf(self);
	return b != NULL ? b->gpuAddress : 0;
}

static NSUInteger
bufferPurgeable(id self, __unused SEL _cmd, NSUInteger state)
{
	struct op2_buffer *b = bufferOf(self);
	if (b == NULL) {
		return MTLPurgeableStateNonVolatile;
	}
	NSUInteger prev = b->purgeableState;
	if (state != MTLPurgeableStateKeepCurrent) {
		b->purgeableState = (uint32_t)state;
	}
	return prev;
}

OP2_RETURNS_RETAINED static id
deviceNewBufferBytes(id self, SEL _cmd, const void *bytes, NSUInteger length, NSUInteger options)
{
	id buf = ((id (*)(id, SEL, NSUInteger, NSUInteger))objc_msgSend)(self, sel_registerName("newBufferWithLength:options:"), length, options);
	void *dest = bufferContents(buf, NULL);
	if (dest && bytes && length) {
		memcpy(dest, bytes, length);
	}
	return buf;
}

OP2_RETURNS_RETAINED static id
deviceNewBufferNoCopy(__unused id self, __unused SEL _cmd, void *pointer, NSUInteger length, NSUInteger options, void (^deallocator)(void *, NSUInteger))
{
	if (gBufferClass == Nil || pointer == NULL) {
		return nil;
	}
	id bufObj = [[gBufferClass alloc] init];
	struct op2_buffer *buf = calloc(1, sizeof(*buf));
	void **slot = stateOf(bufObj);
	if (buf && slot) {
		buf->bytes = pointer;
		buf->length = length;
		buf->options = options;
		buf->deallocator = [deallocator copy];
		buf->purgeableState = MTLPurgeableStateNonVolatile;
		*slot = buf;
		return bufObj;
	}
	free(buf);
	return nil;
}

OP2_RETURNS_RETAINED static id
deviceNewBuffer(id self, SEL _cmd, NSUInteger length, NSUInteger options)
{
	/* G5b: a GPU buffer; `contents` is its own CPU mapping, so what CA writes there is what the GPU reads */
	op2mtl_device *dev = mtl();
	if (dev) {
		op2mtl_buffer *g = M.buffer_new(dev, length);
		void *map = g ? M.buffer_contents(g) : NULL;
		if (map) {
			memset(map, 0, length);
			id buf = deviceNewBufferNoCopy(self, _cmd, map, length, options, NULL);
			struct op2_buffer *b = buf ? bufferOf(buf) : NULL;
			if (b) {
				b->gpu = g;
				return buf;
			}
		}
		if (g)
			M.buffer_free(g);
		op2_log(@"G buffer of %lu bytes not on the GPU: %s", (unsigned long)length, M.last_error());
	}
	void *mem = calloc(1, length ? length : 1);
	if (mem == NULL) {
		return nil;
	}
	id buf = deviceNewBufferNoCopy(self, _cmd, mem, length, options, NULL);
	if (buf == nil) {
		free(mem);
	}
	return buf;
}

/* ---- Command Queue ---- */
static id
queueDevice(__unused id self, __unused SEL _cmd)
{
	return gDeviceInstance;
}

static id
queueLabel(__unused id self, __unused SEL _cmd)
{
	return @"OP2MetalQueue";
}

static void
queueSetLabel(__unused id self, __unused SEL _cmd, __unused NSString *label)
{
}

static void
queueSetGPUPriority(__unused id self, __unused SEL _cmd, __unused unsigned long priority)
{
}

static void
queueSetGPUPriorityOffset(__unused id self, __unused SEL _cmd, __unused unsigned long priority, __unused unsigned long offset)
{
}

static unsigned long
queueGetGPUPriority(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static void
queueSetBackgroundGPUPriority(__unused id self, __unused SEL _cmd, __unused unsigned long priority)
{
}

static void
queueSetBackgroundGPUPriorityOffset(__unused id self, __unused SEL _cmd, __unused unsigned long priority, __unused unsigned long offset)
{
}

static unsigned long
queueGetBackgroundGPUPriority(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static void
queueSetDispatchQueue(__unused id self, __unused SEL _cmd, __unused dispatch_queue_t queue)
{
}

static void
queueFinish(__unused id self, __unused SEL _cmd)
{
}

/* ---- Command Buffer ---- */
struct op2_cmd_buf {
	id queue;
	id presentedDrawable;
	unsigned long status;
	NSMutableArray *handlers;   /* completed / scheduled handlers, run once the GPU is done (G5b) */
	BOOL work;                  /* a render pass of this buffer went to the GPU */
};

static void
cmdBufFree(void *state)
{
	struct op2_cmd_buf *cb = (struct op2_cmd_buf *)state;
	cb->queue = nil;
	cb->presentedDrawable = nil;
	cb->handlers = nil;
	free(cb);
}

static void
queueDealloc(__unsafe_unretained id self, SEL _cmd)
{
	struct objc_super sup = { self, objc_getClass("NSObject") };
	void (*send)(struct objc_super *, SEL) = (void (*)(struct objc_super *, SEL))objc_msgSendSuper;
	send(&sup, _cmd);
}

static void
commandBufferDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gCommandBufferClass, cmdBufFree);
}

static id
queueCommandBuffer(id self, __unused SEL _cmd)
{
	id cb = [[gCommandBufferClass alloc] init];
	struct op2_cmd_buf *state = calloc(1, sizeof(*state));
	void **slot = stateOf(cb);
	if (state && slot) {
		state->queue = self;
		state->status = MTLCommandBufferStatusNotEnqueued;
		*slot = state;
	}
	return cb;
}

OP2_RETURNS_RETAINED static id
deviceNewQueue(id self, __unused SEL _cmd)
{
	gDeviceInstance = self;
	if (gQueueClass == Nil) {
		return nil;
	}
	id queue = [[gQueueClass alloc] init];

	return queue;
}

OP2_RETURNS_RETAINED static id
deviceNewQueueMax(id self, SEL _cmd, __unused unsigned long maxBuffers)
{
	return deviceNewQueue(self, _cmd);
}

static unsigned long
commandBufferStatus(id self, __unused SEL _cmd)
{
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	return cb ? cb->status : MTLCommandBufferStatusCompleted;
}

static id
commandBufferError(__unused id self, __unused SEL _cmd)
{
	return nil;
}

static void
commandBufferCommit(id self, __unused SEL _cmd)
{
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	if (cb) {
		cb->status = MTLCommandBufferStatusCommitted;
		if (gMtl && cb->work)
			gpuCommit();
		if (cb->presentedDrawable != nil) {
			if ([cb->presentedDrawable respondsToSelector:@selector(present)]) {
				[cb->presentedDrawable present];
			}
		}
		cb->status = MTLCommandBufferStatusCompleted;
		NSArray *handlers = cb->handlers;
		cb->handlers = nil;
		for (void (^h)(id) in handlers)
			h(self);
	}
}

static void
commandBufferEnqueue(id self, __unused SEL _cmd)
{
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	if (cb) {
		cb->status = MTLCommandBufferStatusEnqueued;
	}
}

static void
commandBufferWait(id self, __unused SEL _cmd)
{
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	if (cb) {
		cb->status = MTLCommandBufferStatusCompleted;
	}
}

/* G5b: a handler runs when the buffer is done (commit waits for the GPU), or at once if it already is */
static void
commandBufferAddHandler(id self, __unused SEL _cmd, void (^handler)(id))
{
	if (!handler)
		return;
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	if (!cb || cb->status == MTLCommandBufferStatusCompleted) {
		handler(self);
		return;
	}
	if (!cb->handlers)
		cb->handlers = [NSMutableArray array];
	[cb->handlers addObject:[handler copy]];
}

static void
commandBufferPresentDrawable(id self, __unused SEL _cmd, id drawable)
{
	void **slot = stateOf(self);
	struct op2_cmd_buf *cb = slot ? (struct op2_cmd_buf *)*slot : NULL;
	if (cb) {
		cb->presentedDrawable = drawable;
	}
}

static void
commandBufferPresentDrawableAtTime(id self, SEL _cmd, id drawable, __unused double presentationTime)
{
	commandBufferPresentDrawable(self, _cmd, drawable);
}

static void
commandBufferPresentDrawableAfterDuration(id self, SEL _cmd, id drawable, __unused double duration)
{
	commandBufferPresentDrawable(self, _cmd, drawable);
}

static id
commandBufferBlitEncoder(__unused id self, __unused SEL _cmd)
{
	return [[gBlitEncoderClass alloc] init];
}

/* the render encoder (G5b) is with the pipelines, after the texture and function code it uses */

/* ---- Blit Command Encoder ---- */
static void
blitCopyBuffer(__unused id self, __unused SEL _cmd, id src, unsigned long srcOff, id dst, unsigned long dstOff, unsigned long size)
{
	void *s = bufferContents(src, NULL);
	void *d = bufferContents(dst, NULL);
	if (s && d && size) {
		memcpy((char *)d + dstOff, (const char *)s + srcOff, size);
	}
}

static void
blitFillBuffer(__unused id self, __unused SEL _cmd, id buf, NSRange range, uint8_t val)
{
	void *d = bufferContents(buf, NULL);
	if (d && range.length) {
		memset((char *)d + range.location, val, range.length);
	}
}

static void
blitEndEncoding(id self, SEL _cmd)
{
	struct objc_super sup = { self, class_getSuperclass(gBlitEncoderClass) };
	if (class_respondsToSelector(class_getSuperclass(gBlitEncoderClass), _cmd)) {
		((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, _cmd);
	}
}

static unsigned gSumirePromoted, gSumireTransient, gSumireMRT;
static unsigned gSumireMissing43, gSumireMissingOther, gSumireBeginFail, gSumireLockFail;
static BOOL sumireBackboard(void)
{
    const char *name = getprogname();
    return name && !strcmp(name, "backboardd");
}

/* ---- Textures ---- */
struct op2_texture {
	id device;
	id descriptor;
	NSUInteger textureType;
	NSUInteger pixelFormat;
	NSUInteger width;
	NSUInteger height;
	NSUInteger usage;
	void *iosurface;
	NSUInteger plane;
	uint64_t uniqueID;
	BOOL isDrawable;
    BOOL private43;
	NSUInteger allocatedSize;
	void *bytes;
	op2mtl_texture *gpu;     /* G5b: the GPU texture; NULL = the CPU copy in `bytes` (or nothing) */
	NSUInteger levels, storageMode;
	/* newTextureWithBytesNoCopy (CA's layer images): CA's own memory, copied to `gpu` when made and again the
	 * first time the texture is bound after each commit (CA may change the bytes; "no copy" means it can) */
	const void *src;
	NSUInteger srcLen, srcBpr;
	void (^srcDealloc)(void *, NSUInteger);
	uint64_t srcUploaded;    /* gFrameGen of the last copy */
	/* 2026-11-17: Apple's two-plane YCbCr texture formats (500.., what CA asks for video, sampled as RGB by AGX's
	 * own hardware) have no Adreno equivalent: the texture is BGRA on the GPU, filled from the surface's Y and
	 * CbCr planes on the CPU whenever the surface changed (IOSurface seed) and the texture is bound */
	BOOL yuv;
	uint32_t yuvSeed;
	uint8_t *yuvBuf;
};
static volatile uint64_t gFrameGen = 1;   /* bumped by every GPU commit */


static void
textureFree(void *state)
{
	struct op2_texture *t = (struct op2_texture *)state;
	if (t) {
		if (t->gpu) {
			M.texture_free(t->gpu);
		}
		if (t->iosurface) {
			CFRelease(t->iosurface);
		}
		if (t->srcDealloc) {
			t->srcDealloc((void *)t->src, t->srcLen);
		}
		t->srcDealloc = nil;
		if (t->bytes) {
			free(t->bytes);
		}
		free(t->yuvBuf);
		t->device = nil;
		t->descriptor = nil;
		free(t);
	}
}

static void
textureDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gTextureClass, textureFree);
}

static struct op2_texture *
textureOf(id self)
{
	void **slot = stateOf(self);
	return slot ? (struct op2_texture *)*slot : NULL;
}

static id
textureDevice(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->device : nil;
}

static NSUInteger
textureType(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->textureType : 2 /* MTLTextureType2D */;
}

static NSUInteger
texturePixelFormat(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->pixelFormat : 80 /* MTLPixelFormatBGRA8Unorm */;
}

static NSUInteger
textureWidth(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->width : 1080;
}

static NSUInteger
textureHeight(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->height : 1920;
}

static NSUInteger
textureDepth(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static NSUInteger
textureMipmapLevelCount(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t && t->levels ? t->levels : 1;
}

static NSUInteger
textureStorageMode(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->storageMode : MTLStorageModeShared;
}

static size_t
bytesPerPixel(NSUInteger fmt)
{
	switch (fmt) {   /* MTLPixelFormat (FABLE-REVIEW A7: A8 and the wide formats used to be counted as 4) */
	case 1: case 10: case 11: case 12: case 13: case 14: return 1;   /* A8, R8 */
	case 20: case 22: case 23: case 24: case 25:                     /* R16 */
	case 30: case 31: case 32: case 33: case 34:                     /* RG8 */
	case 40: case 41: case 42: case 43: return 2;                    /* packed 16-bit */
	case 103: case 104: case 105: case 110: case 112: case 113: case 114: case 115: return 8;   /* RG32, RGBA16 */
	case 123: case 124: case 125: return 16;                         /* RGBA32 */
	default: return 4;
	}
}

/* a format's block: 1x1 and bytesPerPixel for plain formats; ASTC (MTLPixelFormat 186..200 sRGB, 204..218 LDR,
 * the iOS 12.4 SDK's values) is 16 bytes a block (round g5b-8: CA's wallpaper is ASTC 4x4 LDR) */
static void
formatBlock(NSUInteger fmt, unsigned *bw, unsigned *bh, unsigned *bytes)
{
	static const uint8_t astc[15][2] = { { 4, 4 }, { 5, 4 }, { 5, 5 }, { 6, 5 }, { 6, 6 }, { 0, 0 }, { 8, 5 }, { 8, 6 },
	                                     { 8, 8 }, { 10, 5 }, { 10, 6 }, { 10, 8 }, { 10, 10 }, { 12, 10 }, { 12, 12 } };
	NSUInteger k = fmt >= 204 && fmt <= 218 ? fmt - 204 : fmt >= 186 && fmt <= 200 ? fmt - 186 : 99;
	if (k < 15 && astc[k][0]) {
		*bw = astc[k][0];
		*bh = astc[k][1];
		*bytes = 16;
	} else {
		*bw = *bh = 1;
		*bytes = (unsigned)bytesPerPixel(fmt);
	}
}

/* replaceRegion:mipmapLevel:withBytes:bytesPerRow: */
static void
textureReplace(id self, __unused SEL _cmd, MTLRegion r, NSUInteger level, const void *bytes, NSUInteger bpr)
{
	struct op2_texture *t = textureOf(self);
	if (!t || t->private43 || !bytes || !r.size.width || !r.size.height)
		return;
	if (t->gpu) {
		if (!M.texture_replace(t->gpu, (uint32_t)level, (uint32_t)r.origin.x, (uint32_t)r.origin.y,
		                       (uint32_t)r.size.width, (uint32_t)r.size.height, bytes, bpr))
			op2_log(@"G replaceRegion: %s", M.last_error());
		return;
	}
	if (!t->bytes || level || r.origin.x >= t->width)
		return;
	size_t px = bytesPerPixel(t->pixelFormat), row = t->width * px;
	size_t n = MIN(r.size.width, t->width - r.origin.x) * px;
	for (NSUInteger y = 0; y < r.size.height && r.origin.y + y < t->height; y++)
		memcpy((uint8_t *)t->bytes + (r.origin.y + y) * row + r.origin.x * px,
		       (const uint8_t *)bytes + y * bpr, n);
}

/* replaceRegion:mipmapLevel:slice:withBytes:bytesPerRow:bytesPerImage: (2D only: slice 0) */
static void
textureReplaceSlice(id self, SEL _cmd, MTLRegion r, NSUInteger level, NSUInteger slice, const void *bytes,
                    NSUInteger bpr, __unused NSUInteger bpi)
{
	if (slice == 0)
		textureReplace(self, _cmd, r, level, bytes, bpr);
}

/* getBytes:bytesPerRow:fromRegion:mipmapLevel: */
static void
textureGetBytes(id self, __unused SEL _cmd, void *bytes, NSUInteger bpr, MTLRegion r, NSUInteger level)
{
	struct op2_texture *t = textureOf(self);
	if (!t || t->private43 || !bytes)
		return;
	if (t->gpu) {
		if (!M.texture_read(t->gpu, (uint32_t)level, (uint32_t)r.origin.x, (uint32_t)r.origin.y,
		                    (uint32_t)r.size.width, (uint32_t)r.size.height, bytes, bpr))
			op2_log(@"G getBytes: %s", M.last_error());
		return;
	}
	if (!t->bytes || level || r.origin.x >= t->width)
		return;
	size_t px = bytesPerPixel(t->pixelFormat), row = t->width * px;
	size_t n = MIN(r.size.width, t->width - r.origin.x) * px;
	for (NSUInteger y = 0; y < r.size.height && r.origin.y + y < t->height; y++)
		memcpy((uint8_t *)bytes + y * bpr,
		       (const uint8_t *)t->bytes + (r.origin.y + y) * row + r.origin.x * px, n);
}

static NSUInteger
textureSampleCount(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static NSUInteger
textureArrayLength(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static NSUInteger
textureUsage(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->usage : (0x01 | 0x04);
}

static void *
textureIOSurface(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->iosurface : NULL;
}

static NSUInteger
textureIOSurfacePlane(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->plane : 0;
}

static BOOL
textureIsDrawable(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->isDrawable : NO;
}

static BOOL
textureIsCompressed(__unused id self, __unused SEL _cmd)
{
	return NO;
}

static NSInteger
textureCompressionFeedback(__unused id self, __unused SEL _cmd)
{
	return 0;
}

static uint64_t
textureUniqueID(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->uniqueID : 1001ULL;
}

static NSUInteger
textureAllocatedSize(id self, __unused SEL _cmd)
{
	struct op2_texture *t = textureOf(self);
	return t ? t->allocatedSize : (1080 * 1920 * 4);
}

static uint64_t
textureGPUAddress(__unused id self, __unused SEL _cmd)
{
	return 0;
}

static unsigned int
textureSwizzleKey(__unused id self, __unused SEL _cmd)
{
	return 0;
}

static NSUInteger
textureNumFaces(__unused id self, __unused SEL _cmd)
{
	return 1;
}

static NSUInteger
textureRotation(__unused id self, __unused SEL _cmd)
{
	return 0;
}

OP2_RETURNS_RETAINED static id deviceNewTexture(id self, SEL _cmd, id descriptor);

OP2_RETURNS_RETAINED static id
deviceNewTextureIOSurface(id self, SEL _cmd, id descriptor, void *surface, NSUInteger plane)
{
	if (!surface) {
		/* SpringBoard asks for 162x162 and 2592x2592 render targets this way (round g5b-2): with no surface
		 * it is an ordinary texture, so make one (on the GPU) instead of a stub that cannot be drawn into */
		return deviceNewTexture(self, _cmd, descriptor);
	}
	if (gTextureClass == Nil) {
		return nil;
	}
	id tex = [[gTextureClass alloc] init];
	struct op2_texture *t = calloc(1, sizeof(*t));
	void **slot = stateOf(tex);
	if (!t || !slot) {
		free(t);
		return nil;
	}
	static uint64_t gNextTexID = 1000;
	t->device = self;
	t->descriptor = descriptor;
	t->textureType = [descriptor respondsToSelector:@selector(textureType)] ? [descriptor textureType] : 2;
	t->pixelFormat = [descriptor respondsToSelector:@selector(pixelFormat)] ? [descriptor pixelFormat] : 80;
	t->width = [descriptor respondsToSelector:@selector(width)] ? [descriptor width] : 1080;
	t->height = [descriptor respondsToSelector:@selector(height)] ? [descriptor height] : 1920;
	t->usage = [descriptor respondsToSelector:@selector(usage)] ? [descriptor usage] : (0x01 | 0x04);
	t->iosurface = surface ? (void *)CFRetain(surface) : NULL;   /* the texture keeps its surface alive */
	t->plane = plane;
	t->uniqueID = ++gNextTexID;
	t->isDrawable = YES;
	t->allocatedSize = t->width * t->height * 4;
	t->levels = 1;
	*slot = t;
	/* G5b: the kernel imports the surface's own pages (kOP2Surface), so GPU draws land in it directly */
	op2mtl_device *dev = mtl();
	if (dev && surface) {
		IOSurfaceRef s = (IOSurfaceRef)surface;
		size_t planes = IOSurfaceGetPlaneCount(s);
		if (planes == 2 && t->pixelFormat >= 500 && t->pixelFormat < 600) {
			t->gpu = M.texture_new(dev, 80 /* BGRA8Unorm */, (uint32_t)t->width, (uint32_t)t->height, 1, 1);
			t->yuv = t->gpu != NULL;
			t->yuvSeed = 0xffffffffu;
		} else if (planes == 0 && plane == 0) {
			t->gpu = M.texture_from_iosurface(dev, IOSurfaceGetID(s), (uint32_t)t->pixelFormat, (uint32_t)t->width,
			                                  (uint32_t)t->height, (uint32_t)IOSurfaceGetBytesPerRow(s));
		} else if (plane < planes) {
			/* 2026-11-17: multi-plane surfaces (video, 420v/420f: R8 luma + RG8 chroma). Each plane is its own
			 * texture at the plane's offset and stride; before, only plane 0 existed (with the whole surface's
			 * stride), so CA's YCbCr shader had no chroma: video showed black. */
			static op2mtl_texture *(*fromPlane)(op2mtl_device *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
			                                     uint32_t);
			static int looked;
			if (!looked) {
				fromPlane = dlsym(RTLD_DEFAULT, "op2mtl_texture_from_iosurface_plane");
				looked = 1;
			}
			uint32_t off = (uint32_t)((uintptr_t)IOSurfaceGetBaseAddressOfPlane(s, plane) -
			                          (uintptr_t)IOSurfaceGetBaseAddress(s));
			uint32_t stride = (uint32_t)IOSurfaceGetBytesPerRowOfPlane(s, plane);
			if (fromPlane)
				t->gpu = fromPlane(dev, IOSurfaceGetID(s), (uint32_t)t->pixelFormat, (uint32_t)t->width,
				                   (uint32_t)t->height, stride, off);
			else if (plane == 0)
				t->gpu = M.texture_from_iosurface(dev, IOSurfaceGetID(s), (uint32_t)t->pixelFormat,
				                                  (uint32_t)t->width, (uint32_t)t->height, stride);
		}
		if (!t->gpu)
			op2_log(@"G iosurface texture not on the GPU: %s", M.last_error());
	}
	return tex;
}

OP2_RETURNS_RETAINED static id
newPlainTexture(id self, id descriptor, BOOL internal)
{
	if (gTextureClass == Nil) {
		return nil;
	}
	id tex = [[gTextureClass alloc] init];
	struct op2_texture *t = calloc(1, sizeof(*t));
	void **slot = stateOf(tex);
	if (!t || !slot) {
		free(t);
		return nil;
	}
	static uint64_t gNextTexID = 2000;
	t->device = self;
	t->descriptor = descriptor;
	t->textureType = [descriptor respondsToSelector:@selector(textureType)] ? [descriptor textureType] : 2;
	t->pixelFormat = [descriptor respondsToSelector:@selector(pixelFormat)] ? [descriptor pixelFormat] : 80;
	t->width = [descriptor respondsToSelector:@selector(width)] ? [descriptor width] : 1080;
	t->height = [descriptor respondsToSelector:@selector(height)] ? [descriptor height] : 1920;
	t->usage = [descriptor respondsToSelector:@selector(usage)] ? [descriptor usage] : (0x01 | 0x04);
	t->iosurface = NULL;
	t->plane = 0;
	t->uniqueID = ++gNextTexID;
	t->isDrawable = NO;
	t->allocatedSize = t->width * t->height * 4;
	t->levels = [descriptor respondsToSelector:@selector(mipmapLevelCount)] ? [descriptor mipmapLevelCount] : 1;
	t->storageMode = [descriptor respondsToSelector:@selector(storageMode)] ? [descriptor storageMode] : 0;
	*slot = t;
	/* G5b: 2D textures on the GPU; anything else keeps the CPU copy */
	op2mtl_device *dev = mtl();
	if (dev && t->textureType == 2 /* MTLTextureType2D */) {
        /* The installed v27 backend cannot render BGR5A1. A transient or private target has
         * no user byte layout. Match the pipeline's BGRA8 backend format.
         * No IOSurface, no bytes-no-copy source, no pixel format views. */
        BOOL widen = internal && t->pixelFormat == MTLPixelFormatBGR5A1Unorm &&
            (t->storageMode == MTLStorageModePrivate || t->storageMode == MTLStorageModeMemoryless) &&
            t->levels == 1 &&
            (t->usage & MTLTextureUsageRenderTarget) &&
            !(t->usage & ~(MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget)) &&
            sumireBackboard();
        uint32_t format = widen ? MTLPixelFormatBGRA8Unorm : (uint32_t)t->pixelFormat;
        t->gpu = M.texture_new(dev, format, (uint32_t)t->width, (uint32_t)t->height,
            (uint32_t)t->levels, (uint32_t)t->usage);
        if (t->pixelFormat == 43) {
            t->private43 = widen && t->gpu;
            if (t->private43) __atomic_add_fetch(&gSumirePromoted, 1, __ATOMIC_RELAXED);
            if (t->private43 && t->storageMode == MTLStorageModeMemoryless)
                __atomic_add_fetch(&gSumireTransient, 1, __ATOMIC_RELAXED);
            op2_trace("V40 fmt43 %lux%lu storage=%lu use=%lx backend=%u ok=%d", (unsigned long)t->width,
                (unsigned long)t->height, (unsigned long)t->storageMode, (unsigned long)t->usage,
                format, t->gpu != NULL);
        }
		if (!t->gpu)
			op2_log(@"G texture not on the GPU: %s", M.last_error());
	} else if (dev) {
		op2_log(@"G texture type %lu not on the GPU", (unsigned long)t->textureType);
	}
	if (!t->gpu)
		t->bytes = calloc(1, t->allocatedSize);
	return tex;
}

OP2_RETURNS_RETAINED static id
deviceNewTexture(id self, __unused SEL _cmd, id descriptor)
{
    return newPlainTexture(self, descriptor, YES);
}

/* copy a bytes-no-copy texture's memory to its GPU texture */
static void
textureUploadSource(struct op2_texture *t)
{
	if (t->private43 || !t->gpu || !t->src)
		return;
	if (!M.texture_replace(t->gpu, 0, 0, 0, (uint32_t)t->width, (uint32_t)t->height, t->src, t->srcBpr))
		op2_log(@"G bytes texture upload: %s", M.last_error());
	t->srcUploaded = gFrameGen;
}

/*
 * newTextureWithBytesNoCopy:length:descriptor:deallocator: (round g5b-7: backboardd's layer images come this
 * way; returning nil left everything textured black). The GPU cannot sample CA's memory in place, so this is a GPU
 * texture plus that memory, copied as textureUploadSource says. Rows: length / height (the selector has no
 * bytesPerRow), at least width * bytes per pixel.
 */
OP2_RETURNS_RETAINED static id
deviceNewTextureBytesNoCopy(id self, SEL _cmd, void *bytes, NSUInteger length, id descriptor,
                            void (^deallocator)(void *, NSUInteger))
{
	id tex = newPlainTexture(self, descriptor, NO);
	struct op2_texture *t = tex ? textureOf(tex) : NULL;
	if (!t) {
		if (deallocator)
			deallocator(bytes, length);
		return tex;
	}
	unsigned bw, bh, bb;
	formatBlock(t->pixelFormat, &bw, &bh, &bb);
	NSUInteger rows = (t->height + bh - 1) / bh, minBpr = (t->width + bw - 1) / bw * bb;
	/* packed rows when the length is that plus less than a row of padding (round g5b-9: CA's ASTC wallpaper is
	 * 648 rows of 10368 bytes in 6721536, and length / rows = 10372 sheared every row); otherwise the length's
	 * own row size */
	NSUInteger bpr = rows ? length / rows : 0;
	if (bpr < minBpr || (minBpr * rows <= length && length - minBpr * rows < minBpr))
		bpr = minBpr;
	t->src = bytes;
	t->srcLen = length;
	t->srcBpr = bpr;
	t->srcDealloc = [deallocator copy];
	if (t->gpu && bytes && (uint64_t)bpr * rows <= length) {
		textureUploadSource(t);
	} else if (t->bytes && bytes) {
		memcpy(t->bytes, bytes, MIN(length, t->allocatedSize));   /* CPU stub: a snapshot */
		t->src = NULL;
	} else {
		t->src = NULL;
	}
	return tex;
}

/* ---- Render Pipeline State (made with the encoder, G5b) ---- */
static NSUInteger
pipelineMaxTotalThreads(__unused id self, __unused SEL _cmd)
{
	return 1024;
}

static BOOL
pipelineThreadgroupMatchesTile(__unused id self, __unused SEL _cmd)
{
	return YES;
}

static NSUInteger
pipelineImageblockSampleLength(__unused id self, __unused SEL _cmd)
{
	return 0;
}

/* ---- Libraries & Functions ---- */
struct op2_library {
	NSData *data;
	struct op2_metallib info;
	struct op2_metallib_function *functions;
	NSArray *names;
	NSString *label;
	op2mtl_library *gpu;   /* G5b: made on first pipeline; gpuTried so a failure is not retried */
	BOOL gpuTried;
};

struct op2_function {
	id library;
	struct op2_metallib_function f;
	NSString *name;
	NSString *label;
	struct op2mtl_constant fc[OP2MTL_MAX_FC];   /* its MTLFunctionConstantValues, by index */
	unsigned nfc;
};

static void
libraryFree(void *state)
{
	struct op2_library *lib = (struct op2_library *)state;
	if (lib->gpu)
		M.library_free(lib->gpu);
	free(lib->functions);
	lib->data = nil;
	lib->names = nil;
	lib->label = nil;
	free(lib);
}

static void
libraryDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gLibraryClass, libraryFree);
}

static struct op2_library *
libraryOf(id self)
{
	void **slot = stateOf(self);
	return slot != NULL ? (struct op2_library *)*slot : NULL;
}

static id
libraryFunctionNames(id self, __unused SEL _cmd)
{
	struct op2_library *lib = libraryOf(self);
	return lib != NULL ? lib->names : [NSArray array];
}

OP2_RETURNS_RETAINED static id
libraryNewFunction(id self, __unused SEL _cmd, NSString *name)
{
	struct op2_library *lib = libraryOf(self);
	if (lib == NULL || gFunctionClass == Nil) {
		return nil;
	}
	const char *needle = [name UTF8String];
	size_t nlen = strlen(needle);

	for (uint32_t i = 0; i < lib->info.count; i++) {
		if (lib->functions[i].name_length == nlen &&
		    strncmp(lib->functions[i].name, needle, nlen) == 0) {
			id fn = [[gFunctionClass alloc] init];
			struct op2_function *f = calloc(1, sizeof(*f));
			void **slot = stateOf(fn);
			if (f && slot) {
				f->library = self;
				f->f = lib->functions[i];
				f->name = [name copy];
				*slot = f;
				return fn;
			}
			free(f);
			return nil;
		}
	}
	op2_log(@"G newFunction %@: not in library %@", name, lib->label);
	return nil;
}

/* one line (<= 127 chars) to the kernel log, as 16 scalars of 8 bytes */
static void
kernelLog(const char *line)
{
	static io_connect_t conn;
	if (!conn) {
		io_service_t s = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("OP2GPU"));
		if (!s) return;
		IOServiceOpen(s, mach_task_self(), 0, &conn);
		IOObjectRelease(s);
		if (!conn) return;
	}
	uint64_t w[16] = {0};
	size_t n = strlen(line);
	if (n > 127) n = 127;
	memcpy(w, line, n);
	IOConnectCallScalarMethod(conn, 0x7c, w, 16, NULL, NULL);
}

/*
 * Function constants (G5b): the setters of MTLFunctionConstantValues are hooked to keep each value on the
 * object (an associated NSMutableData of op2mtl_constant), and a function made with them copies them.
 * Values set by name cannot be matched to an index here: they are logged.
 */
static char kFCKey;
static IMP gFCSetIndex, gFCSetRange, gFCSetName;
static struct op2_function *functionOf(id self);

static unsigned
fcSize(NSUInteger t)
{
	if (t >= 3 && t <= 6) return 4 * (unsigned)(t - 2);           /* float..float4 */
	if (t >= 16 && t <= 19) return 2 * (unsigned)(t - 15);        /* half..half4 */
	if (t >= 29 && t <= 36) return 4 * (unsigned)((t - 29) % 4 + 1);   /* int/uint vectors */
	if (t >= 37 && t <= 44) return 2 * (unsigned)((t - 37) % 4 + 1);   /* short/ushort */
	if (t >= 45 && t <= 56) return (unsigned)((t - 45) % 4 + 1);       /* char/uchar/bool */
	return 4;
}

static void
fcStore(id obj, const void *v, NSUInteger type, NSUInteger index)
{
	if (!obj || !v)
		return;
	NSMutableData *d = objc_getAssociatedObject(obj, &kFCKey);
	if (!d) {
		d = [NSMutableData data];
		objc_setAssociatedObject(obj, &kFCKey, d, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
	}
	struct op2mtl_constant c;
	memset(&c, 0, sizeof c);
	c.index = (uint32_t)index;
	unsigned sz = fcSize(type);
	if (sz > sizeof c.bits) {
		op2_log(@"G function constant %lu: type %lu is %u bytes, only 8 kept", (unsigned long)index,
		        (unsigned long)type, sz);
		sz = sizeof c.bits;
	}
	memcpy(&c.bits, v, sz);
	struct op2mtl_constant *a = d.mutableBytes;
	NSUInteger n = d.length / sizeof c;
	for (NSUInteger i = 0; i < n; i++)
		if (a[i].index == c.index) {
			a[i] = c;
			return;
		}
	[d appendBytes:&c length:sizeof c];
}

static void
fcSetIndex(id self, SEL cmd, const void *v, NSUInteger type, NSUInteger index)
{
	fcStore(self, v, type, index);
	((void (*)(id, SEL, const void *, NSUInteger, NSUInteger))gFCSetIndex)(self, cmd, v, type, index);
}

static void
fcSetRange(id self, SEL cmd, const void *v, NSUInteger type, NSRange r)
{
	unsigned sz = fcSize(type);
	for (NSUInteger i = 0; v && i < r.length; i++)
		fcStore(self, (const uint8_t *)v + i * sz, type, r.location + i);
	((void (*)(id, SEL, const void *, NSUInteger, NSRange))gFCSetRange)(self, cmd, v, type, r);
}

static void
fcSetName(id self, SEL cmd, const void *v, NSUInteger type, NSString *name)
{
	op2_log(@"G function constant set by name %@: not passed to the GPU", name);
	((void (*)(id, SEL, const void *, NSUInteger, NSString *))gFCSetName)(self, cmd, v, type, name);
}

static void
installFCHooks(void)
{
	Class c = objc_getClass("MTLFunctionConstantValues");
	if (!c)
		return;
	/* +alloc may hand out a private subclass that overrides the setters: hook the class of a real one */
	id probe = [[c alloc] init];
	Class k = probe ? [probe class] : c;
	gFCSetIndex = class_replaceMethod(k, sel_registerName("setConstantValue:type:atIndex:"), (IMP)fcSetIndex, "v@:^vQQ");
	gFCSetRange = class_replaceMethod(k, sel_registerName("setConstantValues:type:withRange:"), (IMP)fcSetRange,
	                                  "v@:^vQ{_NSRange=QQ}");
	gFCSetName = class_replaceMethod(k, sel_registerName("setConstantValue:type:withName:"), (IMP)fcSetName, "v@:^vQ@");
	if (!gFCSetIndex || !gFCSetRange || !gFCSetName)
		op2_log(@"G function constant hooks: index %d range %d name %d", gFCSetIndex != NULL,
		        gFCSetRange != NULL, gFCSetName != NULL);
}

OP2_RETURNS_RETAINED static id
libraryNewFunctionConstants(id self, SEL _cmd, NSString *name, id constants, __unused NSError **error)
{
	id fn = libraryNewFunction(self, _cmd, name);
	struct op2_function *f = fn ? functionOf(fn) : NULL;
	NSData *d = constants ? objc_getAssociatedObject(constants, &kFCKey) : nil;
	if (f && d) {
		NSUInteger n = MIN(d.length / sizeof(struct op2mtl_constant), (NSUInteger)OP2MTL_MAX_FC);
		memcpy(f->fc, d.bytes, n * sizeof(struct op2mtl_constant));
		f->nfc = (unsigned)n;
	}

	return fn;
}

#ifndef MTLLibraryTypeExecutable
#define MTLLibraryTypeExecutable 0
#endif

static unsigned long
libraryType(__unused id self, __unused SEL _cmd)
{
	return MTLLibraryTypeExecutable;
}

static void
functionFree(void *state)
{
	struct op2_function *f = (struct op2_function *)state;
	f->library = nil;
	f->name = nil;
	f->label = nil;
	free(f);
}

static void
functionDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gFunctionClass, functionFree);
}

static struct op2_function *
functionOf(id self)
{
	void **slot = stateOf(self);
	return slot != NULL ? (struct op2_function *)*slot : NULL;
}

static id
functionName(id self, __unused SEL _cmd)
{
	struct op2_function *f = functionOf(self);
	return f != NULL ? f->name : nil;
}

static unsigned long
functionType(id self, __unused SEL _cmd)
{
	struct op2_function *f = functionOf(self);
	return f != NULL ? f->f.type : 0;
}

OP2_RETURNS_RETAINED static id
libraryMake(NSData *data, NSString *label, NSError **error)
{
	const char *why = NULL;
	const uint8_t *thin = NULL;
	size_t thin_size = 0;
	struct op2_metallib info;
	struct op2_metallib_function *funcs = NULL;

	if (op2_metallib_thin([data bytes], [data length], &thin, &thin_size, &why) != 0) {
		if (error) {
			*error = [NSError errorWithDomain:@"OP2MetalLibraryDomain" code:1 userInfo:@{NSLocalizedDescriptionKey: [NSString stringWithUTF8String:why ? why : "thin failed"]}];
		}
		return nil;
	}

	if (op2_metallib_parse(thin, thin_size, &info, NULL, 0, &why) != 0) {
		if (error) {
			*error = [NSError errorWithDomain:@"OP2MetalLibraryDomain" code:2 userInfo:@{NSLocalizedDescriptionKey: [NSString stringWithUTF8String:why ? why : "parse failed"]}];
		}
		return nil;
	}

	funcs = calloc(info.count ? info.count : 1, sizeof(*funcs));
	if (funcs == NULL || op2_metallib_parse(thin, thin_size, &info, funcs, info.count, &why) != 0) {
		free(funcs);
		return nil;
	}

	NSMutableArray *names = [NSMutableArray arrayWithCapacity:info.count];
	for (uint32_t i = 0; i < info.count; i++) {
		NSString *n = [[NSString alloc] initWithBytes:funcs[i].name length:funcs[i].name_length encoding:NSUTF8StringEncoding];
		if (n) {
			[names addObject:n];
		}
	}

	id libObj = [[gLibraryClass alloc] init];
	struct op2_library *lib = calloc(1, sizeof(*lib));
	void **slot = stateOf(libObj);
	if (lib && slot) {
		lib->data = data;
		lib->info = info;
		lib->functions = funcs;
		lib->names = [names copy];
		lib->label = [label copy];
		*slot = lib;
		return libObj;
	}
	free(funcs);
	free(lib);
	return nil;
}

OP2_RETURNS_RETAINED static id
deviceNewLibraryURL(id self, __unused SEL _cmd, NSURL *url, NSError **error)
{
	gDeviceInstance = self;
	NSData *data = [NSData dataWithContentsOfURL:url options:0 error:error];
	if (data == nil) {
		return nil;
	}
	return libraryMake(data, [url path], error);
}

OP2_RETURNS_RETAINED static id
deviceNewLibraryFile(id self, SEL _cmd, NSString *path, NSError **error)
{
	return deviceNewLibraryURL(self, _cmd, [NSURL fileURLWithPath:path], error);
}

OP2_RETURNS_RETAINED static id
deviceNewLibraryData(id self, __unused SEL _cmd, NSData *data, NSError **error)
{
	gDeviceInstance = self;
	return libraryMake(data, @"data", error);
}

OP2_RETURNS_RETAINED static id
deviceNewDefaultLibraryBundle(id self, SEL _cmd, NSBundle *bundle, NSError **error)
{
	NSURL *url = [bundle URLForResource:@"default" withExtension:@"metallib"];
	if (url == nil) {
		if (error) {
			*error = [NSError errorWithDomain:@"OP2MetalLibraryDomain" code:404 userInfo:@{NSLocalizedDescriptionKey: @"default.metallib not found"}];
		}
		return nil;
	}
	return deviceNewLibraryURL(self, _cmd, url, error);
}

OP2_RETURNS_RETAINED static id
deviceNewDefaultLibrary(id self, SEL _cmd)
{
	return deviceNewDefaultLibraryBundle(self, _cmd, [NSBundle mainBundle], NULL);
}

/* ================================ G5b: samplers, pipelines, render passes ================================ */

static Class gSamplerClass;

/* ---- Sampler states ---- */
static void
samplerFree(void *state)
{
	if (state)
		M.sampler_free((op2mtl_sampler *)state);
}

static void
samplerDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gSamplerClass, samplerFree);
}

static op2mtl_sampler *
samplerOf(id s)
{
	void **slot = s ? stateOf(s) : NULL;
	return slot ? (op2mtl_sampler *)*slot : NULL;
}

OP2_RETURNS_RETAINED static id
deviceNewSampler(__unused id self, __unused SEL _cmd, MTLSamplerDescriptor *d)
{
	if (gSamplerClass == Nil)
		return nil;
	id s = [[gSamplerClass alloc] init];
	void **slot = stateOf(s);
	op2mtl_device *dev = mtl();
	if (dev && d && slot) {
		struct op2mtl_sampler_desc sd = {
			.min_filter = (uint32_t)d.minFilter, .mag_filter = (uint32_t)d.magFilter,
			.mip_filter = (uint32_t)d.mipFilter, .s = (uint32_t)d.sAddressMode,
			.t = (uint32_t)d.tAddressMode, .r = (uint32_t)d.rAddressMode,
			.normalized = d.normalizedCoordinates, .lod_min = d.lodMinClamp, .lod_max = d.lodMaxClamp,
		};
		*slot = M.sampler_new(dev, &sd);
	}
	return s;
}

/* ---- Render pipeline states ---- */
struct op2_pipeline {
    id vertexLibrary, fragmentLibrary;
	op2mtl_pipeline *gpu;   /* NULL: did not compile (logged); draws with it are skipped */
	char v[64], f[64];      /* function names, for the log */
	unsigned serial;
};

static void
pipelineFree(void *state)
{
	struct op2_pipeline *p = (struct op2_pipeline *)state;
	if (p->gpu)
		M.pipeline_free(p->gpu);
    p->vertexLibrary = p->fragmentLibrary = nil;
	free(p);
}

static void
pipelineDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gPipelineClass, pipelineFree);
}

static struct op2_pipeline *
pipelineOf(id p)
{
	void **slot = p ? stateOf(p) : NULL;
	return slot ? (struct op2_pipeline *)*slot : NULL;
}

/* the library on the GPU side, made once (a failure is logged once and not retried) */
static op2mtl_library *
libraryGPU(struct op2_library *lib)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&lock);
	if (!lib->gpuTried) {
		lib->gpuTried = YES;
		lib->gpu = M.library_new(gMtl, lib->data.bytes, lib->data.length);
		if (!lib->gpu)
			op2_log(@"G library %@ not on the GPU: %s", lib->label, M.last_error());
	}
	pthread_mutex_unlock(&lock);
	return lib->gpu;
}

static BOOL
fillFunction(struct op2mtl_function *out, id fn, char *name, size_t cap)
{
	struct op2_function *f = fn ? functionOf(fn) : NULL;
	struct op2_library *lib = f ? libraryOf(f->library) : NULL;
	op2mtl_library *gl = lib ? libraryGPU(lib) : NULL;
	if (!gl)
		return NO;
	strlcpy(name, [f->name UTF8String], cap);
	out->library = gl;
	out->name = name;
	out->num_constants = f->nfc;
	memcpy(out->constants, f->fc, f->nfc * sizeof f->fc[0]);
	return YES;
}


/* Immutable Metal PSOs. Compare only data the backend consumes, never
 * struct padding. The value retains its libraries, so a freed library's
 * address cannot accidentally hit a live entry. NSCache is thread-safe,
 * bounded and can evict entries on memory pressure. */
static NSCache *sumirePipelines(void)
{
    static NSCache *cache;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *prog = getprogname();
        if (prog && (!strcmp(prog, "backboardd") || !strcmp(prog, "SpringBoard"))) {
            cache = [NSCache new];
            cache.countLimit = 64;
        }
    });
    return cache;
}

static NSData *
sumireKey(op2mtl_device *dev, const struct op2mtl_pipeline_desc *d)
{
    NSMutableData *data = [NSMutableData dataWithCapacity:1536];
#define APPEND(x) [data appendBytes:&(x) length:sizeof(x)]
    APPEND(dev);
    APPEND(d->sample_count);
    for (unsigned s = 0; s != 2; ++s) {
        const struct op2mtl_function *fn = s ? &d->fragment : &d->vertex;
        if (!fn->name || strlen(fn->name) >= 63 || fn->num_constants > OP2MTL_MAX_FC)
            return nil;
        APPEND(fn->library);
        [data appendBytes:fn->name length:strlen(fn->name) + 1];
        APPEND(fn->num_constants);
        for (unsigned i = 0; i < fn->num_constants; ++i) {
            APPEND(fn->constants[i].index);
            APPEND(fn->constants[i].bits);
        }
    }
    _Static_assert(sizeof(struct op2mtl_vertex_attribute) == 3 * sizeof(uint32_t), "attribute layout");
    _Static_assert(sizeof(struct op2mtl_vertex_layout) == 3 * sizeof(uint32_t), "vertex layout");
    APPEND(d->attributes);
    APPEND(d->layouts);
    for (unsigned i = 0; i < OP2MTL_MAX_COLOR; ++i) {
        const struct op2mtl_color_attachment *c = &d->color[i];
        APPEND(c->pixel_format); APPEND(c->blending);
        APPEND(c->rgb_op); APPEND(c->alpha_op);
        APPEND(c->src_rgb); APPEND(c->dst_rgb);
        APPEND(c->src_alpha); APPEND(c->dst_alpha);
        APPEND(c->write_mask);
    }
#undef APPEND
    return [data copy];
}

static unsigned gSumireHit, gSumireMiss, gSumireBad, gSumireDropped;
static void
sumireReportPSO(void)
{
    char line[128];
    snprintf(line, sizeof line, "V39 pso %.20s hit=%u miss=%u fail=%u promoted=%u drop=%u",
        getprogname(), __atomic_load_n(&gSumireHit, __ATOMIC_RELAXED),
        __atomic_load_n(&gSumireMiss, __ATOMIC_RELAXED),
        __atomic_load_n(&gSumireBad, __ATOMIC_RELAXED),
        __atomic_load_n(&gSumirePromoted, __ATOMIC_RELAXED),
        __atomic_load_n(&gSumireDropped, __ATOMIC_RELAXED));
    kernelLog(line);
#define COUNT(x) __atomic_load_n(&gSumire##x, __ATOMIC_RELAXED)
    snprintf(line, sizeof line, "V40 mrt %.16s tmp=%u ok=%u no43=%u other=%u begin=%u lock=%u",
        getprogname(), COUNT(Transient), COUNT(MRT), COUNT(Missing43),
        COUNT(MissingOther), COUNT(BeginFail), COUNT(LockFail));
#undef COUNT
    kernelLog(line);
}

OP2_RETURNS_RETAINED static id
deviceNewRenderPipelineState(__unused id self, __unused SEL _cmd, MTLRenderPipelineDescriptor *pd,
                             __unused NSError **error)
{
	if (gPipelineClass == Nil)
		return nil;
	id pipeline = [[gPipelineClass alloc] init];
	struct op2_pipeline *p = calloc(1, sizeof *p);
	void **slot = stateOf(pipeline);
	if (!p || !slot) {
		free(p);
		return pipeline;
	}
	*slot = p;
	static unsigned serial;
    p->serial = __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED);
	op2mtl_device *dev = mtl();
	if (!dev || !pd)
		return pipeline;

	struct op2mtl_pipeline_desc *d = calloc(1, sizeof *d);
	if (!d)
		return pipeline;
	id vf = pd.vertexFunction, ff = pd.fragmentFunction;
    if (!fillFunction(&d->vertex, vf, p->v, sizeof p->v) ||
        !fillFunction(&d->fragment, ff, p->f, sizeof p->f)) {
		op2_log(@"G pipeline #%u: vertex %@ / fragment %@ not on the GPU", p->serial, pd.vertexFunction.name,
		        pd.fragmentFunction.name);
		free(d);
		return pipeline;
	}
	MTLVertexDescriptor *vd = pd.vertexDescriptor;
	for (unsigned i = 0; vd && i < OP2MTL_MAX_ATTRIBS; i++) {
		MTLVertexAttributeDescriptor *a = vd.attributes[i];
		d->attributes[i] = (struct op2mtl_vertex_attribute){ (uint32_t)a.format, (uint32_t)a.offset,
		                                                     (uint32_t)a.bufferIndex };

	}
	for (unsigned i = 0; vd && i < OP2MTL_MAX_BUFFERS; i++) {
		MTLVertexBufferLayoutDescriptor *l = vd.layouts[i];
		d->layouts[i] = (struct op2mtl_vertex_layout){ (uint32_t)l.stride, (uint32_t)l.stepFunction,
		                                               (uint32_t)l.stepRate };
	}

	for (unsigned i = 0; i < OP2MTL_MAX_COLOR; i++) {
		MTLRenderPipelineColorAttachmentDescriptor *c = pd.colorAttachments[i];
		d->color[i] = (struct op2mtl_color_attachment){
			.pixel_format = (uint32_t)c.pixelFormat, .blending = c.blendingEnabled,
			.rgb_op = (uint32_t)c.rgbBlendOperation, .alpha_op = (uint32_t)c.alphaBlendOperation,
			.src_rgb = (uint32_t)c.sourceRGBBlendFactor, .dst_rgb = (uint32_t)c.destinationRGBBlendFactor,
			.src_alpha = (uint32_t)c.sourceAlphaBlendFactor, .dst_alpha = (uint32_t)c.destinationAlphaBlendFactor,
			.write_mask = (uint32_t)c.writeMask,
		};
	}
    d->sample_count = pd.sampleCount ? (uint32_t)pd.sampleCount : 1;
    for (unsigned i = 0; i < OP2MTL_MAX_COLOR; ++i)
        if (d->color[i].pixel_format == MTLPixelFormatBGR5A1Unorm && sumireBackboard())
            d->color[i].pixel_format = MTLPixelFormatBGRA8Unorm;

    NSCache *cache = sumirePipelines();
    NSData *key = cache ? sumireKey(dev, d) : nil;
    if (key) {
        id reused = [cache objectForKey:key];
        if (reused) {
            free(d);
            unsigned n = __atomic_add_fetch(&gSumireHit, 1, __ATOMIC_RELAXED);
            if (n <= 3 || !(n % 64)) sumireReportPSO();
            return reused;
        }
        __atomic_add_fetch(&gSumireMiss, 1, __ATOMIC_RELAXED);
        p->vertexLibrary = functionOf(vf)->library;
        p->fragmentLibrary = functionOf(ff)->library;
    }

	uint64_t t0 = mach_absolute_time();
	p->gpu = M.pipeline_new(dev, d);
	sumireTiming(SumirePipeline, t0, mach_absolute_time());
    if (p->gpu && key) [cache setObject:pipeline forKey:key];
    if (!p->gpu) __atomic_add_fetch(&gSumireBad, 1, __ATOMIC_RELAXED);
    if (p->serial == 1 || !(p->serial % 64)) sumireReportPSO();
	if (!p->gpu)
		op2_trace("P%u error: %.100s", p->serial, M.last_error());
	free(d);
	return pipeline;
}

/* ---- Render command encoders ---- */
struct op2_encoder {
    uint64_t started, waitTicks;
	BOOL gpu;                 /* a pass is open on the GPU; every call below is a no-op otherwise */
	BOOL drawable;            /* the bound pipeline compiled */
	id pipeline;
	__unsafe_unretained id buf[2][OP2MTL_MAX_BUFFERS];   /* stage 0 vertex, 1 fragment: for offsets + trace */
	NSUInteger off[2][OP2MTL_MAX_BUFFERS];
};

/* Time spent in a render pass includes encoding, resource binds and
 * lazy shader work. It is wall time and may overlap pipeline spans. */
static uint64_t sumirePassTicks, sumireLockTicks, sumirePassMax, sumirePassWindow;
static unsigned sumirePassCount;
static void
sumireRecordPass(uint64_t start, uint64_t wait, uint64_t end)
{
    if (!sumirePassWindow) sumirePassWindow = start;
    uint64_t cost = end - start;
    sumirePassTicks += cost;
    sumireLockTicks += wait;
    if (cost > sumirePassMax) sumirePassMax = cost;
    ++sumirePassCount;
    char line[128];
    if (cost >= 100 * 19200ULL || wait >= 50 * 19200ULL) {
        snprintf(line, sizeof line, "V39 slow %.16s pass=%llu:%llu lock_us=%llu",
                 getprogname(), start, end, wait * 10 / 192);
        kernelLog(line);
    }
    if (end - sumirePassWindow >= 19200000ULL) {
        snprintf(line, sizeof line, "V39 enc %.16s t=%llu:%llu n=%u ms=%llu max_us=%llu lock_us=%llu",
             getprogname(), sumirePassWindow, end, sumirePassCount, sumirePassTicks / 19200,
             sumirePassMax * 10 / 192, sumireLockTicks * 10 / 192);
        sumirePassCount = 0;
        sumirePassTicks = sumireLockTicks = sumirePassMax = 0;
        sumirePassWindow = end;
        kernelLog(line);
    }
}



/* per process, under gPassLock */
static struct {
	unsigned commits, draws, failed, skipped, reports, traced;
	double waitMs, maxMs;
} gStat;

static void
encoderClose(struct op2_encoder *e)
{
	if (e && e->gpu) {
        M.pass_end(gMtl);
        sumireRecordPass(e->started, e->waitTicks, mach_absolute_time());
        e->pipeline = nil;
		e->gpu = NO;
		pthread_mutex_unlock(&gPassLock);
	}
}

static void
encoderFree(void *state)
{
	encoderClose((struct op2_encoder *)state);   /* an encoder dropped without endEncoding must not hold the lock */
	free(state);
}

static void
encoderDealloc(__unsafe_unretained id self, SEL _cmd)
{
	deallocWith(self, _cmd, gRenderEncoderClass, encoderFree);
}

static struct op2_encoder *
encOf(id self)
{
	void **slot = stateOf(self);
	struct op2_encoder *e = slot ? (struct op2_encoder *)*slot : NULL;
	return e && e->gpu ? e : NULL;
}

static id
commandBufferRenderEncoder(id self, __unused SEL _cmd, MTLRenderPassDescriptor *rpd)
{
	if (gRenderEncoderClass == Nil)
		return nil;
	id enc = [[gRenderEncoderClass alloc] init];
	struct op2_encoder *e = calloc(1, sizeof *e);
	void **slot = stateOf(enc);
	if (!e || !slot) {
		free(e);
		return enc;
	}
	*slot = e;
	if (!gMtl || !rpd)
		return enc;

	struct op2mtl_pass_attachment att[OP2MTL_MAX_COLOR];
	memset(att, 0, sizeof att);
	BOOL any = NO;
	for (unsigned i = 0; i < OP2MTL_MAX_COLOR; i++) {
		MTLRenderPassColorAttachmentDescriptor *a = rpd.colorAttachments[i];
		id tex = a.texture;
		if (!tex)
			continue;
		struct op2_texture *t = textureOf(tex);
		if (!t || !t->gpu) {
            __atomic_add_fetch(&gSumireDropped, 1, __ATOMIC_RELAXED);
            unsigned *why = t && t->pixelFormat == 43 ? &gSumireMissing43 : &gSumireMissingOther;
            unsigned drops = __atomic_add_fetch(why, 1, __ATOMIC_RELAXED);
            if (drops == 1 || !(drops % 128)) sumireReportPSO();
            op2_log(@"G pass skipped: colour %u (fmt %lu) %lux%lu is not a GPU texture", i, t ? (unsigned long)t->pixelFormat : 0UL, t ? (unsigned long)t->width : 0UL, t ? (unsigned long)t->height : 0UL);
			return enc;
		}
		MTLClearColor cc = a.clearColor;
		att[i] = (struct op2mtl_pass_attachment){ .texture = t->gpu, .load_action = (uint32_t)a.loadAction,
		                                          .clear = { cc.red, cc.green, cc.blue, cc.alpha } };

		any = YES;
	}
	if (!any)
		return enc;
    /* Inter-thread nested WebKit passes must still be bounded. */
    uint64_t requested = mach_absolute_time();
    while (pthread_mutex_trylock(&gPassLock) != 0) {
        if (mach_absolute_time() - requested >= 19200000ULL) {
            __atomic_add_fetch(&gSumireDropped, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&gSumireLockFail, 1, __ATOMIC_RELAXED);
            kernelLog("V39 pass dropped lock=1000ms");
            return enc;
        }
        usleep(1000);
    }
    e->started = mach_absolute_time();
    e->waitTicks = e->started - requested;
    if (!M.pass_begin(gMtl, att)) {
        __atomic_add_fetch(&gSumireBeginFail, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&gSumireDropped, 1, __ATOMIC_RELAXED);
		op2_log(@"G pass: %s", M.last_error());
		pthread_mutex_unlock(&gPassLock);
		return enc;
	}
    if (att[0].texture && att[1].texture) {
        unsigned n = __atomic_add_fetch(&gSumireMRT, 1, __ATOMIC_RELAXED);
        if (n == 1 || !(n % 256)) sumireReportPSO();
    }
    M.set_pipeline(gMtl, NULL);   /* nothing carries over from another pass */
	e->gpu = YES;
	void **cslot = stateOf(self);
	struct op2_cmd_buf *cb = cslot ? (struct op2_cmd_buf *)*cslot : NULL;
	if (cb)
		cb->work = YES;
	return enc;
}

static void
renderEndEncoding(id self, SEL _cmd)
{

	void **slot = stateOf(self);
	encoderClose(slot ? (struct op2_encoder *)*slot : NULL);
	struct objc_super sup = { self, class_getSuperclass(gRenderEncoderClass) };
	if (class_respondsToSelector(class_getSuperclass(gRenderEncoderClass), _cmd))
		((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, _cmd);
}

static void
encSetPipeline(id self, __unused SEL _cmd, id pipeline)
{
	struct op2_encoder *e = encOf(self);
	if (!e)
		return;
	struct op2_pipeline *p = pipelineOf(pipeline);
	e->pipeline = pipeline;
	e->drawable = p && p->gpu;
	M.set_pipeline(gMtl, p ? p->gpu : NULL);
}

static void
encSetViewport(id self, __unused SEL _cmd, MTLViewport v)
{
    if (encOf(self))
        M.set_viewport(gMtl, v.originX, v.originY, v.width, v.height, v.znear, v.zfar);
}

static void
encSetScissor(id self, __unused SEL _cmd, MTLScissorRect r)
{
    if (encOf(self))
        M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
}

/* a buffer that is not a GPU buffer (newBufferWithBytesNoCopy) goes in as a copy of its bytes from offset */
static void
encBind(struct op2_encoder *e, unsigned st, id buffer, NSUInteger offset, NSUInteger index)
{
	if (index >= OP2MTL_MAX_BUFFERS)
		return;
	e->buf[st][index] = buffer;
	e->off[st][index] = offset;
	struct op2_buffer *b = buffer ? bufferOf(buffer) : NULL;
	if (!b) {
		M.set_buffer(gMtl, st, (unsigned)index, NULL, 0);
	} else if (b->gpu) {
		M.set_buffer(gMtl, st, (unsigned)index, b->gpu, offset);
	} else if (offset < b->length) {
		op2_log(@"G %s buffer %lu is CPU memory: copied at bind", st ? "fragment" : "vertex", (unsigned long)index);
		M.set_bytes(gMtl, st, (unsigned)index, (const uint8_t *)b->bytes + offset, b->length - offset);
	}
}

static void
encSetVertexBuffer(id self, __unused SEL _cmd, id buffer, NSUInteger offset, NSUInteger index)
{
	struct op2_encoder *e = encOf(self);
	if (e)
		encBind(e, 0, buffer, offset, index);
}

static void
encSetFragmentBuffer(id self, __unused SEL _cmd, id buffer, NSUInteger offset, NSUInteger index)
{
	struct op2_encoder *e = encOf(self);
	if (e)
		encBind(e, 1, buffer, offset, index);
}

static void
encSetOffset(struct op2_encoder *e, unsigned st, NSUInteger offset, NSUInteger index)
{
	if (index >= OP2MTL_MAX_BUFFERS)
		return;
	struct op2_buffer *b = e->buf[st][index] ? bufferOf(e->buf[st][index]) : NULL;
	if (b && b->gpu) {
		e->off[st][index] = offset;
		M.set_buffer_offset(gMtl, st, (unsigned)index, offset);
	} else if (b) {
		encBind(e, st, e->buf[st][index], offset, index);
	}
}

static void
encSetVertexBufferOffset(id self, __unused SEL _cmd, NSUInteger offset, NSUInteger index)
{
	struct op2_encoder *e = encOf(self);
	if (e)
		encSetOffset(e, 0, offset, index);
}

static void
encSetFragmentBufferOffset(id self, __unused SEL _cmd, NSUInteger offset, NSUInteger index)
{
	struct op2_encoder *e = encOf(self);
	if (e)
		encSetOffset(e, 1, offset, index);
}

static void
encSetBytes(id self, unsigned st, const void *bytes, NSUInteger length, NSUInteger index)
{
	struct op2_encoder *e = encOf(self);
	if (!e || index >= OP2MTL_MAX_BUFFERS)
		return;
	e->buf[st][index] = nil;
	M.set_bytes(gMtl, st, (unsigned)index, bytes, length);

}

static void
encSetVertexBytes(id self, __unused SEL _cmd, const void *bytes, NSUInteger length, NSUInteger index)
{
	encSetBytes(self, 0, bytes, length, index);
}

static void
encSetFragmentBytes(id self, __unused SEL _cmd, const void *bytes, NSUInteger length, NSUInteger index)
{
	encSetBytes(self, 1, bytes, length, index);
}

/* the surface's current 4:2:0 frame (Y plane + interleaved CbCr) -> BGRA, into the texture's GPU copy */
static void
textureUploadYUV(struct op2_texture *t)
{
	IOSurfaceRef s = (IOSurfaceRef)t->iosurface;
	uint32_t seed = IOSurfaceGetSeed(s);
	if (seed == t->yuvSeed)
		return;
	uint32_t w = (uint32_t)t->width, h = (uint32_t)t->height;
	if (!t->yuvBuf)
		t->yuvBuf = malloc((size_t)w * h * 4);
	if (!t->yuvBuf || IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL) != 0)
		return;
	const uint8_t *yp = IOSurfaceGetBaseAddressOfPlane(s, 0), *cp = IOSurfaceGetBaseAddressOfPlane(s, 1);
	size_t ys = IOSurfaceGetBytesPerRowOfPlane(s, 0), cs = IOSurfaceGetBytesPerRowOfPlane(s, 1);
	uint32_t pw = (uint32_t)IOSurfaceGetWidthOfPlane(s, 0), ph = (uint32_t)IOSurfaceGetHeightOfPlane(s, 0);
	if (pw < w) w = pw;
	if (ph < h) h = ph;
	OSType fmt = IOSurfaceGetPixelFormat(s);
	BOOL full = (fmt == '420f');
	/* BT.709 for HD, BT.601 below 720 lines; 16.16 fixed point */
	BOOL hd = h >= 720;
	int crv = hd ? 103206 : 91881, cbu = hd ? 121609 : 116130, cgu = hd ? 12276 : 22554, cgv = hd ? 30679 : 46802;
	int ym = full ? 65536 : 76309, yo = full ? 0 : 16;
	if (!full) { crv = crv * 255 / 224; cbu = cbu * 255 / 224; cgu = cgu * 255 / 224; cgv = cgv * 255 / 224; }
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *yr = yp + y * ys, *cr = cp + (y / 2) * cs;
		uint8_t *o = t->yuvBuf + (size_t)y * w * 4;
		for (uint32_t x = 0; x < w; x++) {
			int Y = (yr[x] - yo) * ym, U = cr[(x & ~1u)] - 128, V = cr[(x & ~1u) + 1] - 128;
			int r = (Y + crv * V) >> 16, g = (Y - cgu * U - cgv * V) >> 16, b = (Y + cbu * U) >> 16;
			o[4 * x + 0] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
			o[4 * x + 1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
			o[4 * x + 2] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
			o[4 * x + 3] = 255;
		}
	}
	IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
	/* the decoder reuses its buffers: if a new frame landed while we read this one, the copy is half old, half
	 * new (a tear); keep the previous picture and convert again at the next bind */
	if (IOSurfaceGetSeed(s) != seed)
		return;
	M.texture_replace(t->gpu, 0, 0, 0, w, h, t->yuvBuf, (size_t)w * 4);
	t->yuvSeed = seed;
}

static void
encSetTexture(id self, unsigned st, id texture, NSUInteger index)
{
	if (!encOf(self))
		return;
	struct op2_texture *t = texture ? textureOf(texture) : NULL;


	if (t && t->src && t->srcUploaded != gFrameGen)
		textureUploadSource(t);
	if (t && t->yuv && t->iosurface)
		textureUploadYUV(t);

	if (t && !t->gpu) {
		static uint64_t sSeen[16];
		static unsigned sSeenN;
		unsigned k, isNew = 1;
		for (k = 0; k < sSeenN; k++)
			if (sSeen[k] == t->uniqueID)
				isNew = 0;
		if (isNew && sSeenN < 16)
			sSeen[sSeenN++] = t->uniqueID;
		if (isNew)
			op2_trace("P cpu tex %s %lu %lux%lu fmt %lu", st ? "fragment" : "vertex",
			    (unsigned long)index, (unsigned long)t->width, (unsigned long)t->height,
			    (unsigned long)t->pixelFormat);
	}
	M.set_texture(gMtl, st, (unsigned)index, t ? t->gpu : NULL);
}

static void
encSetVertexTexture(id self, __unused SEL _cmd, id texture, NSUInteger index)
{
	encSetTexture(self, 0, texture, index);
}

static void
encSetFragmentTexture(id self, __unused SEL _cmd, id texture, NSUInteger index)
{
	encSetTexture(self, 1, texture, index);
}

static void
encSetVertexSampler(id self, __unused SEL _cmd, id sampler, NSUInteger index)
{
	if (encOf(self))
		M.set_sampler(gMtl, 0, (unsigned)index, samplerOf(sampler));
}

static void
encSetFragmentSampler(id self, __unused SEL _cmd, id sampler, NSUInteger index)
{
	if (encOf(self))
		M.set_sampler(gMtl, 1, (unsigned)index, samplerOf(sampler));
}

/* private MTLRenderCommandEncoder SPI CA uses for video (YCbCr) layers: texture + sampler in one call.
 * Unimplemented before 2026-11-17: the video texture was never bound and video layers drew black. */
static void
encSetFragmentTextureSampler(id self, SEL _cmd, id texture, NSUInteger tindex, id sampler, NSUInteger sindex)
{
	encSetFragmentTexture(self, _cmd, texture, tindex);
	encSetFragmentSampler(self, _cmd, sampler, sindex);
}

static void
drawDone(BOOL ok)
{
	gStat.draws++;
	if (!ok) {
		gStat.failed++;
		op2_log(@"G draw failed: %s", M.last_error());
	}
}

static void
encDrawIndexed(id self, __unused SEL _cmd, NSUInteger prim, NSUInteger count, NSUInteger itype, id ibuf,
               NSUInteger ioff, NSUInteger instances)
{
	struct op2_encoder *e = encOf(self);
	if (!e)
		return;
	if (!e->drawable) {
		gStat.skipped++;
		return;
	}
	struct op2_buffer *ib = ibuf ? bufferOf(ibuf) : NULL;
	if (!ib || !ib->gpu) {
		gStat.skipped++;
		op2_log(@"G indexed draw skipped: the index buffer is not a GPU buffer");
		return;
	}
	drawDone(M.draw_indexed(gMtl, (uint32_t)prim, (uint32_t)count, (uint32_t)itype, ib->gpu, ioff,
	                        (uint32_t)(instances ? instances : 1)));
}

static void
encDrawIndexed1(id self, SEL _cmd, NSUInteger prim, NSUInteger count, NSUInteger itype, id ibuf, NSUInteger ioff)
{
	encDrawIndexed(self, _cmd, prim, count, itype, ibuf, ioff, 1);
}

static void
encDraw(id self, __unused SEL _cmd, NSUInteger prim, NSUInteger start, NSUInteger count, NSUInteger instances)
{
	struct op2_encoder *e = encOf(self);
	if (!e)
		return;
	if (!e->drawable) {
		gStat.skipped++;
		return;
	}
	drawDone(M.draw(gMtl, (uint32_t)prim, (uint32_t)start, (uint32_t)count, (uint32_t)(instances ? instances : 1)));
}

static void
encDraw1(id self, SEL _cmd, NSUInteger prim, NSUInteger start, NSUInteger count)
{
	encDraw(self, _cmd, prim, start, count, 1);
}



/*
 * A command buffer with GPU work: flush, then wait for the GPU before the buffer reports completed (its
 * handlers run after this, and CA reuses the surfaces and buffers they release). Synchronous on purpose for
 * the first milestone; the wait time is what the stats line reports.
 */
static void
gpuCommit(void)
{
	uint64_t queued = mach_absolute_time();
    pthread_mutex_lock(&gPassLock);
    uint64_t t0 = mach_absolute_time();
    if (t0 - queued > 50 * 19200ULL) {
        char note[112];
        snprintf(note, sizeof note, "V39 slow %.16s commit_lock=%llu:%llu", getprogname(), queued, t0);
        kernelLog(note);
    }
	uint64_t fence = M.commit(gMtl);
	uint64_t submittedAt = mach_absolute_time();
	BOOL done = M.wait(gMtl, fence, 2000000000ull);
	uint64_t finishedAt = mach_absolute_time();
	sumireTiming(SumireSubmit, t0, submittedAt);
	sumireTiming(SumireWait, submittedAt, finishedAt);
	double ms = msSince(t0);
	gStat.commits++;
	gFrameGen++;
	gStat.waitMs += ms;
	if (ms > gStat.maxMs)
		gStat.maxMs = ms;
	if (!done)
		op2_log(@"G command buffer: the GPU did not finish in 2 s (fence %llu)", fence);
	if (gStat.commits == 1 || (gStat.commits % 300 == 0 && gStat.reports < 40)) {
		gStat.reports++;
		char line[128];
		snprintf(line, sizeof line, "M %s: S %u commits, %u draws (%u failed, %u skipped), GPU %.1f ms avg %.1f max",
		         getprogname(), gStat.commits, gStat.draws, gStat.failed, gStat.skipped,
		         gStat.waitMs / gStat.commits, gStat.maxMs);
		kernelLog(line);
		gStat.maxMs = 0;
        sumireReportPSO();
	}

	pthread_mutex_unlock(&gPassLock);
}

/* ---- Device Property Providers ---- */
static id
deviceName(__unused id self, __unused SEL _cmd)
{
	return @"OnePlus 2 Adreno 430 (OP2Metal)";
}

static unsigned long long
deviceRegistryID(__unused id self, __unused SEL _cmd)
{
	return 0x00018994ULL;
}

static unsigned long long
deviceMaxBufferLength(__unused id self, __unused SEL _cmd)
{
	return 256ULL * 1024 * 1024; /* 256 MB */
}

static MTLSize
deviceMaxThreadsPerThreadgroup(__unused id self, __unused SEL _cmd)
{
	return MTLSizeMake(1024, 1024, 1024);
}

static NSUInteger
deviceFeatureProfile(__unused id self, __unused SEL _cmd)
{
	/*
	 * Return 1: Claims Apple1, Apple2, and Common1.
	 * Required for MPSDevice::GetMPSDevice and MPSKernel during SpringBoard init!
	 */
	return 1;
}

static BOOL
deviceSupportsFamily(__unused id self, __unused SEL _cmd, NSUInteger family)
{
	/* Claim Apple1 (1001), Apple2 (1002), Common1 (3001), Common2 (3002) */
	if (family == 1001 || family == 1002 || family == 3001 || family == 3002) {
		return YES;
	}
	return NO;
}

static unsigned long long
deviceIOSurfaceAlignment(__unused id self, __unused SEL _cmd)
{
	return 64ULL;
}

static NSUInteger
deviceMaxTextureDimension2D(__unused id self, __unused SEL _cmd)
{
	return 8192;
}

static NSUInteger
deviceMaxTextureDimension3D(__unused id self, __unused SEL _cmd)
{
	return 2048;
}

static NSUInteger
deviceMaxColorAttachments(__unused id self, __unused SEL _cmd)
{
	return 8;
}

static BOOL
deviceYes(__unused id self, __unused SEL _cmd)
{
	return YES;
}

static BOOL
deviceNo(__unused id self, __unused SEL _cmd)
{
	return NO;
}

static unsigned long long
deviceNoDedicatedMemory(__unused id self, __unused SEL _cmd)
{
	return 0;
}

static unsigned long long
deviceSharedMemory(__unused id self, __unused SEL _cmd)
{
	return 4096ULL * 1024 * 1024; /* 4GB LPDDR4 unified memory */
}

static BOOL
deviceSupportsFeatureSet(__unused id self, __unused SEL _cmd, unsigned long featureSet)
{
	/* Claim support for iOS GPUFamily1_v1 (0) through GPUFamily3_v2 (5), and Common1_v1 (8) */
	return (featureSet <= 5 || featureSet == 8);
}

/* Descriptor Stubs */
static const struct stubSpec {
	const char *selector;
	const char *cls;
	const char *base;
	const char *protocol;
} gStubSpecs[] = {
	{ "newDepthStencilStateWithDescriptor:", "OP2MetalDepthStencilState", "_MTLDepthStencilState", "MTLDepthStencilState" },
	{ "newComputePipelineStateWithFunction:error:", "OP2MetalComputePipelineState", "_MTLComputePipelineState", "MTLComputePipelineState" },
	{ "newEventWithOptions:", "OP2MetalEvent", "_MTLEvent", "MTLEvent" },
	{ "newFence", "OP2MetalFence", "_MTLFence", "MTLFence" },
};
#define STUB_COUNT (sizeof(gStubSpecs) / sizeof(gStubSpecs[0]))
static Class gStubClass[STUB_COUNT];

OP2_RETURNS_RETAINED static id
stubFactory(__unused id self, SEL _cmd)
{
	const char *called = sel_getName(_cmd);
	for (unsigned i = 0; i < STUB_COUNT; i++) {
		if (strcmp(gStubSpecs[i].selector, called) == 0) {
			if (gStubClass[i] == Nil) {
				return nil;
			}
			return [[gStubClass[i] alloc] init];
		}
	}
	return nil;
}

/* Helper to declare protocol families */
static void
declareProtocolFamily(Class cls, const char *prefix)
{
	unsigned int count = 0;
	Protocol * __unsafe_unretained * all = objc_copyProtocolList(&count);
	size_t len = strlen(prefix);

	for (unsigned int i = 0; i < count; i++) {
		const char *pName = protocol_getName(all[i]);
		if (strncmp(pName, prefix, len) == 0) {
			class_addProtocol(cls, all[i]);
			if (gProtocolCount < (sizeof(gProtocols) / sizeof(gProtocols[0]))) {
				gProtocols[gProtocolCount++] = all[i];
			}
		}
	}
	free(all);
}

static Class
makeCustomClass(const char *name, const char *baseName, const char *protocolFamily, IMP deallocImp)
{
	Class super = baseName ? objc_getClass(baseName) : Nil;
	if (super == Nil) {
		super = objc_getClass("NSObject");
	}
	Class cls = objc_allocateClassPair(super, name, 0);
	if (cls == Nil) {
		return Nil;
	}
	class_addIvar(cls, "_op2State", sizeof(void *), sizeof(void *) == 8 ? 3 : 2, "^v");
	if (protocolFamily) {
		declareProtocolFamily(cls, protocolFamily);
	}
	if (deallocImp) {
		class_addMethod(cls, sel_registerName("dealloc"), deallocImp, "v@:");
	}
	class_addMethod(cls, sel_registerName("device"), (IMP)objectDevice, "@@:");
	class_addMethod(cls, sel_registerName("methodSignatureForSelector:"), (IMP)deviceMethodSignature, "@@::");
	class_addMethod(cls, sel_registerName("forwardInvocation:"), (IMP)deviceForwardInvocation, "v@:@");
	return cls;
}

/* ---- OP2MetalDevice Initialization ---- */
OP2_INIT_METHOD static id
deviceInit(__attribute__((ns_consumed)) id self, SEL _cmd, unsigned int port)
{
	gAcceleratorPort = port;
	gDeviceInstance = self;
	(void)_cmd;

	return self;
}

static void
deviceInitLimits(__unused id self, __unused SEL _cmd)
{

}

static void
deviceRegisterDevices(id self, __unused SEL _cmd)
{

	if (gDeviceInstance == nil) {
		io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IOAcceleratorES"));
		if (!service) {
			service = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("IOAccelerator"));
		}
		id raw = [((Class)self) alloc];
		gDeviceInstance = ((id (*)(id, SEL, unsigned int))objc_msgSend)(raw, sel_registerName("initWithAcceleratorPort:"), service);
		if (service) {
			IOObjectRelease(service);
		}
	}
	if (!gDeviceAdded && gDeviceInstance != nil) {
		void (*pMTLAddDevice)(id) = (void (*)(id))dlsym(RTLD_DEFAULT, "MTLAddDevice");
		if (pMTLAddDevice) {

			pMTLAddDevice(gDeviceInstance);
			gDeviceAdded = YES;
		}
	}
}

/* Process Gate: metal=1/2/3 */
static BOOL
shownToThisProcess(void)
{
	char args[1024] = "";
	size_t size = sizeof(args) - 1;
	const char *prog = getprogname();
    if (!prog || sysctlbyname("kern.bootargs",args,&size,NULL,0) ||
        !size || size>sizeof(args)-1) return NO;
    const char *at=strstr(args,"metal=");
    if (!at || (at>args && at[-1]!=' ') || at[6]!='3' ||
        (at[7] && at[7]!=' ')) return NO;
    return strcmp(prog,"com.apple.WebKit.WebContent") && strcmp(prog,"mediaserverd");
}

/* Preferences crash frames are captured by XNU. */
/*
 * HomeButtonType 2 on an iPhone 6 Plus (round fable-34): Control Center's status bar asks UIKit's status-bar visual
 * provider for the regions of a part only the iPhone X layout has (-regionIdentifiersForPartWithIdentifier:, nil on
 * the 6 Plus provider), and UIKitCore hands that nil to -[NSSet setByAddingObjectsFromSet:], which raises:
 * SpringBoard died on every Control Center swipe. In SpringBoard, a nil or non-set argument now adds nothing (an
 * array or ordered set adds its objects).
 */
static IMP gSetByAddingSet;

static id
safeSetByAddingObjectsFromSet(id self, SEL _cmd, id other)
{
	if (other && ![other isKindOfClass:[NSSet class]]) {
		static int said;
		if (!said++)
			op2_log(@"NSSet setByAddingObjectsFromSet: given a %s, not a set: taken as its objects",
			        object_getClassName(other));
		if ([other isKindOfClass:[NSArray class]])
			other = [NSSet setWithArray:other];
		else if ([other isKindOfClass:[NSOrderedSet class]])
			other = [other set];
		else
			other = nil;
	}
	if (!other)
		return [self copy];   /* ARC: returned autoreleased, as the method would */
	return ((id (*)(id, SEL, id))gSetByAddingSet)(self, _cmd, other);
}

static void
installHomeGestureFixes(void)
{
	if (strcmp(getprogname(), "SpringBoard"))
		return;
	SEL sel = @selector(setByAddingObjectsFromSet:);
	const char *classes[] = { "NSSet", "__NSSetI", "__NSSetM", "__NSSingleObjectSetI", "__NSFrozenSetM",
	                          "__NSCFSet", "NSMutableSet" };
	for (unsigned i = 0; i < sizeof classes / sizeof classes[0]; i++) {
		Class c = objc_getClass(classes[i]);
		if (!c)
			continue;
		/* only where the class implements it itself (not inherited): one original IMP is enough for NSSet's tree */
		unsigned n = 0;
		Method *ms = class_copyMethodList(c, &n);
		for (unsigned j = 0; j < n; j++) {
			if (method_getName(ms[j]) != sel)
				continue;
			IMP old = method_getImplementation(ms[j]);
			if (old == (IMP)safeSetByAddingObjectsFromSet)
				break;
			if (!gSetByAddingSet)
				gSetByAddingSet = old;
			if (old == gSetByAddingSet) {
				method_setImplementation(ms[j], (IMP)safeSetByAddingObjectsFromSet);
				op2_log(@"home gesture fix: -[%s setByAddingObjectsFromSet:] guarded", classes[i]);
			} else {
				op2_log(@"home gesture fix: -[%s setByAddingObjectsFromSet:] has its own IMP, left alone", classes[i]);
			}
			break;
		}
		free(ms);
	}
}

__attribute__((constructor)) static void
registerOP2Metal(void)
{
	if (!shownToThisProcess()) {
		return;
	}
	installHomeGestureFixes();

	gBaseDevice = objc_getClass("MTLIOAccelDevice");
	if (gBaseDevice == Nil) {
		gBaseDevice = objc_getClass("_MTLDevice");
	}
	if (gBaseDevice == Nil) {
		op2_log(@"System lacks MTLIOAccelDevice / _MTLDevice base class; aborting registration");
		return;
	}

	if (objc_getClass("OP2MetalDevice") != Nil) {
		return;
	}

	Class device = objc_allocateClassPair(gBaseDevice, "OP2MetalDevice", 0);
	if (device == Nil) {
		op2_log(@"Failed to allocate class OP2MetalDevice");
		return;
	}

	/* Declare public and private protocols */
	class_addProtocol(device, @protocol(MTLDevice));
	gProtocols[gProtocolCount++] = @protocol(MTLDevice);

	declareProtocolFamily(device, "MTLDevice");

	Protocol *spiProto = objc_getProtocol("MTLDeviceSPI");
	if (spiProto) {
		class_addProtocol(device, spiProto);
		if (gProtocolCount < (sizeof(gProtocols) / sizeof(gProtocols[0]))) {
			gProtocols[gProtocolCount++] = spiProto;
		}
	}

	/* Bind essential MTLDevice methods */
	class_addMethod(device, @selector(initWithAcceleratorPort:), (IMP)deviceInit, "@@:I");
	class_addMethod(device, sel_registerName("initLimits"), (IMP)deviceInitLimits, "v@:");
	class_addMethod(device, @selector(name), (IMP)deviceName, "@@:");
	class_addMethod(device, @selector(registryID), (IMP)deviceRegistryID, "Q@:");
	class_addMethod(device, sel_registerName("maxBufferLength"), (IMP)deviceMaxBufferLength, "Q@:");
	class_addMethod(device, sel_registerName("maxThreadsPerThreadgroup"), (IMP)deviceMaxThreadsPerThreadgroup, "{?=QQQ}@:");
	class_addMethod(device, sel_registerName("featureProfile"), (IMP)deviceFeatureProfile, "Q@:");
	class_addMethod(device, sel_registerName("supportsFamily:"), (IMP)deviceSupportsFamily, "B@:Q");
	class_addMethod(device, sel_registerName("iosurfaceTextureAlignmentBytes"), (IMP)deviceIOSurfaceAlignment, "Q@:");
	class_addMethod(device, sel_registerName("iosurfaceReadOnlyTextureAlignmentBytes"), (IMP)deviceIOSurfaceAlignment, "Q@:");
	class_addMethod(device, sel_registerName("supportsVertexAmplificationCount:"), (IMP)deviceNo, "B@:Q");
	class_addMethod(device, sel_registerName("hasUnifiedMemory"), (IMP)deviceYes, "B@:");
	class_addMethod(device, sel_registerName("dedicatedMemorySize"), (IMP)deviceNoDedicatedMemory, "Q@:");
	class_addMethod(device, sel_registerName("sharedMemorySize"), (IMP)deviceSharedMemory, "Q@:");
	class_addMethod(device, sel_registerName("isLowPower"), (IMP)deviceNo, "B@:");
	class_addMethod(device, sel_registerName("isRemovable"), (IMP)deviceNo, "B@:");
	class_addMethod(device, sel_registerName("isHeadless"), (IMP)deviceNo, "B@:");
	class_addMethod(device, sel_registerName("supportsRenderTargetTextureRotation"), (IMP)deviceNo, "B@:");
	class_addMethod(device, sel_registerName("supportsFeatureSet:"), (IMP)deviceSupportsFeatureSet, "B@:Q");
	class_addMethod(device, sel_registerName("targetDeviceInfo"), (IMP)deviceTargetDeviceInfo, "^v@:");

	class_addMethod(device, sel_registerName("maxTextureWidth2D"), (IMP)deviceMaxTextureDimension2D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureHeight2D"), (IMP)deviceMaxTextureDimension2D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureWidth3D"), (IMP)deviceMaxTextureDimension3D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureHeight3D"), (IMP)deviceMaxTextureDimension3D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureDepth3D"), (IMP)deviceMaxTextureDimension3D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureDimensionCube"), (IMP)deviceMaxTextureDimension2D, "Q@:");
	class_addMethod(device, sel_registerName("maxTextureArrayLayers"), (IMP)deviceMaxTextureDimension3D, "Q@:");
	class_addMethod(device, sel_registerName("maxColorAttachments"), (IMP)deviceMaxColorAttachments, "Q@:");
	class_addMethod(device, sel_registerName("maxFramebufferWidth"), (IMP)deviceMaxTextureDimension2D, "Q@:");
	class_addMethod(device, sel_registerName("maxFramebufferHeight"), (IMP)deviceMaxTextureDimension2D, "Q@:");

	class_addMethod(device, sel_registerName("newCommandQueue"), (IMP)deviceNewQueue, "@@:");
	class_addMethod(device, sel_registerName("newCommandQueueWithMaxCommandBufferCount:"), (IMP)deviceNewQueueMax, "@@:Q");

	class_addMethod(device, sel_registerName("newBufferWithLength:options:"), (IMP)deviceNewBuffer, "@@:QQ");
	class_addMethod(device, sel_registerName("newBufferWithBytes:length:options:"), (IMP)deviceNewBufferBytes, "@@:r^vQQ");
	class_addMethod(device, sel_registerName("newBufferWithBytesNoCopy:length:options:deallocator:"), (IMP)deviceNewBufferNoCopy, "@@:^vQQ@?");

	class_addMethod(device, sel_registerName("newTextureWithDescriptor:"), (IMP)deviceNewTexture, "@@:@");
	class_addMethod(device, sel_registerName("newTextureWithDescriptor:iosurface:plane:"), (IMP)deviceNewTextureIOSurface, "@@:@^vQ");
	class_addMethod(device, sel_registerName("newTextureWithBytesNoCopy:length:descriptor:deallocator:"),
	                (IMP)deviceNewTextureBytesNoCopy, "@@:^vQ@@?");
	class_addMethod(device, sel_registerName("newRenderPipelineStateWithDescriptor:error:"), (IMP)deviceNewRenderPipelineState, "@@:@^@");

	class_addMethod(device, sel_registerName("newLibraryWithURL:error:"), (IMP)deviceNewLibraryURL, "@@:@^@");
	class_addMethod(device, sel_registerName("newLibraryWithFile:error:"), (IMP)deviceNewLibraryFile, "@@:@^@");
	class_addMethod(device, sel_registerName("newLibraryWithData:error:"), (IMP)deviceNewLibraryData, "@@:@^@");
	class_addMethod(device, sel_registerName("newDefaultLibrary"), (IMP)deviceNewDefaultLibrary, "@@:");
	class_addMethod(device, sel_registerName("newDefaultLibraryWithBundle:error:"), (IMP)deviceNewDefaultLibraryBundle, "@@:@^@");

	/* Forwarding fallbacks */
	class_addMethod(device, sel_registerName("methodSignatureForSelector:"), (IMP)deviceMethodSignature, "@@::");
	class_addMethod(device, sel_registerName("forwardInvocation:"), (IMP)deviceForwardInvocation, "v@:@");

	objc_registerClassPair(device);


	/* Bind class method +registerDevices on metaclass */
	Class metaClass = object_getClass((id)device);
	if (metaClass) {
		class_addMethod(metaClass, sel_registerName("registerDevices"), (IMP)deviceRegisterDevices, "v@:");
	}

	/* Command Queue Class */
	gQueueClass = makeCustomClass("OP2MetalQueue", "_MTLCommandQueue", "MTLCommandQueue", (IMP)queueDealloc);
	if (gQueueClass) {
		class_addMethod(gQueueClass, sel_registerName("device"), (IMP)queueDevice, "@@:");
		class_addMethod(gQueueClass, sel_registerName("label"), (IMP)queueLabel, "@@:");
		class_addMethod(gQueueClass, sel_registerName("setLabel:"), (IMP)queueSetLabel, "v@:@");
		class_addMethod(gQueueClass, sel_registerName("setGPUPriority:"), (IMP)queueSetGPUPriority, "v@:Q");
		class_addMethod(gQueueClass, sel_registerName("setGPUPriority:offset:"), (IMP)queueSetGPUPriorityOffset, "v@:QQ");
		class_addMethod(gQueueClass, sel_registerName("getGPUPriority"), (IMP)queueGetGPUPriority, "Q@:");
		class_addMethod(gQueueClass, sel_registerName("setBackgroundGPUPriority:"), (IMP)queueSetBackgroundGPUPriority, "v@:Q");
		class_addMethod(gQueueClass, sel_registerName("setBackgroundGPUPriority:offset:"), (IMP)queueSetBackgroundGPUPriorityOffset, "v@:QQ");
		class_addMethod(gQueueClass, sel_registerName("getBackgroundGPUPriority"), (IMP)queueGetBackgroundGPUPriority, "Q@:");
		class_addMethod(gQueueClass, sel_registerName("setSubmissionQueue:"), (IMP)queueSetDispatchQueue, "v@:@");
		class_addMethod(gQueueClass, sel_registerName("setCompletionQueue:"), (IMP)queueSetDispatchQueue, "v@:@");
		class_addMethod(gQueueClass, sel_registerName("finish"), (IMP)queueFinish, "v@:");
		class_addMethod(gQueueClass, sel_registerName("insertDebugCaptureBoundary"), (IMP)queueFinish, "v@:");
		class_addMethod(gQueueClass, sel_registerName("commandBuffer"), (IMP)queueCommandBuffer, "@@:");
		class_addMethod(gQueueClass, sel_registerName("commandBufferWithUnretainedReferences"), (IMP)queueCommandBuffer, "@@:");
		objc_registerClassPair(gQueueClass);
	}

	/* Command Buffer Class */
	gCommandBufferClass = makeCustomClass("OP2MetalCommandBuffer", "_MTLCommandBuffer", "MTLCommandBuffer", (IMP)commandBufferDealloc);
	if (gCommandBufferClass) {
		class_addMethod(gCommandBufferClass, sel_registerName("status"), (IMP)commandBufferStatus, "Q@:");
		class_addMethod(gCommandBufferClass, sel_registerName("error"), (IMP)commandBufferError, "@@:");
		class_addMethod(gCommandBufferClass, sel_registerName("commit"), (IMP)commandBufferCommit, "v@:");
		class_addMethod(gCommandBufferClass, sel_registerName("commitWithDeadline:"), (IMP)commandBufferCommit, "v@:d");
		class_addMethod(gCommandBufferClass, sel_registerName("enqueue"), (IMP)commandBufferEnqueue, "v@:");
		class_addMethod(gCommandBufferClass, sel_registerName("waitUntilCompleted"), (IMP)commandBufferWait, "v@:");
		class_addMethod(gCommandBufferClass, sel_registerName("waitUntilScheduled"), (IMP)commandBufferWait, "v@:");
		class_addMethod(gCommandBufferClass, sel_registerName("addCompletedHandler:"), (IMP)commandBufferAddHandler, "v@:@?");
		class_addMethod(gCommandBufferClass, sel_registerName("addScheduledHandler:"), (IMP)commandBufferAddHandler, "v@:@?");
		class_addMethod(gCommandBufferClass, sel_registerName("blitCommandEncoder"), (IMP)commandBufferBlitEncoder, "@@:");
		class_addMethod(gCommandBufferClass, sel_registerName("renderCommandEncoderWithDescriptor:"), (IMP)commandBufferRenderEncoder, "@@:@");
		class_addMethod(gCommandBufferClass, sel_registerName("presentDrawable:"), (IMP)commandBufferPresentDrawable, "v@:@");
		class_addMethod(gCommandBufferClass, sel_registerName("presentDrawable:atTime:"), (IMP)commandBufferPresentDrawableAtTime, "v@:@d");
		class_addMethod(gCommandBufferClass, sel_registerName("presentDrawable:afterMinimumDuration:"), (IMP)commandBufferPresentDrawableAfterDuration, "v@:@d");
		objc_registerClassPair(gCommandBufferClass);
	}

	/* Blit Command Encoder */
	gBlitEncoderClass = makeCustomClass("OP2MetalBlitEncoder", "_MTLCommandEncoder", "MTLBlitCommandEncoder", (IMP)queueDealloc);
	if (gBlitEncoderClass) {
		class_addMethod(gBlitEncoderClass, sel_registerName("copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:"), (IMP)blitCopyBuffer, "v@:@Q@QQ");
		class_addMethod(gBlitEncoderClass, sel_registerName("fillBuffer:range:value:"), (IMP)blitFillBuffer, "v@:@{_NSRange=QQ}C");
		class_addMethod(gBlitEncoderClass, sel_registerName("endEncoding"), (IMP)blitEndEncoding, "v@:");
		objc_registerClassPair(gBlitEncoderClass);
	}

	/* Render Command Encoder */
	gRenderEncoderClass = makeCustomClass("OP2MetalRenderEncoder", "_MTLCommandEncoder", "MTLRenderCommandEncoder", (IMP)encoderDealloc);
	if (gRenderEncoderClass) {
		Class E = gRenderEncoderClass;
		class_addMethod(E, sel_registerName("endEncoding"), (IMP)renderEndEncoding, "v@:");
		class_addMethod(E, sel_registerName("setRenderPipelineState:"), (IMP)encSetPipeline, "v@:@");
		class_addMethod(E, sel_registerName("setViewport:"), (IMP)encSetViewport, "v@:{?=dddddd}");
		class_addMethod(E, sel_registerName("setScissorRect:"), (IMP)encSetScissor, "v@:{?=QQQQ}");
		class_addMethod(E, sel_registerName("setVertexBuffer:offset:atIndex:"), (IMP)encSetVertexBuffer, "v@:@QQ");
		class_addMethod(E, sel_registerName("setFragmentBuffer:offset:atIndex:"), (IMP)encSetFragmentBuffer, "v@:@QQ");
		class_addMethod(E, sel_registerName("setVertexBufferOffset:atIndex:"), (IMP)encSetVertexBufferOffset, "v@:QQ");
		class_addMethod(E, sel_registerName("setFragmentBufferOffset:atIndex:"), (IMP)encSetFragmentBufferOffset, "v@:QQ");
		class_addMethod(E, sel_registerName("setVertexBytes:length:atIndex:"), (IMP)encSetVertexBytes, "v@:r^vQQ");
		class_addMethod(E, sel_registerName("setFragmentBytes:length:atIndex:"), (IMP)encSetFragmentBytes, "v@:r^vQQ");
		class_addMethod(E, sel_registerName("setVertexTexture:atIndex:"), (IMP)encSetVertexTexture, "v@:@Q");
		class_addMethod(E, sel_registerName("setFragmentTexture:atIndex:"), (IMP)encSetFragmentTexture, "v@:@Q");
		class_addMethod(E, sel_registerName("setVertexSamplerState:atIndex:"), (IMP)encSetVertexSampler, "v@:@Q");
		class_addMethod(E, sel_registerName("setFragmentSamplerState:atIndex:"), (IMP)encSetFragmentSampler, "v@:@Q");
		class_addMethod(E, sel_registerName("setFragmentTexture:atTextureIndex:samplerState:atSamplerIndex:"),
		                (IMP)encSetFragmentTextureSampler, "v@:@Q@Q");
		class_addMethod(E, sel_registerName("drawPrimitives:vertexStart:vertexCount:"), (IMP)encDraw1, "v@:QQQ");
		class_addMethod(E, sel_registerName("drawPrimitives:vertexStart:vertexCount:instanceCount:"), (IMP)encDraw, "v@:QQQQ");
		class_addMethod(E, sel_registerName("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:"),
		                (IMP)encDrawIndexed1, "v@:QQQ@Q");
		class_addMethod(E, sel_registerName("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:"),
		                (IMP)encDrawIndexed, "v@:QQQ@QQ");
		objc_registerClassPair(gRenderEncoderClass);
	}

	/* Texture Class */
	gTextureClass = makeCustomClass("OP2MetalTexture", "_MTLResource", "MTLTexture", (IMP)textureDealloc);
	if (gTextureClass) {
		declareProtocolFamily(gTextureClass, "MTLTexture");
		declareProtocolFamily(gTextureClass, "MTLResource");
		Protocol *tiProto = objc_getProtocol("MTLTextureImplementation");
		if (tiProto) {
			class_addProtocol(gTextureClass, tiProto);
		}
		class_addMethod(gTextureClass, sel_registerName("device"), (IMP)textureDevice, "@@:");
		class_addMethod(gTextureClass, sel_registerName("textureType"), (IMP)textureType, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("pixelFormat"), (IMP)texturePixelFormat, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("width"), (IMP)textureWidth, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("height"), (IMP)textureHeight, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("depth"), (IMP)textureDepth, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("mipmapLevelCount"), (IMP)textureMipmapLevelCount, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("sampleCount"), (IMP)textureSampleCount, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("arrayLength"), (IMP)textureArrayLength, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("usage"), (IMP)textureUsage, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("iosurface"), (IMP)textureIOSurface, "^v@:");
		class_addMethod(gTextureClass, sel_registerName("iosurfacePlane"), (IMP)textureIOSurfacePlane, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("isDrawable"), (IMP)textureIsDrawable, "B@:");
		class_addMethod(gTextureClass, sel_registerName("isCompressed"), (IMP)textureIsCompressed, "B@:");
		class_addMethod(gTextureClass, sel_registerName("compressionFeedback"), (IMP)textureCompressionFeedback, "q@:");
		class_addMethod(gTextureClass, sel_registerName("uniqueIdentifier"), (IMP)textureUniqueID, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("allocatedSize"), (IMP)textureAllocatedSize, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("gpuAddress"), (IMP)textureGPUAddress, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("swizzleKey"), (IMP)textureSwizzleKey, "I@:");
		class_addMethod(gTextureClass, sel_registerName("numFaces"), (IMP)textureNumFaces, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("rotation"), (IMP)textureRotation, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("storageMode"), (IMP)textureStorageMode, "Q@:");
		class_addMethod(gTextureClass, sel_registerName("replaceRegion:mipmapLevel:withBytes:bytesPerRow:"),
		                (IMP)textureReplace, "v@:{?={?=QQQ}{?=QQQ}}Qr^vQ");
		class_addMethod(gTextureClass, sel_registerName("replaceRegion:mipmapLevel:slice:withBytes:bytesPerRow:bytesPerImage:"),
		                (IMP)textureReplaceSlice, "v@:{?={?=QQQ}{?=QQQ}}QQr^vQQ");
		class_addMethod(gTextureClass, sel_registerName("getBytes:bytesPerRow:fromRegion:mipmapLevel:"),
		                (IMP)textureGetBytes, "v@:^vQ{?={?=QQQ}{?=QQQ}}Q");
		objc_registerClassPair(gTextureClass);
	}

	/* Render Pipeline State Class */
	gPipelineClass = makeCustomClass("OP2MetalRenderPipelineState", "_MTLRenderPipelineState", "MTLRenderPipelineState", (IMP)pipelineDealloc);
	if (gPipelineClass) {
		declareProtocolFamily(gPipelineClass, "MTLRenderPipelineState");
		class_addMethod(gPipelineClass, sel_registerName("device"), (IMP)objectDevice, "@@:");
		class_addMethod(gPipelineClass, sel_registerName("maxTotalThreadsPerThreadgroup"), (IMP)pipelineMaxTotalThreads, "Q@:");
		class_addMethod(gPipelineClass, sel_registerName("threadgroupSizeMatchesTileSize"), (IMP)pipelineThreadgroupMatchesTile, "B@:");
		class_addMethod(gPipelineClass, sel_registerName("imageblockSampleLength"), (IMP)pipelineImageblockSampleLength, "Q@:");
		objc_registerClassPair(gPipelineClass);
	}

	/* Buffer Class */
	gBufferClass = makeCustomClass("OP2MetalBuffer", "_MTLResource", "MTLBuffer", (IMP)bufferDealloc);
	if (gBufferClass) {
		class_addMethod(gBufferClass, sel_registerName("contents"), (IMP)bufferContents, "^v@:");
		class_addMethod(gBufferClass, sel_registerName("length"), (IMP)bufferLength, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("resourceOptions"), (IMP)bufferOptions, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("storageMode"), (IMP)bufferStorageMode, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("cpuCacheMode"), (IMP)bufferCacheMode, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("hazardTrackingMode"), (IMP)bufferHazardMode, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("allocatedSize"), (IMP)bufferAllocatedSize, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("didModifyRange:"), (IMP)bufferDidModify, "v@:{_NSRange=QQ}");
		class_addMethod(gBufferClass, sel_registerName("gpuAddress"), (IMP)bufferGPUAddress, "Q@:");
		class_addMethod(gBufferClass, sel_registerName("setPurgeableState:"), (IMP)bufferPurgeable, "Q@:Q");
		objc_registerClassPair(gBufferClass);
	}

	/* Library Class */
	gLibraryClass = makeCustomClass("OP2MetalLibrary", "_MTLLibrary", "MTLLibrary", (IMP)libraryDealloc);
	if (gLibraryClass) {
		class_addMethod(gLibraryClass, sel_registerName("functionNames"), (IMP)libraryFunctionNames, "@@:");
		class_addMethod(gLibraryClass, sel_registerName("newFunctionWithName:"), (IMP)libraryNewFunction, "@@:@");
		class_addMethod(gLibraryClass, sel_registerName("newFunctionWithName:constantValues:error:"), (IMP)libraryNewFunctionConstants, "@@:@@^@");
		class_addMethod(gLibraryClass, sel_registerName("type"), (IMP)libraryType, "Q@:");
		objc_registerClassPair(gLibraryClass);
	}

	/* Function Class */
	gFunctionClass = makeCustomClass("OP2MetalFunction", "_MTLFunction", "MTLFunction", (IMP)functionDealloc);
	if (gFunctionClass) {
		class_addMethod(gFunctionClass, sel_registerName("name"), (IMP)functionName, "@@:");
		class_addMethod(gFunctionClass, sel_registerName("functionType"), (IMP)functionType, "Q@:");
		objc_registerClassPair(gFunctionClass);
	}

	/* G5b: sampler states on the GPU (a stub with no sampler when the GPU is not there) */
	gSamplerClass = makeCustomClass("OP2MetalSamplerState", "_MTLSamplerState", "MTLSamplerState", (IMP)samplerDealloc);
	if (gSamplerClass) {
		objc_registerClassPair(gSamplerClass);
		class_addMethod(device, sel_registerName("newSamplerStateWithDescriptor:"), (IMP)deviceNewSampler, "@@:@");
	}
	installFCHooks();
	/* Descriptor Stubs */
	for (unsigned i = 0; i < STUB_COUNT; i++) {
		gStubClass[i] = makeCustomClass(gStubSpecs[i].cls, gStubSpecs[i].base, gStubSpecs[i].protocol, NULL);
		if (gStubClass[i]) {
			objc_registerClassPair(gStubClass[i]);
			class_addMethod(device, sel_registerName(gStubSpecs[i].selector), (IMP)stubFactory, "@@:@");
		}
	}
}
