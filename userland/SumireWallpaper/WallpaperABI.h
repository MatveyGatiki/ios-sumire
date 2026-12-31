/* Interfaces used by the 16H81 Settings module. No system binary is
 * included in the link description. The classes come from the iOS cache. */
#import <UIKit/UIKit.h>
/* Expose the inherited field by its exported non-fragile ABI symbol.
 * iOS 12 clears it on reload and reads it directly when making cells. */
@interface PSListController : UIViewController {
@protected
    NSArray *_specifiers;
}
- (NSArray *)loadSpecifiersFromPlistName:(NSString *)name target:(id)target bundle:(NSBundle *)bundle;
@end

@interface WallpaperController : PSListController
- (void)_pushAlbumListTableViewController;
@end

@protocol SWStill <NSObject>
- (BOOL)isComplete;
- (NSInteger)itemType;
- (NSUInteger)wallpaperID;
- (NSString *)wallpaperName;
- (NSString *)fullsizeImagePath;
- (NSString *)thumbnailImagePath;
@end

@protocol SWImporter <NSObject>
+ (id)alloc;
- (id)initWithScreenReferenceSize:(CGSize)reference;
- (NSArray<id<SWStill>> *)wallpaperItemsOfType:(NSInteger)kind;
@end

@interface WallpaperGridViewController : UICollectionViewController
- (instancetype)initWithWallpaperItems:(NSArray *)items;
- (UIImage *)_thumbnailForWallpaperItem:(id<SWStill>)item;
@end

@protocol SWPreview <NSObject>
+ (id)alloc;
- (instancetype)initWithImage:(UIImage *)image name:(NSString *)name;
- (void)setWallpaperForLocations:(NSInteger)locations;
@end

@interface UIScreen (SumireReference)
- (CGRect)_referenceBounds;
@end
