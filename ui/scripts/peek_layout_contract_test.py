#!/usr/bin/env python3
"""Source contract for Peek's card and side buttons (Mock host): one physical
layout for everything. The root view is never mirrored, so in RTL as in LTR
the buttons sit right of the card, where pm::FinalCard keeps their room; the
card painted, its shadow, the backdrop's hit test and the buttons all come
from the same pm::LayOutRail; the room is measured once, from the very font
the Confirm words are drawn in; a stock Close confirming reads "Confirm"; a
button the content area is too low for is not shown; a new page asks anew
(the Confirm of the last one cleared, its timer stopped and refused).
The geometry itself is checked by peek_motion_policy_test (widths 100..1601,
both sides of every threshold, visible centers, edges)."""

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
    assert "room_(pm::RightRoom(label_width_))" in SRC and "const double room_;" in SRC, "room fixed while open"
    assert "gfx::GetStringWidthF(kConfirmLabel,\n                                          ZanPeekRailButton::LabelFont())" in SRC
    assert "label()->SetFontList(LabelFont());" in SRC, "measured in the font drawn"
    layout = body("  pm::RailLayout CurrentLayout(double close_extra) const {")
    assert "pm::LayOutRail(width(), height(), room_, close_extra)" in layout
    assert SRC.count("pm::LayOutRail(") == 1, "one layout"
    # pm::FinalCard only as the motion's own reference (exact, so a card at rest moves by the identity): what is
    # laid out, hit tested and drawn is LayOutRail's card.
    assert SRC.count("pm::FinalCard(") == 2
    assert "pm::FinalCard(width(), height(), room_)" in body("  pm::Rect Final() const {",
                                                            start_at="class ZanPeekRootView")
    assert "pm::FinalCard(panel_.w, panel_.h, room_)" in body("  pm::Rect Final() const {", start_at="class PeekMotion")
    for fn in ("  void Layout(PassKey) override {",
               "  bool OnMousePressed(const ui::MouseEvent& event) override {"):
        assert "CardBounds()" in body(fn, start_at="class ZanPeekRootView"), fn
    assert "backing_ = content_->AddChildView" in ctor, "opaque card before first page paint"
    assert ctor.index("shadow_ =") < ctor.index("backing_ =") < ctor.index("web_view_ =")
    assert "backing_->SetPaintToLayer(ui::LAYER_SOLID_COLOR)" in ctor
    assert "backing_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(kCardRadius))" in ctor
    assert "backing_->SetBoundsRect(gfx::Rect(card.size()))" in body(
        "  void Layout(PassKey) override {", start_at="class ZanPeekRootView")
    color = body("  void UpdateCardColor() {")
    assert "ui::kColorDialogBackground" in color and "SkColorSetA(color, SK_AlphaOPAQUE)" in color
    assert "UpdateCardColor();" in body("  void SetFrameColor(SkColor frame_color) {")
    assert "UpdateCardColor();" in body("  void OnThemeChanged() override {", start_at="class ZanPeekRootView")
    apply = body("  void ApplyFrame(const pm::Frame& frame) {")
    assert "card_->layer()->SetOpacity(static_cast<float>(frame.card_opacity))" in apply
    assert "web_view_->layer()->SetOpacity(static_cast<float>(frame.content_opacity))" in apply
    assert "content_->layer()->SetOpacity" not in apply, "only the live page fades over the card"
    assert "void OnPaint(" not in SRC, "nothing painted but the buttons: the card and pages behind are layers"
    sync = body("  void SyncRail(const pm::Frame& frame) {")
    assert "buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h));" in sync, \
        "the buttons sit at the settled rail rect (no per-frame ride)"
    assert "pm::ConfirmPill(PillProgress(), label_width_, width())" in sync
    assert "SkColorSetRGB(0xFF, 0xFF, 0xFF)" in sync and "SkColorSetRGB(0x2E, 0x2E, 0x30)" in sync, \
        "light fallback matches peek_rail.pion (#FFFFFF fill + #2E2E30 ink)"
    assert "SkColorSetRGB(0x32, 0x32, 0x35)" in sync and "SkColorSetRGB(0xEC, 0xEC, 0xEF)" in sync, \
        "dark fallback matches peek_rail.pion (#323235 fill + #ECECEF ink)"
    assert "SyncRail(motion_ ? motion_->Current() : AwaitingFrame());" in body("  void SyncRail() {")
    awaiting = body("  pm::Frame AwaitingFrame() const {")
    assert "rail_opacity" not in awaiting and "background_active" not in awaiting and "rail_input" not in awaiting, \
        "before its motion: neither card nor buttons shown (pm::Frame's defaults)"
    assert "shadow_->SetShadowVisible(true);" in SRC, "ShadowFrameView makes no shadow until shown"
    assert "CopyFromSurface" not in SRC and "CopySubset" not in SRC and "preview_" not in SRC, \
        "no 4K CopyFromSurface readback or stretched preview thumbnail"
    page = body("ui::Layer* PageLayer(views::WebView* web_view) {")
    assert "return web_view->layer() ? web_view->layer() : web_view->holder()->layer();" in page, \
        "the page's own layer (the view's, else its holder's) is what moves behind"
    # Invar's rail: transparent stand-ins only once it drew; fixed at settled rail rect (no per-frame SetWindowPos).
    assert "const bool invar = mode_.Sync(RailDrawing(), &lost);" in sync
    assert "if (invar) {\n        buttons_[i]->SetTransparent();" in sync
    assert "PushRail(frame, layout, pill, accent);" in sync, "the surface sits fixed and fades with the buttons"
    push = body("  void PushRail(const pm::Frame& frame,")
    assert "const bool shown = layout.shown > 0 && frame.rail_input;" in push
    assert "rail_->SetOpacity(shown ? static_cast<float>(frame.rail_opacity) : 0);" in push
    assert "!frame.background_active || close_generation_" in push and "if (!shown)" not in push, \
        "prepaint through the transparent lead-in, with no early input"
    assert "card_->SetX(layout.card.x);" in sync
    assert "gfx::Rect(s.x, s.y, s.w, s.h) +" in push and "ride" not in push
    assert "ReleaseRail();" in body("  void ReleaseLayers() {"), "every close's end lets the surface go"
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
    assert "buttons_[i]->SetVisible(static_cast<int>(i) < layout.shown &&\n                              frame.rail_input);" in sync, \
        "too low, or hidden by the motion: not shown"

    # Esc's Confirm belongs to one page. Peek's root (and its timer) live on
    # across pages, so another document in the main frame clears it at once:
    # PrimaryPageChanged fires on every cross-document commit of the primary
    # main frame however started (link, script, LoadURL of Peek opened again,
    # reload, back/forward, bfcache restore, prerender activation) and never
    # for a subframe's or a same-document (anchor, pushState) navigation
    # (content/public/browser/web_contents_observer.h, M160).
    observer = body("class ZanPeekWidget::PageObserver : public content::WebContentsObserver {")
    assert "void PrimaryPageChanged(content::Page&) override { changed_.Run(); }" in observer
    for wrong in ("DidFinishNavigation", "DidStartNavigation", "DidFinishLoad", "NavigationEntryCommitted"):
        assert wrong not in observer, f"{wrong} would also fire for subframes or anchors"
    assert "ClearCloseConfirmation();" in body("void ZanPeekWidget::OnPrimaryPageChanged() {")
    opened = body("bool ZanPeekWidget::Open(const GURL& url,\n                         const content::Referrer& referrer,")
    assert opened.index("ClearCloseConfirmation();") < opened.index("LoadURLWithParams(load_params);"), \
        "Peek opened again on a link asks anew at once"
    assert opened.index("page_observer_ = std::make_unique<PageObserver>(") < opened.index("LoadURLWithParams")
    take = body("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
    assert take.index("page_observer_.reset();") < take.index("CancelPageDialogs();"), "a handed-off page is not watched"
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
