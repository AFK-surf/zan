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

#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif

namespace zan {

namespace {

constexpr char kKind[] = "context_menu";
// Site-icon cache scope of the rows' `img:` bitmaps (extension icons).
constexpr char kIconScope[] = "ctxmenu";
constexpr size_t kMaxDepth = 8;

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
    ZanInvarLoader* loader = ZanInvarLoader::Get();
    return surface_id > 0 && loader->is_loaded()
               ? loader->native_view()(surface_id)
               : nullptr;
  }

  std::unique_ptr<views::Widget> widget;
  raw_ptr<views::NativeViewHost> host = nullptr;
  int32_t surface_id = -1;
  bool attached = false;
  double w = 0;  // Window size wanted, shadow room included.
  double h = 0;
  int lit_row = -1;  // Lit row and its rect in this window (`pageMenuRow`).
  PageMenuRect row;
};

ZanContextMenuWidget::ZanContextMenuWidget(ui::SimpleMenuModel* model)
    : model_(model) {}

ZanContextMenuWidget::~ZanContextMenuWidget() {
  StopWatchingInput();
  if (parent_) {  // Only while open: Close() clears it.
    parent_->RemoveObserver(this);
  }
  for (auto& level : levels_) {
    DestroyLevel(std::move(level));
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
  static_cast<ZanContextMenuWidget*>(host_ctx)->HandleInvoke(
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
  parent_ = parent;
  anchor_ = screen_point;
  std::unique_ptr<Level> root = CreateLevel(0);
  if (!root) {
    parent_ = nullptr;
    return false;
  }
  levels_.push_back(std::move(root));
  shown_ = open_ = true;
  shown_models_.push_back(model_->AsWeakPtr());

  // As MenuModelAdapter: metrics, SetShowingContextMenu, the shown notice.
  model_->MenuWillShow();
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
  StartWatchingInput();
  if (views::Widget* top = parent_->GetTopLevelWidget()) {
    paint_as_active_lock_ = top->LockPaintAsActive();
  }
  PlaceLevel(0);
  Push(0);
  levels_[0]->widget->ShowInactive();
  KickAll();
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

void ZanContextMenuWidget::PlaceFrom(size_t level) {
  for (size_t k = level; k < levels_.size(); ++k) {
    PlaceLevel(k);
  }
  PushAll();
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
    if (w <= 0 || h <= 0) {
      return;
    }
    levels_[level]->w = w;
    levels_[level]->h = h;
    PlaceFrom(level);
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
    ++epoch_;
  }
}

const ZanContextMenuWidget::Node* ZanContextMenuWidget::NodeAtLevel(
    size_t level) const {
  return root_ ? PageMenuLevelNode(*root_, path_, level) : nullptr;
}

std::unique_ptr<ZanContextMenuWidget::Level> ZanContextMenuWidget::CreateLevel(
    size_t level) {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!parent_ || !IsInvarUiEnabled() || !loader->EnsureLoaded() ||
      !loader->is_loaded()) {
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
  lv->widget = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_MENU);
  params.parent = parent_->GetNativeView();
  params.bounds = gfx::Rect(anchor_, gfx::Size(1, 1));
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
    return loader->attach()(kKind, static_cast<uint32_t>(sizeof(kKind) - 1),
                            /*clear_bg=*/1, &kVtable, this);
  };
  lv->surface_id = attach();
  while (lv->surface_id <= 0 && (ZanOverlayWidget::ReclaimOneHiddenOverlay() ||
                                 ZanToastWidget::ReclaimOneToast())) {
    lv->surface_id = attach();
  }
  void* nv = lv->native_view();
  if (!nv || !AttachInvarNativeViewPlatform(lv->host, nv,
                                            /*forward_browser_shortcuts=*/false,
                                            lv->key())) {
    DestroyLevel(std::move(lv));
    return nullptr;
  }
  lv->attached = true;
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(lv->key(), lv->widget.get());
#endif
  lv->widget->AddObserver(this);
  return lv;
}

void ZanContextMenuWidget::DestroyLevel(std::unique_ptr<Level> lv) {
  if (!lv) {
    return;
  }
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->UnregisterSurface(lv->key());
#endif
  if (lv->widget) {
    lv->widget->RemoveObserver(this);
  }
  if (lv->attached && lv->host) {
    DetachInvarNativeViewPlatform(lv->host, lv->native_view());
    lv->attached = false;
  }
  if (lv->surface_id > 0) {
    if (ZanInvarLoader::Get()->is_loaded()) {
      ZanInvarLoader::Get()->detach()(lv->surface_id);
    }
    lv->surface_id = -1;
  }
  lv->host = nullptr;
  if (lv->widget && !lv->widget->IsClosed()) {
    lv->widget->CloseNow();
  }
}

void ZanContextMenuWidget::DestroyRetiredLevels() {
  std::vector<std::unique_ptr<Level>> retired = std::move(retired_);
  retired_.clear();
  for (auto& lv : retired) {
    DestroyLevel(std::move(lv));
  }
}

void ZanContextMenuWidget::SyncOpenLevels() {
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
      if (!IsOpen()) {
        return;
      }
      BuildSnapshotItems();
      node = NodeAtLevel(k);
      lv = node && !node->rows.empty() ? CreateLevel(k) : nullptr;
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
    levels_[k]->widget->ShowInactive();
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
    if (levels_.back()->widget) {
      levels_.back()->widget->Hide();
    }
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

void ZanContextMenuWidget::PlaceLevel(size_t k) {
  if (k >= levels_.size() || !levels_[k]->widget) {
    return;
  }
  Level& lv = *levels_[k];
  const Node* node = NodeAtLevel(k);
  if (!node) {
    return;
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
  PageMenuRect r;
  if (k == 0) {
    r = PlaceRootPageMenu(anchor_.x(), anchor_.y(), w, h, work);
  } else {
    const Level& parent = *levels_[k - 1];
    const Node* parent_node = NodeAtLevel(k - 1);
    const int lit = k - 1 < path_.size() ? path_[k - 1] : -1;
    if (!parent.widget || !parent_node || lit < 0) {
      return;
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
  const gfx::Rect bounds =
      gfx::ToEnclosingRect(gfx::RectF(r.x, r.y, r.w, r.h));
  if (bounds != lv.widget->GetWindowBoundsInScreen()) {
    lv.widget->SetBounds(bounds);
  }
  if (void* nv = lv.native_view(); nv && lv.attached) {
    SyncInvarNativeViewBoundsPlatform(lv.host, nv);
  }
}

void ZanContextMenuWidget::Push(size_t k) {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (k >= levels_.size() || levels_[k]->surface_id <= 0 ||
      !loader->is_loaded()) {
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
    if (lv->widget && lv->widget->IsVisible()) {
      ZanWinVsyncPump::Get()->Kick(lv->key());
    }
  }
#endif
}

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
  open_ = false;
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
  if (views::Widget* p = std::exchange(parent_, nullptr)) {
    p->RemoveObserver(this);
    parent = p->GetWeakPtr();
  }
  RetireLevelsFrom(0);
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
      DestroyLevel(std::move(lv));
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
