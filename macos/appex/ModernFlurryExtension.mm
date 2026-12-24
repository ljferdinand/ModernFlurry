#import "ScreenSaverPrivate.h"
#import <objc/message.h>

@interface FlurryScreenSaverView : ScreenSaverView
@end

@interface ModernFlurryExtension : ScreenSaverExtension
@end

@implementation ModernFlurryExtension
@end

@interface ModernFlurryViewController : ScreenSaverViewController
@property (nonatomic, strong) FlurryScreenSaverView *saverView;
@end

@implementation ModernFlurryViewController

- (void)loadView
{
    FlurryScreenSaverView *view = [[FlurryScreenSaverView alloc] initWithFrame:NSZeroRect isPreview:NO];
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.saverView = view;
    self.view = view ?: [[NSView alloc] initWithFrame:NSZeroRect];
}

@end

@interface ModernFlurryConfigurationViewController : ScreenSaverConfigurationViewController
@property (nonatomic, strong) FlurryScreenSaverView *saverView;
@property (nonatomic, strong) NSWindow *retainedSheet;
@property (nonatomic, strong) NSMapTable<NSButton *, id> *originalTargets;
@property (nonatomic, strong) NSMapTable<NSButton *, NSString *> *originalActions;
@end

@implementation ModernFlurryConfigurationViewController

- (void)rewireDismissButtonsInView:(NSView *)view
{
    if ([view isKindOfClass:[NSButton class]]) {
        NSButton *btn = (NSButton *)view;
        BOOL isDismiss = [btn.title isEqualToString:@"OK"] ||
                         [btn.title isEqualToString:@"Cancel"] ||
                         [btn.keyEquivalent isEqualToString:@"\r"] ||
                         [btn.keyEquivalent isEqualToString:@"\x1b"];
        if (isDismiss && btn.action != NULL) {
            if (btn.target) {
                [self.originalTargets setObject:btn.target forKey:btn];
            }
            [self.originalActions setObject:NSStringFromSelector(btn.action) forKey:btn];
            btn.target = self;
            btn.action = @selector(handleSheetButton:);
        }
    }
    for (NSView *subview in view.subviews) {
        [self rewireDismissButtonsInView:subview];
    }
}

- (void)handleSheetButton:(NSButton *)sender
{
    id origTarget = [self.originalTargets objectForKey:sender];
    NSString *origActionName = [self.originalActions objectForKey:sender];
    if (origTarget && origActionName.length > 0) {
        SEL origAction = NSSelectorFromString(origActionName);
        if ([origTarget respondsToSelector:origAction]) {
            ((void (*)(id, SEL, id))objc_msgSend)(origTarget, origAction, sender);
        }
    }
    [self configureSheetDidEnd];
}

- (void)loadView
{
    self.originalTargets = [NSMapTable strongToWeakObjectsMapTable];
    self.originalActions = [NSMapTable strongToStrongObjectsMapTable];

    self.saverView = [[FlurryScreenSaverView alloc] initWithFrame:NSZeroRect isPreview:YES];
    NSWindow *sheet = [self.saverView configureSheet];
    self.retainedSheet = sheet;

    NSView *content = sheet.contentView;
    if (content) {
        sheet.contentView = nil;
        [self rewireDismissButtonsInView:content];
        self.preferredContentSize = content.frame.size;
        self.view = content;
    } else {
        self.preferredContentSize = NSMakeSize(420, 320);
        self.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 420, 320)];
    }
}

- (void)configureSheetDidEnd
{
    [super configureSheetDidEnd];
}

@end
