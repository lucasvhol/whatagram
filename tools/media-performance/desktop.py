"""Win32 helpers for the native desktop regression capture."""

import ctypes as c
from ctypes import wintypes as w
import time

from PIL import ImageGrab


USER = c.WinDLL('user32', use_last_error=True)
KERNEL = c.WinDLL('kernel32', use_last_error=True)
USER.SetProcessDpiAwarenessContext(c.c_void_p(-4))
ENUM = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
for name, args, result in [
    ('GetForegroundWindow', [], w.HWND),
    ('SetForegroundWindow', [w.HWND], w.BOOL),
    ('IsWindowVisible', [w.HWND], w.BOOL),
    ('GetWindowRect', [w.HWND, c.POINTER(w.RECT)], w.BOOL),
    ('GetWindowThreadProcessId', [w.HWND, c.POINTER(w.DWORD)], w.DWORD),
    ('EnumWindows', [ENUM, w.LPARAM], w.BOOL),
    ('ShowWindow', [w.HWND, c.c_int], w.BOOL),
    ('SetWindowPos', [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT], w.BOOL),
    ('AttachThreadInput', [w.DWORD, w.DWORD, w.BOOL], w.BOOL),
]:
    function = getattr(USER, name)
    function.argtypes = args
    function.restype = result


def qpc_100ns():
    ticks = c.c_longlong()
    frequency = c.c_longlong()
    KERNEL.QueryPerformanceCounter(c.byref(ticks))
    KERNEL.QueryPerformanceFrequency(c.byref(frequency))
    return ticks.value * 10_000_000 // frequency.value


def bounds(hwnd):
    rect = w.RECT()
    if not USER.GetWindowRect(hwnd, c.byref(rect)):
        raise OSError(c.get_last_error(), 'GetWindowRect failed')
    return rect.left, rect.top, rect.right, rect.bottom


def owner(hwnd):
    pid = w.DWORD()
    USER.GetWindowThreadProcessId(hwnd, c.byref(pid))
    return pid.value


def windows(pid, minimum=(350, 250)):
    found = []

    @ENUM
    def record(hwnd, _):
        if owner(hwnd) == pid and USER.IsWindowVisible(hwnd):
            x, y, right, bottom = bounds(hwnd)
            if right - x >= minimum[0] and bottom - y >= minimum[1]:
                found.append(hwnd)
        return True

    USER.EnumWindows(record, 0)
    return found


def ensure_foreground(pid):
    if owner(USER.GetForegroundWindow()) != pid:
        raise RuntimeError('The expected fixture process does not have focus')


def bring_forward(hwnd):
    USER.ShowWindow(hwnd, 9)  # SW_RESTORE
    current = KERNEL.GetCurrentThreadId()
    other = USER.GetWindowThreadProcessId(USER.GetForegroundWindow(), None)
    attached = other and other != current and USER.AttachThreadInput(current, other, True)
    try:
        if not USER.SetForegroundWindow(hwnd):
            keys(0x12)
            USER.SetForegroundWindow(hwnd)
    finally:
        if attached:
            USER.AttachThreadInput(current, other, False)
    time.sleep(0.2)
    ensure_foreground(owner(hwnd))


def keys(*virtual_keys):
    for key in virtual_keys:
        USER.keybd_event(key, 0, 0, 0)
    for key in reversed(virtual_keys):
        USER.keybd_event(key, 0, 2, 0)


def type_text(text):
    class Keyboard(c.Structure):
        _fields_ = [('vk', w.WORD), ('scan', w.WORD), ('flags', w.DWORD),
                    ('time', w.DWORD), ('extra', c.c_size_t)]

    class Mouse(c.Structure):
        _fields_ = [('x', w.LONG), ('y', w.LONG), ('data', w.DWORD),
                    ('flags', w.DWORD), ('time', w.DWORD), ('extra', c.c_size_t)]

    class Payload(c.Union):
        _fields_ = [('keyboard', Keyboard), ('mouse', Mouse)]

    class Input(c.Structure):
        _fields_ = [('kind', w.DWORD), ('payload', Payload)]

    units = memoryview(text.encode('utf-16-le')).cast('H')
    events = (Input * (2 * len(units)))(*[
        Input(1, Payload(keyboard=Keyboard(0, unit, flags, 0, 0)))
        for unit in units for flags in (4, 6)])
    if USER.SendInput(len(events), events, c.sizeof(Input)) != len(events):
        raise OSError(c.get_last_error(), 'SendInput failed')


def move(x, y):
    if not USER.SetCursorPos(x, y):
        raise OSError(c.get_last_error(), 'SetCursorPos failed')


def click(x, y, right=False):
    move(x, y)
    down, up = (0x0008, 0x0010) if right else (0x0002, 0x0004)
    USER.mouse_event(down, 0, 0, 0, 0)
    timestamp = qpc_100ns()
    USER.mouse_event(up, 0, 0, 0, 0)
    return timestamp


def grab(box):
    return ImageGrab.grab(bbox=box, all_screens=True)


class ScreenRegion:
    """Reusable top-down DIB for sampling a small region of the desktop."""

    def __init__(self, box):
        import numpy as np

        self.x, self.y, right, bottom = box
        width, height = right - self.x, bottom - self.y
        if width <= 0 or height <= 0:
            raise ValueError('Screen region must have positive dimensions')

        class Header(c.Structure):
            _fields_ = [('size', w.DWORD), ('width', w.LONG), ('height', w.LONG),
                        ('planes', w.WORD), ('bits', w.WORD), ('compression', w.DWORD),
                        ('image_size', w.DWORD), ('x_pixels_m', w.LONG), ('y_pixels_m', w.LONG),
                        ('colors', w.DWORD), ('important_colors', w.DWORD)]

        self.gdi = c.WinDLL('gdi32', use_last_error=True)
        self.gdi.CreateCompatibleDC.restype = w.HDC
        self.gdi.CreateCompatibleDC.argtypes = [w.HDC]
        self.gdi.CreateDIBSection.argtypes = [w.HDC, c.POINTER(Header), w.UINT,
                                              c.POINTER(c.c_void_p), w.HANDLE, w.DWORD]
        self.gdi.CreateDIBSection.restype = w.HBITMAP
        self.gdi.SelectObject.argtypes = [w.HDC, w.HGDIOBJ]
        self.gdi.SelectObject.restype = w.HGDIOBJ
        self.gdi.BitBlt.argtypes = [w.HDC, c.c_int, c.c_int, c.c_int, c.c_int,
                                    w.HDC, c.c_int, c.c_int, w.DWORD]
        self.gdi.DeleteObject.argtypes = [w.HGDIOBJ]
        self.gdi.DeleteDC.argtypes = [w.HDC]
        USER.GetDC.restype = w.HDC
        USER.ReleaseDC.argtypes = [w.HWND, w.HDC]
        self.screen = USER.GetDC(None)
        self.memory = self.gdi.CreateCompatibleDC(self.screen)
        bits = c.c_void_p()
        header = Header(c.sizeof(Header), width, -height, 1, 32)
        self.bitmap = self.gdi.CreateDIBSection(self.memory, c.byref(header), 0, c.byref(bits), None, 0)
        self.old = self.gdi.SelectObject(self.memory, self.bitmap)
        if not self.bitmap or not self.old:
            self.close()
            raise OSError(c.get_last_error(), 'Could not allocate screen sampling region')
        buffer = (c.c_ubyte * (4 * width * height)).from_address(bits.value)
        self.pixels = np.ctypeslib.as_array(buffer).reshape(height, width, 4)

    def sample(self):
        height, width = self.pixels.shape[:2]
        if not self.gdi.BitBlt(self.memory, 0, 0, width, height,
                               self.screen, self.x, self.y, 0x00CC0020):
            raise OSError(c.get_last_error(), 'Screen sampling failed')
        self.gdi.GdiFlush()
        return self.pixels

    def close(self):
        if self.old:
            self.gdi.SelectObject(self.memory, self.old)
        if self.bitmap:
            self.gdi.DeleteObject(self.bitmap)
        self.gdi.DeleteDC(self.memory)
        USER.ReleaseDC(None, self.screen)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
