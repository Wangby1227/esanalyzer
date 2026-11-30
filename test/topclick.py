"""临时把 GUI 窗口置顶并点击指定位置，用于截图验证（用完自动取消置顶）。"""
import ctypes, sys, time
from ctypes import wintypes

u = ctypes.windll.user32
found = []


@ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
def cb(hwnd, lp):
    n = u.GetWindowTextLengthW(hwnd)
    if n:
        buf = ctypes.create_unicode_buffer(n + 1)
        u.GetWindowTextW(hwnd, buf, n + 1)
        if "码流分析器" in buf.value:
            found.append(hwnd)
    return True


u.EnumWindows(cb, 0)
if not found:
    print("window not found")
    sys.exit(1)

hwnd = found[0]
u.ShowWindow(hwnd, 9)
SWP = 0x0001 | 0x0002 | 0x0040
u.SetWindowPos(hwnd, -1, 0, 0, 0, 0, SWP)      # HWND_TOPMOST
time.sleep(0.4)

if len(sys.argv) >= 3:
    cx, cy = int(sys.argv[1]), int(sys.argv[2])

    class POINT(ctypes.Structure):
        _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]

    pt = POINT(cx, cy)
    u.ClientToScreen(hwnd, ctypes.byref(pt))
    u.SetCursorPos(pt.x, pt.y)
    time.sleep(0.25)
    u.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.06)
    u.mouse_event(0x0004, 0, 0, 0, 0)
    print(f"clicked client {cx} {cy} -> screen {pt.x} {pt.y}")
    time.sleep(0.5)

if len(sys.argv) >= 4 and sys.argv[3] == "untop":
    u.SetWindowPos(hwnd, -2, 0, 0, 0, 0, SWP)
    print("topmost released")
