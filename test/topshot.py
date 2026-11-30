"""置顶 GUI 窗口后直接截图（同一进程完成，避免被别的窗口抢回前台）。"""
import ctypes
import sys
import time
from ctypes import wintypes

from PIL import ImageGrab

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
out = sys.argv[1] if len(sys.argv) > 1 else "shot.png"
SWP = 0x0001 | 0x0002 | 0x0040

u.ShowWindow(hwnd, 9)
u.SetWindowPos(hwnd, -1, 0, 0, 0, 0, SWP)      # HWND_TOPMOST
time.sleep(0.6)

img = ImageGrab.grab()
img.save(out)
print("saved", out, img.size)

u.SetWindowPos(hwnd, -2, 0, 0, 0, 0, SWP)      # 还原
