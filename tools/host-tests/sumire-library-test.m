/* macOS, только тестовый класс. Никаких вызовов на реальном устройстве. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define OP2_RETURNS_RETAINED __attribute__((ns_returns_retained))
static unsigned logged;
static void kernelLog(const char *line)
{
    unsigned kind=0;
    assert(sscanf(line,"V69 library unsupported=%u",&kind)==1 && kind>=1 && kind<=4);
    assert(!strstr(line,"payload") && !(logged&(1u<<kind)));
    logged|=1u<<kind;
}
#include "library.inc"

@protocol S69Methods <NSObject>
- (id)newLibraryWithSource:(NSString *)text options:(id)opt error:(NSError **)error;
- (void)newLibraryWithSource:(NSString *)text options:(id)opt completionHandler:(MTLNewLibraryCompletionHandler)cb;
- (id)newLibraryWithCIFilters:(id)filters imageFilterFunctionInfo:(const void *)info error:(NSError **)error;
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error;
@end
static void failure(NSError *e)
{
    assert(e && [e.domain isEqual:MTLLibraryErrorDomain] && e.code==MTLLibraryErrorUnsupported);
}
int main(void)
{
    @autoreleasepool {
        Class c=objc_allocateClassPair([NSObject class],"LabUnsupportedDevice",0);
        assert(c);
        s69LibraryMethods(c);
        objc_registerClassPair(c);
        id<S69Methods> dev=[c new];
        for (int i=0;i<32;++i) {
            NSError *e=nil;
            assert(![dev newLibraryWithSource:@"payload" options:nil error:&e]);
            failure(e);
            e=nil;
            assert(![dev newLibraryWithCIFilters:nil imageFilterFunctionInfo:NULL error:&e]);
            failure(e);
            e=nil;
            assert(![dev newPipelineLibraryWithFilePath:@"payload" error:&e]);
            failure(e);
            assert(![dev newLibraryWithSource:nil options:nil error:NULL]);
            assert(![dev newLibraryWithCIFilters:nil imageFilterFunctionInfo:NULL error:NULL]);
            assert(![dev newPipelineLibraryWithFilePath:nil error:NULL]);
            dispatch_semaphore_t wait=dispatch_semaphore_create(0);
            __block unsigned completed=0;
            [dev newLibraryWithSource:@"payload" options:nil completionHandler:^(id<MTLLibrary> lib,NSError *err) {
                assert(!lib && ![NSThread isMainThread]);
                failure(err);
                assert(++completed==1);
                dispatch_semaphore_signal(wait);
            }];
            assert(!dispatch_semaphore_wait(wait,dispatch_time(DISPATCH_TIME_NOW,2*NSEC_PER_SEC)));
            assert(completed==1);
            [dev newLibraryWithSource:nil options:nil completionHandler:nil];
        }
        assert(logged==30);
        assert(![dev respondsToSelector:NSSelectorFromString(@"newLibraryWithURL:error:")]);
        assert(![dev respondsToSelector:NSSelectorFromString(@"newLibraryWithData:error:")]);
        puts("32 cycles, four Metal library methods, sync/async, NSError, no duplication OK");
    }
    return 0;
}
