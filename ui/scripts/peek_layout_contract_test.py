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


def body(start: str) -> str:
    i = SRC.index(start)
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
    assert SRC.count("pm::LayOutRail(") == 1 and "pm::FinalCard(" not in SRC, "one layout"
    for fn in ("  void Layout(PassKey) override {", "  void OnPaint(gfx::Canvas* canvas) override {",
               "  bool OnMousePressed(const ui::MouseEvent& event) override {"):
        assert "CardBounds()" in body(fn), fn
    sync = body("  void SyncRail() {")
    assert "buttons_[i]->SetBoundsRect(gfx::Rect(b.x, b.y, b.w, b.h));" in sync
    assert "pm::ConfirmPill(PillProgress(), label_width_)" in sync
    look = body("  void SetLook(SkColor fill, SkColor ink, bool confirming, int gap, bool words) {")
    assert "SetText(words ? kConfirmLabel : u\"\");" in look and "kConfirmColor" in look
    for caller in ("  void Layout(PassKey) override {", "  void OnThemeChanged() override {",
                   "  void SetConfirming(bool confirming) {",
                   "  void OnAnimationStep(base::TimeTicks timestamp) override {"):
        assert "SyncRail();" in body(caller), caller
    assert "buttons_[i]->SetVisible(static_cast<int>(i) < layout.shown);" in sync, "too low: not shown"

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
    for step in ("confirm_timer_.Stop();", "++confirm_generation_;", "StopAnimating();", "confirming_ = false;",
                 "pill_start_ = base::TimeTicks();", "buttons_[0]->SetName(kCloseTooltip);", "SyncRail();"):
        assert step in clear, step
    show = body("  void ShowCloseConfirmation() {")
    assert "&ZanPeekRootView::LapseConfirmation" in show and "confirm_generation_" in show, "the lapse knows its page"
    lapse = body("  void LapseConfirmation(uint64_t generation) {")
    assert "if (generation == confirm_generation_) {" in lapse, "an older page's lapse is refused"
    esc = body("void ZanPeekWidget::OnEscape() {")
    assert "!root_view_->IsConfirmingClose()" in esc and "IsFocusedElementEditable()" in esc

    print("peek_layout_contract_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
