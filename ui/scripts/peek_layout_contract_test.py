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
    assert "ZanPeekRailButton::LabelFont()" in ctor
    assert "label()->SetFontList(LabelFont());" in SRC
    layout = body("  pm::RailLayout CurrentLayout(double close_extra) const {")
    assert "pm::LayOutRail(width(), height(), close_extra, split_enabled_)" in layout
    assert SRC.count("pm::LayOutRail(") == 1
    assert "card_->AddChildView" in ctor and "header_->AddChildView" in ctor
    assert "header_->AddChildView(std::make_unique<ZanPeekRailButton>" in ctor
    assert ctor.index("scrim_ =") < ctor.index("card_ =") < ctor.index("shadow_ =") < ctor.index("backing_ =") < ctor.index("web_view_ =")
    assert "backing_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(kCardRadius))" in ctor
    assert "web_view_->layer()->SetRoundedCornerRadius(PageCorners())" in ctor
    assert "SetNativeViewCornerRadii(PageCorners())" in SRC
    assert "gfx::RoundedCornersF(0, 0, kCardRadius, kCardRadius)" in SRC
    assert "ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR" in ctor
    bounds = body("  void Layout(PassKey) override {")
    for text in ("CardBounds()", "scrim_->SetBoundsRect(GetLocalBounds())",
                 "header_->SetBounds(0, 0, card.width(), bar)",
                 "web_view_->SetBounds(0, bar, card.width(), card.height() - bar)",
                 "outline_->SetBoundsRect(gfx::Rect(card.size()))"):
        assert text in bounds, text
    assert "!CardBounds().Contains(event.location())" in SRC
    color = body("  void UpdateCardColor() {")
    for text in ("0.45f", "0.24f", "0xD1, 0xD7, 0xDC", "0x1B, 0x1D, 0x1F",
                 "0x2A, 0x2C, 0x2F", "0xF2, 0xF2, 0xF2", "CreateRoundedRectBorder"):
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
    assert "frame.at_rest && layout.full && !close_generation_" in sync
    assert "mode_.Sync(RailDrawing(), &lost, present)" in sync
    assert "rail_->SetOpacity(invar ? 1.0f : 0.0f)" in sync
    assert "host_->SetVisible(!invar)" in sync and "path_->SetVisible(!invar)" in sync
    assert "buttons_[i]->SetTransparent()" in sync and "buttons_[i]->SetLook(" in sync
    push = body("  void PushRail(const pm::RailLayout& layout,")
    assert "gfx::Rect(c.x, c.y, c.w, pm::kHeaderHeight)" in push
    assert 'state.Set("mode", "header");' in push
    for key in ("mode", "url", "host", "path", "loading", "dark", "accent",
                "back", "forward", "reload", "expand", "split", "close",
                "showSplit", "confirming", "label", "pillGap", "pillLabel",
                "pillWords", "barHeight", "width"):
        assert f'state.Set("{key}",' in push, key
    nav = body("  void NavigatePage(pm::Button button) {")
    for action in ("CanGoBack()", "GoBack()", "CanGoForward()", "GoForward()",
                   "page->Stop()", "controller.Reload("):
        assert action in nav
    update = body("  void UpdateHeader(content::WebContents& page,")
    for field in ("url.host()", "url.port()", "url.PathForRequest()", "url.ref()",
                  'path_text_ == "/"', "page.ShouldShowLoadingUI()"):
        assert field in update
    assert "url.spec()" not in update, "no user info in the displayed address"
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
    bounds_changed = body("void ZanPeekWidget::OnWidgetBoundsChanged(views::Widget* widget,")
    assert "else if (widget == widget_.get() && root_view_)" in bounds_changed and \
        "root_view_->SyncRail();" in bounds_changed, "pure translation of Peek widget syncs the rail popup"
    assert "mode_.OnDrawn();" in body("  void OnRailDrawn() {"), "stock till Invar's receipt"
    look = body("  void SetLook(SkColor fill, SkColor ink, bool confirming, int gap, bool words) {")
    assert "SetText(words ? kConfirmLabel : u\"\");" in look and "kConfirmColor" in look
    root = "class ZanPeekRootView"
    assert "ApplyFrame(motion_ ? motion_->Current() : AwaitingFrame());" in body("  void Layout(PassKey) override {")
    assert "SyncRail(frame);" in body("  void ApplyFrame(const pm::Frame& frame) {")
    for caller in ("  void OnThemeChanged() override {", "  void SetConfirming(bool confirming) {",
                   "  void OnAnimationStep(base::TimeTicks timestamp) override {"):
        assert "SyncRail();" in body(caller, start_at=root), caller
    assert "buttons_[i]->SetVisible(b.w > 0)" in sync

    # Esc's Confirm belongs to one page. Peek's root (and its timer) live on
    # across pages, so another document in the main frame clears it at once:
    # PrimaryPageChanged fires on every cross-document commit of the primary
    # main frame however started (link, script, LoadURL of Peek opened again,
    # reload, back/forward, bfcache restore, prerender activation) and never
    # for a subframe's or a same-document (anchor, pushState) navigation
    # (content/public/browser/web_contents_observer.h, M160).
    observer = body("class ZanPeekWidget::PageObserver : public content::WebContentsObserver {")
    assert "void PrimaryPageChanged(content::Page&) override { changed_.Run(); }" in observer
    for event in ("DidFinishNavigation", "DidStartNavigation"):
        method = body("  void " + event, start_at="class ZanPeekWidget::PageObserver")
        assert "IsInPrimaryMainFrame()" in method and "refresh_.Run()" in method
        assert "changed_.Run()" not in method
    assert "ClearCloseConfirmation();" in body("void ZanPeekWidget::OnPrimaryPageChanged() {")
    opened = body("bool ZanPeekWidget::Open(const GURL& url,\n                         const content::Referrer& referrer,")
    assert opened.index("ClearCloseConfirmation();") < opened.index("LoadURLWithParams(load_params);"), \
        "Peek opened again on a link asks anew at once"
    assert opened.index("page_observer_ = std::make_unique<PageObserver>(") < opened.index("LoadURLWithParams")
    take = body("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
    assert take.index("page_observer_.reset();") < take.index("CancelPageDialogs();"), "a handed-off page is not watched"
    destroy = body("ZanPeekWidget::~ZanPeekWidget() {")
    assert destroy.index("page_observer_.reset();") < destroy.index("CancelPageDialogs();") < destroy.index("contents_.reset();")
    clear = body("  void ClearCloseConfirmation() {")
    assert "CancelConfirmationInput();" in clear and "SetConfirming(false);" in clear
    cancel = body("  void CancelConfirmationInput() {")
    for step in ("confirm_timer_.Stop();", "++confirm_generation_;", "button->CancelGesture();"):
        assert step in cancel, step
    assert "AsSolidColor()->SetColor(" in color
    show = body("  void ShowCloseConfirmation() {")
    assert "&ZanPeekRootView::LapseConfirmation" in show and "confirm_generation_" in show, "the lapse knows its page"
    lapse = body("  void LapseConfirmation(uint64_t generation) {")
    assert "if (generation == confirm_generation_) {" in lapse, "an older page's lapse is refused"
    esc = body("void ZanPeekWidget::OnEscape() {")
    assert "!root_view_->IsConfirmingClose()" in esc and "IsFocusedElementEditable()" in esc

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
