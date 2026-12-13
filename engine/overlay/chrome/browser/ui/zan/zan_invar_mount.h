#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_MOUNT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_MOUNT_H_

#include <optional>

namespace zan {

// Whether a loader surface's native `view` is still mounted where it was put:
// it and `parent` (the hosting widget's own window or view) both alive, and
// `parent` its parent. `hosted` is what the NativeViewHost holds where the
// platform mounts through it (macOS: host->Attach()), which must be this very
// view; Windows mounts by SetParent() alone (the host holds nothing), so
// passes none. `os` answers Alive(v) and ParentOf(v).
template <typename V, typename Os>
bool InvarViewMounted(V view, V parent, std::optional<V> hosted, const Os& os) {
  return view && parent && (!hosted || *hosted == view) && os.Alive(view) &&
         os.Alive(parent) && os.ParentOf(view) == parent;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_MOUNT_H_
