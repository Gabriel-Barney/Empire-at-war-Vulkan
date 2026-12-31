"""Windows desktop adapter for dev.cmd ab. All window coordinates are physical pixels."""

import _winapi
from collections import namedtuple
from contextlib import contextmanager, ExitStack
import ctypes as c
from ctypes import wintypes as w
import struct

import dev_job


Monitor = namedtuple("Monitor", "index name x y width height dpi primary")
Window = namedtuple("Window", "hwnd pid title rect owner", defaults=(0,))

_user = c.WinDLL("user32", use_last_error=True)
_kernel = c.WinDLL("kernel32", use_last_error=True)
_dwm = c.WinDLL("dwmapi")
_shcore = c.WinDLL("shcore")
_user.SetThreadDpiAwarenessContext(w.HANDLE(-4))  # PER_MONITOR_AWARE_V2


def _check(result):
    if not result:
        raise c.WinError(c.get_last_error())
    return result


class _MonitorInfo(c.Structure):
    _fields_ = [("size", w.DWORD), ("bounds", w.RECT), ("work", w.RECT),
                ("flags", w.DWORD), ("name", w.WCHAR * 32)]


def monitors():
    displays = []

    @c.WINFUNCTYPE(w.BOOL, w.HMONITOR, w.HDC, w.LPRECT, w.LPARAM)
    def collect(handle, dc, rect, data):
        info = _MonitorInfo(c.sizeof(_MonitorInfo))
        monitor = w.HMONITOR(handle)
        if not _user.GetMonitorInfoW(monitor, c.byref(info)):
            return False
        dx, dy = w.UINT(), w.UINT()
        _shcore.GetDpiForMonitor(monitor, 0, c.byref(dx), c.byref(dy))  # MDT_EFFECTIVE_DPI
        r = info.bounds
        displays.append((r.left, r.top, info.name, r.right - r.left, r.bottom - r.top, dx.value,
                         bool(info.flags & 1)))
        return True

    _check(_user.EnumDisplayMonitors(None, None, collect, 0))
    return [Monitor(i, name, x, y, width, height, dpi, primary)
            for i, (x, y, name, width, height, dpi, primary) in enumerate(sorted(displays), 1)]


_user.GetWindow.restype = _user.GetForegroundWindow.restype = w.HWND


def windows(include_minimized=False):
    """Return visible windows in front-to-back order, including owned popups."""
    visible = []

    @c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    def collect(hwnd, data):
        h = w.HWND(hwnd)
        if not _user.IsWindowVisible(h):
            return True
        minimized = _user.IsIconic(h)
        if minimized and not include_minimized:
            return True
        cloaked = w.DWORD()
        if not minimized:
            _dwm.DwmGetWindowAttribute(h, 14, c.byref(cloaked), c.sizeof(cloaked))  # DWMWA_CLOAKED
        r = w.RECT()
        if cloaked.value or not _user.GetWindowRect(h, c.byref(r)) or r.right <= r.left or r.bottom <= r.top:
            return True
        pid = w.DWORD()
        _user.GetWindowThreadProcessId(h, c.byref(pid))
        title = c.create_unicode_buffer(512)
        _user.GetWindowTextW(h, title, len(title))
        owner = _user.GetWindow(h, 4) or 0  # GW_OWNER
        visible.append(Window(hwnd, pid.value, title.value, (r.left, r.top, r.right, r.bottom), owner))
        return True

    _check(_user.EnumWindows(collect, 0))
    return visible


def foreground():
    return _user.GetForegroundWindow() or 0


def focus(hwnd):
    return bool(_user.SetForegroundWindow(w.HWND(hwnd)))


def place(hwnd, monitor):
    """Remove the frame and fit the monitor. Return whether a change was needed."""
    h = w.HWND(hwnd)
    if _user.IsIconic(h):
        _user.ShowWindow(h, 9)  # SW_RESTORE
    frame = 0x00C70000  # caption, sizing frame, min/max boxes
    edges = 0x00020201  # dialog frame, client edge, static edge
    style = _user.GetWindowLongW(h, -16)
    extended = _user.GetWindowLongW(h, -20)
    r = w.RECT()
    _check(_user.GetWindowRect(h, c.byref(r)))
    target = monitor.x, monitor.y, monitor.width, monitor.height
    if style & frame or extended & edges:
        _user.SetWindowLongW(h, -16, (style & ~frame) | 0x80000000)  # WS_POPUP
        _user.SetWindowLongW(h, -20, extended & ~edges)
    elif (r.left, r.top, r.right - r.left, r.bottom - r.top) == target:
        return False
    _check(_user.SetWindowPos(h, None, *target, 0x0034))  # NOZORDER | NOACTIVATE | FRAMECHANGED
    return True


def close(hwnd, pid):
    h = w.HWND(hwnd)
    owner = w.DWORD()
    _check(_user.GetWindowThreadProcessId(h, c.byref(owner)))
    if owner.value != pid:
        raise RuntimeError(f"Window no longer belongs to PID {pid}")
    _check(_user.PostMessageW(h, 0x0010, 0, 0))  # WM_CLOSE


def park_cursor(rect):
    left, top, right, bottom = rect
    for display in monitors():
        x, y = display.x + display.width // 2, display.y + display.height // 2
        if not (left <= x < right and top <= y < bottom):
            _check(_user.SetCursorPos(x, y))
            return
    _check(_user.SetCursorPos(left, top))


def processes():
    return {pid: name for pid, (_, name) in dev_job.process_tree().items()}


_QUERY = 0x1000  # PROCESS_QUERY_LIMITED_INFORMATION


@contextmanager
def _process(pid, access=_QUERY):
    handle = _winapi.OpenProcess(access, False, pid)
    try:
        yield handle
    finally:
        _winapi.CloseHandle(handle)


def _identity(handle):
    path = c.create_unicode_buffer(32768)
    length = w.DWORD(len(path))
    _check(_kernel.QueryFullProcessImageNameW(w.HANDLE(handle), 0, path, c.byref(length)))
    created, exited, kernel, user = (c.c_uint64() for _ in range(4))
    _check(_kernel.GetProcessTimes(w.HANDLE(handle), c.byref(created), c.byref(exited),
                                   c.byref(kernel), c.byref(user)))
    return path.value, created.value  # creation FILETIME


def identity(pid):
    try:
        with _process(pid, _QUERY | _winapi.SYNCHRONIZE) as handle:
            if _winapi.WaitForSingleObject(handle, 0) == _winapi.WAIT_OBJECT_0:
                return None  # Windows can retain an exited process until all handles close.
            return _identity(handle)
    except OSError:
        return None


class _UnicodeString(c.Structure):
    _fields_ = [("length", w.USHORT), ("capacity", w.USHORT), ("text", w.LPVOID)]


def command_line(pid):
    """Verify Steam forwarded the requested arguments before accepting a new PID."""
    # ProcessCommandLineInformation returns a UNICODE_STRING and its backing buffer.
    info = c.create_string_buffer(c.sizeof(_UnicodeString) + 65536)
    try:
        with _process(pid) as handle:
            status = c.windll.ntdll.NtQueryInformationProcess(w.HANDLE(handle), 60, info, len(info), None)
    except OSError:
        return None
    if status != 0:
        return None
    value = _UnicodeString.from_buffer(info)
    return c.wstring_at(value.text, value.length // 2) if value.text else None


def command_args(pid):
    line = command_line(pid)
    if not line:
        return None
    shell = c.WinDLL("shell32", use_last_error=True)
    shell.CommandLineToArgvW.restype = c.POINTER(w.LPWSTR)
    argc = c.c_int()
    argv = _check(shell.CommandLineToArgvW(line, c.byref(argc)))
    try:
        return argv[:argc.value]
    finally:
        _kernel.LocalFree(argv)


def terminate(pid, expected_identity):
    # Hold the same handle through validation and termination to exclude PID reuse.
    with _process(pid, _QUERY | 1) as handle:  # PROCESS_TERMINATE
        if not expected_identity or _identity(handle) != expected_identity:
            raise RuntimeError(f"PID {pid} no longer belongs to this session")
        _winapi.TerminateProcess(handle, 1)


def wait_exit(pid, expected_identity, timeout_sec):
    """Wait for a verified process to exit. Return True if it exited or the PID was reused."""
    if not expected_identity:
        return True
    if timeout_sec is None:
        ms = _winapi.INFINITE
    elif timeout_sec <= 0:
        ms = 0
    else:
        ms = max(1, int(timeout_sec * 1000))
    try:
        # Hold one handle across identity check and wait so PID reuse cannot block on another process.
        with _process(pid, _QUERY | _winapi.SYNCHRONIZE) as handle:
            if _identity(handle) != expected_identity:
                return True
            return _winapi.WaitForSingleObject(handle, ms) == _winapi.WAIT_OBJECT_0
    except OSError:
        return True


def launch_retail(exe, args):
    import subprocess

    return subprocess.Popen([exe, *args], cwd=exe.parent, creationflags=subprocess.CREATE_NO_WINDOW).pid


_gdi = c.WinDLL("gdi32", use_last_error=True)
_user.GetDC.restype = _gdi.CreateCompatibleDC.restype = w.HDC
_gdi.CreateDIBSection.restype = w.HBITMAP
_gdi.SelectObject.restype = w.HGDIOBJ


def capture(rect):
    """Copy the visible desktop rectangle to top-down BGRX pixels."""
    left, top, right, bottom = rect
    width, height = right - left, bottom - top
    if width <= 0 or height <= 0:
        raise ValueError(f"Invalid capture rectangle {rect}")
    # BITMAPINFOHEADER with negative height to put the first scanline at the top.
    header = struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
    with ExitStack() as cleanup:
        screen = w.HDC(_check(_user.GetDC(None)))
        cleanup.callback(_user.ReleaseDC, None, screen)
        memory = w.HDC(_check(_gdi.CreateCompatibleDC(screen)))
        cleanup.callback(_gdi.DeleteDC, memory)
        pixels = c.c_void_p()
        bitmap = w.HBITMAP(_check(_gdi.CreateDIBSection(screen, header, 0, c.byref(pixels), None, 0)))
        cleanup.callback(_gdi.DeleteObject, bitmap)
        previous = w.HGDIOBJ(_check(_gdi.SelectObject(memory, bitmap)))
        cleanup.callback(_gdi.SelectObject, memory, previous)
        _check(_gdi.BitBlt(memory, 0, 0, width, height, screen, left, top, 0x40CC0020))  # SRCCOPY | CAPTUREBLT
        _check(_gdi.GdiFlush())
        return c.string_at(pixels, width * height * 4)


def png(rect, pixels):
    """Encode a BGRX capture as an opaque RGB PNG without a third-party dependency."""
    import zlib

    def chunk(name, data):
        crc = zlib.crc32(data, zlib.crc32(name))
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", crc)

    left, top, right, bottom = rect
    width, height = right - left, bottom - top
    if len(pixels) != width * height * 4:
        raise ValueError("Pixel data does not match the capture dimensions")
    stride = width * 3 + 1  # each row starts with PNG filter byte 0
    rgb = bytearray(height * stride)
    for y in range(height):
        row = pixels[y * width * 4:(y + 1) * width * 4]
        start, end = y * stride + 1, (y + 1) * stride
        rgb[start:end:3] = row[2::4]
        rgb[start + 1:end:3] = row[1::4]
        rgb[start + 2:end:3] = row[0::4]
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rgb, level=1)) + chunk(b"IEND", b""))
