#import <AppKit/AppKit.h>
#include "host/effect/native_menu.h"

@interface MomentumMenuSelection : NSObject
@property(nonatomic) NSInteger selected;
- (void)choose:(NSMenuItem*)sender;
@end
@implementation MomentumMenuSelection
- (void)choose:(NSMenuItem*)sender { self.selected = sender.tag; }
@end

namespace momentum {
int ShowNativeMenu(const std::vector<NativeMenuItem>& items) {
  @autoreleasepool {
    MomentumMenuSelection* target = [[MomentumMenuSelection alloc] init];
    target.selected = -1;
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    menu.autoenablesItems = NO;
    for (size_t i = 0; i < items.size(); ++i) {
      NSString* title = [NSString stringWithUTF8String:items[i].label.c_str()];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title ?: @"" action:@selector(choose:) keyEquivalent:@""];
      item.target = target;
      item.tag = static_cast<NSInteger>(i);
      item.enabled = items[i].enabled;
      item.state = items[i].selected ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
      [item release];
    }
    [menu popUpMenuPositioningItem:nil atLocation:[NSEvent mouseLocation] inView:nil];
    const int selected = static_cast<int>(target.selected);
    [menu release];
    [target release];
    return selected;
  }
}
}
