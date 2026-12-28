#include <cassert>

#include "chrome/browser/ui/zan/zan_popup.h"

namespace {

using zan::PopupCaller;
using zan::PopupOrigin;
using zan::PopupOwner;
using zan::PopupPointerFocus;
using zan::PopupSurface;
using zan::ResolveActivePopupSurface;
using zan::ResolveSidebarPopupHostTarget;
using zan::ShouldDismissPopupOnSurfaceChange;
using zan::SidebarPopupHostTarget;

void TestActivePopupSurfaceSelection() {
  const PopupSurface texture{42, 3};
  const PopupSurface legacy{7, 1};

  // Texture host active: selects texture surface, never hidden legacy surface.
  assert(ResolveActivePopupSurface(true, texture, legacy) == texture);
  assert(ResolveActivePopupSurface(true, texture, legacy) != legacy);

  // Texture host active but detached/invalid: returns invalid surface, never
  // falls back to hidden legacy surface.
  const PopupSurface detached{0, 3};
  const PopupSurface invalid = ResolveActivePopupSurface(true, detached, legacy);
  assert(invalid == PopupSurface{});
  assert(invalid.slot <= 0);
  assert(invalid != legacy);

  // Legacy host active (fallback / non-texture): selects legacy surface.
  assert(ResolveActivePopupSurface(false, texture, legacy) == legacy);
  assert(ResolveActivePopupSurface(false, PopupSurface{}, legacy) == legacy);
}

void TestHostTargetSelection() {
  assert(ResolveSidebarPopupHostTarget(true, true, true) ==
         SidebarPopupHostTarget::kTextureView);
  assert(ResolveSidebarPopupHostTarget(true, false, true) ==
         SidebarPopupHostTarget::kNone);
  assert(ResolveSidebarPopupHostTarget(false, true, true) ==
         SidebarPopupHostTarget::kLegacyNativeView);
  assert(ResolveSidebarPopupHostTarget(false, true, false) ==
         SidebarPopupHostTarget::kNone);
}

void TestSurfaceTransitionDismissal() {
  const PopupSurface tex_epoch1{42, 1};
  const PopupSurface tex_epoch2{42, 2};
  const PopupSurface legacy{7, 1};

  // Same live surface: keep popup open.
  assert(!ShouldDismissPopupOnSurfaceChange(tex_epoch1, tex_epoch1));
  assert(!ShouldDismissPopupOnSurfaceChange(legacy, legacy));

  // Texture -> legacy fallback or legacy -> texture promotion: dismiss.
  assert(ShouldDismissPopupOnSurfaceChange(tex_epoch1, legacy));
  assert(ShouldDismissPopupOnSurfaceChange(legacy, tex_epoch1));

  // Same slot recycled with newer epoch: dismiss.
  assert(ShouldDismissPopupOnSurfaceChange(tex_epoch1, tex_epoch2));

  // Detached/invalid surface: always dismiss.
  assert(ShouldDismissPopupOnSurfaceChange(tex_epoch1, PopupSurface{}));
  assert(ShouldDismissPopupOnSurfaceChange(PopupSurface{}, PopupSurface{}));
}

void TestOriginAndCallerEpochIsolation() {
  const PopupSurface overlay{100, 1};
  const PopupSurface tex_v1{42, 1};
  const PopupSurface tex_v2{42, 2};
  const PopupSurface legacy{7, 1};

  const PopupOrigin origin_tex_v1{"win-1", "Profile 1", tex_v1, 1};
  const PopupOrigin origin_tex_v2{"win-1", "Profile 1", tex_v2, 1};
  const PopupOrigin origin_legacy{"win-1", "Profile 1", legacy, 1};

  // Caller from texture surface matches active texture origin, not legacy.
  const PopupCaller tex_caller{tex_v1, true};
  assert(tex_caller.IsLive(tex_v1, overlay));
  assert(!tex_caller.IsLive(legacy, overlay));
  assert(!tex_caller.IsLive(tex_v2, overlay));

  // Caller from hidden legacy surface is rejected while texture host is active.
  const PopupCaller legacy_caller{legacy, true};
  assert(!legacy_caller.IsLive(tex_v1, overlay));
  assert(legacy_caller.IsLive(legacy, overlay));

  // PopupOwner refuses cross-talk after fallback or epoch bump.
  PopupOwner owner;
  owner.origin = origin_tex_v1;
  owner.id = "tab-menu";
  owner.generation = 1;
  assert(owner.Matches(origin_tex_v1, "tab-menu", 1));
  assert(!owner.Matches(origin_tex_v2, "tab-menu", 1));
  assert(!owner.Matches(origin_legacy, "tab-menu", 1));
  assert(owner.HasSidebarPopupFor(origin_tex_v1, "win-1"));
  assert(!owner.HasSidebarPopupFor(origin_tex_v2, "win-1"));
  assert(!owner.HasSidebarPopupFor(origin_legacy, "win-1"));
}

void TestTexturePointerFocusTransitions() {
  PopupPointerFocus<bool> pf;

  // Web page had focus (HasFocus() == false) before right-click on texture view.
  pf.Begin(false);
  pf.Request();
  assert(!pf.Open(/*current=*/true, /*keyboard=*/false));
  pf.open.reset();

  // Sidebar already had focus before click.
  pf.Begin(true);
  pf.Request();
  assert(pf.Open(/*current=*/true, /*keyboard=*/false));

  // Direct A -> B handoff inherits the original owner (true).
  pf.Begin(false);
  pf.Request();
  assert(pf.Open(/*current=*/false, /*keyboard=*/false));
  pf.open.reset();

  // Keyboard opener always returns focus to sidebar.
  pf.Begin(false);
  pf.Request();
  assert(pf.Open(/*current=*/true, /*keyboard=*/true));
}

}  // namespace

int main() {
  TestActivePopupSurfaceSelection();
  TestHostTargetSelection();
  TestSurfaceTransitionDismissal();
  TestOriginAndCallerEpochIsolation();
  TestTexturePointerFocusTransitions();
  return 0;
}
