#import <AppKit/AppKit.h>
#include "host/effect/getter_preview_wheel.h"
#include <fstream>

namespace momentum {
namespace {
id monitor = nil;
GetterPreviewWheelStats stats;
std::string transportPath;
double wheelTotal = 0;

void InvalidateSubviews(NSView* view) {
  [view setNeedsDisplay:YES];
  for (NSView* child in view.subviews) InvalidateSubviews(child);
}

void PublishWheelTotal() {
  std::ofstream output(transportPath.c_str(), std::ios::trunc);
  if (output) output << wheelTotal;
}
}

void StartGetterPreviewWheelBridge(const std::string& path) {
  if (monitor) return;
  stats = {};
  transportPath = path;
  wheelTotal = 0;
  PublishWheelTotal();
  monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskScrollWheel
    handler:^NSEvent*(NSEvent* event) {
      NSWindow* window = event.window;
      if (!window || ![window.title isEqualToString:@"Property source"])
        return event;
      ++stats.seen;
      NSView* content = window.contentView;
      if (!content) return event;
      const NSPoint point = [content convertPoint:event.locationInWindow fromView:nil];
      const NSRect bounds = content.bounds;
      const CGFloat fromBottom = content.isFlipped ? NSHeight(bounds) - point.y : point.y;
      stats.lastX = static_cast<int>(point.x);
      stats.lastY = static_cast<int>(fromBottom);
      stats.width = static_cast<int>(NSWidth(bounds));
      stats.height = static_cast<int>(NSHeight(bounds));
      // The picker has a fixed 440 x 120 preview, below the fixed property
      // tree and above the message/actions row. Keep all other AE scrolling.
      if (point.x < 12 || point.x >= NSWidth(bounds) - 28 ||
          fromBottom < 65 || fromBottom >= 205)
        return event;
      const double delta = event.hasPreciseScrollingDeltas ?
        -event.scrollingDeltaY : -event.deltaY * 12.0;
      if (delta == 0) return event;
      wheelTotal += delta;
      PublishWheelTotal();
      InvalidateSubviews(content);
      ++stats.applied;
      return nil;
    }];
}

GetterPreviewWheelStats StopGetterPreviewWheelBridge() {
  if (monitor) {
    [NSEvent removeMonitor:monitor];
    monitor = nil;
  }
  return stats;
}
}
