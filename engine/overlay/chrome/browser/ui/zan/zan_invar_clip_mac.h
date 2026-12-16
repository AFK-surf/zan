#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_CLIP_MAC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_CLIP_MAC_H_

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

static inline void ZanApplyNativeClip(NSView* view, CGFloat radius) {
  // The remote box only routes input. Its pixels are clipped by the
  // compositor's LayerWithExternalTexture, outside the NSView hierarchy.
  if ([view isKindOfClass:NSClassFromString(@"ZanRemoteBox")])
    return;
  view.wantsLayer = YES;
  view.layer.cornerRadius = radius;
  view.layer.masksToBounds = radius > 0;
}

#endif
