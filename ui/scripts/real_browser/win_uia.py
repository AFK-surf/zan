"""Retry helpers for transient Windows UIA COMError(-2147220991) during virtual-tree rebuilds."""
import _ctypes
import time

TRANSIENT_UIA_HRESULT = -2147220991


def is_transient_uia_error(error, com_error_type=None):
    """An element vanished mid-enumeration: UIA_E_ELEMENTNOTAVAILABLE, or pywinauto's
    find_wrapper looking up the None control_type of an element already gone."""
    com_error = com_error_type if com_error_type is not None else getattr(_ctypes, "COMError", None)
    if com_error is not None and isinstance(error, com_error):
        return error.hresult == TRANSIENT_UIA_HRESULT
    return isinstance(error, KeyError) and error.args == (None,)


def invoke_control(resolve_fn, *, initial=None, sleep=time.sleep, com_error_type=None):
    """Invoke a UIA control, re-resolving and retrying only on transient UIA errors."""
    for attempt in range(3):
        control = initial if (attempt == 0 and initial is not None) else resolve_fn()
        if control is None:
            raise LookupError("Control disappeared before Invoke")
        try:
            control.iface_invoke.Invoke()
            return
        except Exception as error:
            if not is_transient_uia_error(error, com_error_type) or attempt == 2:
                raise
            sleep(.05)


def resolve_center(
    resolve_fn,
    center_fn,
    *,
    initial=None,
    sleep=time.sleep,
    clock=time.monotonic,
    deadline=None,
    com_error_type=None,
    action="input",
):
    """Resolve a control and its click point, respecting an optional deadline."""
    for attempt in range(3):
        if deadline is not None and clock() > deadline:
            raise RuntimeError(f"Timed out waiting to click before {action}")
        try:
            el = initial if (attempt == 0 and initial is not None) else resolve_fn()
            if deadline is not None and clock() > deadline:
                raise RuntimeError(f"Timed out waiting to click before {action}")
            point = center_fn(el)
            if deadline is not None and clock() > deadline:
                raise RuntimeError(f"Timed out waiting to click before {action}")
            return el, point
        except Exception as error:
            if not is_transient_uia_error(error, com_error_type) or attempt == 2:
                raise
            if deadline is not None and clock() >= deadline:
                raise RuntimeError(f"Timed out waiting to click before {action}") from error
            sleep(0.05)


def click_resolved_control(
    resolve_fn,
    center_fn,
    send_click_fn,
    *,
    initial=None,
    sleep=time.sleep,
    clock=time.monotonic,
    deadline=None,
    com_error_type=None,
    action="input",
):
    """Resolve a control's center and inject a click only if still within deadline."""
    el, point = resolve_center(
        resolve_fn,
        center_fn,
        initial=initial,
        sleep=sleep,
        clock=clock,
        deadline=deadline,
        com_error_type=com_error_type,
        action=action,
    )
    if deadline is not None and clock() > deadline:
        raise RuntimeError(f"Timed out waiting to click before {action}")
    send_click_fn(point)
    return el


def focus_control(
    resolve_fn,
    click_fn,
    *,
    initial=None,
    timeout=5.0,
    retry_click_after=0.5,
    sleep=time.sleep,
    clock=time.monotonic,
    com_error_type=None,
    action="text input",
):
    """Click a UIA control and wait until it holds keyboard focus."""
    started = clock()
    deadline = started + timeout
    retry_click_at = started + retry_click_after

    def click_with_retry(candidate_initial):
        attempt_initial = candidate_initial
        while True:
            if clock() > deadline:
                raise RuntimeError(f"Field never took keyboard focus before {action}")
            try:
                return click_fn(attempt_initial, deadline=deadline, clock=clock)
            except Exception as error:
                if not is_transient_uia_error(error, com_error_type):
                    raise
                if clock() >= deadline:
                    raise RuntimeError(f"Field never took keyboard focus before {action}") from error
                sleep(0.025)
                attempt_initial = None

    control = click_with_retry(initial)
    retried_click = False
    while True:
        if clock() > deadline:
            raise RuntimeError(f"Field never took keyboard focus before {action}")
        try:
            if control is None:
                control = resolve_fn()
                if clock() > deadline:
                    raise RuntimeError(f"Field never took keyboard focus before {action}")
            if control is not None and control.element_info.element.CurrentHasKeyboardFocus:
                if clock() > deadline:
                    raise RuntimeError(f"Field never took keyboard focus before {action}")
                return control
        except Exception as error:
            if not is_transient_uia_error(error, com_error_type):
                raise
            if clock() >= deadline:
                raise RuntimeError(f"Field never took keyboard focus before {action}") from error
            sleep(0.025)
            control = None
            continue
        now = clock()
        if now >= deadline:
            raise RuntimeError(f"Field never took keyboard focus before {action}")
        if not retried_click and now >= retry_click_at:
            retried_click = True
            control = click_with_retry(None)
            continue
        sleep(0.025)


def rect_nonempty(rect):
    if rect is None:
        return False
    return rect.right > rect.left and rect.bottom > rect.top


def is_visible_control(is_offscreen, rect, *, require_nonempty_rect=True):
    if is_offscreen:
        return False
    if require_nonempty_rect and not rect_nonempty(rect):
        return False
    return True


def filter_cached_entries(entries, *, require_nonempty_rect=True):
    """Filter (name, control_type, is_offscreen, rect, payload) tuples to visible controls."""
    out = []
    for name, control_type, is_offscreen, rect, payload in entries:
        if not is_visible_control(
            is_offscreen, rect, require_nonempty_rect=require_nonempty_rect
        ):
            continue
        out.append((name or "", control_type, payload))
    return out


def match_specs(spec_list, entries, wrap=None):
    """Group visible (name, control_type, payload) entries into {spec: [wrapped, ...]}."""
    unique_specs = list(dict.fromkeys(spec_list))
    results = {spec: [] for spec in unique_specs}
    by_label = {}
    for spec in unique_specs:
        by_label.setdefault(spec[0], []).append(spec)
    for name, control_type, payload in entries:
        candidates = by_label.get(name)
        if not candidates:
            continue
        matched = [spec for spec in candidates if spec[1] is None or spec[1] == control_type]
        if not matched:
            continue
        item = wrap(payload) if wrap is not None else payload
        for spec in matched:
            results[spec].append(item)
    return results


def filter_settings_entries(roles, entries):
    """Select visible (name, control_type, payload) entries matching {label: role}."""
    return [
        (name, control_type, payload)
        for name, control_type, payload in entries
        if roles.get(name) == control_type
    ]


def filter_tab_button_entries(entries):
    """Select visible (name, payload) entries whose control_type is TabItem or Button."""
    return [
        (name, payload)
        for name, control_type, payload in entries
        if control_type in ("TabItem", "Button")
    ]


def extract_rename_profile_names(entries, prefix="Rename Profile "):
    """Extract profile names from visible Button entries whose label starts with prefix."""
    return [
        name[len(prefix):]
        for name, control_type, _ in entries
        if control_type == "Button" and name.startswith(prefix)
    ]
