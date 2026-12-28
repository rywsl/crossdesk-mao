/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */

#include "privacy_cover_view.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {
NSImage* LoadPrivacyLogo() {
  // The macOS installer currently packages the icon as "crossedesk.icns".
  for (NSString* name in @[@"crossdesk", @"crossedesk"]) {
    NSString* path = [NSBundle.mainBundle pathForResource:name ofType:@"icns"];
    if (path) {
      NSImage* image = [[NSImage alloc] initWithContentsOfFile:path];
      if (image.valid) return image;
    }
  }
  // Support unbundled development builds, including launches from outside
  // the repository. No source-tree path is embedded in the executable.
  NSString* resource = @"apps/desktop/resources/macos/crossdesk.icns";
  NSString* directory = NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent;
  NSMutableArray<NSString*>* paths = [NSMutableArray arrayWithObject:
      [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:resource]];
  for (int depth = 0; directory.length && depth <= 4; ++depth) {
    [paths addObject:[directory stringByAppendingPathComponent:resource]];
    directory = directory.stringByDeletingLastPathComponent;
  }
  for (NSString* path in paths) {
    NSImage* image = [[NSImage alloc] initWithContentsOfFile:path.stringByStandardizingPath];
    if (image.valid) return image;
  }
  return nil;
}

NSAttributedString* Text(NSString* value, CGFloat size, NSFontWeight weight, NSColor* color,
                         NSTextAlignment alignment = NSTextAlignmentLeft) {
  NSMutableParagraphStyle* paragraph = [[NSMutableParagraphStyle alloc] init];
  paragraph.lineBreakMode = NSLineBreakByWordWrapping;
  paragraph.alignment = alignment;
  return [[NSAttributedString alloc] initWithString:value attributes:@{
      NSFontAttributeName: [NSFont systemFontOfSize:size weight:weight],
      NSForegroundColorAttributeName: color,
      NSParagraphStyleAttributeName: paragraph}];
}
constexpr NSStringDrawingOptions kTextOptions =
    NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingUsesFontLeading;

CGFloat TextHeight(NSAttributedString* text, CGFloat width) {
  return std::ceil([text boundingRectWithSize:NSMakeSize(width, CGFLOAT_MAX)
                                    options:kTextOptions].size.height);
}

}

@interface CrossDeskPrivacyCoverView : NSView
@property(nonatomic, strong) NSImage* logo;
@property(nonatomic) BOOL blackScreen;
@end

@implementation CrossDeskPrivacyCoverView
- (BOOL)isOpaque { return YES; }
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
  [NSColor.blackColor setFill];
  NSRectFill(self.bounds);
  if (self.blackScreen) return;
  const CGFloat width = NSWidth(self.bounds), height = NSHeight(self.bounds);
  if (width <= 0 || height <= 0) return;
  // Match the Windows cover's sizes, colors and bottom-left alignment.
  // AppKit coordinates are points; Retina backing scale is applied by AppKit.
  const CGFloat scale = std::min({CGFloat(1), width / 960, height / 280});
  const CGFloat margin = 32 * scale, brand_gap = 8 * scale;
  NSAttributedString* brand = Text(@" CrossDesk 远程控制中", 29 * scale,
                                   NSFontWeightSemibold, NSColor.whiteColor);
  const CGFloat logo_size = 60 * scale;
  const CGFloat brand_text_width = std::ceil(brand.size.width);
  const CGFloat brand_text_height = std::ceil(brand.size.height);
  // Keep the corner branding fixed while privacy is active.
  const CGFloat brand_bottom = height - margin;
  const CGFloat logo_top = brand_bottom - logo_size;
  [self.logo drawInRect:NSMakeRect(margin, logo_top, logo_size, logo_size)
              fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
              fraction:1 respectFlipped:YES hints:@{NSImageHintInterpolation: @(NSImageInterpolationHigh)}];
  const CGFloat text_left = margin + logo_size + brand_gap;
  [brand drawWithRect:NSMakeRect(text_left, brand_bottom - brand_text_height,
                                brand_text_width, brand_text_height)
             options:kTextOptions];
}
@end

namespace crossdesk {
bool UpdateMacPrivacyCoverView(NSView* view, bool black_screen) {
  auto* cover = static_cast<CrossDeskPrivacyCoverView*>(view);
  if (!black_screen && !cover.logo) {
    cover.logo = LoadPrivacyLogo();
    if (!cover.logo) return false;
  }
  cover.blackScreen = black_screen;
  cover.needsDisplay = YES;
  return true;
}
NSView* CreateMacPrivacyCoverView(NSRect frame, bool black_screen) {
  auto* view = [[CrossDeskPrivacyCoverView alloc] initWithFrame:frame];
  if (!UpdateMacPrivacyCoverView(view, black_screen)) return nil;
  view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  return view;
}
}
