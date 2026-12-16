#!/usr/bin/env python3
"""Mock host. Shared card geometry, navigation, surface and focus contracts."""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_peek_widget.cc").read_text(encoding="utf-8")


def body(start: str, start_at: str = "") -> str:
    i = SRC.index(start, SRC.index(start_at) if start_at else 0)
    depth = 0
    for j in range(SRC.index("{", i), len(SRC)):
        depth += {"{": 1, "}": -1}.get(SRC[j], 0)
        if depth == 0:
            return SRC[i : j + 1]
    raise AssertionError(start)


def main() -> int:
    ctor = body("  ZanPeekRootView(std::unique_ptr<views::WebView> web_view, Callbacks callbacks)")
    assert "SetMirrored(false);" in ctor, "physical coordinates for the card and the buttons"
    assert "GetMirroredRect" not in SRC, "no second transform"
    assert "RightRoom" not in SRC and "card_->SetX" not in SRC
    assert "kCardRadius = 12" in SRC
    for removed in ("kConfirmColor", "kConfirmLabel", "ShowCloseConfirmation",
                    "ClearCloseConfirmation", "FreezeCloseConfirmation",
                    "IsConfirmingClose", "IsFocusedElementEditable",
                    "SetConfirming", "LapseConfirmation", "PillProgress"):
        assert removed not in SRC, f"close confirmation must be removed: {removed}"
    assert "class ZanPeekRootView : public views::View, public PeekRailHost {" in SRC
    layout = body("  pm::RailLayout CurrentLayout() const {")
    assert "pm::LayOutRail(width(), height(), split_enabled_)" in layout
    assert SRC.count("pm::LayOutRail(") == 1
    assert "card_->AddChildView" in ctor
    assert "header_->" not in SRC and "divider_->" not in SRC and "host_->" not in SRC and "path_->" not in SRC and "kHeaderHeight" not in SRC
    assert "NavigatePage" not in SRC and "PageCorners" not in SRC
    assert "buttons_[i] = AddChildView(std::make_unique<ZanPeekRailButton>" in ctor
    assert ctor.index("scrim_ =") < ctor.index("card_ =") < ctor.index("shadow_ =") < ctor.index("backing_ =") < ctor.index("web_view_ =")
    assert "backing_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(kCardRadius))" in ctor
    assert "web_view_->layer()->SetRoundedCornerRadius(\n        gfx::RoundedCornersF(kCardRadius))" in ctor
    assert "SetNativeViewCornerRadii(\n        gfx::RoundedCornersF(kCardRadius))" in SRC
    assert "ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR" in ctor
    bounds = body("  void Layout(PassKey) override {")
    for text in ("CardBounds()", "scrim_->SetBoundsRect(GetLocalBounds())",
                 "web_view_->SetBoundsRect(gfx::Rect(card.size()))",
                 "outline_->SetBoundsRect(gfx::Rect(card.size()))"):
        assert text in bounds, text
    assert "!CardBounds().Contains(event.location())" in SRC
    color = body("  void UpdateCardColor() {")
    for text in ("0.45f", "0.24f", "0xD1, 0xD7, 0xDC", "0x1B, 0x1D, 0x1F",
                 "CreateRoundedRectBorder"):
        assert text in color, text
    assert "UpdateCardColor();" in body("  void SetFrameColor(SkColor frame_color) {")
    apply = body("  void ApplyFrame(const pm::Frame& frame) {")
    for layer in ("scrim_", "card_", "web_view_"):
        assert layer + "->layer()->SetOpacity(" in apply
    assert "GetVisiblePanes" not in body("void ZanPeekWidget::BeginOpening(")
    assert "PeekLayerTouch" not in body("class PeekMotion : public ui::CompositorAnimationObserver {")
    assert "void OnPaint(" not in SRC and "CopyFromSurface" not in SRC
    sync = body("  void SyncRail(const pm::Frame& frame) {")
    assert "buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h));" in sync
    assert "const bool active = frame.at_rest && !close_generation_;" in sync
    assert "const bool present = active && layout.shown > 0;" in sync
    assert "mode_.Sync(RailDrawing(), &lost, present)" in sync
    assert "rail_->SetOpacity(invar ? 1.0f : 0.0f)" in sync
    assert "buttons_[i]->SetVisible(visible);" in sync
    assert "buttons_[i]->SetCanProcessEventsWithinSubtree(visible);" in sync
    assert "SkColorSetARGB(0xD6, 0x1A, 0x1A, 0x1E)" in sync
    assert "SkColorSetARGB(0xE0, 0x28, 0x28, 0x2C)" in sync
    assert "SkColorSetARGB(0x1A, 0xFF, 0xFF, 0xFF)" in sync
    assert "SkColorSetARGB(0x24, 0xFF, 0xFF, 0xFF)" in sync
    assert "SkColorSetARGB(0xF5, 0xFF, 0xFF, 0xFF)" in sync
    assert "SkColorSetRGB(0xF5, 0xF5, 0xF7)" in sync
    assert "buttons_[i]->SetTransparent()" in sync and "buttons_[i]->SetLook(fill, rim, ink)" in sync
    push = body("  void PushRail(const pm::RailLayout& layout) {")
    assert "const auto& s = layout.rail_surface;" in push
    assert "gfx::Rect(s.x, s.y, s.w, s.h)" in push
    assert 'state.Set("mode", "rail");' in push
    assert 'state.Set("confirming", false);' in push
    for key in ("mode", "buttonSize", "left", "top", "gap", "shown",
                "close", "expand", "split", "confirming", "dark", "accent"):
        assert f'state.Set("{key}",' in push, key
    for removed_key in ("pillGap", "pillLabel", "pillWords", "label"):
        assert f'state.Set("{removed_key}",' not in push, removed_key
    assert "SetSplitEnabled(CanPromoteToSplit())" in body("void ZanPeekWidget::UpdateControls() {")
    assert "ReleaseRail();" in body("  void ReleaseLayers() {")
    assert "ReleaseRail();" in body("  ~ZanPeekRootView() override {")
    assert "rail_->Hide();" in body("  void ReleaseRail() {"), "hides popup immediately before DeleteSoon"
    finish = body("void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {")
    assert finish.index("closing->widget->SetOpacity(0.0f);") < finish.index("closing->widget->Hide();") < \
        finish.index("closing->root->ReleaseLayers();") < finish.index("SetWebContents(nullptr);"), \
        "FinishClosing hides widget at opacity 0 before releasing layers and detaching WebContents"
    # Win32 rail popup click-through contract (Order #1 layer boundary):
    # 1) Chromium's own TYPE_POPUP parent HWND subclasses WM_NCHITTEST -> HTTRANSPARENT without WS_EX_LAYERED;
    # 2) MountPeekRailViewPlatform NEVER touches child (no SetWindowSubclass/EnableWindow/SetWindowLongPtrW on child);
    # 3) ZanPeekRailWidget attaches child via attach_ex(NON_ACTIVATING | CLICK_THROUGH).
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    rail_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_peek_rail_widget.cc").read_text(encoding="utf-8")
    assert "ZanPeekRailParentClickThroughSubclassProc" in win_src and "WM_NCHITTEST" in win_src and "HTTRANSPARENT" in win_src, \
        "Win32 Peek rail parent popup must subclass WM_NCHITTEST -> HTTRANSPARENT for click-through"
    mount_body = win_src[win_src.index("bool MountPeekRailViewPlatform("):win_src.index("bool PeekRailViewMountedPlatform(")]
    assert "SetWindowSubclass(parent, ZanPeekRailParentClickThroughSubclassProc" in mount_body, \
        "MountPeekRailViewPlatform must attach ZanPeekRailParentClickThroughSubclassProc to parent popup HWND"
    assert "WS_EX_LAYERED" not in mount_body, \
        "MountPeekRailViewPlatform must not add WS_EX_LAYERED (preserves DComp)"
    for forbidden in ("SetWindowSubclass(child", "EnableWindow(child", "SetWindowLongPtrW(child"):
        assert forbidden not in mount_body, \
            f"MountPeekRailViewPlatform must not call {forbidden} (Invar Order #1 handles embedded child natively)"
    assert "attach_ex()" in rail_src and "ZAN_INVAR_EMBED_NON_ACTIVATING" in rail_src and "ZAN_INVAR_EMBED_CLICK_THROUGH" in rail_src, \
        "ZanPeekRailWidget must attach with ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH"
    assert "ZAN_INVAR_CAP_PEEK_RAIL" in rail_src and "ZAN_INVAR_CAP_PEEK_ARC_RAIL" in rail_src, \
        "ZanPeekRailWidget must negotiate ZAN_INVAR_CAP_PEEK_ARC_RAIL to avoid mismatched old dylibs"
    bounds_changed = body("void ZanPeekWidget::OnWidgetBoundsChanged(views::Widget* widget,")
    assert "else if (widget == widget_.get() && root_view_)" in bounds_changed and \
        "root_view_->SyncRail();" in bounds_changed, "pure translation of Peek widget syncs the rail popup"
    assert "mode_.OnDrawn();" in body("  void OnRailDrawn() {"), "stock till Invar's receipt"
    look = body("  void SetLook(SkColor fill, SkColor rim, SkColor ink) {")
    assert "CreateRoundedRectBackground(" in look and "CreatePaddedBorder(" in look and "CreateRoundedRectBorder(" in look
    trans = body("  void SetTransparent() {")
    assert "CreateEmptyBorder(" in trans, "transparent mode clears stock 1pt rim"
    root = "class ZanPeekRootView"
    assert "ApplyFrame(motion_ ? motion_->Current() : AwaitingFrame());" in body("  void Layout(PassKey) override {")
    assert "SyncRail(frame);" in body("  void ApplyFrame(const pm::Frame& frame) {")
    assert "SyncRail();" in body("  void OnThemeChanged() override {", start_at=root)
    assert "buttons_[i]->SetVisible(visible);" in sync

    # Page changes cancel in-flight button gestures; Esc closes immediately without confirmation.
    observer = body("class ZanPeekWidget::PageObserver : public content::WebContentsObserver {")
    assert "void PrimaryPageChanged(content::Page&) override { changed_.Run(); }" in observer
    for event in ("DidFinishNavigation", "DidStartNavigation"):
        method = body("  void " + event, start_at="class ZanPeekWidget::PageObserver")
        assert "IsInPrimaryMainFrame()" in method and "refresh_.Run()" in method
        assert "changed_.Run()" not in method
    assert "CancelButtonGestures();" in body("void ZanPeekWidget::OnPrimaryPageChanged() {")
    opened = body("bool ZanPeekWidget::Open(const GURL& url,\n                         const content::Referrer& referrer,")
    assert opened.index("CancelButtonGestures();") < opened.index("LoadURLWithParams(load_params);")
    assert opened.index("page_observer_ = std::make_unique<PageObserver>(") < opened.index("LoadURLWithParams")
    take = body("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
    assert take.index("page_observer_.reset();") < take.index("CancelPageDialogs();"), "a handed-off page is not watched"
    destroy = body("ZanPeekWidget::~ZanPeekWidget() {")
    assert destroy.index("page_observer_.reset();") < destroy.index("CancelPageDialogs();") < destroy.index("contents_.reset();")
    cancel = body("  void CancelButtonGestures() {")
    assert "button->CancelGesture();" in cancel
    assert "AsSolidColor()->SetColor(" in color
    esc = body("void ZanPeekWidget::OnEscape() {")
    assert "RequestClose();" in esc
    assert "Close();" not in esc.replace("RequestClose();", ""), "OnEscape must route through RequestClose(), not bypass beforeunload with Close()"
    assert "Confirm" not in esc and "IsFocusedElementEditable" not in esc

    for fn in ("PromoteFromButton", "RunFileChooser", "EnumerateDirectory", "RequestMediaAccessPermission"):
        entry = body("void ZanPeekWidget::" + fn + "(")
        guard = entry.split("PromoteTo")[0]
        assert "beforeunload_pending_" in guard and "return;" in guard, fn + " must not hand off a pending page"
        if fn in ("RunFileChooser", "EnumerateDirectory"):
            assert "FileSelectionCanceled();" in guard
        if fn == "RequestMediaAccessPermission":
            assert "std::move(callback).Run(" in guard and "INVALID_STATE" in guard
    print("peek_layout_contract_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
