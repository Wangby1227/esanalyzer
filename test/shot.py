import sys, time
from PIL import ImageGrab

out = sys.argv[1]
delay = float(sys.argv[2]) if len(sys.argv) > 2 else 2.0
time.sleep(delay)
img = ImageGrab.grab()
img.save(out)
print("saved", out, img.size)
