#include "chrome/browser/ui/zan/zan_live_pages_overlay.h"

#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_flags.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/sessions/session_tab_helper_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_live_pages_pool.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_ui_language_prefs.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/input/native_web_keyboard_event.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/session_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/tab_groups/tab_group_id.h"
#include "components/tabs/public/split_tab_data.h"
#include "components/tabs/public/tab_interface.h"
#include "components/web_modal/web_contents_modal_dialog_manager.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/input/web_mouse_wheel_event.h"
#include "third_party/blink/public/mojom/choosers/file_chooser.mojom.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPathBuilder.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/layer.h"
#include "ui/content_accelerators/accelerator_util.h"
#include "ui/events/blink/web_input_event.h"
#include "ui/events/event.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/gfx/shadow_value.h"
#include "ui/gfx/skia_paint_util.h"
#include "ui/gfx/text_constants.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/webview/webview.h"
#include "url/gurl.h"

namespace zan {
namespace {

std::map<const BrowserWindowInterface*, ZanLivePagesOverlay*>&
OverlaysByBrowser() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, ZanLivePagesOverlay*>>
      map;
  return *map;
}

BrowserWindowInterface* ResolveHostBrowser(BrowserWindowInterface* browser) {
  if (!browser) return nullptr;
  const BrowserWindowInterface* host = GetHostForMemberBrowser(browser);
  return host ? const_cast<BrowserWindowInterface*>(host) : browser;
}

void ActivateBrowserWindow(BrowserWindowInterface* browser) {
  if (auto* bv = BrowserView::GetBrowserViewForBrowser(browser);
      bv && bv->GetWidget()) {
    bv->GetWidget()->Activate();
  }
}

enum class FocusSplitResult { kNotSplit, kFocused, kUnavailable };

FocusSplitResult FocusSplitIfMounted(ZanLivePagesPool* pool,
                                     const std::string& pin_id) {
  auto kind = pool ? pool->GetMountKind(pin_id) : std::nullopt;
  if (!kind || *kind != ZanLivePagesPool::MountKind::kSplit) {
    return FocusSplitResult::kNotSplit;
  }
  BrowserWindowInterface* target = pool->FindMountedBrowser(pin_id);
  if (!target || target->IsDeleteScheduled()) {
    return FocusSplitResult::kUnavailable;
  }
  base::WeakPtr<BrowserWindowInterface> target_weak = target->GetWeakPtr();
  BrowserWindowInterface* host = ResolveHostBrowser(target);
  base::WeakPtr<BrowserWindowInterface> host_weak =
      host ? host->GetWeakPtr() : nullptr;
  if (!host || !EnsureWindowGroupActiveProfile(host, target->GetProfile())) {
    return FocusSplitResult::kUnavailable;
  }
  if (!target_weak || target_weak->IsDeleteScheduled()) {
    return FocusSplitResult::kUnavailable;
  }
  TabStripModel* model = target_weak->GetTabStripModel();
  if (!model) return FocusSplitResult::kUnavailable;
  for (int i = 0; i < model->count(); ++i) {
    if (GetTabLivePageCompanionPinId(model->GetWebContentsAt(i)) == pin_id) {
      model->ActivateTabAt(i);
      ActivateBrowserWindow(host_weak ? host_weak.get() : target_weak.get());
      return FocusSplitResult::kFocused;
    }
  }
  return FocusSplitResult::kUnavailable;
}

struct PinSplitBase {
  base::WeakPtr<content::WebContents> base_wc;
  base::WeakPtr<content::WebContents> old_comp;
  bool active_is_companion = false;
  std::string_view error;
};

bool IsNormalPinTabMatching(TabStripModel* model,
                            int idx,
                            content::WebContents* wc,
                            std::string_view target_pin_id) {
  return model && wc && !target_pin_id.empty() &&
         idx != TabStripModel::kNoTab && model->IsTabPinned(idx) &&
         !IsLivePageCompanionWebContents(wc) && !IsEmptyPlaceholderTab(wc) &&
         !IsTabEssential(wc) && GetTabPlacementPinId(wc) == target_pin_id;
}

PinSplitBase ResolvePinSplitBase(BrowserWindowInterface* browser,
                                 TabStripModel* model,
                                 std::string_view target_pin_id = {}) {
  PinSplitBase out;
  const int active_idx = model ? model->active_index() : TabStripModel::kNoTab;
  content::WebContents* active =
      active_idx != TabStripModel::kNoTab ? model->GetActiveWebContents()
                                         : nullptr;
  if (!active || IsEmptyPlaceholderTab(active)) {
    out.error = live_pages_wire::kErrNoBaseTab;
    return out;
  }
  if (auto split = model->GetSplitForTab(active_idx)) {
    if (const auto* data = model->GetSplitData(*split)) {
      for (tabs::TabInterface* tab : data->ListTabs()) {
        content::WebContents* wc = tab ? tab->GetContents() : nullptr;
        if (!wc) continue;
        if (IsLivePageCompanionWebContents(wc)) out.old_comp = wc->GetWeakPtr();
        else if (!IsEmptyPlaceholderTab(wc)) out.base_wc = wc->GetWeakPtr();
      }
    }
    const int base_idx =
        out.base_wc ? model->GetIndexOfWebContents(out.base_wc.get())
                    : TabStripModel::kNoTab;
    if (!out.old_comp) out.error = live_pages_wire::kErrAlreadySplit;
    else if (!out.base_wc ||
             IsNormalPinTabMatching(model, base_idx, out.base_wc.get(),
                                    target_pin_id)) {
      out.base_wc.reset();
      out.error = live_pages_wire::kErrNoBaseTab;
    } else {
      out.active_is_companion = (out.old_comp.get() == active);
    }
    return out;
  }
  const std::string space = browser ? WindowSpace(browser) : std::string();
  std::vector<LivePagesPinSplitTabInfo> tabs;
  tabs.reserve(static_cast<size_t>(model->count()));
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    const bool unloaded_pin =
        model->IsTabPinned(i) &&
        (!wc || wc->WasDiscarded() || wc->GetController().NeedsReload());
    tabs.push_back(
        {IsEmptyPlaceholderTab(wc), IsLivePageCompanionWebContents(wc),
         model->GetSplitForTab(i).has_value(),
         IsNormalPinTabMatching(model, i, wc, target_pin_id),
         IsTabInWindowSpace(wc, space), unloaded_pin});
  }
  const int chosen = SelectLivePagesPinSplitBaseIndex(
      tabs, active_idx, model->zan_lifecycle().PreviousTabIndex(*model));
  if (chosen < 0) {
    out.error = live_pages_wire::kErrNoBaseTab;
    return out;
  }
  out.base_wc = model->GetWebContentsAt(chosen)->GetWeakPtr();
  return out;
}

gfx::Rect ContentsAreaScreenBounds(BrowserWindowInterface* browser) {
  auto* bv = BrowserView::GetBrowserViewForBrowser(browser);
  if (!bv) return {};
  views::View* view = bv->contents_container();
  return view ? view->GetBoundsInScreen() : bv->GetBoundsInScreen();
}

int CardTopInsetDip(BrowserWindowInterface* browser,
                    const gfx::Rect& area,
                    bool rail_on_right) {
  constexpr bool kIsWin =
#if BUILDFLAG(IS_WIN)
      true;
#else
      false;
#endif
  BrowserWindowInterface* host = ResolveHostBrowser(browser);
  auto* host_bv = BrowserView::GetBrowserViewForBrowser(host);
  int contents_top = 0;
  if (host_bv) {
    if (!area.IsEmpty()) {
      contents_top =
          LivePagesMaxInt(0, area.y() - host_bv->GetBoundsInScreen().y());
    } else if (host_bv->contents_container()) {
      contents_top = host_bv->contents_container()->y();
    }
  }
  return ComputeLivePagesCardTopInsetDip(
      kIsWin, rail_on_right, IsTopToolbarHiddenForBrowser(host),
      host_bv && host_bv->IsFullscreen(), contents_top);
}

bool IsChineseUiLanguage() {
  const PrefService* ls =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  const std::string_view pref = ReadUiLanguageFromLocalState(ls);
  const std::string locale =
      g_browser_process ? g_browser_process->GetApplicationLocale()
                        : std::string();
  return IsLivePagesChineseUiLocale(pref, locale);
}

std::u16string BiText(bool zh, const char* en_utf8, const char* zh_utf8) {
  return base::UTF8ToUTF16(zh ? zh_utf8 : en_utf8);
}

std::u16string PinDisabledReasonText(LivePagesPinDisabledReason reason,
                                     bool zh) {
  switch (reason) {
    case LivePagesPinDisabledReason::kAlreadySplit:
      return BiText(
          zh, "Split View already has two panes. Open it as a tab instead.",
          "\xE5\xB7\xB2\xE6\x9C\x89\xE4\xB8\xA4\xE6\xA0\x8F\xE5\x88\x86\xE5"
          "\xB1\x8F\xEF\xBC\x8C\xE6\x97\xA0\xE6\xB3\x95\xE5\x86\x8D\xE5\x9B"
          "\xBA\xE5\xAE\x9A\xE3\x80\x82\xE5\x8F\xAF\xE5\x9C\xA8\xE4\xB8\xBB"
          "\xE6\xA0\x87\xE7\xAD\xBE\xE9\xA1\xB5\xE4\xB8\xAD\xE6\x89\x93\xE5"
          "\xBC\x80\xE3\x80\x82");
    case LivePagesPinDisabledReason::kNarrowWindow:
      return BiText(
          zh, "Window is too narrow to pin to Split View (< 520 DIP).",
          "\xE7\xAA\x97\xE5\x8F\xA3\xE8\xBF\x87\xE7\xAA\x84\xEF\xBC\x8C\xE6"
          "\x97\xA0\xE6\xB3\x95\xE5\x9B\xBA\xE5\xAE\x9A\xE5\x88\xB0\xE5\x88"
          "\x86\xE5\xB1\x8F\xEF\xBC\x88\xE9\x9C\x80\xE8\x87\xB3\xE5\xB0\x91"
          " 520 DIP\xEF\xBC\x89\xE3\x80\x82");
    case LivePagesPinDisabledReason::kNoBaseTab:
      return BiText(
          zh, "Open a page first before pinning to Split View.",
          "\xE8\xAF\xB7\xE5\x85\x88\xE6\x89\x93\xE5\xBC\x80\xE4\xB8\x80\xE4"
          "\xB8\xAA\xE9\xA1\xB5\xE9\x9D\xA2\xE5\x86\x8D\xE5\x9B\xBA\xE5\xAE"
          "\x9A\xE5\x88\xB0\xE5\x88\x86\xE5\xB1\x8F\xE3\x80\x82");
    case LivePagesPinDisabledReason::kModalLocked:
      return BiText(
          zh, "Finish the active dialog before pinning to Split View.",
          "\xE8\xAF\xB7\xE5\x85\x88\xE5\xAE\x8C\xE6\x88\x90\xE5\xBD\x93\xE5"
          "\x89\x8D\xE5\xAF\xB9\xE8\xAF\x9D\xE6\xA1\x86\xE5\x86\x8D\xE5\x9B"
          "\xBA\xE5\xAE\x9A\xE5\x88\xB0\xE5\x88\x86\xE5\xB1\x8F\xE3\x80\x82");
    case LivePagesPinDisabledReason::kNone:
      return {};
  }
}

bool IsWebContentsModalLocked(content::WebContents* wc) {
  if (!wc) return false;
  if (auto* mgr =
          web_modal::WebContentsModalDialogManager::FromWebContents(wc);
      mgr && mgr->IsDialogActive()) {
    return true;
  }
  if (auto* tab = tabs::TabInterface::MaybeGetFromContents(wc);
      tab && (tab->IsBlocked() || !tab->CanShowModalUI())) {
    return true;
  }
  return false;
}

enum class HeaderIconKind { kPinSplit, kReload, kOpenTab, kClose };

class HeaderIconButton final : public views::Button {
  METADATA_HEADER(HeaderIconButton, views::Button)

 public:
  HeaderIconButton(PressedCallback callback, HeaderIconKind kind)
      : views::Button(std::move(callback)), kind_(kind) {
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
  }

  void SetAppearance(bool dark, bool rail_on_right) {
    if (dark_ == dark && rail_on_right_ == rail_on_right) return;
    dark_ = dark;
    rail_on_right_ = rail_on_right;
    SchedulePaint();
  }

  void SetA11yAndTooltip(const std::u16string& name,
                         const std::u16string& tooltip,
                         const std::u16string& description) {
    SetTooltipText(tooltip);
    GetViewAccessibility().SetName(name);
    if (description.empty()) {
      GetViewAccessibility().RemoveDescription();
    } else {
      GetViewAccessibility().SetDescription(description);
    }
  }

  ui::Cursor GetCursor(const ui::MouseEvent& event) override {
    return GetEnabled() ? ui::Cursor(ui::mojom::CursorType::kHand)
                        : ui::Cursor();
  }

  void PaintButtonContents(gfx::Canvas* canvas) override {
    if (!canvas) return;
    const gfx::RectF bounds(GetLocalBounds());
    const bool enabled = GetEnabled();
    const ButtonState st = GetState();
    if (enabled && (st == STATE_HOVERED || st == STATE_PRESSED)) {
      cc::PaintFlags bg;
      bg.setAntiAlias(true);
      bg.setStyle(cc::PaintFlags::kFill_Style);
      const U8CPU alpha =
          st == STATE_PRESSED ? (dark_ ? 40 : 32) : (dark_ ? 24 : 18);
      bg.setColor(SkColorSetA(dark_ ? SK_ColorWHITE : SK_ColorBLACK, alpha));
      canvas->DrawRoundRect(bounds, 6.0f, bg);
    }
    if (HasFocus()) {
      gfx::RectF ring = bounds;
      ring.Inset(1.0f);
      cc::PaintFlags rf;
      rf.setAntiAlias(true);
      rf.setStyle(cc::PaintFlags::kStroke_Style);
      rf.setStrokeWidth(1.5f);
      rf.setColor(dark_ ? SkColorSetA(SkColorSetRGB(0x40, 0x9C, 0xFF), 220)
                        : SkColorSetA(SkColorSetRGB(0x00, 0x66, 0xCC), 200));
      canvas->DrawRoundRect(ring, 5.0f, rf);
    }

    const SkColor base_ink = dark_ ? SkColorSetRGB(0xD1, 0xD1, 0xD6)
                                   : SkColorSetRGB(0x3A, 0x3A, 0x3C);
    const SkColor hot_ink =
        dark_ ? SK_ColorWHITE : SkColorSetRGB(0x1D, 0x1D, 0x1F);
    SkColor ink = base_ink;
    if (!enabled) {
      ink = SkColorSetA(base_ink, dark_ ? 76 : 82);
    } else if (st == STATE_HOVERED || st == STATE_PRESSED) {
      ink = hot_ink;
    }

    cc::PaintFlags stroke;
    stroke.setAntiAlias(true);
    stroke.setStyle(cc::PaintFlags::kStroke_Style);
    stroke.setStrokeWidth(1.35f);
    stroke.setStrokeCap(cc::PaintFlags::kRound_Cap);
    stroke.setStrokeJoin(cc::PaintFlags::kRound_Join);
    stroke.setColor(ink);

    const float ox = (bounds.width() - 14.0f) * 0.5f;
    const float oy = (bounds.height() - 14.0f) * 0.5f;
    switch (kind_) {
      case HeaderIconKind::kPinSplit: {
        cc::PaintFlags fill;
        fill.setAntiAlias(true);
        fill.setStyle(cc::PaintFlags::kFill_Style);
        fill.setColor(SkColorSetA(ink, enabled ? 64 : 32));
        canvas->DrawRoundRect(
            gfx::RectF(ox + (rail_on_right_ ? 8.2f : 1.5f), oy + 2.5f, 4.3f,
                       9.0f),
            1.0f, fill);
        canvas->DrawRoundRect(gfx::RectF(ox + 1.0f, oy + 2.0f, 12.0f, 10.0f),
                              2.0f, stroke);
        const float dx = ox + (rail_on_right_ ? 8.0f : 6.0f);
        canvas->DrawLine(gfx::PointF(dx, oy + 2.0f),
                         gfx::PointF(dx, oy + 12.0f), stroke);
        break;
      }
      case HeaderIconKind::kReload: {
        SkPathBuilder p;
        p.arcTo(SkRect::MakeXYWH(ox + 2.25f, oy + 2.25f, 9.5f, 9.5f), -35.0f,
                295.0f, true);
        p.moveTo(ox + 11.4f, oy + 2.1f).lineTo(ox + 11.4f, oy + 5.3f)
            .lineTo(ox + 8.2f, oy + 5.3f);
        canvas->DrawPath(p.detach(), stroke);
        break;
      }
      case HeaderIconKind::kOpenTab: {
        SkPathBuilder p;
        p.moveTo(ox + 6.8f, oy + 2.5f).lineTo(ox + 3.0f, oy + 2.5f)
            .lineTo(ox + 2.5f, oy + 3.0f).lineTo(ox + 2.5f, oy + 11.0f)
            .lineTo(ox + 3.0f, oy + 11.5f).lineTo(ox + 11.0f, oy + 11.5f)
            .lineTo(ox + 11.5f, oy + 11.0f).lineTo(ox + 11.5f, oy + 7.2f)
            .moveTo(ox + 6.4f, oy + 7.6f).lineTo(ox + 11.6f, oy + 2.4f)
            .moveTo(ox + 8.3f, oy + 2.4f).lineTo(ox + 11.6f, oy + 2.4f)
            .lineTo(ox + 11.6f, oy + 5.7f);
        canvas->DrawPath(p.detach(), stroke);
        break;
      }
      case HeaderIconKind::kClose:
        canvas->DrawLine(gfx::PointF(ox + 3.5f, oy + 3.5f),
                         gfx::PointF(ox + 10.5f, oy + 10.5f), stroke);
        canvas->DrawLine(gfx::PointF(ox + 10.5f, oy + 3.5f),
                         gfx::PointF(ox + 3.5f, oy + 10.5f), stroke);
        break;
    }
  }

 private:
  HeaderIconKind kind_;
  bool dark_ = false;
  bool rail_on_right_ = true;
};

BEGIN_METADATA(HeaderIconButton)
END_METADATA

}  // namespace

class ZanLivePagesOverlay::ModalFileSelectListener final
    : public content::FileSelectListener {
 public:
  ModalFileSelectListener(base::ScopedClosureRunner unlock,
                          scoped_refptr<content::FileSelectListener> inner)
      : unlock_(std::move(unlock)), inner_(std::move(inner)) {}

  void FileSelected(std::vector<blink::mojom::FileChooserFileInfoPtr> files,
                    const base::FilePath& base_dir,
                    blink::mojom::FileChooserParams::Mode mode) override {
    unlock_.RunAndReset();
    if (inner_) inner_->FileSelected(std::move(files), base_dir, mode);
  }

  void FileSelectionCanceled() override {
    unlock_.RunAndReset();
    if (inner_) inner_->FileSelectionCanceled();
  }

 private:
  ~ModalFileSelectListener() override = default;

  base::ScopedClosureRunner unlock_;
  scoped_refptr<content::FileSelectListener> inner_;
};

class ZanLivePagesOverlay::HeaderView final : public views::View {
  METADATA_HEADER(HeaderView, views::View)

 public:
  explicit HeaderView(ZanLivePagesOverlay* owner) : owner_(owner) {
    auto label = std::make_unique<views::Label>();
    label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    label->SetElideBehavior(gfx::ELIDE_TAIL);
    label->SetMultiLine(false);
    label->SetAutoColorReadabilityEnabled(false);
    label->SetFontList(views::Label::GetDefaultFontList().Derive(
        0, gfx::Font::NORMAL, gfx::Font::Weight::MEDIUM));
    title_label_ = AddChildView(std::move(label));

    auto add_btn = [&](void (HeaderView::*fn)(), HeaderIconKind kind) {
      return AddChildView(std::make_unique<HeaderIconButton>(
          base::BindRepeating(fn, base::Unretained(this)), kind));
    };
    pin_btn_ = add_btn(&HeaderView::OnPinPressed, HeaderIconKind::kPinSplit);
    reload_btn_ = add_btn(&HeaderView::OnReloadPressed,
                          HeaderIconKind::kReload);
    open_tab_btn_ = add_btn(&HeaderView::OnOpenTabPressed,
                            HeaderIconKind::kOpenTab);
    close_btn_ = add_btn(&HeaderView::OnClosePressed, HeaderIconKind::kClose);
  }

  void DetachOwner() { owner_ = nullptr; }

  void UpdateState(const std::u16string& title,
                   const LivePagesPinButtonState& pin_state,
                   bool has_contents,
                   bool modal_locked,
                   bool dark,
                   bool rail_on_right,
                   bool zh) {
    dark_ = dark;
    const SkColor bg = dark_ ? SkColorSetRGB(0x1E, 0x1E, 0x20)
                             : SkColorSetRGB(0xFF, 0xFF, 0xFF);
    SetBackground(views::CreateSolidBackground(bg));
    title_label_->SetText(title);
    title_label_->SetBackgroundColor(bg);
    title_label_->SetEnabledColor(dark_ ? SkColorSetRGB(0xF2, 0xF2, 0xF7)
                                        : SkColorSetRGB(0x1D, 0x1D, 0x1F));

    auto set_btn = [&](HeaderIconButton* b, bool on, const std::u16string& name,
                       const std::u16string& desc) {
      b->SetEnabled(on);
      b->SetAppearance(dark_, rail_on_right);
      b->SetA11yAndTooltip(name, desc.empty() ? name : desc, desc);
    };
    const std::u16string pin_reason =
        pin_state.enabled ? std::u16string()
                          : PinDisabledReasonText(pin_state.reason, zh);
    set_btn(pin_btn_, pin_state.enabled,
            BiText(zh, "Pin to Split",
                   "\xE5\x9B\xBA\xE5\xAE\x9A\xE5\x88\xB0\xE5\x88\x86\xE5\xB1"
                   "\x8F"),
            pin_reason);
    set_btn(reload_btn_, has_contents,
            BiText(zh, "Reload",
                   "\xE9\x87\x8D\xE6\x96\xB0\xE5\x8A\xA0\xE8\xBD\xBD"),
            {});
    set_btn(open_tab_btn_, has_contents && !modal_locked,
            BiText(zh, "Open as Tab",
                   "\xE5\x9C\xA8\xE6\x96\xB0\xE6\xA0\x87\xE7\xAD\xBE\xE9\xA1"
                   "\xB5\xE4\xB8\xAD\xE6\x89\x93\xE5\xBC\x80"),
            {});
    set_btn(close_btn_, !modal_locked,
            BiText(zh, "Close", "\xE5\x85\xB3\xE9\x97\xAD"), {});
    SchedulePaint();
  }

  void Layout(PassKey) override {
    const int w = width();
    const int h = height();
    const int content_h =
        LivePagesMaxInt(0, h - kLivePagesCardHeaderDividerHeightDip);
    const int bw = kLivePagesCardHeaderButtonWidthDip;
    const int bh = kLivePagesCardHeaderButtonHeightDip;
    const int gap = kLivePagesCardHeaderButtonGapDip;
    const int by = LivePagesMaxInt(0, (content_h - bh) / 2);
    int right_x = w - 8;
    auto place = [&](views::View* btn) {
      right_x -= bw;
      btn->SetBounds(right_x, by, bw, bh);
      right_x -= gap;
    };
    place(close_btn_);
    place(open_tab_btn_);
    place(reload_btn_);
    place(pin_btn_);
    const int title_x = 12;
    const int title_w = LivePagesMaxInt(0, right_x + gap - 8 - title_x);
    title_label_->SetBounds(title_x, 0, title_w, content_h);
  }

  void OnPaint(gfx::Canvas* canvas) override {
    views::View::OnPaint(canvas);
    if (!canvas) return;
    const SkColor bg = dark_ ? SkColorSetRGB(0x1E, 0x1E, 0x20)
                             : SkColorSetRGB(0xFF, 0xFF, 0xFF);
    canvas->FillRect(GetLocalBounds(), bg);
    if (height() >= kLivePagesCardHeaderDividerHeightDip) {
      const SkColor div = dark_ ? SkColorSetA(SK_ColorWHITE, 28)
                                : SkColorSetA(SK_ColorBLACK, 24);
      canvas->FillRect(
          gfx::Rect(0, height() - kLivePagesCardHeaderDividerHeightDip, width(),
                    kLivePagesCardHeaderDividerHeightDip),
          div);
    }
  }

 private:
  void OnPinPressed() { if (owner_) owner_->OnPinButtonPressed(); }
  void OnReloadPressed() { if (owner_) owner_->OnReloadButtonPressed(); }
  void OnOpenTabPressed() { if (owner_) owner_->OnOpenTabButtonPressed(); }
  void OnClosePressed() { if (owner_) owner_->OnCloseButtonPressed(); }

  raw_ptr<ZanLivePagesOverlay> owner_ = nullptr;
  raw_ptr<views::Label> title_label_ = nullptr;
  raw_ptr<HeaderIconButton> pin_btn_ = nullptr;
  raw_ptr<HeaderIconButton> reload_btn_ = nullptr;
  raw_ptr<HeaderIconButton> open_tab_btn_ = nullptr;
  raw_ptr<HeaderIconButton> close_btn_ = nullptr;
  bool dark_ = false;
};

BEGIN_METADATA(ZanLivePagesOverlay, HeaderView)
END_METADATA

class ZanLivePagesOverlay::ResizeHandleView final : public views::View {
  METADATA_HEADER(ResizeHandleView, views::View)

 public:
  explicit ResizeHandleView(ZanLivePagesOverlay* owner) : owner_(owner) {
    GetViewAccessibility().SetIsIgnored(true);
  }

  void DetachOwner() {
    owner_ = nullptr;
    dragging_ = false;
  }

  void SetDarkMode(bool dark) {
    if (dark_ == dark) return;
    dark_ = dark;
    SchedulePaint();
  }

  ui::Cursor GetCursor(const ui::MouseEvent& event) override {
    return ui::Cursor(ui::mojom::CursorType::kEastWestResize);
  }

  void OnMouseEntered(const ui::MouseEvent&) override { SetHover(true); }
  void OnMouseExited(const ui::MouseEvent&) override { SetHover(false); }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (!owner_ || !owner_->card_host_ || owner_->IsModalLocked() ||
        !event.IsOnlyLeftMouseButton()) {
      return false;
    }
    dragging_ = true;
    drag_start_screen_x_ =
        views::View::ConvertPointToScreen(this, event.location()).x();
    drag_start_width_dip_ = owner_->card_host_->width();
    SchedulePaint();
    return true;
  }

  bool OnMouseDragged(const ui::MouseEvent& event) override {
    if (!dragging_ || !owner_ || !event.IsLeftMouseButton()) return false;
    const int cur_x =
        views::View::ConvertPointToScreen(this, event.location()).x();
    owner_->ApplyResizeDrag(drag_start_width_dip_,
                            cur_x - drag_start_screen_x_);
    return true;
  }

  void OnMouseReleased(const ui::MouseEvent&) override { EndDrag(); }
  void OnMouseCaptureLost() override { EndDrag(); }

  void OnPaint(gfx::Canvas* canvas) override {
    views::View::OnPaint(canvas);
    if (!canvas || (!hovered_ && !dragging_) || width() <= 0 || height() <= 0) {
      return;
    }
    const float pill_w = 2.0f;
    const float pill_h =
        static_cast<float>(LivePagesMinInt(36, LivePagesMaxInt(0, height())));
    const float x = (static_cast<float>(width()) - pill_w) * 0.5f;
    const float y = (static_cast<float>(height()) - pill_h) * 0.5f;
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    const U8CPU alpha = dragging_ ? 115 : 64;
    flags.setColor(SkColorSetA(dark_ ? SK_ColorWHITE : SK_ColorBLACK, alpha));
    canvas->DrawRoundRect(gfx::RectF(x, y, pill_w, pill_h), 1.0f, flags);
  }

 private:
  void SetHover(bool v) { hovered_ = v; SchedulePaint(); }
  void EndDrag() { if (dragging_) { dragging_ = false; SchedulePaint(); } }
  raw_ptr<ZanLivePagesOverlay> owner_ = nullptr;
  bool dark_ = false;
  bool hovered_ = false;
  bool dragging_ = false;
  int drag_start_screen_x_ = 0;
  int drag_start_width_dip_ = kLivePagesCardDefaultWidthDip;
};

BEGIN_METADATA(ZanLivePagesOverlay, ResizeHandleView)
END_METADATA

class ZanLivePagesOverlay::ScrimView final : public views::View {
 public:
  explicit ScrimView(ZanLivePagesOverlay* owner) : owner_(owner) {}

  void DetachOwner() {
    owner_ = nullptr;
    card_host_ = nullptr;
    resize_handle_ = nullptr;
  }
  void set_card_host(const views::View* card_host) { card_host_ = card_host; }
  void set_resize_handle(const views::View* handle) { resize_handle_ = handle; }
  void set_rail_on_right(bool rail_on_right) { rail_on_right_ = rail_on_right; }

  bool IsDarkMode() const {
    const ui::ColorProvider* cp = nullptr;
    if (owner_ && owner_->browser_) {
      BrowserWindowInterface* host = ResolveHostBrowser(owner_->browser_);
      if (auto* bv = BrowserView::GetBrowserViewForBrowser(host)) {
        cp = bv->GetColorProvider();
      }
    }
    if (!cp) cp = GetColorProvider();
    if (!cp) return false;
    const SkColor bg = cp->GetColor(ui::kColorDialogBackground);
    return static_cast<int>(SkColorGetR(bg)) * 299 +
               static_cast<int>(SkColorGetG(bg)) * 587 +
               static_cast<int>(SkColorGetB(bg)) * 114 <
           128000;
  }

  void OnPaint(gfx::Canvas* canvas) override {
    views::View::OnPaint(canvas);
    if (!canvas || !card_host_ || card_host_->bounds().IsEmpty()) return;

    const bool dark = IsDarkMode();
    const int dx = rail_on_right_ ? -4 : 4;
    const SkColor fill_color = dark ? SkColorSetRGB(0x1E, 0x1E, 0x20)
                                    : SkColorSetRGB(0xFF, 0xFF, 0xFF);
    const SkColor stroke_color =
        dark ? SkColorSetA(SK_ColorWHITE, 56) : SkColorSetA(SK_ColorBLACK, 46);
    const gfx::ShadowValues shadows = {
        gfx::ShadowValue(gfx::Vector2d(0, 1), 6.0,
                         SkColorSetA(SK_ColorBLACK, dark ? 90 : 28)),
        gfx::ShadowValue(gfx::Vector2d(dx, 3), 18.0,
                         SkColorSetA(SK_ColorBLACK, dark ? 140 : 52)),
    };

    const gfx::RectF card_rect(card_host_->bounds());
    const float radius = static_cast<float>(kLivePagesCardCornerRadiusDip);
    cc::PaintFlags fill_flags;
    fill_flags.setAntiAlias(true);
    fill_flags.setStyle(cc::PaintFlags::kFill_Style);
    fill_flags.setColor(fill_color);
    fill_flags.setLooper(gfx::CreateShadowDrawLooper(shadows));
    canvas->DrawRoundRect(card_rect, radius, fill_flags);

    gfx::RectF border_rect = card_rect;
    border_rect.Outset(0.5f);
    cc::PaintFlags border_flags;
    border_flags.setAntiAlias(true);
    border_flags.setStyle(cc::PaintFlags::kStroke_Style);
    border_flags.setStrokeWidth(1.0f);
    border_flags.setColor(stroke_color);
    canvas->DrawRoundRect(border_rect, radius + 0.5f, border_flags);
  }

  void OnThemeChanged() override {
    views::View::OnThemeChanged();
    if (owner_) owner_->RefreshHeaderState();
    SchedulePaint();
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (!owner_ || IsInsideCard(event.location())) return false;
    owner_->OnScrimOutsideClick();
    return true;
  }

  bool OnMouseWheel(const ui::MouseWheelEvent& event) override {
    if (!owner_ || IsInsideCard(event.location())) return false;
    owner_->ForwardWheelToBasePage(
        views::View::ConvertPointToScreen(this, event.location()),
        ui::MakeWebMouseWheelEvent(event));
    return true;
  }

  void OnScrollEvent(ui::ScrollEvent* event) override {
    if (!event || !owner_ || IsInsideCard(event->location()) ||
        event->type() != ui::EventType::kScroll) {
      return;
    }
    owner_->ForwardWheelToBasePage(
        views::View::ConvertPointToScreen(this, event->location()),
        ui::MakeWebMouseWheelEvent(*event));
    event->SetHandled();
  }

 private:
  bool IsInsideCard(const gfx::Point& pt) const {
    return (card_host_ && card_host_->bounds().Contains(pt)) ||
           (resize_handle_ && resize_handle_->bounds().Contains(pt));
  }

  raw_ptr<ZanLivePagesOverlay> owner_ = nullptr;
  raw_ptr<const views::View> card_host_ = nullptr;
  raw_ptr<const views::View> resize_handle_ = nullptr;
  bool rail_on_right_ = true;
};

// static
ZanLivePagesOverlay* ZanLivePagesOverlay::ForBrowser(
    BrowserWindowInterface* browser) {
  auto it = OverlaysByBrowser().find(browser);
  return it != OverlaysByBrowser().end() ? it->second : nullptr;
}

// static
ZanLivePagesOverlay* ZanLivePagesOverlay::FromContents(
    const content::WebContents* wc) {
  if (!wc) return nullptr;
  for (const auto& [_, overlay] : OverlaysByBrowser()) {
    if (overlay && overlay->contents_.get() == wc) return overlay;
  }
  return nullptr;
}

ZanLivePagesOverlay::ZanLivePagesOverlay(BrowserWindowInterface* browser)
    : browser_(browser) {
  OverlaysByBrowser()[browser_] = this;
  if (TabStripModel* model =
          browser_ ? browser_->GetTabStripModel() : nullptr) {
    observed_tab_strip_ = model;
    observed_tab_strip_->AddObserver(this);
  }
  if (auto* pool = ZanLivePagesPool::Get(browser_->GetProfile())) {
    pool->RegisterBrowser(browser_);
    pool_sub_ = pool->RegisterChangedCallback(base::BindRepeating(
        &ZanLivePagesOverlay::OnPoolChanged, weak_.GetWeakPtr()));
  }
}

ZanLivePagesOverlay::~ZanLivePagesOverlay() {
  if (observed_tab_strip_) {
    observed_tab_strip_->RemoveObserver(this);
    observed_tab_strip_ = nullptr;
  }
  Observe(nullptr);
  if (auto it = OverlaysByBrowser().find(browser_);
      it != OverlaysByBrowser().end() && it->second == this) {
    OverlaysByBrowser().erase(it);
  }
  CloseOverlay(/*unload=*/false, /*restore_focus=*/false);
  DestroyWidgetSafely();
}

bool ZanLivePagesOverlay::IsModalLocked() const {
  return modal_lock_count_ > 0 || standalone_host_.IsModalDialogActive();
}

bool ZanLivePagesOverlay::CanPinToSplit() const {
  if (IsModalLocked()) return false;
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  return ResolvePinSplitBase(browser_, model, active_pin_id_).error.empty() &&
         CanPinLivePageToSplitWidth(GetNetSplitWidthDip());
}

std::string_view ZanLivePagesOverlay::OpenPin(const std::string& pin_id,
                                              const std::string& url_hint) {
  if (IsModalLocked()) return live_pages_wire::kErrWindowUnavailable;
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  if (!pool || !pool->enabled()) return live_pages_wire::kErrInvalidPin;
  const auto pin_url = pool->FindBoundPinUrl(pin_id);
  if (!pin_url) return live_pages_wire::kErrInvalidPin;
  const std::string bound_url =
      !pin_url->empty() ? std::string(*pin_url) : url_hint;

  if (const FocusSplitResult focus = FocusSplitIfMounted(pool, pin_id);
      focus != FocusSplitResult::kNotSplit) {
    return focus == FocusSplitResult::kFocused
               ? std::string_view()
               : live_pages_wire::kErrWindowUnavailable;
  }
  if (IsOpen() && active_pin_id_ == pin_id) {
    CloseOverlay(/*unload=*/false, /*restore_focus=*/true);
    return {};
  }
  if (auto kind = pool->GetMountKind(pin_id);
      kind && *kind == ZanLivePagesPool::MountKind::kOverlay) {
    if (auto* other = pool->FindMountedBrowser(pin_id);
        other && other != browser_) {
      BrowserWindowInterface* host = ResolveHostBrowser(other);
      base::WeakPtr<BrowserWindowInterface> other_weak = other->GetWeakPtr();
      base::WeakPtr<BrowserWindowInterface> host_weak =
          host ? host->GetWeakPtr() : nullptr;
      if (!host ||
          !EnsureWindowGroupActiveProfile(host, other->GetProfile()) ||
          !other_weak) {
        return live_pages_wire::kErrWindowUnavailable;
      }
      ActivateBrowserWindow(host_weak ? host_weak.get() : other_weak.get());
      if (!other_weak) return live_pages_wire::kErrWindowUnavailable;
      if (auto* other_ov = ForBrowser(other_weak.get());
          other_ov && other_ov->IsOpen() &&
          other_ov->active_pin_id() == pin_id && other_ov->widget_) {
        other_ov->widget_->Activate();
        return {};
      }
      return live_pages_wire::kErrWindowUnavailable;
    }
  }
  if (ResolvePinSplitBase(browser_, browser_->GetTabStripModel(), pin_id)
          .active_is_companion) {
    return PinToSplit(pin_id);
  }

  // Acquire warm contents BEFORE closing the current overlay so parking the
  // outgoing overlay into a full K=3 warm pool cannot evict the target pin.
  std::unique_ptr<content::WebContents> wc = pool->TakeWarm(pin_id);
  if (IsOpen()) CloseOverlay(/*unload=*/false, /*restore_focus=*/false);
  if (!EnsureWidget()) {
    if (wc) pool->ParkWarm(pin_id, std::move(wc));
    return live_pages_wire::kErrWindowUnavailable;
  }
  if (!wc) {
    TakeoverResult taken = TakeOverNormalPinTab(pin_id, nullptr);
    if (!ShouldFallbackCreateAfterLivePagesTakeover(taken.status) &&
        !taken.contents) {
      return live_pages_wire::kErrWindowUnavailable;
    }
    wc = std::move(taken.contents);
  }
  if (!wc) wc = CreateLiveContents(pin_id, bound_url);
  if (!wc) return live_pages_wire::kErrWindowUnavailable;

  active_pin_id_ = pin_id;
  contents_ = std::move(wc);
  Observe(contents_.get());
  contents_->SetDelegate(this);
  MarkWebContentsAsLivePageCompanion(browser_, contents_.get(), pin_id);
  web_view_->SetWebContents(contents_.get());
  standalone_host_.Attach(
      contents_.get(), browser_->GetProfile(), widget_.get(), web_view_,
      base::BindRepeating(&ZanLivePagesOverlay::OnStandaloneBlockedChanged,
                          weak_.GetWeakPtr()));
  pool->NoteMounted(pin_id, ZanLivePagesPool::MountKind::kOverlay, browser_,
                    contents_.get());
  Reposition();
  RefreshHeaderState();
  widget_->Show();
  web_view_->RequestFocus();
  return {};
}

void ZanLivePagesOverlay::CloseOverlay(bool unload, bool restore_focus) {
  if (!contents_) {
    if (widget_ && widget_->IsVisible()) widget_->Hide();
    return;
  }
  const std::string pin = active_pin_id_;
  std::unique_ptr<content::WebContents> owned =
      DetachOwnedContents(/*for_promote=*/!unload);
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  if (!unload && pool && pool->enabled() && pool->IsPinInBoundFolder(pin)) {
    pool->ParkWarm(pin, std::move(owned));
  } else {
    ClearTabLivePageCompanion(owned.get(), /*keep_session_excluded=*/false);
    if (pool) pool->ClearMounted(pin, owned.get());
    owned.reset();
  }
  if (restore_focus) {
    if (TabStripModel* model = browser_->GetTabStripModel()) {
      if (auto* active = model->GetActiveWebContents()) active->Focus();
    }
  }
}

std::string_view ZanLivePagesOverlay::PinToSplit(const std::string& pin_arg) {
  if (IsModalLocked()) return live_pages_wire::kErrWindowUnavailable;
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  const std::string pin_id = !pin_arg.empty() ? pin_arg : active_pin_id_;
  const auto pin_url = (pool && pool->enabled() && !pin_id.empty())
                           ? pool->FindBoundPinUrl(pin_id)
                           : std::nullopt;
  if (!pin_url) return live_pages_wire::kErrInvalidPin;
  const std::string bound_url(*pin_url);
  if (const FocusSplitResult focus = FocusSplitIfMounted(pool, pin_id);
      focus != FocusSplitResult::kNotSplit) {
    return focus == FocusSplitResult::kFocused
               ? std::string_view()
               : live_pages_wire::kErrWindowUnavailable;
  }
  TabStripModel* model = browser_->GetTabStripModel();
  const PinSplitBase base = ResolvePinSplitBase(browser_, model, pin_id);
  if (!base.error.empty()) return base.error;

  BrowserWindowInterface* host = ResolveHostBrowser(browser_);
  const bool rail_on_right = !IsSidebarSideRightActiveForBrowser(host);
  const auto ratio = ComputeLivePagesPinSplitRatio(
      GetNetSplitWidthDip(), pool->card_width_dip(), rail_on_right);
  if (!ratio) return live_pages_wire::kErrWindowUnavailable;

  // Acquire target WebContents BEFORE parking any replaced split companion so
  // parking L1 into a full warm pool cannot evict L2. Exclude base_wc so
  // takeover can never detach the chosen base tab.
  std::unique_ptr<content::WebContents> owned =
      AcquireOwnedContents(pool, pin_id, bound_url, base.base_wc.get());
  if (!owned) return live_pages_wire::kErrWindowUnavailable;
  if (IsOpen()) CloseOverlay(/*unload=*/false, /*restore_focus=*/false);

  auto index_of = [&](const base::WeakPtr<content::WebContents>& wc) {
    return wc ? model->GetIndexOfWebContents(wc.get()) : TabStripModel::kNoTab;
  };
  if (const int old_idx = index_of(base.old_comp);
      old_idx != TabStripModel::kNoTab) {
    CloseLivePageCompanionTab(browser_, model, old_idx, false);
  }
  const int base_idx = index_of(base.base_wc);
  if (base_idx == TabStripModel::kNoTab) {
    pool->ParkWarm(pin_id, std::move(owned));
    return live_pages_wire::kErrNoBaseTab;
  }

  // Insert and pair into split in the same synchronous task. Inherit A's
  // pinned/group state and pass A first as pivot so A is never unpinned.
  int add_types = AddTabTypes::ADD_FORCE_INDEX;
  if (model->IsTabPinned(base_idx)) add_types |= AddTabTypes::ADD_PINNED;
  content::WebContents* raw_l = owned.get();
  MarkWebContentsAsLivePageCompanion(browser_, raw_l, pin_id);
  model->InsertWebContentsAt(base_idx + 1, std::move(owned), add_types,
                             model->GetTabGroupForTab(base_idx));
  const int a_idx = index_of(base.base_wc);
  const int l_idx = model->GetIndexOfWebContents(raw_l);
  if (a_idx == TabStripModel::kNoTab || l_idx == TabStripModel::kNoTab) {
    return live_pages_wire::kErrWindowUnavailable;
  }
  model->AddToNewSplit(
      {a_idx, l_idx},
      split_tabs::SplitTabVisualData(split_tabs::SplitTabLayout::kSideBySide,
                                     *ratio),
      split_tabs::SplitTabCreatedSource::kToolbarButton);

  const int a_after = index_of(base.base_wc);
  const int l_after = model->GetIndexOfWebContents(raw_l);
  if (!rail_on_right && a_after != TabStripModel::kNoTab &&
      l_after != TabStripModel::kNoTab && l_after > a_after) {
    if (auto split = model->GetSplitForTab(l_after)) {
      model->ReverseTabsInSplit(*split);
    }
  }
  const int final_l_idx = model->GetIndexOfWebContents(raw_l);
  if (final_l_idx != TabStripModel::kNoTab) {
    model->ActivateTabAt(final_l_idx);
  }
  pool->NoteMounted(pin_id, ZanLivePagesPool::MountKind::kSplit, browser_,
                    raw_l);
  return {};
}

std::string_view ZanLivePagesOverlay::OpenAsTab(const std::string& pin_arg) {
  if (IsModalLocked()) return live_pages_wire::kErrWindowUnavailable;
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  const std::string pin_id = !pin_arg.empty() ? pin_arg : active_pin_id_;
  const auto pin_url =
      (pool && !pin_id.empty()) ? pool->FindBoundPinUrl(pin_id) : std::nullopt;
  if (!pin_url) return live_pages_wire::kErrInvalidPin;
  const std::string bound_url(*pin_url);
  TabStripModel* model = browser_->GetTabStripModel();
  if (!model) return live_pages_wire::kErrWindowUnavailable;

  std::unique_ptr<content::WebContents> owned =
      AcquireOwnedContents(pool, pin_id, bound_url, nullptr);
  if (!owned) return live_pages_wire::kErrWindowUnavailable;
  base::WeakPtr<content::WebContents> raw_weak = owned->GetWeakPtr();
  ClearTabLivePageCompanion(owned.get(), /*keep_session_excluded=*/false);
  pool->ClearMounted(pin_id, owned.get());
  model->AppendWebContents(std::move(owned), /*foreground=*/true);
  if (raw_weak) {
    RestoreLivePageTabToSession(browser_, model, raw_weak.get(),
                                /*already_inserted=*/true);
  }
  return {};
}

void ZanLivePagesOverlay::Reposition() {
  if (!widget_ || !card_host_) return;
  const gfx::Rect area = ContentsAreaScreenBounds(browser_);
  if (area.IsEmpty()) return;
  widget_->SetBounds(area);
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  const int card_w =
      pool ? pool->card_width_dip() : kLivePagesCardDefaultWidthDip;
  BrowserWindowInterface* host = ResolveHostBrowser(browser_);
  const bool rail_on_right = !IsSidebarSideRightActiveForBrowser(host);
  const LivePagesOverlayRect card = ComputeLivePagesOverlayBounds(
      area.width(), area.height(), card_w, rail_on_right,
      CardTopInsetDip(browser_, area, rail_on_right));
  card_host_->SetBounds(card.x, card.y, card.width, card.height);
  const int header_h =
      LivePagesMinInt(kLivePagesCardHeaderHeightDip, card.height);
  const int web_h = LivePagesMaxInt(0, card.height - header_h);
  if (header_view_) header_view_->SetBounds(0, 0, card.width, header_h);
  if (web_view_) web_view_->SetBounds(0, header_h, card.width, web_h);
  if (resize_handle_) {
    const LivePagesOverlayRect hb =
        ComputeLivePagesResizeHandleBounds(card, area.width(), rail_on_right);
    resize_handle_->SetBounds(hb.x, hb.y, hb.width, hb.height);
  }
  if (scrim_) {
    scrim_->set_rail_on_right(rail_on_right);
    scrim_->SchedulePaint();
  }
  RefreshHeaderState();
  standalone_host_.NotifyPositionRequiresUpdate();
}

void ZanLivePagesOverlay::NotifyThemeChanged() {
  RefreshHeaderState();
  if (scrim_) scrim_->SchedulePaint();
}

content::WebContents* ZanLivePagesOverlay::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)> cb) {
  if (source != contents_.get()) return nullptr;
  if (ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
          source, params.url, params.transition, params.user_gesture,
          params.initiator_origin, content::WeakDocumentPtr())) {
    return nullptr;
  }
  if (!params.url.SchemeIsHTTPOrHTTPS()) return nullptr;
  const GURL& cur_url = source->GetVisibleURL().is_valid()
                            ? source->GetVisibleURL()
                            : source->GetLastCommittedURL();
  if (params.disposition == WindowOpenDisposition::kCurrentTab &&
      IsSameOriginLivePageNavigation(cur_url, params.url)) {
    content::NavigationController::LoadURLParams load(params);
    if (auto h = source->GetController().LoadURLWithParams(load); h && cb) {
      std::move(cb).Run(*h);
    }
    return source;
  }
  NavigateParams nav(browser_, params.url, params.transition);
  nav.FillNavigateParamsFromOpenURLParams(params);
  nav.disposition = WindowOpenDisposition::kNewForegroundTab;
  nav.source_contents = source;
  if (auto h = ::Navigate(&nav); h && cb) std::move(cb).Run(*h);
  return nav.navigated_or_inserted_contents;
}

content::WebContents* ZanLivePagesOverlay::AddNewContents(
    content::WebContents* source,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features,
    bool user_gesture,
    bool* was_blocked) {
  if (source == contents_.get() &&
      ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
          source, target_url, ui::PAGE_TRANSITION_LINK, user_gesture,
          std::nullopt, content::WeakDocumentPtr())) {
    if (was_blocked) *was_blocked = true;
    return nullptr;
  }
  if (!user_gesture || !browser_) {
    if (was_blocked) *was_blocked = true;
    return nullptr;
  }
  return chrome::AddWebContents(browser_, source, std::move(new_contents),
                                target_url, disposition, window_features);
}

content::KeyboardEventProcessingResult
ZanLivePagesOverlay::PreHandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  using Result = content::KeyboardEventProcessingResult;
  const auto type = event.GetType();
  if (source != contents_.get() ||
      (type != blink::WebInputEvent::Type::kRawKeyDown &&
       type != blink::WebInputEvent::Type::kKeyDown)) {
    return Result::NOT_HANDLED;
  }
  const ui::Accelerator acc =
      ui::GetAcceleratorFromNativeWebKeyboardEvent(event);
#if BUILDFLAG(IS_MAC)
  const bool primary = acc.IsCmdDown() && !acc.IsCtrlDown() && !acc.IsAltDown();
#else
  const bool primary = acc.IsCtrlDown() && !acc.IsAltDown();
#endif
  if (primary && !acc.IsShiftDown()) {
    switch (acc.key_code()) {
      case ui::VKEY_R:
        contents_->GetController().Reload(content::ReloadType::NORMAL, true);
        return Result::HANDLED;
      case ui::VKEY_W:
        if (!IsModalLocked()) CloseOverlay(false, true);
        return Result::HANDLED;
      case ui::VKEY_F:
        if (!IsModalLocked()) AutoPromoteAndRun(IDC_FIND);
        return Result::HANDLED;
      case ui::VKEY_P:
        if (!IsModalLocked()) AutoPromoteAndRun(IDC_PRINT);
        return Result::HANDLED;
      default:
        break;
    }
  }
  return Result::NOT_HANDLED;
}

bool ZanLivePagesOverlay::HandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  if (source != contents_.get()) return false;
  if (!IsModalLocked()) {
    const ui::Accelerator acc =
        ui::GetAcceleratorFromNativeWebKeyboardEvent(event);
    if (acc.key_code() == ui::VKEY_ESCAPE &&
        ui::Accelerator::MaskOutKeyEventFlags(acc.modifiers()) == ui::EF_NONE) {
      CloseOverlay(/*unload=*/false, /*restore_focus=*/true);
      return true;
    }
  }
  return widget_ && unhandled_keyboard_event_handler_.HandleKeyboardEvent(
                        event, widget_->GetFocusManager());
}

void ZanLivePagesOverlay::RunFileChooser(
    content::RenderFrameHost* render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams& params) {
  if (!render_frame_host ||
      content::WebContents::FromRenderFrameHost(render_frame_host) !=
          contents_.get()) {
    if (listener) listener->FileSelectionCanceled();
    return;
  }
  FileSelectHelper::RunFileChooser(
      render_frame_host,
      base::MakeRefCounted<ModalFileSelectListener>(AcquireModalLock(),
                                                    std::move(listener)),
      params);
}

void ZanLivePagesOverlay::EnumerateDirectory(
    content::WebContents* web_contents,
    scoped_refptr<content::FileSelectListener> listener,
    const base::FilePath& path) {
  if (!web_contents || web_contents != contents_.get()) {
    if (listener) listener->FileSelectionCanceled();
    return;
  }
  FileSelectHelper::EnumerateDirectory(
      web_contents,
      base::MakeRefCounted<ModalFileSelectListener>(AcquireModalLock(),
                                                    std::move(listener)),
      path);
}

void ZanLivePagesOverlay::RequestMediaAccessPermission(
    content::WebContents* web_contents,
    const content::MediaStreamRequest& request,
    content::MediaResponseCallback callback) {
  if (web_contents && web_contents == contents_.get()) {
    callback = base::BindOnce(
        [](base::ScopedClosureRunner guard,
           content::MediaResponseCallback inner,
           const blink::mojom::StreamDevicesSet& devices,
           blink::mojom::MediaStreamRequestResult result,
           std::unique_ptr<content::MediaStreamUI> ui) {
          guard.RunAndReset();
          if (inner) std::move(inner).Run(devices, result, std::move(ui));
        },
        AcquireModalLock(), std::move(callback));
  }
  MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(
      web_contents, request, std::move(callback));
}

bool ZanLivePagesOverlay::CheckMediaAccessPermission(
    content::RenderFrameHost* render_frame_host,
    const url::Origin& security_origin,
    blink::mojom::MediaStreamType type) {
  return MediaCaptureDevicesDispatcher::GetInstance()
      ->CheckMediaAccessPermission(render_frame_host, security_origin, type);
}

bool ZanLivePagesOverlay::CanEnterFullscreenModeForTab(
    content::RenderFrameHost* requesting_frame) {
  return contents_ && requesting_frame && requesting_frame->IsActive() &&
         content::WebContents::FromRenderFrameHost(requesting_frame) ==
             contents_.get();
}

void ZanLivePagesOverlay::EnterFullscreenModeForTab(
    content::RenderFrameHost* requesting_frame,
    const blink::mojom::FullscreenOptions& options) {
  if (!CanEnterFullscreenModeForTab(requesting_frame)) return;
  const content::WeakDocumentPtr weak_doc =
      requesting_frame->GetWeakDocumentPtr();
  base::WeakPtr<content::WebContents> wc = contents_->GetWeakPtr();
  if (!PromoteActiveForBrowserDelegate() || !wc) {
    if (wc) wc->ExitFullscreen(/*will_cause_resize=*/false);
    return;
  }
  content::RenderFrameHost* rfh = weak_doc.AsRenderFrameHostIfValid();
  if (auto* delegate = wc->GetDelegate();
      rfh && rfh->IsActive() && delegate && delegate != this &&
      delegate->CanEnterFullscreenModeForTab(rfh)) {
    delegate->EnterFullscreenModeForTab(rfh, options);
  } else {
    wc->ExitFullscreen(/*will_cause_resize=*/false);
  }
}

content::PictureInPictureResult ZanLivePagesOverlay::EnterPictureInPicture(
    content::WebContents* web_contents) {
  if (!web_contents || web_contents != contents_.get()) {
    return content::PictureInPictureResult::kNotSupported;
  }
  base::WeakPtr<content::WebContents> wc = contents_->GetWeakPtr();
  if (!PromoteActiveForBrowserDelegate() || !wc) {
    return content::PictureInPictureResult::kNotSupported;
  }
  if (auto* delegate = wc->GetDelegate(); delegate && delegate != this) {
    return delegate->EnterPictureInPicture(wc.get());
  }
  return content::PictureInPictureResult::kNotSupported;
}

void ZanLivePagesOverlay::CloseContents(content::WebContents* source) {
  if (source == contents_.get()) {
    CloseOverlay(/*unload=*/true, /*restore_focus=*/true);
  }
}

void ZanLivePagesOverlay::TitleWasSet(content::NavigationEntry* entry) {
  if (IsOpen()) RefreshHeaderState();
}

void ZanLivePagesOverlay::DidFinishNavigation(
    content::NavigationHandle* handle) {
  if (IsOpen() && handle && handle->IsInPrimaryMainFrame() &&
      handle->HasCommitted()) {
    RefreshHeaderState();
  }
}

void ZanLivePagesOverlay::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  if (IsOpen()) RefreshHeaderState();
  NotifyRailStateChanged();
}

void ZanLivePagesOverlay::OnSplitTabChanged(const SplitTabChange& change) {
  if (IsOpen()) RefreshHeaderState();
  NotifyRailStateChanged();
}

void ZanLivePagesOverlay::OnTabStripModelDestroyed(TabStripModel* model) {
  if (observed_tab_strip_ == model) {
    observed_tab_strip_->RemoveObserver(this);
    observed_tab_strip_ = nullptr;
  }
}

void ZanLivePagesOverlay::OnViewBoundsChanged(views::View* observed_view) {
  if (IsOpen()) Reposition();
}

void ZanLivePagesOverlay::OnViewIsDeleting(views::View* observed_view) {
  contents_container_obs_.Reset();
}

void ZanLivePagesOverlay::OnWidgetBoundsChanged(views::Widget* widget,
                                                const gfx::Rect& new_bounds) {
  if (IsOpen()) Reposition();
}

void ZanLivePagesOverlay::OnWidgetDestroying(views::Widget* widget) {
  CloseOverlay(/*unload=*/false, /*restore_focus=*/false);
  DestroyWidgetSafely();
}

void ZanLivePagesOverlay::OnScrimOutsideClick() {
  if (IsModalLocked()) return;
  CloseOverlay(/*unload=*/false, /*restore_focus=*/true);
}

void ZanLivePagesOverlay::ForwardWheelToBasePage(
    const gfx::Point& screen_pt,
    blink::WebMouseWheelEvent wheel) {
  using Phase = blink::WebMouseWheelEvent::Phase;
  if (IsModalLocked() ||
      wheel.GetType() != blink::WebInputEvent::Type::kMouseWheel ||
      (wheel.delta_x == 0.0f && wheel.delta_y == 0.0f &&
       wheel.phase == Phase::kPhaseNone &&
       wheel.momentum_phase == Phase::kPhaseNone)) {
    return;
  }
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  if (!model || model->active_index() == TabStripModel::kNoTab) return;

  const bool zero_terminal =
      wheel.delta_x == 0.0f && wheel.delta_y == 0.0f &&
      (wheel.phase == Phase::kPhaseEnded ||
       wheel.phase == Phase::kPhaseCancelled ||
       wheel.momentum_phase == Phase::kPhaseEnded ||
       wheel.momentum_phase == Phase::kPhaseCancelled);
  auto send_to = [&](content::WebContents* wc, bool require_hit) -> bool {
    content::RenderWidgetHostView* rwhv =
        wc ? wc->GetRenderWidgetHostView() : nullptr;
    if (!rwhv) return false;
    const gfx::Rect bounds = rwhv->GetViewBounds();
    if (require_hit && !bounds.Contains(screen_pt)) return false;
    content::RenderWidgetHost* rwh = rwhv->GetRenderWidgetHost();
    if (!rwh) return false;
    blink::WebMouseWheelEvent ev = wheel;
    ev.SetPositionInWidget(static_cast<float>(screen_pt.x() - bounds.x()),
                           static_cast<float>(screen_pt.y() - bounds.y()));
    ev.SetPositionInScreen(static_cast<float>(screen_pt.x()),
                           static_cast<float>(screen_pt.y()));
    if (ev.phase == Phase::kPhaseNone &&
        ev.momentum_phase == Phase::kPhaseNone) {
      ev.phase = Phase::kPhaseBegan;
      ev.has_synthetic_phase = true;
      rwh->ForwardWheelEvent(ev);
      blink::WebMouseWheelEvent end = ev;
      end.delta_x = 0.0f;
      end.delta_y = 0.0f;
      end.wheel_ticks_x = 0.0f;
      end.wheel_ticks_y = 0.0f;
      end.phase = Phase::kPhaseEnded;
      end.dispatch_type = blink::WebInputEvent::DispatchType::kEventNonBlocking;
      rwh->ForwardWheelEvent(end);
      return true;
    }
    rwh->ForwardWheelEvent(ev);
    return true;
  };
  if (auto split = model->GetSplitForTab(model->active_index())) {
    if (const auto* data = model->GetSplitData(*split)) {
      for (tabs::TabInterface* tab : data->ListTabs()) {
        if (tab && send_to(tab->GetContents(), !zero_terminal) &&
            !zero_terminal) {
          return;
        }
      }
    }
  } else {
    send_to(model->GetActiveWebContents(), !zero_terminal);
  }
}

bool ZanLivePagesOverlay::EnsureWidget() {
  if (widget_ && widget_->IsClosed()) DestroyWidgetSafely();
  if (widget_) return true;
  auto* bv = BrowserView::GetBrowserViewForBrowser(browser_);
  views::Widget* browser_widget = bv ? bv->GetWidget() : nullptr;
  if (!browser_widget) return false;

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.name = "ZanLivePagesOverlay";
  params.parent = browser_widget->GetNativeView();
  params.context = browser_widget->GetNativeWindow();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#if BUILDFLAG(IS_WIN)
  params.dont_show_in_taskbar = true;
#endif
  widget_->Init(std::move(params));
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  auto scrim = std::make_unique<ScrimView>(this);
  auto card = std::make_unique<views::View>();
  card->SetPaintToLayer();
  card->layer()->SetFillsBoundsOpaquely(false);
  card->layer()->SetMasksToBounds(true);
  const float r = static_cast<float>(kLivePagesCardCornerRadiusDip);
  card->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(r));
  header_view_ = card->AddChildView(std::make_unique<HeaderView>(this));
  auto web_view = std::make_unique<views::WebView>(browser_->GetProfile());
  web_view->SetPaintToLayer();
  web_view->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(0.0f, 0.0f, r, r));
  web_view_ = card->AddChildView(std::move(web_view));
  card_host_ = scrim->AddChildView(std::move(card));
  resize_handle_ =
      scrim->AddChildView(std::make_unique<ResizeHandleView>(this));
  scrim->set_card_host(card_host_);
  scrim->set_resize_handle(resize_handle_);
  scrim_ = widget_->SetContentsView(std::move(scrim));
  browser_widget_obs_.Reset();
  browser_widget_obs_.Observe(browser_widget);
  contents_container_obs_.Reset();
  if (auto* container = bv->contents_container()) {
    contents_container_obs_.Observe(container);
  }
  return true;
}

void ZanLivePagesOverlay::DestroyWidgetSafely() {
  contents_container_obs_.Reset();
  browser_widget_obs_.Reset();
  if (header_view_) header_view_->DetachOwner();
  if (resize_handle_) resize_handle_->DetachOwner();
  if (scrim_) scrim_->DetachOwner();
  scrim_ = nullptr;
  card_host_ = nullptr;
  header_view_ = nullptr;
  web_view_ = nullptr;
  resize_handle_ = nullptr;
  widget_.reset();
}

std::unique_ptr<content::WebContents> ZanLivePagesOverlay::DetachOwnedContents(
    bool for_promote) {
  if (!contents_) return nullptr;
  if (contents_->IsFullscreen()) {
    contents_->ExitFullscreen(/*will_cause_resize=*/false);
  }
  Observe(nullptr);
  // Reset idle self-created PermissionRequestManager when parking warm or
  // promoting so TabFeatures::Init adopts it cleanly on split/tab attach.
  standalone_host_.DetachForPromoteOrDestroy(for_promote);
  if (web_view_) web_view_->SetWebContents(nullptr);
  if (widget_ && widget_->IsVisible()) widget_->Hide();
  std::unique_ptr<content::WebContents> owned = std::move(contents_);
  active_pin_id_.clear();
  owned->SetDelegate(nullptr);
  return owned;
}

std::unique_ptr<content::WebContents> ZanLivePagesOverlay::AcquireOwnedContents(
    ZanLivePagesPool* pool,
    const std::string& pin_id,
    const std::string& fallback_url,
    const content::WebContents* exclude_wc) {
  std::unique_ptr<content::WebContents> owned;
  if (contents_ && active_pin_id_ == pin_id) {
    if (IsModalLocked()) return nullptr;
    owned = DetachOwnedContents(/*for_promote=*/true);
  } else if (auto* other = pool->FindMountedBrowser(pin_id)) {
    if (auto* ov = ForBrowser(other); ov && ov->active_pin_id_ == pin_id) {
      if (ov->IsModalLocked()) return nullptr;
      owned = ov->DetachOwnedContents(/*for_promote=*/true);
    }
  }
  if (!owned) owned = pool->TakeWarm(pin_id);
  if (!owned) {
    TakeoverResult taken = TakeOverNormalPinTab(pin_id, exclude_wc);
    if (!ShouldFallbackCreateAfterLivePagesTakeover(taken.status) &&
        !taken.contents) {
      return nullptr;
    }
    owned = std::move(taken.contents);
  }
  if (!owned) owned = CreateLiveContents(pin_id, fallback_url);
  return owned;
}

ZanLivePagesOverlay::TakeoverResult ZanLivePagesOverlay::TakeOverNormalPinTab(
    const std::string& pin_id,
    const content::WebContents* exclude_wc) {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile || !profile->IsRegularProfile() || profile->IsOffTheRecord() ||
      profile->IsGuestSession() || pin_id.empty()) {
    return {LivePagesTakeoverStatus::kNotFound, nullptr};
  }

  auto build_candidate = [&](BrowserWindowInterface* win, TabStripModel* model,
                             int idx, content::WebContents* wc) {
    LivePagesPinTakeoverCandidate c;
    c.same_profile = (win->GetProfile() == profile);
    c.normal_browser = (win->GetType() == BrowserWindowInterface::TYPE_NORMAL);
    c.browser_closing = win->IsDeleteScheduled() || model->closing_all();
    c.tab_is_pinned = model->IsTabPinned(idx);
    c.is_live_companion = IsLivePageCompanionWebContents(wc);
    c.is_placeholder = IsEmptyPlaceholderTab(wc);
    c.is_essential = IsTabEssential(wc);
    c.is_in_split = model->GetSplitForTab(idx).has_value();
    c.is_modal_locked = IsWebContentsModalLocked(wc);
    c.is_excluded_base = (wc == exclude_wc);
    c.pin_id_matches = (GetTabPlacementPinId(wc) == pin_id);
    c.tab_count = model->count();
    return c;
  };

  BrowserWindowInterface* target_browser = nullptr;
  content::WebContents* target_wc = nullptr;
  LivePagesPinTakeoverDecision target_decision;
  auto scan_browser = [&](BrowserWindowInterface* win) -> bool {
    TabStripModel* model = win ? win->GetTabStripModel() : nullptr;
    if (!model) return false;
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (!wc) continue;
      const auto dec =
          EvaluateLivePagesPinTakeover(build_candidate(win, model, i, wc));
      if (dec.should_take_over) {
        target_browser = win;
        target_wc = wc;
        target_decision = dec;
        return true;
      }
    }
    return false;
  };

  if (!scan_browser(browser_)) {
    GlobalBrowserCollection::GetInstance()->ForEach(
        [&](BrowserWindowInterface* win) {
          return win == browser_ || !scan_browser(win);
        });
  }
  if (!target_browser || !target_wc) {
    return {LivePagesTakeoverStatus::kNotFound, nullptr};
  }

  base::WeakPtr<BrowserWindowInterface> src_weak = target_browser->GetWeakPtr();
  base::WeakPtr<content::WebContents> wc_weak = target_wc->GetWeakPtr();
  TabStripModel* src_model = target_browser->GetTabStripModel();
  if (!src_model) return {LivePagesTakeoverStatus::kAborted, nullptr};

  // Switch focus inside the same Space (or insert a foreground fallback tab)
  // and exit fullscreen BEFORE final re-validation so Chromium never switches
  // the window to a hidden tab in another Space on detach.
  base::WeakPtr<content::WebContents> inserted_fallback;
  const int cur_idx = src_model->GetIndexOfWebContents(wc_weak.get());
  const bool was_active = (src_model->GetActiveWebContents() == wc_weak.get());
  if (was_active || target_decision.insert_fallback_tab) {
    int next_idx = TabStripModel::kNoTab;
    if (exclude_wc) {
      const int ex = src_model->GetIndexOfWebContents(exclude_wc);
      if (ex != TabStripModel::kNoTab && ex != cur_idx &&
          !IsEmptyPlaceholderTab(exclude_wc) &&
          !IsLivePageCompanionWebContents(exclude_wc)) {
        next_idx = ex;
      }
    }
    if (next_idx == TabStripModel::kNoTab) {
      const std::string space = WindowSpace(target_browser);
      std::vector<PinnedUnloadCandidate> cands;
      cands.reserve(static_cast<size_t>(src_model->count()));
      for (int i = 0; i < src_model->count(); ++i) {
        content::WebContents* cwc = src_model->GetWebContentsAt(i);
        const bool is_pin = src_model->IsTabPinned(i);
        const bool unloaded =
            !cwc || cwc->WasDiscarded() ||
            (is_pin && cwc->GetController().NeedsReload());
        cands.push_back({i, IsEmptyPlaceholderTab(cwc) ||
                                IsLivePageCompanionWebContents(cwc),
                         false, IsTabInWindowSpace(cwc, space), is_pin,
                         unloaded, false, false, false});
      }
      next_idx = SelectNextTabAfterPinnedUnload(
          cands, cur_idx,
          src_model->zan_lifecycle().PreviousTabIndex(*src_model));
    }
    if (next_idx >= 0) {
      src_model->ActivateTabAt(next_idx);
    } else if (ShouldUseEmptyPlaceholderForEmptyBrowser(target_browser)) {
      auto ph = content::WebContents::Create(
          content::WebContents::CreateParams(profile));
      MarkAsEmptyPlaceholderTab(ph.get());
      inserted_fallback = ph->GetWeakPtr();
      src_model->AppendWebContents(std::move(ph), was_active);
    } else {
      const int prev_n = src_model->count();
      chrome::AddTabAt(target_browser, GURL(), -1, was_active);
      if (src_weak && src_weak->GetTabStripModel() == src_model &&
          src_model->count() > prev_n) {
        inserted_fallback =
            src_model->GetWebContentsAt(src_model->count() - 1)->GetWeakPtr();
      }
    }
  }
  if (wc_weak && wc_weak->IsFullscreen()) {
    wc_weak->ExitFullscreen(/*will_cause_resize=*/false);
  }
  auto abort_takeover = [&]() -> TakeoverResult {
    if (src_weak && !src_weak->IsDeleteScheduled()) {
      if (TabStripModel* m = src_weak->GetTabStripModel();
          m && !m->closing_all()) {
        if (was_active && wc_weak) {
          if (int widx = m->GetIndexOfWebContents(wc_weak.get());
              widx != TabStripModel::kNoTab) {
            m->ActivateTabAt(widx);
          }
        }
        if (inserted_fallback) {
          int fidx = m->GetIndexOfWebContents(inserted_fallback.get());
          if (fidx != TabStripModel::kNoTab && m->count() > 1 &&
              (IsEmptyPlaceholderTab(inserted_fallback.get()) ||
               inserted_fallback->GetController().GetEntryCount() <= 1)) {
            m->CloseWebContentsAt(fidx, TabCloseTypes::CLOSE_NONE);
          }
        }
      }
    }
    return {LivePagesTakeoverStatus::kAborted, nullptr};
  };
  if (!src_weak || !wc_weak) return abort_takeover();
  src_model = src_weak->GetTabStripModel();
  const int idx =
      src_model ? src_model->GetIndexOfWebContents(wc_weak.get())
                : TabStripModel::kNoTab;
  if (!src_model || !src_model->GetActiveTab() ||
      idx == TabStripModel::kNoTab || src_model->count() <= 1 ||
      src_model->GetActiveWebContents() == wc_weak.get()) {
    return abort_takeover();
  }
  const auto final_dec = EvaluateLivePagesPinTakeover(
      build_candidate(src_weak.get(), src_model, idx, wc_weak.get()));
  if (!final_dec.should_take_over || final_dec.insert_fallback_tab) {
    return abort_takeover();
  }

  // Keep kInsertedIntoOtherTabStrip detach so sidebar keeps the cold Pin,
  // while explicitly closing the old tab in SessionService's incremental log.
  auto owned = src_model->DetachWebContentsAtForInsertion(idx);
  if (!owned) return abort_takeover();
  ClearTabPinPlacementForLivePageTakeover(owned.get());
  if (auto* service = SessionServiceFactory::GetForProfileIfExisting(profile)) {
    service->TabClosing(owned.get());
  }
  if (auto* h = sessions::SessionTabHelper::FromWebContents(owned.get())) {
    h->SetWindowID(SessionID::InvalidValue());
  }
  MarkWebContentsAsLivePageCompanion(browser_, owned.get(), pin_id);
  if (owned->GetController().NeedsReload() && !owned->IsCrashed()) {
    owned->GetController().LoadIfNecessary();
  }
  return {LivePagesTakeoverStatus::kTakenOver, std::move(owned)};
}

std::unique_ptr<content::WebContents> ZanLivePagesOverlay::CreateLiveContents(
    const std::string& pin_id,
    const std::string& url_str) {
  auto wc = content::WebContents::Create(
      content::WebContents::CreateParams(browser_->GetProfile()));
  // Attach SessionTabHelper before MarkWebContentsAsLivePageCompanion so
  // SessionID is valid when entered into the exclusion registry.
  CreateSessionServiceTabHelper(wc.get());
  MarkWebContentsAsLivePageCompanion(browser_, wc.get(), pin_id);
  const GURL url(url_str);
  if (url.is_valid() && url.SchemeIsHTTPOrHTTPS()) {
    content::NavigationController::LoadURLParams load(url);
    load.transition_type = ui::PAGE_TRANSITION_AUTO_BOOKMARK;
    wc->GetController().LoadURLWithParams(load);
  }
  return wc;
}

bool ZanLivePagesOverlay::PromoteActiveForBrowserDelegate() {
  if (active_pin_id_.empty()) return false;
  const std::string pin_id = active_pin_id_;
  return PinToSplit(pin_id).empty() || OpenAsTab(pin_id).empty();
}

void ZanLivePagesOverlay::AutoPromoteAndRun(int command_id) {
  if (PromoteActiveForBrowserDelegate()) {
    chrome::ExecuteCommand(browser_, command_id);
  }
}

void ZanLivePagesOverlay::OnPoolChanged() {
  auto* pool = ZanLivePagesPool::GetIfExists(browser_->GetProfile());
  if (contents_ && (!pool || !pool->enabled() ||
                    !pool->IsPinInBoundFolder(active_pin_id_))) {
    CloseOverlay(/*unload=*/true, /*restore_focus=*/false);
  } else if (IsOpen()) {
    Reposition();
  }
}

void ZanLivePagesOverlay::OnModalLockDelta(int delta) {
  modal_lock_count_ = LivePagesMaxInt(0, modal_lock_count_ + delta);
  if (IsOpen()) RefreshHeaderState();
  NotifyRailStateChanged();
}

void ZanLivePagesOverlay::OnStandaloneBlockedChanged(bool blocked) {
  if (IsOpen()) RefreshHeaderState();
  NotifyRailStateChanged();
}

void ZanLivePagesOverlay::NotifyRailStateChanged() {
  if (auto* pool = browser_
                       ? ZanLivePagesPool::GetIfExists(browser_->GetProfile())
                       : nullptr) {
    pool->NotifyOverlayStateChanged();
  }
}

base::ScopedClosureRunner ZanLivePagesOverlay::AcquireModalLock() {
  OnModalLockDelta(1);
  return base::ScopedClosureRunner(base::BindOnce(
      &ZanLivePagesOverlay::OnModalLockDelta, weak_.GetWeakPtr(), -1));
}

int ZanLivePagesOverlay::GetNetSplitWidthDip() const {
  BrowserWindowInterface* host = ResolveHostBrowser(browser_);
  const int container_w = ContentsAreaScreenBounds(browser_).width();
  const int claimed_gap = DockedSidebarClaimedGapForBrowser(browser_);
  const bool on_right = IsSidebarSideRightActiveForBrowser(host);
  const int side_insets =
      ComputeCardSideInsetDip(kPageFrameInsetDip, claimed_gap, !on_right) +
      ComputeCardSideInsetDip(kPageFrameInsetDip, claimed_gap, on_right);
  return ComputeLivePagesNetSplitWidthDip(container_w, side_insets);
}

LivePagesPinButtonState ZanLivePagesOverlay::ComputeCurrentPinButtonState()
    const {
  TabStripModel* model = browser_ ? browser_->GetTabStripModel() : nullptr;
  const PinSplitBase base =
      ResolvePinSplitBase(browser_, model, active_pin_id_);
  const bool already_regular_split =
      base.error == live_pages_wire::kErrAlreadySplit;
  const bool has_base_tab = base.error.empty() || already_regular_split;
  return ComputeLivePagesPinButtonState(
      !active_pin_id_.empty(), IsModalLocked(), has_base_tab,
      already_regular_split, GetNetSplitWidthDip());
}

std::u16string ZanLivePagesOverlay::ResolveHeaderTitle() const {
  if (contents_) {
    std::u16string title = std::u16string(
        base::TrimWhitespace(contents_->GetTitle(), base::TRIM_ALL));
    if (!title.empty()) return title;
    const GURL& url = contents_->GetVisibleURL().is_valid()
                          ? contents_->GetVisibleURL()
                          : contents_->GetLastCommittedURL();
    if (url.is_valid()) {
      if (!url.host().empty()) return base::UTF8ToUTF16(url.host());
      return base::UTF8ToUTF16(url.spec());
    }
  }
  if (auto* pool = browser_ ? ZanLivePagesPool::GetIfExists(
                                  browser_->GetProfile())
                            : nullptr) {
    if (auto t = pool->FindBoundPinTitle(active_pin_id_); t && !t->empty()) {
      return base::UTF8ToUTF16(*t);
    }
    if (auto u = pool->FindBoundPinUrl(active_pin_id_); u && !u->empty()) {
      const GURL url(*u);
      if (url.is_valid() && !url.host().empty()) {
        return base::UTF8ToUTF16(url.host());
      }
      return base::UTF8ToUTF16(*u);
    }
  }
  return BiText(IsChineseUiLanguage(), "Live Page",
                "\xE5\xAE\x9E\xE6\x97\xB6\xE9\xA1\xB5\xE9\x9D\xA2");
}

void ZanLivePagesOverlay::RefreshHeaderState() {
  const bool dark = scrim_ && scrim_->IsDarkMode();
  if (resize_handle_) resize_handle_->SetDarkMode(dark);
  if (!header_view_) return;
  BrowserWindowInterface* host = ResolveHostBrowser(browser_);
  const bool rail_on_right = !IsSidebarSideRightActiveForBrowser(host);
  header_view_->UpdateState(ResolveHeaderTitle(),
                            ComputeCurrentPinButtonState(),
                            contents_ != nullptr, IsModalLocked(), dark,
                            rail_on_right, IsChineseUiLanguage());
}

void ZanLivePagesOverlay::ApplyResizeDrag(int start_width_dip,
                                          int drag_delta_x_dip) {
  auto* pool = browser_
                   ? ZanLivePagesPool::GetIfExists(browser_->GetProfile())
                   : nullptr;
  if (!pool) return;
  const int area_w = ContentsAreaScreenBounds(browser_).width();
  if (area_w <= 0) return;
  BrowserWindowInterface* host = ResolveHostBrowser(browser_);
  const bool rail_on_right = !IsSidebarSideRightActiveForBrowser(host);
  const int clamped = ComputeLivePagesResizedCardWidthDip(
      start_width_dip, drag_delta_x_dip, rail_on_right, area_w);
  pool->SetCardWidthDip(clamped);
  Reposition();
}

void ZanLivePagesOverlay::OnPinButtonPressed() {
  if (!IsOpen() || active_pin_id_.empty()) return;
  PinToSplit(active_pin_id_);
}

void ZanLivePagesOverlay::OnReloadButtonPressed() {
  if (contents_) {
    contents_->GetController().Reload(content::ReloadType::NORMAL, true);
  }
}

void ZanLivePagesOverlay::OnOpenTabButtonPressed() {
  if (!IsOpen() || active_pin_id_.empty()) return;
  OpenAsTab(active_pin_id_);
}

void ZanLivePagesOverlay::OnCloseButtonPressed() {
  if (!IsOpen() || IsModalLocked()) return;
  CloseOverlay(/*unload=*/false, /*restore_focus=*/true);
}

}  // namespace zan
