/* На ВМ передаются только классы стенда, без обращения к Photos/Contacts. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <assert.h>
#include <stdio.h>
static BOOL s48_ok(id object, SEL sel, const char *type)
{
    Method m=class_getInstanceMethod(object_getClass(object),sel);
    return m && !strcmp(method_getTypeEncoding(m),type);
}
#define S48_CHECK(t,sel,enc) s48_ok((id)(t),@selector(sel),enc)
static void kernelLog(const char *s) { (void)s; abort(); }
#include "Access.inc"

static NSInteger state;
static unsigned calls[2];
@interface Good : NSObject <S70Authorization> @end
@implementation Good
+ (NSInteger)authorizationStatus { ++calls[1]; if (state==42) [NSException raise:@"Test" format:@"test"]; return state; }
+ (NSInteger)authorizationStatusForEntityType:(NSInteger)type { assert(type==0); ++calls[0]; return state; }
@end
@interface Wrong : NSObject @end
@implementation Wrong
+ (int)authorizationStatus { abort(); }
+ (NSInteger)authorizationStatusForEntityType:(NSString *)type { (void)type; abort(); }
@end

int main(void)
{
    @autoreleasepool {
        assert(!s70AccessTarget(NULL) && !s70AccessTarget("contactsd") && s70AccessTarget("SpringBoard")==4);
        assert(s70AccessTarget("Contacts")==1 && s70AccessTarget("MobileSlideShow")==2 &&
               s70AccessTarget("PhotosWidget")==3);
        s71AccessObserve(NO); s71AccessObserve(YES);
        assert(s70AccessRead(0,Good.class)==4 && s70AccessRead(5,Good.class)==4);
        for (unsigned n=1;n<=4;++n) {
            assert(s70AccessRead(n,Nil)==4);
            assert(s70AccessRead(n,(Class)Wrong.class)==5);
            assert(s70AccessRead(n,(Class)NSObject.class)==5);
            for (state=-1;state<=4;++state)
                assert(s70AccessRead(n,Good.class)==(unsigned)(state<0||state>3 ? 6 : state));
        }
        state=42;
        assert(s70AccessRead(2,Good.class)==7 && calls[0]==6 && calls[1]==19);
        puts("Access: public status only, 25 simulated replies, absent class, ABI, process filter and exception OK");
    }
    return 0;
}
