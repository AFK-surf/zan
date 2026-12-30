"""Windows input via the native Invar window's UIA controls (its window class is still `mbui`), as in the pixel smoke."""
from ctypes import Structure, Union, c_int32, c_uint32, c_uint64, c_void_p, sizeof, windll
from _ctypes import COMError
import time

windll.user32.SetProcessDpiAwarenessContext(c_void_p(-4))

# Attribute imports from the package keep the mock-host tests' single stubbed pywinauto module working.
from pywinauto import Desktop, ElementNotFoundError, controls, keyboard, mouse, uia_element_info
import win32gui
import win32process

UIAWrapper = controls.uiawrapper.UIAWrapper
UIAElementInfo = uia_element_info.UIAElementInfo
SM_SWAPBUTTON, SM_CXDOUBLECLK, SM_CYDOUBLECLK = 23, 36, 37
INPUT_MOUSE = 0
# (down, up) MOUSEEVENTF_* flags per physical button.
MOUSE_FLAGS = {"left": (0x0002, 0x0004), "right": (0x0008, 0x0010), "middle": (0x0020, 0x0040)}
# UIA_E_ELEMENTNOTAVAILABLE and E_INVALIDARG: the window closed between EnumWindows and wrapping.
CLOSED_WINDOW_HRESULTS = (-2147220991, -2147024809)
ERROR_INVALID_WINDOW_HANDLE = 1400


def _is_invalid_window_handle(error):
    """A window closed between enumeration/focus lookup and a Win32 HWND query."""
    # Avoid importing pywintypes at top level so offline mock-host tests run without pywin32.
    err_type = getattr(win32gui, "error", None)
    if isinstance(err_type, type) and issubclass(err_type, BaseException) and not isinstance(error, err_type):
        return False
    winerror = getattr(error, "winerror", None)
    if winerror is None and getattr(error, "args", ()):
        winerror = error.args[0]
    return winerror == ERROR_INVALID_WINDOW_HANDLE


try:
    from win_uia import (
        click_resolved_control as _click_resolved_control,
        extract_rename_profile_names,
        filter_cached_entries,
        filter_settings_entries,
        filter_tab_button_entries,
        focus_control as _focus_control,
        invoke_control as _invoke_control,
        is_transient_uia_error,
        match_specs,
        resolve_center as _resolve_center_helper,
    )
except ModuleNotFoundError:
    from pathlib import Path as _Path
    import sys as _sys

    _dir = str(_Path(__file__).resolve().parent)
    if _dir not in _sys.path:
        _sys.path.insert(0, _dir)
    from win_uia import (
        click_resolved_control as _click_resolved_control,
        extract_rename_profile_names,
        filter_cached_entries,
        filter_settings_entries,
        filter_tab_button_entries,
        focus_control as _focus_control,
        invoke_control as _invoke_control,
        is_transient_uia_error,
        match_specs,
        resolve_center as _resolve_center_helper,
    )


def _is_transient_uia_error(error):
    return is_transient_uia_error(error, COMError)


def invoke_control(resolve_fn, *, initial=None, sleep=time.sleep):
    return _invoke_control(resolve_fn, initial=initial, sleep=sleep, com_error_type=COMError)


# Win64 ABI layouts (winuser.h): MOUSEINPUT is 32 bytes, INPUT is 40.
class MOUSEINPUT(Structure):
    _fields_ = [("dx", c_int32), ("dy", c_int32), ("mouseData", c_uint32),
                ("dwFlags", c_uint32), ("time", c_uint32), ("dwExtraInfo", c_uint64)]


class _INPUTUNION(Union):
    _fields_ = [("mi", MOUSEINPUT)]


class INPUT(Structure):
    _fields_ = [("type", c_uint32), ("u", _INPUTUNION)]


def mouse_inputs(flags):
    return (INPUT * len(flags))(*(INPUT(INPUT_MOUSE, _INPUTUNION(mi=MOUSEINPUT(dwFlags=f))) for f in flags))


def send_click(user32, point, button, last, clock=time.monotonic, sleep=time.sleep):
    """Click at a screen point; return the new last-click record (time, button, x, y).

    pywinauto's click_input waits out the double-click time after ANY input (a
    key press included) and sleeps 90 ms after every click. Only a click on the
    same button inside the double-click rectangle and time of the previous one
    can turn into a double click, so wait out just that remainder.
    """
    x, y = point
    if last is not None:
        then, last_button, last_x, last_y = last
        window = user32.GetDoubleClickTime() / 1000.0
        elapsed = clock() - then
        if (last_button == button and elapsed < window
                and abs(x - last_x) <= user32.GetSystemMetrics(SM_CXDOUBLECLK)
                and abs(y - last_y) <= user32.GetSystemMetrics(SM_CYDOUBLECLK)):
            sleep(window - elapsed)
    physical = button
    if button in ("left", "right") and user32.GetSystemMetrics(SM_SWAPBUTTON):
        physical = "right" if button == "left" else "left"
    if not user32.SetCursorPos(x, y):
        raise RuntimeError("SetCursorPos failed")
    sleep(0.015)
    down_flag, up_flag = MOUSE_FLAGS[physical]
    if user32.SendInput(1, mouse_inputs((down_flag,)), sizeof(INPUT)) != 1:
        raise RuntimeError("SendInput did not inject the click")
    released = False
    try:
        sleep(0.015)
        if user32.SendInput(1, mouse_inputs((up_flag,)), sizeof(INPUT)) != 1:
            raise RuntimeError("SendInput did not inject the click")
        released = True
    finally:
        if not released:
            try:
                user32.SendInput(1, mouse_inputs((up_flag,)), sizeof(INPUT))
            except Exception:
                pass
    return clock(), button, x, y


def _wrap_hwnd(h):
    try:
        return UIAWrapper(UIAElementInfo(h))
    except ElementNotFoundError:
        return None
    except COMError as error:
        if error.hresult not in CLOSED_WINDOW_HRESULTS:
            raise
        return None


REMOTE_SURFACE_CLASS = "ZanRemoteInputViewWin"
REMOTE_MISS_BACKOFF_S = 0.5
GW_OWNER = 4

# Standard Microsoft UI Automation (UIAutomationClient.h) ABI constants.
TREE_SCOPE_ELEMENT = 1
TREE_SCOPE_CHILDREN = 2
TREE_SCOPE_DESCENDANTS = 4
UIA_BOUNDING_RECTANGLE_PROPERTY_ID = 30001
UIA_CONTROL_TYPE_PROPERTY_ID = 30003
UIA_NAME_PROPERTY_ID = 30005
UIA_CLASS_NAME_PROPERTY_ID = 30012
UIA_IS_OFFSCREEN_PROPERTY_ID = 30022
_UNSET = object()


class _UiaRuntime:
    """Cached native IUIAutomation conditions and CacheRequests for one DesktopInput."""

    def __init__(self, iuia_inst):
        self.iuia = iuia_inst.iuia
        self.known_control_types = dict(getattr(iuia_inst, "known_control_types", None) or {})
        raw_ids = getattr(iuia_inst, "known_control_type_ids", None)
        if raw_ids:
            self.known_control_type_ids = dict(raw_ids)
        else:
            self.known_control_type_ids = {v: k for k, v in self.known_control_types.items()}
        self.true_cond = self.iuia.CreateTrueCondition()
        self.remote_surface_cond = self.iuia.CreatePropertyCondition(
            UIA_CLASS_NAME_PROPERTY_ID, REMOTE_SURFACE_CLASS
        )

        class_req = self.iuia.CreateCacheRequest()
        class_req.AddProperty(UIA_CLASS_NAME_PROPERTY_ID)
        class_req.TreeScope = TREE_SCOPE_ELEMENT
        self.class_name_cache_req = class_req

        ctrl_req = self.iuia.CreateCacheRequest()
        for prop_id in (
            UIA_NAME_PROPERTY_ID,
            UIA_CONTROL_TYPE_PROPERTY_ID,
            UIA_IS_OFFSCREEN_PROPERTY_ID,
            UIA_BOUNDING_RECTANGLE_PROPERTY_ID,
        ):
            ctrl_req.AddProperty(prop_id)
        ctrl_req.TreeScope = TREE_SCOPE_ELEMENT
        self.control_cache_req = ctrl_req


def _load_uia_runtime():
    try:
        from pywinauto import uia_defines
    except ImportError:
        return None
    iuia_cls = getattr(uia_defines, "IUIA", None)
    if iuia_cls is None:
        return None
    try:
        inst = iuia_cls()
    except Exception:
        return None
    if getattr(inst, "iuia", None) is None:
        return None
    return _UiaRuntime(inst)


def _com_element(wrapper):
    info = getattr(wrapper, "element_info", None)
    if info is None:
        return None
    elem = getattr(info, "element", None)
    if elem is None or not callable(getattr(elem, "FindAll", None)):
        return None
    return elem


def _iter_uia_array(arr):
    if arr is None:
        return
    length = arr.Length
    for idx in range(length):
        elem = arr.GetElement(idx)
        if elem is not None:
            yield elem


def _wrap_com_element(elem):
    return UIAWrapper(UIAElementInfo(elem))


def _find_remote_surfaces_via_children(wrapper):
    children_fn = getattr(wrapper, "children", None)
    if not callable(children_fn):
        return []
    try:
        direct_children = children_fn()
    except (COMError, ValueError, KeyError, ElementNotFoundError):
        return []
    found = []
    for child in direct_children:
        try:
            info = getattr(child, "element_info", None)
            if getattr(info, "class_name", None) == "InvarWebViewChild":
                continue
            found.extend(child.descendants(class_name=REMOTE_SURFACE_CLASS))
        except (COMError, ValueError, KeyError, ElementNotFoundError):
            continue
    return found


def _build_or_condition(iuia, conds):
    cond = conds[0]
    for extra in conds[1:]:
        cond = iuia.CreateOrCondition(cond, extra)
    return cond


def _build_spec_condition(rt, label, control_type):
    parts = []
    if label is not None:
        parts.append(rt.iuia.CreatePropertyCondition(UIA_NAME_PROPERTY_ID, label))
    if control_type is not None:
        ct_id = rt.known_control_types.get(control_type)
        if ct_id is None:
            return None
        parts.append(rt.iuia.CreatePropertyCondition(UIA_CONTROL_TYPE_PROPERTY_ID, ct_id))
    if not parts:
        return rt.true_cond
    if len(parts) == 1:
        return parts[0]
    return rt.iuia.CreateAndCondition(parts[0], parts[1])


def _has_window_owner(hwnd):
    get_window = getattr(win32gui, "GetWindow", None)
    if get_window is None:
        return False
    try:
        return bool(get_window(hwnd, GW_OWNER))
    except Exception as error:
        if _is_invalid_window_handle(error):
            return True
        raise


def _remote_surface_runtime_id(surface):
    info = getattr(surface, "element_info", None)
    if info is None:
        return None
    rid = getattr(info, "runtime_id", None)
    if not rid:
        return None
    try:
        return tuple(rid)
    except TypeError:
        return None


class DesktopInput:
    def __init__(self, pid, *, allow_remote=True, require_remote=False, clock=time.monotonic):
        if require_remote and not allow_remote:
            raise ValueError("require_remote cannot be combined with allow_remote=False")
        self.pid = pid
        self.desktop = Desktop(backend="uia")
        self._user32 = windll.user32
        self._last_click = None
        self._allow_remote = allow_remote
        self._require_remote = require_remote
        self._clock = clock
        self._remote_seen = set()
        self._remote_miss_until = {}
        self._uia_rt = _UNSET

    def _uia_runtime(self):
        rt = getattr(self, "_uia_rt", _UNSET)
        if rt is _UNSET:
            rt = _load_uia_runtime()
            self._uia_rt = rt
        return rt

    def _find_remote_surfaces(self, wrapper):
        rt = self._uia_runtime()
        com_elem = _com_element(wrapper) if rt is not None else None
        if rt is not None and com_elem is not None:
            surfaces = []
            try:
                arr = com_elem.FindAll(TREE_SCOPE_DESCENDANTS, rt.remote_surface_cond)
                for elem in _iter_uia_array(arr):
                    try:
                        surfaces.append(_wrap_com_element(elem))
                    except (COMError, ValueError, KeyError, ElementNotFoundError):
                        continue
            except (COMError, ValueError, KeyError, ElementNotFoundError):
                surfaces = []
            if surfaces:
                return surfaces
            # Invar's InvarWebViewChild WM_GETOBJECT provider truncates (or errors on)
            # parent FindAll(TreeScope_Descendants) on Chrome_WidgetWin_1 (reported
            # upstream to AFK-surf/invar); fall back to direct children and skip
            # InvarWebViewChild so BrowserRootView's ZanRemoteInputViewWin is found.
            find_cached = getattr(com_elem, "FindAllBuildCache", None)
            if not callable(find_cached):
                return _find_remote_surfaces_via_children(wrapper)
            try:
                children_arr = find_cached(
                    TREE_SCOPE_CHILDREN, rt.true_cond, rt.class_name_cache_req
                )
            except (COMError, ValueError, KeyError, ElementNotFoundError):
                return _find_remote_surfaces_via_children(wrapper)
            found = []
            try:
                children = list(_iter_uia_array(children_arr))
            except (COMError, ValueError, KeyError, ElementNotFoundError):
                return _find_remote_surfaces_via_children(wrapper)
            for child in children:
                try:
                    if child.CachedClassName == "InvarWebViewChild":
                        continue
                    sub_arr = child.FindAll(TREE_SCOPE_DESCENDANTS, rt.remote_surface_cond)
                    for elem in _iter_uia_array(sub_arr):
                        try:
                            found.append(_wrap_com_element(elem))
                        except (COMError, ValueError, KeyError, ElementNotFoundError):
                            continue
                except (COMError, ValueError, KeyError, ElementNotFoundError):
                    continue
            return found

        surfaces = wrapper.descendants(class_name=REMOTE_SURFACE_CLASS)
        if surfaces:
            return surfaces
        return _find_remote_surfaces_via_children(wrapper)

    def _query_cached_root(self, root, cond, *, require_nonempty_rect=True):
        rt = self._uia_runtime()
        if rt is None:
            return None
        com_elem = _com_element(root)
        if com_elem is None:
            return None
        find_cached = getattr(com_elem, "FindAllBuildCache", None)
        if not callable(find_cached):
            return None
        arr = find_cached(TREE_SCOPE_DESCENDANTS, cond, rt.control_cache_req)
        raw_entries = [
            (
                elem.CachedName or "",
                rt.known_control_type_ids.get(elem.CachedControlType),
                bool(elem.CachedIsOffscreen),
                elem.CachedBoundingRectangle,
                elem,
            )
            for elem in _iter_uia_array(arr)
        ]
        return filter_cached_entries(
            raw_entries, require_nonempty_rect=require_nonempty_rect
        )

    def _find_in_roots(self, roots, *, label=None, control_type=None, require_nonempty_rect=True):
        rt = self._uia_runtime()
        cond = _build_spec_condition(rt, label, control_type) if rt is not None else _UNSET
        if cond is None:
            return []
        results = []
        for root in roots:
            if rt is not None:
                cached = self._query_cached_root(
                    root, cond, require_nonempty_rect=require_nonempty_rect
                )
                if cached is not None:
                    results.extend(_wrap_com_element(elem) for _, _, elem in cached)
                    continue
            kwargs = {}
            if label is not None:
                kwargs["title"] = label
            if control_type is not None and label is None:
                kwargs["control_type"] = control_type
            for el in root.descendants(**kwargs):
                if control_type is not None and el.element_info.control_type != control_type:
                    continue
                if not el.is_visible():
                    continue
                if require_nonempty_rect:
                    rect = el.rectangle()
                    if rect.width() <= 0 or rect.height() <= 0:
                        continue
                results.append(el)
        return results

    @property
    def require_remote(self):
        return self._require_remote

    def _root_entries(self):
        entries = []
        top_windows = []

        def top(hwnd, _):
            try:
                if (win32gui.IsWindowVisible(hwnd)
                        and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid):
                    top_windows.append(hwnd)
            except Exception as error:
                if not _is_invalid_window_handle(error):
                    raise

        win32gui.EnumWindows(top, None)
        miss_until = getattr(self, "_remote_miss_until", None)
        if miss_until is None:
            miss_until = {}
            self._remote_miss_until = miss_until
        remote_seen = getattr(self, "_remote_seen", None)
        if remote_seen is None:
            remote_seen = set()
            self._remote_seen = remote_seen
        allow_remote = getattr(self, "_allow_remote", True)
        clock = getattr(self, "_clock", time.monotonic)
        live_top = set(top_windows)
        for stale in list(miss_until):
            if stale not in live_top:
                del miss_until[stale]
        for stale in list(remote_seen):
            if stale not in live_top:
                remote_seen.discard(stale)

        # Visit owned popup HWNDs before unowned owner windows so an owned
        # popup's ZanRemoteInputViewWin binds to its own top_hwnd rather than
        # being duplicated when walking its owner's UIA subtree, while
        # preserving EnumWindows top-window ordering in the returned list.
        ordered_windows = sorted(top_windows, key=lambda h: not _has_window_owner(h))
        seen_remote_rids = set()
        entries_by_hwnd = {}

        for top_hwnd in ordered_windows:
            handles = []

            def collect(hwnd, _):
                try:
                    if (win32gui.IsWindowVisible(hwnd)
                            and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid):
                        if win32gui.GetClassName(hwnd) == "mbui":
                            handles.append(hwnd)
                except Exception as error:
                    if not _is_invalid_window_handle(error):
                        raise

            try:
                collect(top_hwnd, None)
                win32gui.EnumChildWindows(top_hwnd, collect, None)
            except Exception as error:
                if not _is_invalid_window_handle(error):
                    raise
            require_remote = getattr(self, "_require_remote", False)
            check_remote_with_local = bool(
                allow_remote
                and handles
                and (top_hwnd in remote_seen or (require_remote and not _has_window_owner(top_hwnd)))
            )
            remote_added = []
            if allow_remote and (not handles or check_remote_with_local):
                is_chrome = False
                try:
                    is_chrome = win32gui.GetClassName(top_hwnd) == "Chrome_WidgetWin_1"
                except Exception as error:
                    if not _is_invalid_window_handle(error):
                        raise
                if is_chrome:
                    deadline = miss_until.get(top_hwnd)
                    if top_hwnd in remote_seen or deadline is None or clock() >= deadline or check_remote_with_local:
                        wrapper = _wrap_hwnd(top_hwnd)
                        if wrapper is not None:
                            try:
                                surfaces = self._find_remote_surfaces(wrapper)
                            except (COMError, KeyError, ElementNotFoundError):
                                if top_hwnd in remote_seen:
                                    continue
                                if not handles:
                                    miss_until[top_hwnd] = clock() + REMOTE_MISS_BACKOFF_S
                                surfaces = []
                            if surfaces:
                                for surface in surfaces:
                                    rid = _remote_surface_runtime_id(surface)
                                    if rid is not None:
                                        if rid in seen_remote_rids:
                                            continue
                                        seen_remote_rids.add(rid)
                                    remote_added.append(surface)
                            elif top_hwnd not in remote_seen and not handles:
                                miss_until[top_hwnd] = clock() + REMOTE_MISS_BACKOFF_S

            if remote_added:
                remote_seen.add(top_hwnd)
                miss_until.pop(top_hwnd, None)
                hwnd_entries = [(top_hwnd, surface) for surface in remote_added]
                # Allow coexisting local Invar child surfaces (e.g. drm_container) alongside remote chrome.
                for handle in handles:
                    root = _wrap_hwnd(handle)
                    if root is not None:
                        hwnd_entries.append((top_hwnd, root))
                entries_by_hwnd[top_hwnd] = hwnd_entries
                continue

            if handles:
                if require_remote and not _has_window_owner(top_hwnd):
                    raise RuntimeError(
                        f"Unexpected legacy local Invar host detected "
                        f"(top_hwnd={top_hwnd:#x}, child_hwnd={handles[0]:#x})"
                    )
                miss_until.pop(top_hwnd, None)
                remote_seen.discard(top_hwnd)
                hwnd_entries = []
                for handle in handles:
                    root = _wrap_hwnd(handle)
                    if root is not None:
                        hwnd_entries.append((top_hwnd, root))
                if hwnd_entries:
                    entries_by_hwnd[top_hwnd] = hwnd_entries
                continue

        for top_hwnd in top_windows:
            entries.extend(entries_by_hwnd.get(top_hwnd, ()))
        return entries

    def has_remote_root(self) -> bool:
        return bool(getattr(self, "_remote_seen", None))

    def roots(self):
        return [root for _, root in self._root_entries()]

    def foreground_roots(self, window):
        if not window:
            return []
        return [root for top_hwnd, root in self._root_entries() if top_hwnd == window]

    def focus(self):
        fg = win32gui.GetForegroundWindow()
        try:
            if fg and win32process.GetWindowThreadProcessId(fg)[1] == self.pid:
                return True
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
        handles = []

        def collect(hwnd, _):
            try:
                if (win32gui.IsWindowVisible(hwnd)
                        and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
                        and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1"):
                    handles.append(hwnd)
            except Exception as error:
                if not _is_invalid_window_handle(error):
                    raise

        win32gui.EnumWindows(collect, None)
        if handles:
            try:
                win32gui.SetForegroundWindow(handles[0])
            except Exception:
                pass
        fg = win32gui.GetForegroundWindow()
        try:
            return bool(fg and win32process.GetWindowThreadProcessId(fg)[1] == self.pid)
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
            return False

    def diagnostics(self):
        fg = win32gui.GetForegroundWindow()
        try:
            fg_pid = win32process.GetWindowThreadProcessId(fg)[1] if fg else None
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
            fg_pid = None
        return dict(foreground_pid=fg_pid, own_pid=self.pid,
                    windows=self.window_titles(), labels=self.labels())

    def sidebar_groups(self, window):
        return self._find_in_roots(
            self.foreground_roots(window),
            label="Sidebar",
            control_type="Group",
            require_nonempty_rect=False,
        )

    def sidebar_buttons(self, label):
        window = win32gui.GetForegroundWindow()
        groups = self.sidebar_groups(window)
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in foreground window")
        buttons = self.find(label, within=groups[0], buttons_only=True) if groups else []
        return buttons if win32gui.GetForegroundWindow() == window else []

    def sidebar_tabs(self, label):
        window = win32gui.GetForegroundWindow()
        groups = self.sidebar_groups(window)
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in foreground window")
        tabs = self.find(label, within=groups[0], control_type="TabItem") if groups else []
        return tabs if win32gui.GetForegroundWindow() == window else []

    def sidebar_on_left(self):
        window = win32gui.GetForegroundWindow()
        if not self._is_own_window(window):
            return None
        left, _, right, _ = win32gui.GetWindowRect(window)
        if right <= left:
            return None
        groups = self.sidebar_groups(window)
        if len(groups) != 1 or win32gui.GetForegroundWindow() != window:
            return None
        rect = groups[0].rectangle()
        if rect.right <= rect.left:
            return None
        return (rect.left + rect.right) < (left + right)

    def _is_own_window(self, hwnd):
        if not hwnd:
            return False
        try:
            return win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
            return False

    def focused_address(self):
        for attempt in range(4):
            window = win32gui.GetForegroundWindow()
            if not self._is_own_window(window):
                return None
            try:
                roots = self.foreground_roots(window)
                fields = self._find_in_roots(
                    roots, label="Address Bar", control_type="Edit", require_nonempty_rect=True
                )
                if len(fields) > 1:
                    raise RuntimeError("Ambiguous address field in foreground window")
                if not fields:
                    if roots and attempt < 3:
                        time.sleep(.05)
                        continue
                    return None
                if fields[0].element_info.element.CurrentHasKeyboardFocus:
                    value = self.field_value(fields[0])
                    fg_after = win32gui.GetForegroundWindow()
                    has_focus_after = bool(fields[0].element_info.element.CurrentHasKeyboardFocus)
                    if fg_after == window and has_focus_after:
                        return window, value
                    if fg_after != window and self._is_own_window(fg_after):
                        if attempt < 3:
                            time.sleep(.05)
                            continue
                        return None
                    return None
                return None
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error):
                    raise
                if attempt == 3:
                    return None
                time.sleep(.05)

    def settings_panel(self, roles):
        for attempt in range(3):
            window = win32gui.GetForegroundWindow()
            try:
                panels = self._find_in_roots(
                    self.foreground_roots(window),
                    label="Settings",
                    control_type="Window",
                    require_nonempty_rect=False,
                )
                if len(panels) != 1:
                    return None
                panel = panels[0]
                items = []
                focus = value = None
                rt = self._uia_runtime()
                cached = None
                if rt is not None:
                    role_conds = [
                        cond
                        for label, role in roles.items()
                        if (cond := _build_spec_condition(rt, label, role)) is not None
                    ]
                    if role_conds:
                        cached = self._query_cached_root(
                            panel, _build_or_condition(rt.iuia, role_conds), require_nonempty_rect=True
                        )
                    else:
                        cached = []
                if cached is not None:
                    for label, role, elem in filter_settings_entries(roles, cached):
                        el = _wrap_com_element(elem)
                        items.append((label, el))
                        if role == "Edit":
                            focus = el.element_info.element.CurrentHasKeyboardFocus
                            value = self.field_value(el)
                else:
                    for el in panel.descendants():
                        role = el.element_info.control_type
                        label = el.element_info.name
                        if roles.get(label) != role or not el.is_visible():
                            continue
                        rect = el.rectangle()
                        if rect.width() <= 0 or rect.height() <= 0:
                            continue
                        items.append((label, el))
                        if role == "Edit":
                            focus = el.element_info.element.CurrentHasKeyboardFocus
                            value = self.field_value(el)
                if win32gui.GetForegroundWindow() == window:
                    return window, items, focus, value
                return None
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error):
                    raise
                if attempt == 2:
                    return None
                time.sleep(.05)

    def browser_window_metrics(self):
        """Return (client_width_px, dpi_scale) for the unowned main Chrome_WidgetWin_1 window."""
        hwnd = win32gui.GetForegroundWindow()
        try:
            if not (hwnd and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
                    and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1"
                    and not _has_window_owner(hwnd)):
                hwnd = None
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
            hwnd = None
        if not hwnd:
            handles = []

            def collect(h, _):
                try:
                    if (win32gui.IsWindowVisible(h)
                            and win32process.GetWindowThreadProcessId(h)[1] == self.pid
                            and win32gui.GetClassName(h) == "Chrome_WidgetWin_1"
                            and not _has_window_owner(h)):
                        handles.append(h)
                except Exception as error:
                    if not _is_invalid_window_handle(error):
                        raise

            win32gui.EnumWindows(collect, None)
            hwnd = handles[0] if handles else None
        if not hwnd:
            return None, 1.0
        try:
            _, _, width, _ = win32gui.GetClientRect(hwnd)
        except Exception as error:
            if _is_invalid_window_handle(error):
                return None, 1.0
            raise
        dpi = 96
        get_dpi = getattr(self._user32, "GetDpiForWindow", None)
        if get_dpi is not None:
            try:
                raw_dpi = int(get_dpi(hwnd))
                if raw_dpi > 0:
                    dpi = raw_dpi
            except Exception:
                pass
        return (width if width > 0 else None), dpi / 96.0

    def find_many(self, specs, *, within=None):
        """Find multiple (label, control_type) specs in a single roots() and UIA tree pass."""
        spec_list = list(dict.fromkeys(specs))
        if not spec_list:
            return {}
        by_label = {}
        for spec in spec_list:
            label, _ = spec
            by_label.setdefault(label, []).append(spec)
        rt = self._uia_runtime()
        combined_cond = _UNSET
        if rt is not None:
            conds = [
                cond
                for label, want_type in spec_list
                if (cond := _build_spec_condition(rt, label, want_type)) is not None
            ]
            combined_cond = _build_or_condition(rt.iuia, conds) if conds else None
        for attempt in range(3):
            try:
                roots = self.roots() if within is None else [within]
                results = {spec: [] for spec in spec_list}
                if combined_cond is None:
                    return results
                for root in roots:
                    if rt is not None:
                        cached = self._query_cached_root(
                            root, combined_cond, require_nonempty_rect=True
                        )
                        if cached is not None:
                            matched_root = match_specs(spec_list, cached, wrap=_wrap_com_element)
                            for spec, elems in matched_root.items():
                                results[spec].extend(elems)
                            continue
                    for el in root.descendants():
                        name = el.element_info.name
                        candidates = by_label.get(name)
                        if not candidates:
                            continue
                        ct = el.element_info.control_type
                        matched = [spec for spec in candidates if spec[1] is None or spec[1] == ct]
                        if not matched:
                            continue
                        if not el.is_visible():
                            continue
                        rect = el.rectangle()
                        if rect.width() <= 0 or rect.height() <= 0:
                            continue
                        for spec in matched:
                            results[spec].append(el)
                return results
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error) or attempt == 2:
                    raise
                time.sleep(.05)

    def find(self, label, *, within=None, buttons_only=False, control_type=None):
        # Closing a native menu can invalidate its UIA provider between the
        # enumeration and bounds query. Require a fresh complete enumeration.
        want_type = "Button" if buttons_only else control_type
        for attempt in range(3):
            try:
                roots = self.roots() if within is None else [within]
                return self._find_in_roots(
                    roots, label=label, control_type=want_type, require_nonempty_rect=True
                )
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error) or attempt == 2:
                    raise
                time.sleep(.05)

    def require_own_point(self, point):
        if win32process.GetWindowThreadProcessId(win32gui.WindowFromPoint(point))[1] != self.pid:
            raise RuntimeError("Control is obscured by another process")

    def center(self, el):
        point = el.rectangle().mid_point()
        self.require_own_point((point.x, point.y))
        return point.x, point.y

    def hover(self, el):
        mouse.move(coords=self.center(el))

    def click(self, el, button="left"):
        self._last_click = send_click(self._user32, self.center(el), button, self._last_click)

    def _resolve_center(
        self,
        resolve_fn,
        *,
        initial=None,
        sleep=time.sleep,
        deadline=None,
        clock=time.monotonic,
        action="input",
    ):
        return _resolve_center_helper(
            resolve_fn,
            self.center,
            initial=initial,
            sleep=sleep,
            clock=clock,
            deadline=deadline,
            com_error_type=COMError,
            action=action,
        )

    def click_resolved(
        self,
        resolve_fn,
        *,
        initial=None,
        button="left",
        sleep=time.sleep,
        deadline=None,
        clock=time.monotonic,
        action="input",
    ):
        def dispatch(point):
            self._last_click = send_click(self._user32, point, button, self._last_click)

        return _click_resolved_control(
            resolve_fn,
            self.center,
            dispatch,
            initial=initial,
            sleep=sleep,
            clock=clock,
            deadline=deadline,
            com_error_type=COMError,
            action=action,
        )

    pointer_click = click

    @staticmethod
    def row_point(el, height_fraction=.5):
        rect = el.rectangle()
        return int(rect.left + rect.width() * .4), int(rect.top + rect.height() * height_fraction)

    def drag(self, start, end):
        self.require_own_point(start)
        self.require_own_point(end)
        mouse.press(coords=start)
        try:
            for i in range(1, 9):
                time.sleep(.025)
                mouse.move(coords=tuple(round(a + (b - a) * i / 8) for a, b in zip(start, end)))
        finally:
            mouse.release(coords=end)

    def context_menu(self, el):
        self.click(el, button="right")

    right_click = context_menu

    def context_menu_at(self, position):
        self.require_own_point(position)
        self._last_click = send_click(self._user32, position, "right", self._last_click)

    def views_address_visible(self):
        # Older hosts (and GPU fallback windows) expose the Views omnibox in the Chromium window.
        handles = []

        def collect(hwnd, _):
            try:
                if (win32gui.IsWindowVisible(hwnd)
                        and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
                        and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1"):
                    handles.append(hwnd)
            except Exception as error:
                if not _is_invalid_window_handle(error):
                    raise

        win32gui.EnumWindows(collect, None)
        for window in filter(None, map(_wrap_hwnd, handles)):
            for field in self._find_in_roots(
                [window],
                label="Address and search bar",
                control_type="Edit",
                require_nonempty_rect=True,
            ):
                center = field.rectangle().mid_point()
                hit = self.desktop.from_point(center.x, center.y)
                while hit is not None and hit.process_id() == self.pid:
                    if hit == field:
                        return True
                    hit = hit.parent()
        return False

    def native_address_visible(self):
        # find scopes the exact title to visible, nonempty controls in Zan's Invar windows.
        if any(el.element_info.control_type == "ToolBar" for el in self.find("Top Address Toolbar")):
            return True
        return self.views_address_visible()

    def fullscreen_focus(self):
        hwnd = win32gui.GetForegroundWindow()
        try:
            return bool(hwnd and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
                        and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1")
        except Exception as error:
            if not _is_invalid_window_handle(error):
                raise
            return False

    def fullscreen_settings(self, browser, until):
        until("foreground fullscreen browser window", self.fullscreen_focus, browser.proc)
        hwnd = win32gui.GetForegroundWindow()
        _, _, width, height = win32gui.GetClientRect(hwnd)
        for x in (width // 2, 1):
            point = win32gui.ClientToScreen(hwnd, (x, height // 2))
            self.require_focus()
            if win32process.GetWindowThreadProcessId(win32gui.WindowFromPoint(point))[1] != self.pid:
                raise RuntimeError("Fullscreen sidebar trigger is obscured")
            mouse.move(coords=point)
        browser.open_settings()

    def fullscreen(self):
        self.shortcut("{F11}")

    def require_focus(self):
        if win32process.GetWindowThreadProcessId(win32gui.GetForegroundWindow())[1] != self.pid:
            raise RuntimeError("Zan must own keyboard focus")

    def shortcut(self, combo):
        self.require_focus()
        # pywinauto defaults to 50 ms per key (62.5 ms on a 15.6 ms tick) and a
        # NumLock round trip; SendInput already delivers keys in order.
        keyboard.send_keys(combo, pause=0, turn_off_numlock=False, vk_packet=False)

    def window_titles(self):
        titles = []

        def collect(hwnd, _):
            try:
                if win32gui.IsWindowVisible(hwnd) and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid:
                    titles.append(win32gui.GetWindowText(hwnd))
            except Exception as error:
                if not _is_invalid_window_handle(error):
                    raise

        win32gui.EnumWindows(collect, None)
        return titles

    def open_site_controls(self, until, proc, *, clock=time.monotonic, retry_after=1.0):
        # Closing a page or menu can lag focus or push a tab-switch snapshot that
        # dismisses Site Controls. Confirm the panel is open and retry if dismissed.
        last = dict(focused=False, hovered=False, invokes=0,
                    site_controls=[], dismiss_seen=False, dialog_seen=False)
        last_invoke = None

        def advance():
            nonlocal last_invoke
            try:
                dismiss = self.find("Dismiss Site Controls", buttons_only=True)
                dialog = self.find("Site Controls", control_type="Window")
                last["dismiss_seen"] = bool(dismiss)
                last["dialog_seen"] = bool(dialog)
                if dismiss and dialog:
                    return True
                focused = self.focus()
                last["focused"] = focused
                if not focused:
                    return None
                controls = self.sidebar_buttons("Site Controls")
                if not last["hovered"] or not controls:
                    addresses = self.sidebar_buttons("Address Bar")
                    if len(addresses) == 1:
                        self.hover(addresses[0])
                        last["hovered"] = True
                        controls = self.sidebar_buttons("Site Controls")
                enabled = [bool(el.element_info.element.CurrentIsEnabled) for el in controls]
                last["site_controls"] = enabled
                if len(controls) > 1:
                    raise RuntimeError("Ambiguous native extension button Site Controls")
                if len(controls) == 1 and enabled[0]:
                    now = clock()
                    if last_invoke is None or now - last_invoke >= retry_after:
                        controls[0].iface_invoke.Invoke()
                        last["invokes"] += 1
                        last_invoke = now
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error):
                    raise
            return None

        try:
            return until("focused sidebar and open Site Controls panel", advance, proc)
        except Exception:
            print("Site Controls open failed:", last, self.diagnostics(), flush=True)
            raise

    def tab_buttons(self):
        rt = self._uia_runtime()
        tab_cond = _UNSET
        if rt is not None:
            conds = [
                cond
                for ct in ("TabItem", "Button")
                if (cond := _build_spec_condition(rt, None, ct)) is not None
            ]
            tab_cond = _build_or_condition(rt.iuia, conds) if conds else None
        for attempt in range(3):
            try:
                rows = []
                if tab_cond is None:
                    return rows
                for group in self.find("Tabs"):
                    if rt is not None:
                        cached = self._query_cached_root(
                            group, tab_cond, require_nonempty_rect=True
                        )
                        if cached is not None:
                            for name, elem in filter_tab_button_entries(cached):
                                rows.append((name, _wrap_com_element(elem)))
                            continue
                    for el in group.descendants():
                        if el.element_info.control_type not in ("TabItem", "Button"):
                            continue
                        if not el.is_visible():
                            continue
                        rect = el.rectangle()
                        if rect.width() > 0 and rect.height() > 0:
                            rows.append((el.window_text(), el))
                return rows
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error) or attempt == 2:
                    raise
                time.sleep(.05)

    def quit_browser(self):
        self.shortcut("%{F4}")

    def text(self, value):
        self.shortcut("^a")
        self.require_focus()
        # Text input must preserve case. The virtual-key path maps a and A to
        # the same VK without pressing Shift. Keep shortcuts on virtual keys.
        keyboard.send_keys(value, pause=0, turn_off_numlock=False, vk_packet=True, with_spaces=True)

    @staticmethod
    def field_value(el):
        return el.iface_value.CurrentValue

    def labels(self):
        return [el.window_text() for root in self.roots() for el in root.descendants()
                if el.is_visible() and el.window_text()]

    def rename_profile_names(self):
        prefix = "Rename Profile "
        rt = self._uia_runtime()
        btn_cond = _build_spec_condition(rt, None, "Button") if rt is not None else _UNSET
        for attempt in range(3):
            try:
                if btn_cond is None:
                    return []
                names = []
                for root in self.roots():
                    if rt is not None:
                        cached = self._query_cached_root(
                            root, btn_cond, require_nonempty_rect=False
                        )
                        if cached is not None:
                            names.extend(extract_rename_profile_names(cached, prefix=prefix))
                            continue
                    names.extend(
                        el.window_text()[len(prefix):]
                        for el in root.descendants(control_type="Button")
                        if el.is_visible() and el.window_text().startswith(prefix)
                    )
                return names
            except (COMError, KeyError) as error:
                if attempt == 2 or not _is_transient_uia_error(error):
                    raise

    def fill(self, el, value, *, timeout=5.0, sleep=time.sleep, clock=time.monotonic):
        _focus_control(
            lambda: el,
            lambda _initial=None, *, deadline=None, clock=clock: self.click_resolved(
                lambda: el,
                initial=el,
                sleep=sleep,
                deadline=deadline,
                clock=clock,
                action="text input",
            ),
            initial=el,
            timeout=timeout,
            sleep=sleep,
            clock=clock,
            com_error_type=COMError,
            action="text input",
        )
        self.text(value)

    def fill_resolved(
        self,
        resolve_fn,
        value,
        *,
        initial=None,
        timeout=5.0,
        sleep=time.sleep,
        clock=time.monotonic,
    ):
        _focus_control(
            resolve_fn,
            lambda candidate_el=None, *, deadline=None, clock=clock: self.click_resolved(
                resolve_fn,
                initial=candidate_el,
                sleep=sleep,
                deadline=deadline,
                clock=clock,
                action="text input",
            ),
            initial=initial,
            timeout=timeout,
            sleep=sleep,
            clock=clock,
            com_error_type=COMError,
            action="text input",
        )
        self.text(value)

    def tab(self):
        self.shortcut("{TAB}")

    def enter(self, control, timeout=5.0):
        # Enter goes to whatever holds the keyboard focus: the field first, or Enter is lost or sent elsewhere.
        if not control.element_info.element.CurrentHasKeyboardFocus:
            self.click(control)
            deadline = time.monotonic() + timeout
            while not control.element_info.element.CurrentHasKeyboardFocus:
                if time.monotonic() > deadline:
                    raise RuntimeError("Field never took keyboard focus before Enter")
                time.sleep(.025)
        self.shortcut("{ENTER}")

    def enter_resolved(self, resolve_fn, *, initial=None, timeout=5.0, sleep=time.sleep):
        # Resolve focus state and click coordinates before injecting any input.
        for attempt in range(3):
            control = initial if (attempt == 0 and initial is not None) else resolve_fn()
            try:
                has_focus = bool(control.element_info.element.CurrentHasKeyboardFocus)
                point = None if has_focus else self.center(control)
                break
            except (COMError, KeyError) as error:
                if not _is_transient_uia_error(error) or attempt == 2:
                    raise
                sleep(.05)
        if not has_focus:
            self._last_click = send_click(self._user32, point, "left", self._last_click)
            deadline = time.monotonic() + timeout
            while True:
                try:
                    if control.element_info.element.CurrentHasKeyboardFocus:
                        break
                except (COMError, KeyError) as error:
                    if not _is_transient_uia_error(error):
                        raise
                    if time.monotonic() > deadline:
                        raise RuntimeError("Field never took keyboard focus before Enter") from error
                    sleep(.025)
                    control = resolve_fn()
                    continue
                if time.monotonic() > deadline:
                    raise RuntimeError("Field never took keyboard focus before Enter")
                sleep(.025)
        self.shortcut("{ENTER}")


if __name__ == "__main__":
    import json
    import sys

    desktop = DesktopInput(int(sys.argv[1]))
    tab_title = sys.argv[2]
    # Scope navigation to the native surface that owns the expected tab. Its
    # window caption can lag the row and a renderer document may repeat it.
    roots = [root for root in desktop.roots()
             if not tab_title or root.descendants(title=tab_title)]
    if tab_title and len(roots) > 1:
        sys.exit(6)
    if len(sys.argv) == 4:
        button, = [el for root in roots for el in root.descendants(title=sys.argv[3], control_type="Button")
                   if el.is_visible()]
        desktop.click(button)
    else:
        print(json.dumps([el.window_text() for root in roots for el in root.descendants()
                          if el.is_visible() and el.window_text()]))
