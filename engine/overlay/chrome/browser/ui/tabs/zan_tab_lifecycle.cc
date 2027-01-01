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
#include "components/tabs/public/split_tab_data.h"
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
  if (!foreground) {
    sibling_group_.insert_or_assign(child->GetHandle(), parent);
  }
  last_related_.insert_or_assign(parent, child->GetHandle());
  // AddTab enforces split and pinned contiguity after this index is supplied.
  return std::max(index + 1, strip.IndexOfFirstNonPinnedTab());
}

void TabLifecycle::OnChange(const TabStripModelChange& change,
                            const TabStripSelectionChange& selection) {
  auto is_removed = [&](tabs::TabHandle handle) {
    if (change.type() != TabStripModelChange::kRemoved) {
      return false;
    }
    for (const auto& removed : change.GetRemove()->contents) {
      if (removed.tab->GetHandle() == handle) {
        return true;
      }
    }
    return false;
  };
  if (selection.old_tab && selection.old_tab != selection.new_tab) {
    const auto old = selection.old_tab->GetHandle();
    const std::optional<tabs::TabHandle> next =
        selection.new_tab ? std::make_optional(selection.new_tab->GetHandle())
                          : std::nullopt;
    auto group_of = [&](tabs::TabHandle h) -> std::optional<tabs::TabHandle> {
      const auto it = sibling_group_.find(h);
      return it != sibling_group_.end() ? std::make_optional(it->second)
                                        : std::nullopt;
    };
    auto stays_in_group = [&](tabs::TabHandle parent) {
      return next.has_value() && (*next == parent || group_of(*next) == parent);
    };
    if (const auto old_parent = group_of(old);
        old_parent && !stays_in_group(*old_parent)) {
      std::erase_if(sibling_group_, [&](const auto& pair) {
        return pair.second == *old_parent;
      });
    }
    if (!stays_in_group(old)) {
      std::erase_if(sibling_group_,
                    [&](const auto& pair) { return pair.second == old; });
    }
    if (is_removed(old)) {
      previous_tab_.reset();
    } else {
      const auto* old_wc = selection.old_tab->GetContents();
      if (old_wc && !IsEmptyPlaceholderTab(old_wc)) {
        previous_tab_ = old;
      } else {
        previous_tab_.reset();
      }
    }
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
      if (previous_tab_ == handle) {
        previous_tab_.reset();
      }
      if (preview_parent_ == handle) {
        preview_parent_.reset();
      }
      auto involves_tab = [handle](const auto& pair) {
        return pair.first == handle || pair.second == handle;
      };
      std::erase_if(owner_, involves_tab);
      std::erase_if(sibling_group_, involves_tab);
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

int TabLifecycle::PreviousTabIndex(const TabStripModel& strip) const {
  if (!IsShellEnabled() || !previous_tab_) {
    return TabStripModel::kNoTab;
  }
  return IndexOfTabHandle(strip, *previous_tab_);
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
  const auto closing_handle = closing->GetHandle();
  const auto focus = strip.GetFocusedGroup();
  const auto space = WindowSpace(browser);
  auto is_eligible = [&](int i, bool allow_external_discarded) {
    if (!strip.ContainsIndex(i) || i == index) {
      return false;
    }
    auto* tab = strip.GetTabAtIndex(i);
    auto* wc = tab->GetContents();
    if (IsEmptyPlaceholderTab(wc) || strip.IsTabCollapsed(i) ||
        std::ranges::find(closing_, tab->GetHandle()) != closing_.end() ||
        (focus && !tabs::TabStripModelSelectionState::IsTabValidInFocusedGroup(
                      tab, focus)) ||
        wc->IsBeingDestroyed() ||
        (tab->IsPinned() && wc->GetController().NeedsReload()) ||
        !IsTabInWindowSpace(wc, space)) {
      return false;
    }
    if (!allow_external_discarded && wc->WasDiscarded() &&
        memory_saver::GetDiscardReason(wc) ==
            mojom::LifecycleUnitDiscardReason::EXTERNAL) {
      return false;
    }
    return true;
  };
  auto select_candidate = [&](bool allow_external_discarded) -> int {
    if (!closing_back_without_history_) {
      if (const auto sib = sibling_group_.find(closing_handle);
          sib != sibling_group_.end()) {
        const auto parent = sib->second;
        for (int i = index + 1; i < strip.count(); ++i) {
          if (!is_eligible(i, allow_external_discarded)) {
            continue;
          }
          const auto it =
              sibling_group_.find(strip.GetTabAtIndex(i)->GetHandle());
          if (it != sibling_group_.end() && it->second == parent) {
            return i;
          }
        }
        for (int i = index - 1; i >= 0; --i) {
          if (!is_eligible(i, allow_external_discarded)) {
            continue;
          }
          const auto it =
              sibling_group_.find(strip.GetTabAtIndex(i)->GetHandle());
          if (it != sibling_group_.end() && it->second == parent) {
            return i;
          }
        }
        const int parent_idx = IndexOfTabHandle(strip, parent);
        if (is_eligible(parent_idx, allow_external_discarded)) {
          return parent_idx;
        }
      }
    }
    if (const auto owner = owner_.find(closing_handle);
        owner != owner_.end()) {
      const int owner_idx = IndexOfTabHandle(strip, owner->second);
      if (is_eligible(owner_idx, allow_external_discarded)) {
        return owner_idx;
      }
    }
    for (int i = index - 1; i >= 0; --i) {
      if (is_eligible(i, allow_external_discarded)) {
        return i;
      }
    }
    for (int i = index + 1; i < strip.count(); ++i) {
      if (is_eligible(i, allow_external_discarded)) {
        return i;
      }
    }
    return TabStripModel::kNoTab;
  };
  int best = select_candidate(/*allow_external_discarded=*/false);
  if (best == TabStripModel::kNoTab) {
    best = select_candidate(/*allow_external_discarded=*/true);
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
      base::AutoReset<bool> closing_back(
          &strip->zan_lifecycle().closing_back_without_history_, true);
      strip->CloseWebContentsAt(tab_index,
                                TabCloseTypes::CLOSE_USER_GESTURE |
                                    TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB);
    }
  }
  return true;
}

bool IsCompanionSplit(const TabStripModel& strip,
                      const split_tabs::SplitTabId& split_id) {
  auto* data = strip.GetSplitData(split_id);
  return data && std::ranges::any_of(
                     data->ListTabs(), [](const tabs::TabInterface* t) {
                       return t && IsTabLivePageCompanion(t->GetContents());
                     });
}

int SessionSelectedIndex(const TabStripModel& strip) {
  const int active = strip.active_index();
  if (active < 0 || active >= strip.count() ||
      !IsTabLivePageCompanion(strip.GetWebContentsAt(active))) {
    return active;
  }
  if (auto split = strip.GetSplitForTab(active)) {
    if (auto* data = strip.GetSplitData(*split)) {
      for (const tabs::TabInterface* t : data->ListTabs()) {
        if (t && !IsTabLivePageCompanion(t->GetContents())) {
          const int peer = strip.GetIndexOfTab(t);
          if (peer != TabStripModel::kNoTab) {
            return peer;
          }
        }
      }
    }
  }
  for (int i = active - 1; i >= 0; --i) {
    if (!IsTabLivePageCompanion(strip.GetWebContentsAt(i))) {
      return i;
    }
  }
  for (int i = active + 1; i < strip.count(); ++i) {
    if (!IsTabLivePageCompanion(strip.GetWebContentsAt(i))) {
      return i;
    }
  }
  return active;
}

}  // namespace zan
