#include "chrome/browser/ui/zan/zan_context_menu_widget.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_context_menu_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/models/image_model.h"
#include "ui/base/models/menu_model.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/controls/native/native_view_host.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {

namespace {

constexpr char kKind[] = "context_menu";
// Site-icon cache scope of the rows' `img:` bitmaps (extension icons).
constexpr char kIconScope[] = "ctxmenu";
constexpr size_t kMaxDepth = 8;

ZanInvarLoader* LoaderForContextMenu() {
#if BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(kKind);
#else
  return ZanInvarLoader::Get();
#endif
}

bool IsRemoteContextMenuLoader(const ZanInvarLoader* loader) {
#if BUILDFLAG(IS_WIN)
  return loader != nullptr && loader == ZanInvarLoader::RemoteIfLoaded();
#else
  (void)loader;
  return false;
#endif
}

PageMenuRect ToPageRect(const gfx::Rect& r) {
  return {static_cast<double>(r.x()), static_cast<double>(r.y()),
          static_cast<double>(r.width()), static_cast<double>(r.height())};
}

std::vector<int> ParsePath(const base::DictValue& params) {
  std::vector<int> path;
  if (const base::ListValue* list = params.FindList("path")) {
    for (const base::Value& v : *list) {
      path.push_back(static_cast<int>(v.GetIfDouble().value_or(-1)));
    }
  }
  return path;
}

std::string IconFor(const ui::MenuModel& model, size_t index, float scale) {
  const int id = model.GetCommandIdAt(index);
  if (std::string_view glyph = GlyphForContextMenuCommand(id); !glyph.empty()) {
    return std::string(glyph);
  }
  const ui::ImageModel icon = model.GetIconAt(index);
  const gfx::ImageSkia skia =
      icon.IsImage() ? icon.GetImage().AsImageSkia() : gfx::ImageSkia();
  if (skia.isNull()) {
    return std::string();  // Vector icons have no shell glyph.
  }
  const std::string key = "cmd" + base::NumberToString(id);
  PushFaviconBitmapIfChanged(kIconScope, key,
                             skia.GetRepresentation(scale).GetBitmap(),
                             /*source_key=*/0, /*overwrite_existing=*/true);
  return IsFaviconHostCached(kIconScope, key) ? "img:" + key : std::string();
}

int NextProcessMenuEpoch() {
  static int g_next_epoch = 0;
  return NextPageMenuEpoch(g_next_epoch);
}

}  // namespace

struct ZanContextMenuWidget::Node {
  struct Row {
    PageMenuRowKind kind = PageMenuRowKind::kCommand;
    bool enabled = false;
    size_t model_index = 0;
    int id = 0;
    std::unique_ptr<Node> sub;
  };
  base::WeakPtr<ui::MenuModel> model;
  std::vector<Row> rows;
  std::vector<PageMenuRowKind> kinds;
  size_t max_label = 0;
  size_t max_accel = 0;
  bool icons = false;
  bool submenus = false;
};

struct ZanContextMenuWidget::Level {
  uint64_t key() const { return reinterpret_cast<uint64_t>(this); }
  void* native_view() const {
    return surface_id > 0 && loader && loader->is_loaded()
               ? loader->native_view()(surface_id)
               : nullptr;
  }

  // Stable invoke routing target: cleared before parking in the warm pool or
  // destroying, so stale surface callbacks after close can never UAF.
  base::WeakPtr<ZanContextMenuWidget> owner;
  raw_ptr<ZanInvarLoader> loader = nullptr;
  bool is_remote = false;
  std::unique_ptr<views::Widget> widget;
  raw_ptr<views::NativeViewHost> host = nullptr;
  int32_t surface_id = -1;
  bool attached = false;
  bool visual_cleared = true;
  double w = 0;  // Window size wanted, shadow room included.
  double h = 0;
  PageMenuPoint pivot;  // Fractions of the visible card, excluding the shadow.
  int lit_row = -1;  // Lit row and its rect in this window (`pageMenuRow`).
  PageMenuRect row;
};

// Single-slot parent-bound warm pool for Level 0 context menu surfaces.
// Keeps at most 1 hidden Level 0 widget + surface warm for 30s so repeated
// right-clicks skip HWND + surface creation, while freeing immediately on
// parent destruction, loader change/fallback, timeout, or surface-pool pressure.
class ZanContextMenuWidget::WarmMenuPool final : public views::WidgetObserver {
 public:
  static WarmMenuPool& Get() {
    static base::NoDestructor<WarmMenuPool> pool;
    return *pool;
  }

  WarmMenuPool() = default;
  WarmMenuPool(const WarmMenuPool&) = delete;
  WarmMenuPool& operator=(const WarmMenuPool&) = delete;
  ~WarmMenuPool() override = default;

  std::unique_ptr<Level> Take(views::Widget* parent, ZanInvarLoader* loader) {
    const bool parent_alive = parent && !parent->IsClosed();
    const PageMenuWarmAcquireResult res = policy_.TryAcquire(
        KeyOf(parent), parent_alive, /*slot_out=*/nullptr, KeyOfLoader(loader));
    switch (res) {
      case PageMenuWarmAcquireResult::kMiss:
        return nullptr;
      case PageMenuWarmAcquireResult::kEvictDifferentParentAndMiss:
      case PageMenuWarmAcquireResult::kEvictLoaderMismatchAndMiss:
        ResetOwnedSlot();
        return nullptr;
      case PageMenuWarmAcquireResult::kReuseSameParent: {
        reclaim_timer_.Stop();
#if BUILDFLAG(IS_WIN)
        remote_fallback_sub_ = {};
#endif
        if (parent_) {
          parent_->RemoveObserver(this);
          parent_ = nullptr;
        }
        std::unique_ptr<Level> lv = std::move(slot_);
        if (lv && lv->widget) {
          lv->widget->RemoveObserver(this);
        }
        const bool loader_ready =
            lv && lv->loader == loader && lv->loader &&
            lv->loader->is_loaded() &&
            (!lv->is_remote || IsRemoteContextMenuLoader(lv->loader));
        if (loader_ready && lv->widget && !lv->widget->IsClosed() &&
            lv->surface_id > 0 && lv->attached) {
          return lv;
        }
        DestroyLevel(std::move(lv), nullptr);
        return nullptr;
      }
    }
    return nullptr;
  }

  // Parks `lv` into the single-slot warm pool. Returns nullptr when parked, or
  // hands `lv` back untouched (never calling DestroyLevel/detach synchronously)
  // when rejected so callers in an Invar invoke stack can retire it safely.
  std::unique_ptr<Level> Park(views::Widget* parent,
                              std::unique_ptr<Level> lv,
                              bool teardown_now) {
    if (lv) {
      lv->owner.reset();
    }
    const bool parent_alive = parent && !parent->IsClosed();
    const bool loader_ready =
        lv && lv->loader && lv->loader->is_loaded() &&
        (!lv->is_remote || IsRemoteContextMenuLoader(lv->loader));
    const bool healthy = loader_ready && lv->widget && !lv->widget->IsClosed() &&
                         lv->surface_id > 0 && lv->attached;
    const PageMenuWarmParkResult res = policy_.TryPark(
        lv ? lv->key() : 0, KeyOf(parent), parent_alive, teardown_now, healthy,
        NowMs(), /*evicted_slot_out=*/nullptr,
        KeyOfLoader(lv ? lv->loader.get() : nullptr));
    if (res == PageMenuWarmParkResult::kRejectedDestroy) {
      return lv;
    }
    if (res == PageMenuWarmParkResult::kReplacedAndParked) {
      ResetOwnedSlot();
    }
#if BUILDFLAG(IS_WIN)
    if (lv->is_remote) {
      ParkRemoteLayer(lv->loader, lv->surface_id);
    } else if (ShouldUsePageMenuLegacyVsyncPump(lv->is_remote)) {
      ZanWinVsyncPump::Get()->UnregisterSurface(lv->key());
    }
#endif
    lv->widget->Hide();
    PushEmptySnapshot(lv->loader, lv->surface_id);
    lv->visual_cleared =
        (!lv->is_remote && lv->surface_id > 0 && lv->loader &&
         lv->loader->is_loaded() && lv->loader->clear_visual())
            ? (lv->loader->clear_visual()(lv->surface_id) != 0)
            : false;
    lv->w = 0;
    lv->h = 0;
    lv->lit_row = -1;
    lv->row = PageMenuRect();
    slot_ = std::move(lv);
    parent_ = parent;
    parent_->AddObserver(this);
    slot_->widget->AddObserver(this);
#if BUILDFLAG(IS_WIN)
    if (slot_->is_remote) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&WarmMenuPool::OnWinRemoteFallback,
                              base::Unretained(this)));
    } else {
      remote_fallback_sub_ = {};
    }
#endif
    reclaim_timer_.Start(FROM_HERE, base::Seconds(kPageMenuWarmReclaimSeconds),
                         base::BindOnce(&WarmMenuPool::OnReclaimTimeout,
                                        base::Unretained(this)));
    return nullptr;
  }

  bool ReclaimOne() {
    const bool had_policy_slot = policy_.ReclaimOne();
    const bool had_owned_slot = slot_ != nullptr;
    ResetOwnedSlot();
    return had_policy_slot || had_owned_slot;
  }

  bool ReclaimFor(const ZanInvarLoader* loader) {
    if (!policy_.ReclaimForLoader(KeyOfLoader(loader))) {
      return false;
    }
    ResetOwnedSlot();
    return true;
  }

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override {
    HandleWidgetGone(widget);
  }

  void OnWidgetDestroyed(views::Widget* widget) override {
    HandleWidgetGone(widget);
  }

 private:
  static uintptr_t KeyOf(views::Widget* widget) {
    return reinterpret_cast<uintptr_t>(widget);
  }

  static uintptr_t KeyOfLoader(const ZanInvarLoader* loader) {
    return reinterpret_cast<uintptr_t>(loader);
  }

  static int64_t NowMs() {
    return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
  }

  void ResetOwnedSlot() {
    reclaim_timer_.Stop();
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
#endif
    if (parent_) {
      parent_->RemoveObserver(this);
      parent_ = nullptr;
    }
    if (slot_) {
      DestroyLevel(std::move(slot_), this);
    }
  }

  void OnReclaimTimeout() {
    policy_.ReclaimOne();
    ResetOwnedSlot();
  }

#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback() {
    remote_fallback_sub_ = {};
    if (slot_ && slot_->is_remote) {
      policy_.ReclaimOne();
      ResetOwnedSlot();
    }
  }
#endif

  void HandleWidgetGone(views::Widget* widget) {
    if (!widget) {
      return;
    }
    if (widget == parent_) {
      policy_.OnParentDestroyed(KeyOf(widget));
      ResetOwnedSlot();
      return;
    }
    if (slot_ && widget == slot_->widget.get()) {
      policy_.ReclaimOne();
      reclaim_timer_.Stop();
#if BUILDFLAG(IS_WIN)
      remote_fallback_sub_ = {};
#endif
      if (parent_) {
        parent_->RemoveObserver(this);
        parent_ = nullptr;
      }
      widget->RemoveObserver(this);
      base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
          FROM_HERE, std::move(slot_->widget));
      DestroyLevel(std::move(slot_), nullptr);
    }
  }

  PageMenuWarmPoolState policy_;
  std::unique_ptr<Level> slot_;
  raw_ptr<views::Widget> parent_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  base::OneShotTimer reclaim_timer_;
};

// static
bool ZanContextMenuWidget::ReclaimOneWarmMenu() {
  return WarmMenuPool::Get().ReclaimOne();
}

// static
void ZanContextMenuWidget::PushEmptySnapshot(ZanInvarLoader* loader,
                                             int32_t surface_id) {
  if (surface_id <= 0 || !loader || !loader->is_loaded()) {
    return;
  }
  // Non-positive epoch resets page_menu.pion to PageMenuState::empty(),
  // clearing rows and pending timers before the surface is hidden and reused.
  static constexpr std::string_view kEmptySnapshot =
      R"({"pageMenuOnly":true,"menu":{"epoch":0,"level":0,"pivotX":0.0,"pivotY":0.0,"items":[],"path":[],"subRect":[0,0,0,0],"iconScope":""}})";
  loader->push_snapshot()(surface_id, kEmptySnapshot.data(),
                          static_cast<uint32_t>(kEmptySnapshot.size()));
}

ZanContextMenuWidget::ZanContextMenuWidget(ui::SimpleMenuModel* model)
    : model_(model) {}

ZanContextMenuWidget::~ZanContextMenuWidget() {
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
#endif
  StopWatchingInput();
  if (parent_) {  // Only while open: Close() clears it.
    parent_->RemoveObserver(this);
  }
  for (auto& level : levels_) {
    DestroyLevel(std::move(level), this);
  }
  DestroyRetiredLevels();
}

// static
void ZanContextMenuWidget::OnInvokeThunk(void* host_ctx,
                                         uint64_t /*req_id*/,
                                         const char* method,
                                         uint32_t method_len,
                                         const char* params_json,
                                         uint32_t params_len) {
  if (!host_ctx || !method) {
    return;
  }
  auto* lv = static_cast<Level*>(host_ctx);
  if (!PageMenuShouldDispatchInvoke(lv->owner != nullptr,
                                    lv->owner && lv->owner->IsOpen())) {
    return;
  }
  lv->owner->HandleInvoke(
      std::string(method, method_len),
      params_json && params_len > 0 ? std::string(params_json, params_len)
                                    : std::string("{}"));
}

bool ZanContextMenuWidget::Show(views::Widget* parent,
                                const gfx::Point& screen_point,
                                content::WebContents* source) {
  if (!parent || parent->IsClosed() || !model_ || shown_) {
    return false;
  }
  ZanInvarLoader* loader = LoaderForContextMenu();
  if (!IsInvarUiEnabled() || !loader || !loader->EnsureLoaded() ||
      !loader->is_loaded()) {
    return false;
  }
  parent_ = parent;
  anchor_ = screen_point;

  // Acquire or create Level 0 BEFORE calling model_->MenuWillShow() so that a
  // false return leaves `model_` completely untouched for the native fallback.
  std::unique_ptr<Level> root = WarmMenuPool::Get().Take(parent_, loader);
  if (root) {
    root->owner = weak_factory_.GetWeakPtr();
    root->w = 0;
    root->h = 0;
    root->pivot = {};
    root->lit_row = -1;
    root->row = PageMenuRect();
    root->widget->AddObserver(this);
#if BUILDFLAG(IS_WIN)
    if (ShouldUsePageMenuLegacyVsyncPump(root->is_remote)) {
      ZanWinVsyncPump::Get()->RegisterSurface(root->key(), root->widget.get());
    }
#endif
  } else {
    const gfx::Rect pre_bounds = EstimateInitialRootBounds();
    root = CreateLevel(0, pre_bounds);
    if (!root) {
      parent_ = nullptr;
      return false;
    }
    root->pivot =
        PageMenuPivot(anchor_.x(), anchor_.y(), ToPageRect(pre_bounds));
  }
  levels_.push_back(std::move(root));
  shown_ = open_ = true;
  shown_models_.push_back(model_->AsWeakPtr());
#if BUILDFLAG(IS_WIN)
  if (levels_[0]->is_remote) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanContextMenuWidget::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  }
#endif

  // As MenuModelAdapter: metrics, SetShowingContextMenu, the shown notice.
  model_->MenuWillShow();
  if (!open_ || !parent_ || parent_->IsClosed()) {
    Close(std::nullopt, 0, /*teardown_now=*/true);
    return true;
  }
  if (const ui::ColorProvider* cp = parent_->GetColorProvider()) {
    dark_mode_ =
        IsDarkDialogBackgroundArgb(cp->GetColor(ui::kColorDialogBackground));
  }
  BuildSnapshotItems();
  parent_->AddObserver(this);
  Observe(source);
  if (root_->rows.empty()) {
    Close(std::nullopt, 0, /*teardown_now=*/true);
    return true;
  }

  const int show_epoch = epoch_;
  base::WeakPtr<ZanContextMenuWidget> weak_self = weak_factory_.GetWeakPtr();
  needs_present_after_measure_ = false;
  pending_place_level_.reset();

  // Push the new snapshot before sizing/syncing so any synchronous WM_SIZE on
  // a reused warm window never lays out the parked empty state. Size the
  // still-hidden Level 0 window to the final estimated bounds before revealing
  // it, avoiding any 1x1 -> estimated ResizeBuffers.
  double est_w = 0;
  double est_h = 0;
  const gfx::Rect final_bounds = EstimateLevelBounds(0, &est_w, &est_h);
  levels_[0]->w = est_w;
  levels_[0]->h = est_h;
  // A warm window still has the previous menu's bounds at the first push.
  levels_[0]->pivot =
      PageMenuPivot(anchor_.x(), anchor_.y(), ToPageRect(final_bounds));
  Push(0);
  if (final_bounds != levels_[0]->widget->GetWindowBoundsInScreen()) {
    levels_[0]->widget->SetBounds(final_bounds);
  }
  levels_[0]->widget->LayoutRootViewIfNecessary();
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }
  if (void* nv = levels_[0]->native_view(); nv && levels_[0]->attached) {
    SyncInvarNativeViewBoundsPlatform(levels_[0]->host, nv);
  }
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }

  const auto placed_pivot = PageMenuPivot(
      anchor_.x(), anchor_.y(),
      ToPageRect(levels_[0]->widget->GetWindowBoundsInScreen()));
  if (placed_pivot != levels_[0]->pivot) {
    levels_[0]->pivot = placed_pivot;
    Push(0);
  }
  StartWatchingInput();
  if (views::Widget* top = parent_->GetTopLevelWidget()) {
    paint_as_active_lock_ = top->LockPaintAsActive();
  }

  if (!ShouldUsePageMenuLegacyPresent(levels_[0]->is_remote)) {
#if BUILDFLAG(IS_WIN)
    PrepareRemoteLayer(levels_[0]->loader, levels_[0]->surface_id,
                       levels_[0]->host, 0);
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
#endif
    levels_[0]->widget->ShowInactive();
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
    levels_[0]->widget->LayoutRootViewIfNecessary();
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
    if (void* nv = levels_[0]->native_view(); nv && levels_[0]->attached) {
      SyncInvarNativeViewBoundsPlatform(levels_[0]->host, nv);
    }
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
#if BUILDFLAG(IS_WIN)
    SyncRemoteLayer(levels_[0]->loader, levels_[0]->surface_id,
                    levels_[0]->host, 0);
#endif
    return true;
  }

  ZanInvarLoader* root_loader = levels_[0]->loader;
  const bool use_zero_vblank = ShouldUsePageMenuZeroVblank({
      .visual_is_clean = levels_[0]->visual_cleared,
      .has_clear_visual = root_loader && root_loader->clear_visual() != nullptr,
      .has_present_now_ex =
          root_loader && root_loader->present_now_ex() != nullptr,
  });
  levels_[0]->visual_cleared = false;
  std::optional<ScopedInvarRootCloak> cloak;
  if (!use_zero_vblank && root_loader && levels_[0]->surface_id > 0) {
    cloak.emplace(root_loader->set_root_cloaked(), levels_[0]->surface_id);
  }
  bool presented = TryPresentNow(0, /*no_dwm_flush=*/use_zero_vblank);
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }
  if (pending_place_level_) {
    const size_t pl = *pending_place_level_;
    pending_place_level_.reset();
    const bool bounds_changed = pl < levels_.size() ? PlaceFrom(pl) : false;
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
    if (bounds_changed) {
      needs_present_after_measure_ = true;
    }
  }
  if (needs_present_after_measure_) {
    needs_present_after_measure_ = false;
    presented = PageMenuPresentedAfterMeasure(
        presented, /*needs_second=*/true,
        TryPresentNow(0, /*no_dwm_flush=*/use_zero_vblank));
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
    pending_place_level_.reset();
  }
  levels_[0]->widget->ShowInactive();
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }
  levels_[0]->widget->LayoutRootViewIfNecessary();
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }
  if (void* nv = levels_[0]->native_view(); nv && levels_[0]->attached) {
    SyncInvarNativeViewBoundsPlatform(levels_[0]->host, nv);
  }
  if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
    return true;
  }
  if (!presented && root_loader && !root_loader->present_now_ex()) {
    // Legacy DLL fallback without present_now_ex(SYNC_PARENT): present once
    // ShowInactive() + SyncInvarNativeViewBoundsPlatform sized the child.
    presented = TryPresentNow(0, /*no_dwm_flush=*/false);
    if (!weak_self || !IsOpen() || epoch_ != show_epoch || levels_.empty()) {
      return true;
    }
  }
  if (cloak) {
    cloak->Release();
  }
  if (!presented) {
    KickAll();
  }
  return true;
}

bool ZanContextMenuWidget::IsOpen() const {
  return open_;
}

void ZanContextMenuWidget::Cancel() {
  Close(std::nullopt, 0, /*teardown_now=*/false);
}

void ZanContextMenuWidget::Rebuild() {
  if (!IsOpen()) {
    return;
  }
  BuildSnapshotItems();
  SyncOpenLevels();
  PlaceFrom(0);
}

bool ZanContextMenuWidget::PlaceFrom(size_t level) {
  bool any_changed = false;
  for (size_t k = level; k < levels_.size(); ++k) {
    if (PlaceLevel(k)) {
      any_changed = true;
    }
  }
  PushAll();
  return any_changed;
}

gfx::Rect ZanContextMenuWidget::GetRootBoundsInScreen() const {
  return levels_.empty() || !levels_[0]->widget ? gfx::Rect()
         : levels_[0]->widget->GetWindowBoundsInScreen();
}

void ZanContextMenuWidget::HandleInvoke(const std::string& method,
                                        const std::string& params_json) {
  if (!IsOpen()) {
    return;
  }
  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      params_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  const base::DictValue params = parsed ? std::move(*parsed) : base::DictValue();
  const size_t level =
      static_cast<size_t>(std::max(0, params.FindInt("level").value_or(0)));

  // Path, row and activation of an older model epoch are dropped.
  const bool current = params.FindInt("epoch").value_or(-1) == epoch_;

  if (method == "pageMenuCancel") {
    Cancel();
  } else if (method == "pageMenuActivate") {
    if (current) {
      // ui::EF_* modifier bits of the click / Enter (Shift, Ctrl, Alt, Cmd).
      const int flags = params.FindInt("flags").value_or(0) & 0x1E;
      Close(ParsePath(params), flags, /*teardown_now=*/false);
    }
  } else if (method == "pageMenuPath") {
    if (current) {
      path_ = ParsePath(params);
      SyncOpenLevels();
      PushAll();
    }
  } else if (method == "pageMenuRow" && current && level < levels_.size()) {
    const base::ListValue* rect = params.FindList("rect");
    if (!rect || rect->size() != 4) {
      return;
    }
    Level& lv = *levels_[level];
    lv.lit_row = params.FindInt("index").value_or(-1);
    auto at = [&](size_t i) { return (*rect)[i].GetIfDouble().value_or(0); };
    lv.row = {at(0), at(1), at(2), at(3)};
    const bool owns_open_sub = level + 1 < levels_.size() &&
                               level < path_.size() &&
                               path_[level] == lv.lit_row;
    if (owns_open_sub && !params.FindBool("shown").value_or(true)) {
      // Scrolled out of the card: its submenu closes (Pion closes it too).
      lv.row = PageMenuRect();
      path_.resize(level + 1);
      SyncOpenLevels();
      PushAll();
    } else if (owns_open_sub) {
      PlaceFrom(level + 1);
    }
  } else if (method == "pageMenuMeasured" && level < levels_.size()) {
    const double w = params.FindDouble("w").value_or(0);
    const double h = params.FindDouble("h").value_or(0);
    const Node* node = NodeAtLevel(level);
    const bool level_has_rows = node && !node->rows.empty();
    if (!PageMenuAcceptMeasuredBounds(epoch_, params.FindInt("epoch"),
                                      level_has_rows, w, h)) {
      return;
    }
    levels_[level]->w = w;
    levels_[level]->h = h;
    // INFRA-WORKAROUND(invar): defer PlaceFrom() while TryPresentNow() is on
    // the stack because pageMenuMeasured is emitted inside drawFrame(); retire
    // once Invar exposes a pre-present measure-only pass.
    if (in_present_now_) {
      if (!pending_place_level_ || level < *pending_place_level_) {
        pending_place_level_ = level;
      }
      return;
    }
    base::WeakPtr<ZanContextMenuWidget> weak_self = weak_factory_.GetWeakPtr();
    const int measured_epoch = epoch_;
    const bool bounds_changed = PlaceFrom(level);
    if (!weak_self || !IsOpen() || epoch_ != measured_epoch ||
        level >= levels_.size()) {
      return;
    }
    if (bounds_changed &&
        ShouldUsePageMenuLegacyPresent(levels_[level]->is_remote)) {
      bool presented = TryPresentNow(level);
      if (!weak_self || !IsOpen() || epoch_ != measured_epoch) {
        return;
      }
      if (pending_place_level_) {
        const size_t pl = *pending_place_level_;
        pending_place_level_.reset();
        const bool follow_changed =
            pl < levels_.size() ? PlaceFrom(pl) : false;
        if (!weak_self || !IsOpen() || epoch_ != measured_epoch) {
          return;
        }
        if (follow_changed && pl < levels_.size()) {
          presented = PageMenuPresentedAfterMeasure(
              presented, /*needs_second=*/true, TryPresentNow(pl));
          if (!weak_self || !IsOpen() || epoch_ != measured_epoch) {
            return;
          }
          pending_place_level_.reset();
        }
      }
      if (presented) {
        return;
      }
    }
  }
  KickAll();
}

std::unique_ptr<ZanContextMenuWidget::Node> ZanContextMenuWidget::BuildNode(
    ui::MenuModel* model,
    base::ListValue* out,
    size_t depth) {
  auto node = std::make_unique<Node>();
  node->model = model->AsWeakPtr();
  const float scale = display::Screen::Get()
                          ->GetDisplayNearestPoint(anchor_)
                          .device_scale_factor();

  std::vector<std::pair<size_t, PageMenuRowKind>> visible;
  std::vector<PageMenuRowKind> kinds;
  for (size_t i = 0; i < model->GetItemCount(); ++i) {
    // Google-only items arrive invisible (zan_context_menu_filter in Show()).
    if (!model->IsVisibleAt(i)) {
      continue;
    }
    static_assert(ui::MenuModel::TYPE_BUTTON_ITEM == 4 &&
                  ui::MenuModel::TYPE_TITLE == 8);
    const std::optional<PageMenuRowKind> kind =
        PageMenuRowKindForItemType(model->GetTypeAt(i));
    if (!kind) {
      continue;
    }
    visible.emplace_back(i, *kind);
    kinds.push_back(*kind);
  }

  const std::vector<bool> keep = KeepAfterSeparatorCollapse(kinds);
  for (size_t c = 0; c < visible.size(); ++c) {
    if (!keep[c]) {
      continue;
    }
    const auto [i, kind] = visible[c];
    Node::Row row;
    row.kind = kind;
    row.model_index = i;
    row.id = model->GetCommandIdAt(i);
    row.enabled = kind != PageMenuRowKind::kSeparator && model->IsEnabledAt(i);
    base::DictValue item;
    item.Set("type", PageMenuRowKindName(kind));
    item.Set("id", row.id);
    if (kind != PageMenuRowKind::kSeparator) {
      const std::u16string label = StripMenuMnemonics(model->GetLabelAt(i));
      ui::Accelerator accelerator;
      const std::u16string accel = model->GetAcceleratorAt(i, &accelerator)
                                       ? accelerator.GetShortcutText()
                                       : std::u16string();
      const bool checkable =
          kind == PageMenuRowKind::kCheck || kind == PageMenuRowKind::kRadio;
      const std::string icon = IconFor(*model, i, scale);
      item.Set("label", label);
      item.Set("accel", accel);
      item.Set("enabled", row.enabled);
      item.Set("checked", checkable && model->IsItemCheckedAt(i));
      item.Set("icon", icon);
      node->max_label = std::max(node->max_label, label.size());
      node->max_accel = std::max(node->max_accel, accel.size());
      node->icons = node->icons || checkable || !icon.empty();
      if (kind == PageMenuRowKind::kSubmenu) {
        node->submenus = true;
        base::ListValue sub_items;
        if (ui::MenuModel* sub = model->GetSubmenuModelAt(i);
            sub && depth + 1 < kMaxDepth) {
          row.sub = BuildNode(sub, &sub_items, depth + 1);
        }
        item.Set("items", std::move(sub_items));
      }
    }
    node->kinds.push_back(kind);
    node->rows.push_back(std::move(row));
    out->Append(std::move(item));
  }
  return node;
}

void ZanContextMenuWidget::BuildSnapshotItems() {
  base::ListValue items;
  root_ = BuildNode(model_, &items, 0);
  if (epoch_ == 0 || items != items_) {
    items_ = std::move(items);
    epoch_ = NextProcessMenuEpoch();
  }
}

const ZanContextMenuWidget::Node* ZanContextMenuWidget::NodeAtLevel(
    size_t level) const {
  return root_ ? PageMenuLevelNode(*root_, path_, level) : nullptr;
}

gfx::Rect ZanContextMenuWidget::EstimateInitialRootBounds() const {
  std::vector<PageMenuRowKind> raw_kinds;
  std::vector<size_t> visible_indices;
  if (model_) {
    for (size_t i = 0; i < model_->GetItemCount(); ++i) {
      if (!model_->IsVisibleAt(i)) {
        continue;
      }
      const std::optional<PageMenuRowKind> kind =
          PageMenuRowKindForItemType(model_->GetTypeAt(i));
      if (!kind) {
        continue;
      }
      visible_indices.push_back(i);
      raw_kinds.push_back(*kind);
    }
  }
  const std::vector<bool> keep = KeepAfterSeparatorCollapse(raw_kinds);
  std::vector<PageMenuRowKind> kinds;
  size_t max_label = 0;
  size_t max_accel = 0;
  bool icons = false;
  bool submenus = false;
  for (size_t c = 0; c < visible_indices.size(); ++c) {
    if (!keep[c]) {
      continue;
    }
    const size_t i = visible_indices[c];
    const PageMenuRowKind kind = raw_kinds[c];
    kinds.push_back(kind);
    if (kind == PageMenuRowKind::kSeparator) {
      continue;
    }
    const std::u16string label = StripMenuMnemonics(model_->GetLabelAt(i));
    max_label = std::max(max_label, label.size());
    ui::Accelerator accelerator;
    if (model_->GetAcceleratorAt(i, &accelerator)) {
      max_accel = std::max(max_accel, accelerator.GetShortcutText().size());
    }
    if (kind == PageMenuRowKind::kCheck || kind == PageMenuRowKind::kRadio ||
        !GlyphForContextMenuCommand(model_->GetCommandIdAt(i)).empty() ||
        model_->GetIconAt(i).IsImage()) {
      icons = true;
    }
    if (kind == PageMenuRowKind::kSubmenu) {
      submenus = true;
    }
  }
  const double est_w = EstimatePageMenuWidth(max_label, max_accel, icons,
                                             submenus);
  const double est_h =
      kinds.empty()
          ? 2.0 * (kPageMenuShadowPad + kPageMenuCardPad) + 4.0 * kPageMenuRowH
          : EstimatePageMenuHeight(kinds);
  const PageMenuRect work = ToPageRect(
      display::Screen::Get()->GetDisplayNearestPoint(anchor_).work_area());
  const PageMenuRect r = PlaceRootPageMenu(
      anchor_.x(), anchor_.y(), std::min(est_w, work.w), std::min(est_h, work.h),
      work);
  return gfx::ToEnclosingRect(gfx::RectF(r.x, r.y, r.w, r.h));
}

gfx::Rect ZanContextMenuWidget::EstimateLevelBounds(size_t k,
                                                    double* width_out,
                                                    double* height_out) const {
  const Node* node = NodeAtLevel(k);
  if (!node) {
    return gfx::Rect(anchor_, gfx::Size(1, 1));
  }
  const double est_w = EstimatePageMenuWidth(node->max_label, node->max_accel,
                                             node->icons, node->submenus);
  const double est_h = EstimatePageMenuHeight(node->kinds);
  if (width_out) {
    *width_out = est_w;
  }
  if (height_out) {
    *height_out = est_h;
  }
  const PageMenuRect work = ToPageRect(
      display::Screen::Get()->GetDisplayNearestPoint(anchor_).work_area());
  const double w = std::min(est_w, work.w);
  const double h = std::min(est_h, work.h);
  PageMenuRect r;
  if (k == 0) {
    r = PlaceRootPageMenu(anchor_.x(), anchor_.y(), w, h, work);
  } else {
    if (k - 1 >= levels_.size()) {
      return gfx::Rect(anchor_, gfx::Size(1, 1));
    }
    const Level& parent = *levels_[k - 1];
    const Node* parent_node = NodeAtLevel(k - 1);
    const int lit = k - 1 < path_.size() ? path_[k - 1] : -1;
    if (!parent.widget || !parent_node || lit < 0) {
      return gfx::Rect(anchor_, gfx::Size(1, 1));
    }
    PageMenuRect row = parent.row;
    if (parent.lit_row != lit || row.h <= 0) {
      const double inset = kPageMenuShadowPad + kPageMenuCardPad;
      row = {inset, PageMenuRowTop(parent_node->kinds, static_cast<size_t>(lit)),
             parent.w - 2.0 * inset, kPageMenuRowH};
    }
    r = PlaceSubPageMenu(
        ToPageRect(parent.widget->GetWindowBoundsInScreen()), row, w, h, work);
  }
  return gfx::ToEnclosingRect(gfx::RectF(r.x, r.y, r.w, r.h));
}

std::unique_ptr<ZanContextMenuWidget::Level> ZanContextMenuWidget::CreateLevel(
    size_t /*level*/,
    const gfx::Rect& initial_bounds) {
  ZanInvarLoader* loader = LoaderForContextMenu();
  if (!parent_ || !IsInvarUiEnabled() || !loader || !loader->EnsureLoaded() ||
      !loader->is_loaded()) {
    return nullptr;
  }
  if (!levels_.empty() && levels_[0]->loader != loader) {
    return nullptr;
  }
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      &ZanContextMenuWidget::OnInvokeThunk,
      /*set_drag_rects=*/nullptr,
      /*on_unhandled_key=*/nullptr,
  };
  auto lv = std::make_unique<Level>();
  lv->owner = weak_factory_.GetWeakPtr();
  lv->loader = loader;
  lv->is_remote = IsRemoteContextMenuLoader(loader);
  lv->widget = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_MENU);
  params.parent = parent_->GetNativeView();
  params.bounds = initial_bounds.IsEmpty() ? gfx::Rect(anchor_, gfx::Size(1, 1))
                                           : initial_bounds;
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  // WS_EX_NOACTIVATE as the native menu: the page keeps its focus and
  // selection; keys come through the input hooks (StartWatchingInput).
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#if BUILDFLAG(IS_WIN)
  params.dont_show_in_taskbar = true;
#endif
  params.name = "ZanContextMenuWidget";
  lv->widget->Init(std::move(params));
  lv->widget->SetVisibilityChangedAnimationsEnabled(false);
  lv->host =
      lv->widget->SetContentsView(std::make_unique<views::NativeViewHost>());

  auto attach = [&] {
    if (loader->attach_ex()) {
      return loader->attach_ex()(
          kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/1,
          ZAN_INVAR_EMBED_NON_ACTIVATING, &kVtable, lv.get());
    }
    return loader->attach()(kKind, static_cast<uint32_t>(sizeof(kKind) - 1),
                            /*clear_bg=*/1, &kVtable, lv.get());
  };
  lv->surface_id = attach();
  while (lv->surface_id <= 0 &&
         (WarmMenuPool::Get().ReclaimFor(loader) ||
          ZanOverlayWidget::ReclaimHiddenFor(loader) ||
          (!lv->is_remote && ZanToastWidget::ReclaimOneToast()))) {
    lv->surface_id = attach();
  }
  void* nv = lv->native_view();
  if (!nv || !AttachInvarNativeViewPlatform(lv->host, nv,
                                            /*forward_browser_shortcuts=*/false,
                                            lv->key())) {
    DestroyLevel(std::move(lv), nullptr);
    return nullptr;
  }
  lv->attached = true;
#if BUILDFLAG(IS_WIN)
  if (ShouldUsePageMenuLegacyVsyncPump(lv->is_remote)) {
    ZanWinVsyncPump::Get()->RegisterSurface(lv->key(), lv->widget.get());
  }
#endif
  lv->widget->AddObserver(this);
  return lv;
}

// static
void ZanContextMenuWidget::HideLevelForRetire(Level& lv) {
  lv.owner.reset();
#if BUILDFLAG(IS_WIN)
  if (lv.is_remote && lv.surface_id > 0) {
    ParkRemoteLayer(lv.loader, lv.surface_id);
  } else if (ShouldUsePageMenuLegacyVsyncPump(lv.is_remote)) {
    ZanWinVsyncPump::Get()->UnregisterSurface(lv.key());
  }
#endif
  if (lv.widget) {
    lv.widget->Hide();
  }
}

// static
void ZanContextMenuWidget::DestroyLevel(std::unique_ptr<Level> lv,
                                        views::WidgetObserver* observer) {
  if (!lv) {
    return;
  }
  lv->owner.reset();
#if BUILDFLAG(IS_WIN)
  if (ShouldUsePageMenuLegacyVsyncPump(lv->is_remote)) {
    ZanWinVsyncPump::Get()->UnregisterSurface(lv->key());
  }
#endif
  if (lv->widget && observer) {
    lv->widget->RemoveObserver(observer);
  }
  if (lv->attached && lv->host) {
    void* nv = lv->native_view();
#if BUILDFLAG(IS_WIN)
    if (lv->is_remote && lv->surface_id > 0) {
      SyncRemoteLayer(lv->loader, lv->surface_id, nullptr, 0);
    }
#endif
    DetachInvarNativeViewPlatform(lv->host, nv);
    lv->attached = false;
  }
  if (lv->surface_id > 0) {
    if (lv->loader && lv->loader->is_loaded()) {
      lv->loader->detach()(lv->surface_id);
    }
    lv->surface_id = -1;
  }
  lv->loader = nullptr;
  lv->host = nullptr;
  if (lv->widget && !lv->widget->IsClosed()) {
    lv->widget->CloseNow();
  }
}

void ZanContextMenuWidget::DestroyRetiredLevels() {
  std::vector<std::unique_ptr<Level>> retired = std::move(retired_);
  retired_.clear();
  for (auto& lv : retired) {
    DestroyLevel(std::move(lv), this);
  }
}

void ZanContextMenuWidget::SyncOpenLevels() {
  base::WeakPtr<ZanContextMenuWidget> weak_self = weak_factory_.GetWeakPtr();
  const size_t depth =
      std::max<size_t>(1, root_ ? PageMenuOpenDepth(*root_, path_) : 0);
  // Levels from the first whose submenu changed (a sibling opened) close too.
  size_t keep = std::min(depth, shown_models_.size());
  for (size_t k = 1; k < keep; ++k) {
    const Node* node = NodeAtLevel(k);
    if (shown_models_[k].get() != (node ? node->model.get() : nullptr)) {
      keep = k;
    }
  }
  CloseModelsFrom(keep);
  RetireLevelsFrom(keep);
  while (levels_.size() < depth) {
    const size_t k = levels_.size();
    const Node* node = NodeAtLevel(k);
    base::WeakPtr<ui::MenuModel> sub = node ? node->model : nullptr;
    std::unique_ptr<Level> lv;
    if (sub) {
      // A submenu may fill its rows as it shows; build again after.
      shown_models_.push_back(sub);
      sub->MenuWillShow();
      if (!weak_self) {
        return;
      }
      if (!IsOpen()) {
        break;
      }
      BuildSnapshotItems();
      node = NodeAtLevel(k);
      if (node && !node->rows.empty()) {
        double est_w = 0;
        double est_h = 0;
        const gfx::Rect initial_bounds = EstimateLevelBounds(k, &est_w, &est_h);
        lv = CreateLevel(k, initial_bounds);
        if (lv) {
          lv->w = est_w;
          lv->h = est_h;
        }
      }
    }
    if (!lv) {
      // Not mounted: close what showed and keep the path at the mounted depth.
      CloseModelsFrom(k);
      path_.resize(k);
      break;
    }
    levels_.push_back(std::move(lv));
    PlaceLevel(k);
    Push(k);
#if BUILDFLAG(IS_WIN)
    if (levels_[k]->is_remote) {
      PrepareRemoteLayer(levels_[k]->loader, levels_[k]->surface_id,
                         levels_[k]->host, 0);
      if (!weak_self) {
        return;
      }
      if (!IsOpen() || k >= levels_.size()) {
        break;
      }
    }
#endif
    levels_[k]->widget->ShowInactive();
    if (!weak_self) {
      return;
    }
    if (!IsOpen() || k >= levels_.size()) {
      break;
    }
    levels_[k]->widget->LayoutRootViewIfNecessary();
    if (!weak_self) {
      return;
    }
    if (!IsOpen() || k >= levels_.size()) {
      break;
    }
    if (void* nv = levels_[k]->native_view(); nv && levels_[k]->attached) {
      SyncInvarNativeViewBoundsPlatform(levels_[k]->host, nv);
    }
#if BUILDFLAG(IS_WIN)
    if (levels_[k]->is_remote) {
      SyncRemoteLayer(levels_[k]->loader, levels_[k]->surface_id,
                      levels_[k]->host, 0);
    }
#endif
  }
  if (!retired_.empty()) {
    // The closing level may be the surface whose invoke runs right now.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanContextMenuWidget::DestroyRetiredLevels,
                                  weak_factory_.GetWeakPtr()));
  }
}

void ZanContextMenuWidget::RetireLevelsFrom(size_t level) {
  while (levels_.size() > level) {
    HideLevelForRetire(*levels_.back());
    retired_.push_back(std::move(levels_.back()));
    levels_.pop_back();
  }
}

void ZanContextMenuWidget::CloseModelsFrom(size_t level) {
  while (shown_models_.size() > level) {
    if (base::WeakPtr<ui::MenuModel> m = shown_models_.back()) {
      m->MenuWillClose();
    }
    shown_models_.pop_back();
  }
}

bool ZanContextMenuWidget::PlaceLevel(size_t k) {
  if (k >= levels_.size() || !levels_[k]->widget) {
    return false;
  }
  Level& lv = *levels_[k];
  const Node* node = NodeAtLevel(k);
  if (!node) {
    return false;
  }
  const PageMenuRect work = ToPageRect(
      display::Screen::Get()->GetDisplayNearestPoint(anchor_).work_area());
  if (lv.w <= 0 || lv.h <= 0) {
    lv.w = EstimatePageMenuWidth(node->max_label, node->max_accel, node->icons,
                                 node->submenus);
    lv.h = EstimatePageMenuHeight(node->kinds);
  }
  const double w = std::min(lv.w, work.w);
  const double h = std::min(lv.h, work.h);
  PageMenuPoint anchor{static_cast<double>(anchor_.x()),
                       static_cast<double>(anchor_.y())};
  PageMenuRect r;
  if (k == 0) {
    r = PlaceRootPageMenu(anchor_.x(), anchor_.y(), w, h, work);
  } else {
    const Level& parent = *levels_[k - 1];
    const Node* parent_node = NodeAtLevel(k - 1);
    const int lit = k - 1 < path_.size() ? path_[k - 1] : -1;
    if (!parent.widget || !parent_node || lit < 0) {
      return false;
    }
    PageMenuRect row = parent.row;
    if (parent.lit_row != lit || row.h <= 0) {
      const double inset = kPageMenuShadowPad + kPageMenuCardPad;
      row = {inset, PageMenuRowTop(parent_node->kinds, static_cast<size_t>(lit)),
             parent.w - 2.0 * inset, kPageMenuRowH};
    }
    const PageMenuRect parent_window =
        ToPageRect(parent.widget->GetWindowBoundsInScreen());
    r = PlaceSubPageMenu(parent_window, row, w, h, work);
    anchor = PageMenuSubAnchor(parent_window, row, r);
  }
  const gfx::Rect bounds =
      gfx::ToEnclosingRect(gfx::RectF(r.x, r.y, r.w, r.h));
  const bool bounds_changed = bounds != lv.widget->GetWindowBoundsInScreen();
  if (bounds_changed) {
    lv.widget->SetBounds(bounds);
  }
  const PageMenuPoint pivot = PageMenuPivot(
      anchor.x, anchor.y, ToPageRect(lv.widget->GetWindowBoundsInScreen()));
  const bool pivot_changed = pivot != lv.pivot;
  lv.pivot = pivot;
  lv.widget->LayoutRootViewIfNecessary();
  if (void* nv = lv.native_view(); nv && lv.attached) {
    SyncInvarNativeViewBoundsPlatform(lv.host, nv);
  }
#if BUILDFLAG(IS_WIN)
  if (lv.is_remote && lv.attached && lv.surface_id > 0) {
    SyncRemoteLayer(lv.loader, lv.surface_id, lv.host, 0);
  }
#endif
  return bounds_changed || pivot_changed;
}

bool ZanContextMenuWidget::TryPresentNow(size_t k, bool no_dwm_flush) {
  if (k >= levels_.size() ||
      !ShouldUsePageMenuLegacyPresent(levels_[k]->is_remote)) {
    return false;
  }
  ZanInvarLoader* loader = levels_[k]->loader;
  if (!loader) {
    return false;
  }
  const int32_t surface_id = levels_[k]->surface_id;
  const bool use_ex = loader->present_now_ex() != nullptr;
  const PageMenuPresentDecision decision = DecidePageMenuPresent({
      .loader_ready = loader->is_loaded(),
      .has_present_now = use_ex || loader->present_now() != nullptr,
      .surface_id = surface_id,
      .in_present_now = in_present_now_,
      .widget_open = IsOpen(),
      .bounds_changed = true,
  });
  if (decision != PageMenuPresentDecision::kPresentNow) {
    return false;
  }
  struct ScopedPresentGuard {
    base::WeakPtr<ZanContextMenuWidget> weak;
    bool prev = false;
    ScopedPresentGuard(base::WeakPtr<ZanContextMenuWidget> w)
        : weak(std::move(w)), prev(weak->in_present_now_) {
      weak->in_present_now_ = true;
    }
    ~ScopedPresentGuard() {
      if (weak) {
        weak->in_present_now_ = prev;
      }
    }
  };
  base::WeakPtr<ZanContextMenuWidget> weak_self = weak_factory_.GetWeakPtr();
  ScopedPresentGuard guard(weak_self);
  const uint32_t present_flags =
      ZAN_INVAR_PRESENT_SYNC_PARENT |
      (no_dwm_flush ? ZAN_INVAR_PRESENT_NO_DWM_FLUSH : 0u);
  const bool presented =
      use_ex ? (loader->present_now_ex()(surface_id, present_flags) != 0)
             : (loader->present_now()(surface_id) != 0);
  return weak_self && IsOpen() &&
         !PageMenuNeedsKickAfterPresent(decision, presented);
}

void ZanContextMenuWidget::Push(size_t k) {
  if (k >= levels_.size()) {
    return;
  }
  ZanInvarLoader* loader = levels_[k]->loader;
  if (levels_[k]->surface_id <= 0 || !loader || !loader->is_loaded()) {
    return;
  }
  base::ListValue path;
  for (int p : path_) {
    path.Append(p);
  }
  PageMenuRect sub;
  if (k + 1 < levels_.size() && levels_[k]->widget && levels_[k + 1]->widget) {
    sub = PageMenuSubRect(
        ToPageRect(levels_[k]->widget->GetWindowBoundsInScreen()),
        ToPageRect(levels_[k + 1]->widget->GetWindowBoundsInScreen()));
  }
  base::ListValue sub_rect;
  for (double v : {sub.x, sub.y, sub.w, sub.h}) {
    sub_rect.Append(v);
  }

  base::DictValue menu;
  menu.Set("epoch", epoch_);
  menu.Set("level", static_cast<int>(k));
  menu.Set("pivotX", levels_[k]->pivot.x);
  menu.Set("pivotY", levels_[k]->pivot.y);
  menu.Set("items", items_.Clone());
  menu.Set("path", std::move(path));
  menu.Set("subRect", std::move(sub_rect));
  menu.Set("iconScope", kIconScope);
  if (dark_mode_) {
    menu.Set("darkMode", *dark_mode_);
  }
  base::DictValue root;
  root.Set("pageMenuOnly", true);
  root.Set("menu", std::move(menu));
  std::optional<std::string> encoded = base::WriteJson(root);
  if (!encoded) {
    return;
  }
  loader->push_snapshot()(levels_[k]->surface_id, encoded->data(),
                          static_cast<uint32_t>(encoded->size()));
}

void ZanContextMenuWidget::PushAll() {
  for (size_t k = 0; k < levels_.size(); ++k) {
    Push(k);
  }
}

void ZanContextMenuWidget::KickAll() {
#if BUILDFLAG(IS_WIN)
  for (const auto& lv : levels_) {
    if (ShouldUsePageMenuLegacyVsyncPump(lv->is_remote) && lv->widget &&
        lv->widget->IsVisible()) {
      ZanWinVsyncPump::Get()->Kick(lv->key());
    }
  }
#endif
}

#if BUILDFLAG(IS_WIN)
void ZanContextMenuWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (IsOpen()) {
    Close(std::nullopt, 0, /*teardown_now=*/true);
  }
}
#endif

bool ZanContextMenuWidget::AnyLevelActive() const {
  return std::any_of(levels_.begin(), levels_.end(), [](const auto& lv) {
    return lv->widget && lv->widget->IsActive();
  });
}

void ZanContextMenuWidget::CheckActivation() {
  // Lives while its parent (or, after an Invar SetFocus, a level) is active.
  if (IsOpen() && !(parent_ && parent_->IsActive()) && !AnyLevelActive()) {
    Cancel();
  }
}

void ZanContextMenuWidget::Close(std::optional<std::vector<int>> activate_path,
                                 int event_flags,
                                 bool teardown_now) {
  if (!open_) {
    return;
  }
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
#endif
  open_ = false;
  needs_present_after_measure_ = false;
  pending_place_level_.reset();
  Target target;
  size_t row = 0;
  if (const Node* node =
          activate_path && root_
              ? PageMenuActivationNode(*root_, *activate_path, &row)
              : nullptr) {
    target = {node->model, node->rows[row].model_index, node->rows[row].id,
              event_flags};
  }
  // Every model shown, deepest first (a level destroyed under us included).
  std::vector<base::WeakPtr<ui::MenuModel>> open_models(
      shown_models_.rbegin(), shown_models_.rend());
  shown_models_.clear();
  const bool had_focus = AnyLevelActive();
  StopWatchingInput();
  Observe(nullptr);
  base::WeakPtr<views::Widget> parent;
  views::Widget* raw_parent = std::exchange(parent_, nullptr);
  if (raw_parent) {
    raw_parent->RemoveObserver(this);
    parent = raw_parent->GetWeakPtr();
  }
  // Submenus (levels_[1..]) always retire and destroy; Level 0 parks in the
  // single-slot warm pool unless tearing down now or the parent is gone.
  if (!levels_.empty()) {
    RetireLevelsFrom(1);
    std::unique_ptr<Level> root_level = std::move(levels_[0]);
    levels_.clear();
    if (root_level) {
      root_level->owner.reset();
      if (root_level->widget) {
        root_level->widget->RemoveObserver(this);
      }
      if (teardown_now) {
        DestroyLevel(std::move(root_level), nullptr);
      } else if (raw_parent && !raw_parent->IsClosed()) {
        if (std::unique_ptr<Level> rejected = WarmMenuPool::Get().Park(
                raw_parent, std::move(root_level), /*teardown_now=*/false)) {
          HideLevelForRetire(*rejected);
          retired_.push_back(std::move(rejected));
        }
      } else {
        HideLevelForRetire(*root_level);
        retired_.push_back(std::move(root_level));
      }
    }
  }
  paint_as_active_lock_.reset();
  if (teardown_now) {
    DestroyRetiredLevels();
  } else if (had_focus && parent && !parent->IsClosed() &&
             parent->IsVisible()) {
    parent->Activate();
  }
  // Never run the command (or detach the invoking surface) inside an Invar
  // invoke: the command may tear down this menu's WebContents.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanContextMenuWidget::FinishClose,
                                weak_factory_.GetWeakPtr(),
                                std::move(open_models), std::move(target)));
}

void ZanContextMenuWidget::FinishClose(
    std::vector<base::WeakPtr<ui::MenuModel>> open_models,
    Target target) {
  DestroyRetiredLevels();
  // MenuModelAdapter's order: MenuWillClose (posts MenuClosed), ActivatedAt.
  for (const auto& model : open_models) {
    if (model) {
      model->MenuWillClose();
    }
  }
  // Only the very item chosen, if the model still shows it there.
  if (ui::MenuModel* m = target.model.get();
      m && PageMenuTargetStillValid(*m, target.index, target.command_id)) {
    m->ActivatedAt(target.index, target.event_flags);
  }
}

void ZanContextMenuWidget::OnWidgetActivationChanged(views::Widget* widget,
                                                     bool active) {
  if (IsOpen() && !active) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanContextMenuWidget::CheckActivation,
                                  weak_factory_.GetWeakPtr()));
  }
}

void ZanContextMenuWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                                 const gfx::Rect& new_bounds) {
  if (widget == parent_) {
    Cancel();
  }
}

void ZanContextMenuWidget::OnWidgetVisibilityChanged(views::Widget* widget,
                                                     bool visible) {
  if (widget == parent_ && !visible) {
    Cancel();
  }
}

void ZanContextMenuWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == parent_) {
    Close(std::nullopt, 0, /*teardown_now=*/true);  // Clears `parent_`.
    return;
  }
  // A level window closed under us: its surface now, the Widget after this.
  for (auto* list : {&levels_, &retired_}) {
    for (auto& lv : *list) {
      if (lv->widget.get() != widget) {
        continue;
      }
      widget->RemoveObserver(this);
      base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
          FROM_HERE, std::move(lv->widget));
      DestroyLevel(std::move(lv), nullptr);
      list->erase(std::find(list->begin(), list->end(), nullptr));
      Cancel();
      return;
    }
  }
}

void ZanContextMenuWidget::DidStartNavigation(
    content::NavigationHandle* handle) {
  if (handle->IsInPrimaryMainFrame() && !handle->IsSameDocument()) {
    Cancel();
  }
}

void ZanContextMenuWidget::OnVisibilityChanged(content::Visibility visibility) {
  if (visibility == content::Visibility::HIDDEN) {
    Cancel();
  }
}

void ZanContextMenuWidget::WebContentsDestroyed() {
  Cancel();
}

bool ZanContextMenuWidget::PointerOutside() const {
  // Exclude the transparent shadow padding around each level's card.
  const gfx::Point p = display::Screen::Get()->GetCursorScreenPoint();
  return std::none_of(levels_.begin(), levels_.end(), [&](const auto& lv) {
    return lv->widget &&
           PageMenuPointInCard(ToPageRect(lv->widget->GetWindowBoundsInScreen()),
                               static_cast<double>(p.x()),
                               static_cast<double>(p.y()));
  });
}

void ZanContextMenuWidget::HandleKey(PageMenuKey key, int event_flags) {
  if (!IsOpen() || !root_) {
    return;
  }
  std::vector<int> path = path_;
  if (const PageMenuKeyAct act = PageMenuApplyKey(*root_, path, key);
      act != PageMenuKeyAct::kStay) {
    act == PageMenuKeyAct::kActivate ? Close(path, event_flags, false)
                                     : Cancel();
    return;
  }
  if (path != path_) {
    path_ = std::move(path);
    SyncOpenLevels();
    PushAll();
    KickAll();
  }
}

#if BUILDFLAG(IS_WIN)
namespace {

// Thread-local hooks of the open page menu, as the native MenuController owns
// input without activation: keys go to the menu; a non-right press or wheel
// outside its cards closes it and is eaten (its button-up too), while a right
// press outside closes it and passes through so a new menu can open at once.
struct MenuInputHooks {
  base::WeakPtr<ZanContextMenuWidget> menu;
  HHOOK keyboard = nullptr;
  HHOOK mouse = nullptr;
  UINT eat_up = 0;
  bool cancel_posted = false;
};

MenuInputHooks& Hooks() {
  static base::NoDestructor<MenuInputHooks> hooks;
  return *hooks;
}

void UnhookIfIdle() {
  MenuInputHooks& h = Hooks();
  if (h.menu) {
    return;
  }
  // The mouse hook waits for the eaten press's button-up.
  for (HHOOK* hook : {&h.keyboard, &h.mouse}) {
    if (*hook && (hook == &h.keyboard || !h.eat_up)) {
      ::UnhookWindowsHookEx(*hook);
      *hook = nullptr;
    }
  }
}

std::optional<PageMenuKey> MenuKeyFor(WPARAM vk) {
  static constexpr std::pair<WPARAM, PageMenuKey> kKeys[] = {
      {VK_UP, PageMenuKey::kUp},          {VK_DOWN, PageMenuKey::kDown},
      {VK_LEFT, PageMenuKey::kLeft},      {VK_RIGHT, PageMenuKey::kRight},
      {VK_RETURN, PageMenuKey::kEnter},   {VK_ESCAPE, PageMenuKey::kEscape}};
  for (const auto& [code, key] : kKeys) {
    if (code == vk) {
      return key;
    }
  }
  return std::nullopt;
}

bool IsModifierKey(WPARAM vk) {
  static constexpr WPARAM kModifiers[] = {
      VK_SHIFT,  VK_CONTROL,  VK_MENU,  VK_LSHIFT, VK_RSHIFT, VK_LCONTROL,
      VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN,   VK_RWIN};
  return std::ranges::find(kModifiers, vk) != std::end(kModifiers);
}

int HeldEventFlags() {
  auto down = [](int vk) { return (::GetKeyState(vk) & 0x8000) != 0; };
  return PageMenuModsToEventFlags(
      (down(VK_SHIFT) ? 1 : 0) | (down(VK_CONTROL) ? 2 : 0) |
      (down(VK_MENU) ? 4 : 0) | (down(VK_LWIN) || down(VK_RWIN) ? 8 : 0));
}

// The button-up of a press (0 for anything else).
UINT ButtonUpFor(UINT msg) {
  static constexpr std::pair<UINT, UINT> kPresses[] = {
      {WM_LBUTTONDOWN, WM_LBUTTONUP},     {WM_RBUTTONDOWN, WM_RBUTTONUP},
      {WM_MBUTTONDOWN, WM_MBUTTONUP},     {WM_XBUTTONDOWN, WM_XBUTTONUP},
      {WM_NCLBUTTONDOWN, WM_NCLBUTTONUP}, {WM_NCRBUTTONDOWN, WM_NCRBUTTONUP},
      {WM_NCMBUTTONDOWN, WM_NCMBUTTONUP}};
  for (const auto& [down, up] : kPresses) {
    if (down == msg) {
      return up;
    }
  }
  return 0;
}

// The work runs as a task: never re-enter the menu from inside a hook.
void PostToMenu(base::OnceCallback<void(ZanContextMenuWidget*)> work) {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<ZanContextMenuWidget> menu,
                        base::OnceCallback<void(ZanContextMenuWidget*)> w) {
                       if (menu) {
                         std::move(w).Run(menu.get());
                       }
                     },
                     Hooks().menu, std::move(work)));
}

LRESULT CALLBACK MenuKeyboardHook(int code, WPARAM vk, LPARAM lparam) {
  MenuInputHooks& h = Hooks();
  // Chords other than modifier+Enter pass (Shift+Tab, Ctrl+L, Alt+Tab), as in
  // Pion.
  if (code != HC_ACTION || !h.menu || !h.menu->IsOpen() || h.cancel_posted ||
      !PageMenuHookTakesKey(IsModifierKey(vk), HeldEventFlags() != 0,
                            vk == VK_RETURN)) {
    return ::CallNextHookEx(nullptr, code, vk, lparam);
  }
  const bool down = (HIWORD(lparam) & KF_UP) == 0;
  if (std::optional<PageMenuKey> key = MenuKeyFor(vk); key && down) {
    PostToMenu(base::BindOnce(
        [](PageMenuKey k, int flags, ZanContextMenuWidget* m) {
          m->HandleKey(k, flags);
        },
        *key, HeldEventFlags()));
  }
  return 1;
}

LRESULT CALLBACK MenuMouseHook(int code, WPARAM wparam, LPARAM lparam) {
  MenuInputHooks& h = Hooks();
  const UINT msg = static_cast<UINT>(wparam);
  // A new press once the menu closed: that button-up was let go elsewhere.
  if (code == HC_ACTION && h.eat_up &&
      (msg == h.eat_up || (!h.menu && ButtonUpFor(msg) != 0))) {
    const bool eat = msg == h.eat_up;
    h.eat_up = 0;
    UnhookIfIdle();
    if (eat) {
      return 1;
    }
  }
  if (code == HC_ACTION && h.menu && h.menu->IsOpen() && !h.cancel_posted &&
      h.menu->PointerOutside()) {
    switch (PageMenuOutsideMouseActionForMsg(msg)) {
      case PageMenuOutsideMouseAction::kCancelAndEat:
        h.eat_up = ButtonUpFor(msg);
        h.cancel_posted = true;
        PostToMenu(base::BindOnce([](ZanContextMenuWidget* m) { m->Cancel(); }));
        return 1;
      case PageMenuOutsideMouseAction::kCancelAndPassThrough:
        h.eat_up = 0;
        h.cancel_posted = true;
        PostToMenu(base::BindOnce([](ZanContextMenuWidget* m) { m->Cancel(); }));
        break;
      case PageMenuOutsideMouseAction::kPassThrough:
        break;
    }
  }
  return ::CallNextHookEx(nullptr, code, wparam, lparam);
}

}  // namespace
#endif  // BUILDFLAG(IS_WIN)

void ZanContextMenuWidget::StartWatchingInput() {
#if BUILDFLAG(IS_WIN)
  MenuInputHooks& h = Hooks();
  h.menu = weak_factory_.GetWeakPtr();
  h.eat_up = 0;
  h.cancel_posted = false;
  const DWORD thread = ::GetCurrentThreadId();
  if (!h.keyboard) {
    h.keyboard = ::SetWindowsHookExW(WH_KEYBOARD, &MenuKeyboardHook, nullptr,
                                     thread);
  }
  if (!h.mouse) {
    h.mouse = ::SetWindowsHookExW(WH_MOUSE, &MenuMouseHook, nullptr, thread);
  }
#endif  // Only Windows runs the Invar page menu (macOS keeps its NSMenu).
}

void ZanContextMenuWidget::StopWatchingInput() {
#if BUILDFLAG(IS_WIN)
  MenuInputHooks& h = Hooks();
  if (!h.menu || h.menu.get() == this) {
    h.menu = nullptr;
    h.cancel_posted = false;
    UnhookIfIdle();
  }
#endif
}

}  // namespace zan
