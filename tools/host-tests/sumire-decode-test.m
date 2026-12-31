/* Read only built-in 16H81 wallpaper pairs from a read-only test image. */
#import "SumireDecode.h"
#include <assert.h>
#include <sys/mount.h>
int main(int argc, char **argv)
{
    @autoreleasepool {
        assert(argc==2);
        NSString *folder=[NSString stringWithUTF8String:argv[1]];
        struct statfs fs;
        assert(!statfs(argv[1],&fs) && (fs.f_flags&MNT_RDONLY));
        unsigned count=0,lit=0,dark=0;
        for (NSString *leaf in [NSFileManager.defaultManager contentsOfDirectoryAtPath:folder error:nil]) {
            @autoreleasepool {
                if (![leaf containsString:@".thumbnail-"]) continue;
                NSString *small=[folder stringByAppendingPathComponent:leaf];
                NSString *large=[small stringByReplacingOccurrencesOfString:@".thumbnail-" withString:@"-"];
                if (!SWFile(folder,large))
                    large=[large.stringByDeletingPathExtension stringByAppendingPathExtension:@"png"];
                for (NSString *path in @[small,large]) {
                    BOOL color=NO;
                    CGImageRef rendered=SWDecode(folder,path,path==small,&color);
                    assert(rendered && CGImageGetHeight(rendered) && CGImageGetWidth(rendered));
                    assert(CGImageGetBitsPerPixel(rendered)==32);
                    BOOL solid=[path.lastPathComponent hasPrefix:@"400.Solid_Black-"] &&
                               [path.pathExtension isEqualToString:@"png"];
                    assert(color==!solid);
                    if (color) ++lit; else ++dark;
                    CGImageRelease(rendered);
                }
                ++count;
            }
        }
        assert(count==19 && lit==37 && dark==1);
        assert(!SWFile(folder,[folder stringByAppendingPathComponent:@"missing.jpg"]));
        assert(!SWFile(folder,[folder stringByAppendingPathComponent:@"../bad.png"]));
        printf("verified %u pairs, %u colored and %u solid black files\n",count,lit,dark);
    }
    return 0;
}
