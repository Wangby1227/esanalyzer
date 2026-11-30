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
u.ShowWindow(hwnd, 9)                       # SW_RESTORE
# 前台锁：把自己线程挂到当前前台线程上再抢
fg = u.GetForegroundWindow()
fg_tid = u.GetWindowThreadProcessId(fg, None)
cur_tid = ctypes.windll.kernel32.GetCurrentThreadId()
u.AttachThreadInput(cur_tid, fg_tid, True)
u.SetForegroundWindow(hwnd)
u.SetFocus(hwnd)
u.BringWindowToTop(hwnd)
u.AttachThreadInput(cur_tid, fg_tid, False)
time.sleep(0.25)
# 置顶再取消置顶，确保在最前面
SWP_FLAGS = 0x0001 | 0x0002 | 0x0040
u.SetWindowPos(hwnd, -1, 0, 0, 0, 0, SWP_FLAGS)   # HWND_TOPMOST
u.SetWindowPos(hwnd, -2, 0, 0, 0, 0, SWP_FLAGS)   # HWND_NOTOPMOST

# 先点标题栏确保激活
class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]

r = RECT()
u.GetWindowRect(hwnd, ctypes.byref(r))
u.SetCursorPos(r.left + 200, r.top + 12)
time.sleep(0.15)
u.mouse_event(0x0002, 0, 0, 0, 0)
time.sleep(0.05)
u.mouse_event(0x0004, 0, 0, 0, 0)
time.sleep(0.35)

cx, cy = int(sys.argv[1]), int(sys.argv[2])

class POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]

pt = POINT(cx, cy)
u.ClientToScreen(hwnd, ctypes.byref(pt))
u.SetCursorPos(pt.x, pt.y)
time.sleep(0.2)
u.mouse_event(0x0002, 0, 0, 0, 0)
time.sleep(0.06)
u.mouse_event(0x0004, 0, 0, 0, 0)
print("clicked client", cx, cy, "-> screen", pt.x, pt.y)
