#import <ScreenSaver/ScreenSaver.h>
#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface ScreenSaverExtension : NSObject
- (instancetype)init;
@end

@interface ScreenSaverViewController : NSViewController
- (void)startAnimation;
- (void)stopAnimation;
- (BOOL)remoteViewSizeChanged:(NSSize)size transaction:(nullable id)transaction;
@end

@interface ScreenSaverConfigurationViewController : NSViewController
- (void)configureSheetWillPresent;
- (void)configureSheetDidEnd;
@end

NS_ASSUME_NONNULL_END
