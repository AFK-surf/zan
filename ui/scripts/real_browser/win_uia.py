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
