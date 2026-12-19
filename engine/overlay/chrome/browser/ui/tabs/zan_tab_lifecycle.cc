#include "chrome/browser/ui/tabs/zan_tab_lifecycle.h"

#include <algorithm>
#include <utility>

#include "chrome/browser/resource_coordinator/lifecycle_unit_state.mojom.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/performance_controls/memory_saver_utils.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_delegate.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"

namespace zan {

namespace {

int IndexOfTabHandle(const TabStripModel& strip, tabs::TabHandle handle) {
  tabs::TabInterface* tab = handle.Get();
  return tab ? strip.GetIndexOfTab(tab) : TabStripModel::kNoTab;
}

}  // namespace

TabLifecycle::TabLifecycle() = default;
TabLifecycle::~TabLifecycle() = default;

void TabLifecycle::RememberPreview(content::WebContents* preview,
                                   tabs::TabInterface* parent) {
  preview_ = preview->GetWeakPtr();
  preview_parent_ =
      parent ? std::make_optional(parent->GetHandle()) : std::nullopt;
}

content::WebContents* TabLifecycle::LinkSource(const TabStripModel& strip,
                                               content::WebContents* source) const {
  // Promotion keeps the WebContents but makes it a tab in its own right.
  if (!source || source != preview_.get() ||
      strip.GetIndexOfWebContents(source) != TabStripModel::kNoTab) {
    return source;
  }
  return preview_parent_ &&
                 IndexOfTabHandle(strip, *preview_parent_) !=
                     TabStripModel::kNoTab
             ? preview_parent_->Get()->GetContents()
             : nullptr;
}

int TabLifecycle::OpenRelated(const TabStripModel& strip,
                              content::WebContents* source,
                              tabs::TabInterface* child, bool foreground) {
  const auto* browser = strip.delegate()->GetBrowserWindowInterface();
  if (!IsShellEnabled() || !browser ||
      browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      !source || IsEmptyPlaceholderTab(source)) {
    return TabStripModel::kNoTab;
  }
  int index = strip.GetIndexOfWebContents(source);
  if (!strip.ContainsIndex(index)) {
    return TabStripModel::kNoTab;
  }
  auto parent = strip.GetTabAtIndex(index)->GetHandle();
  auto latest = last_related_.find(parent);
  const int previous_index =
      latest != last_related_.end() ? IndexOfTabHandle(strip, latest->second)
                                    : TabStripModel::kNoTab;
  const bool has_previous = previous_index != TabStripModel::kNoTab;
  if (has_previous) {
    index = previous_index;
    owner_.erase(latest->second);
  }
  // A background tab receives an owner only when it starts a related series.
  if (foreground || !has_previous) {
    owner_.insert_or_assign(child->GetHandle(), parent);
  }
  last_related_.insert_or_assign(parent, child->GetHandle());
  // AddTab enforces split and pinned contiguity after this index is supplied.
  return std::max(index + 1, strip.IndexOfFirstNonPinnedTab());
}

void TabLifecycle::OnChange(const TabStripModelChange& change,
                            const TabStripSelectionChange& selection) {
  if (selection.old_tab && selection.old_tab != selection.new_tab) {
    auto old = selection.old_tab->GetHandle();
    // Every previously active candidate has left the foreground. A background
    // insertion also has a creation timestamp but does not count as a visit.
    last_visit_.insert_or_assign(old, ++visit_sequence_);
    owner_.erase(old);
    auto it = last_related_.find(old);
    if (it != last_related_.end() && it->second.Get() != selection.new_tab) {
      owner_.erase(it->second);
    }
    last_related_.clear();
  }
  if (change.type() == TabStripModelChange::kRemoved) {
    for (const auto& removed : change.GetRemove()->contents) {
      const auto handle = removed.tab->GetHandle();
      last_visit_.erase(handle);
      if (preview_parent_ == handle) {
        preview_parent_.reset();
      }
      auto involves_tab = [handle](const auto& pair) {
        return pair.first == handle || pair.second == handle;
      };
      std::erase_if(owner_, involves_tab);
      std::erase_if(last_related_, involves_tab);
    }
  }
}

base::AutoReset<std::vector<tabs::TabHandle>> TabLifecycle::ClosingBatch(
    base::span<content::WebContents* const> contents) {
  std::vector<tabs::TabHandle> handles;
  if (contents.size() > 1) {
    for (auto* tab : contents) {
      handles.push_back(tabs::TabInterface::GetFromContents(tab)->GetHandle());
    }
  }
  return {&closing_, std::move(handles)};
}

std::optional<int> TabLifecycle::AfterClosing(const TabStripModel& strip,
                                              int index) const {
  if (!IsShellEnabled() || strip.count() < 2 || index != strip.active_index()) {
    return std::nullopt;
  }
  auto* closing = strip.GetTabAtIndex(index);
  auto* browser = strip.delegate()->GetBrowserWindowInterface();
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      IsEmptyPlaceholderTab(closing->GetContents())) {
    return std::nullopt;
  }
  auto owner = owner_.find(closing->GetHandle());
  const auto focus = strip.GetFocusedGroup();
  const auto space = WindowSpace(browser);
  auto recency = [this](const tabs::TabInterface* tab) {
    const auto it = last_visit_.find(tab->GetHandle());
    // Chromium's time breaks ties among tabs with no visit in this window,
    // including tabs restored from a previous session.
    return std::pair(it == last_visit_.end() ? uint64_t{0} : it->second,
                     tab->GetLastActiveTime());
  };
  int best = TabStripModel::kNoTab;
  bool best_discarded = false;
  for (int i = 0; i < strip.count(); ++i) {
    auto* tab = strip.GetTabAtIndex(i);
    auto* wc = tab->GetContents();
    if (i == index || IsEmptyPlaceholderTab(wc) || strip.IsTabCollapsed(i) ||
        std::ranges::find(closing_, tab->GetHandle()) != closing_.end() ||
        (focus && !tabs::TabStripModelSelectionState::IsTabValidInFocusedGroup(
                      tab, focus)) ||
        wc->IsBeingDestroyed() ||
        (tab->IsPinned() && wc->GetController().NeedsReload()) ||
        !IsTabInWindowSpace(wc, space)) {
      continue;
    }
    if (owner != owner_.end() && owner->second == tab->GetHandle()) {
      best = i;
      break;
    }
    const bool discarded =
        wc->WasDiscarded() &&
        memory_saver::GetDiscardReason(wc) ==
            mojom::LifecycleUnitDiscardReason::EXTERNAL;
    if (best == TabStripModel::kNoTab || (best_discarded && !discarded) ||
        (best_discarded == discarded &&
         recency(tab) > recency(strip.GetTabAtIndex(best)))) {
      best = i;
      best_discarded = discarded;
    }
  }
  if (best == TabStripModel::kNoTab) {
    return std::nullopt;
  }
  return best > index ? best - 1 : best;
}

std::optional<bool> TabLifecycle::BackWithoutHistory(content::WebContents* contents,
                                                      bool close) {
  if (!IsShellEnabled()) {
    return std::nullopt;
  }
  auto* tab = contents ? tabs::TabInterface::MaybeGetFromContents(contents) : nullptr;
  auto* browser = tab ? tab->GetBrowserWindowInterface() : nullptr;
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return std::nullopt;
  }
  auto* strip = browser->GetTabStripModel();
  if (!strip || strip->GetActiveTab() != tab ||
      IsEmptyPlaceholderTab(contents) || tab->IsPinned() ||
      contents->GetController().CanGoBack()) {
    return false;
  }
  const auto& owners = strip->zan_lifecycle().owner_;
  auto owner = owners.find(tab->GetHandle());
  if (owner == owners.end() ||
      IndexOfTabHandle(*strip, owner->second) == TabStripModel::kNoTab) {
    return false;
  }
  if (close) {
    const int tab_index = strip->GetIndexOfTab(tab);
    if (tab_index != TabStripModel::kNoTab) {
      strip->CloseWebContentsAt(tab_index,
                                TabCloseTypes::CLOSE_USER_GESTURE |
                                    TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    }
  }
  return true;
}

}  // namespace zan
