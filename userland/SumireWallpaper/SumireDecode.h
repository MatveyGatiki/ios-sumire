/* Decode a built-in still into an ordinary BGRA image. The same function
 * is compiled into the Settings module and the offline test on macOS. */
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <Foundation/Foundation.h>
#include <sys/stat.h>

static BOOL SWFile(NSString *root, NSString *path)
{
    if (![path isKindOfClass:NSString.class] || ![path.stringByDeletingLastPathComponent isEqualToString:root] ||
        ![path.stringByStandardizingPath isEqualToString:path] ||
        !([path.pathExtension.lowercaseString isEqualToString:@"jpg"] ||
          [path.pathExtension.lowercaseString isEqualToString:@"png"])) return NO;
    struct stat sb;
    return !lstat(path.fileSystemRepresentation,&sb) && S_ISREG(sb.st_mode) &&
           sb.st_size>0 && sb.st_size<=16*1024*1024;
}

static CGImageRef SWDecode(NSString *root, NSString *path, BOOL small, BOOL *hasColor) CF_RETURNS_RETAINED;
static CGImageRef SWDecode(NSString *root, NSString *path, BOOL small, BOOL *hasColor)
{
    *hasColor=NO;
    if (!SWFile(root,path)) return NULL;
    NSData *data=[NSData dataWithContentsOfFile:path];
    if (!data) return NULL;
    CGImageSourceRef source=CGImageSourceCreateWithData((__bridge CFDataRef)data,NULL);
    if (!source) return NULL;
    NSDictionary *props=CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source,0,NULL));
    NSUInteger w=[props[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedIntegerValue];
    NSUInteger h=[props[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedIntegerValue];
    if (!w || !h || w>4096 || h>4096 || CGImageSourceGetCount(source)!=1) {
        CFRelease(source);
        return NULL;
    }
    NSDictionary *opts=@{(__bridge NSString *)kCGImageSourceShouldCacheImmediately:@YES,
                         (__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways:@YES,
                         (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform:@YES,
                         (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize:small ? @480 : @2592};
    CGImageRef decoded=CGImageSourceCreateThumbnailAtIndex(source,0,(__bridge CFDictionaryRef)opts);
    CFRelease(source);
    if (!decoded) return NULL;
    size_t width=CGImageGetWidth(decoded),height=CGImageGetHeight(decoded);
    CGColorSpaceRef space=CGColorSpaceCreateDeviceRGB();
    CGContextRef draw=space && width && height && width<=2592 && height<=2592 ?
        CGBitmapContextCreate(NULL,width,height,8,0,space,kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little) : NULL;
    if (space) CGColorSpaceRelease(space);
    if (!draw) { CGImageRelease(decoded); return NULL; }
    CGContextDrawImage(draw,CGRectMake(0,0,width,height),decoded);
    CGImageRelease(decoded);
    const uint8_t *pixels=CGBitmapContextGetData(draw);
    size_t row=CGBitmapContextGetBytesPerRow(draw);
    if (pixels) {
        for (size_t y=0;y<height && !*hasColor;y+=MAX((size_t)1,height/32)) {
            for (size_t x=0;x<width;x+=MAX((size_t)1,width/32)) {
                const uint8_t *p=pixels+row*y+4*x;
                if (p[3] && (p[0]>12 || p[1]>12 || p[2]>12)) { *hasColor=YES; break; }
            }
        }
    }
    CGImageRef image=CGBitmapContextCreateImage(draw);
    CGContextRelease(draw);
    return image;
}
