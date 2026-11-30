"""生成 GUI/exe 图标：深色圆角底 + 柱状波形（中间红柱代表 I 帧）。"""
from PIL import Image, ImageDraw

SIZES = (16, 24, 32, 48, 64, 128, 256)


def draw(size):
    ss = size * 8                       # 超采样，缩小时抗锯齿
    img = Image.new("RGBA", (ss, ss), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    # 圆角底板
    d.rounded_rectangle([0, 0, ss - 1, ss - 1], radius=ss * 0.23,
                        fill=(26, 28, 34, 255), outline=(74, 82, 96, 255),
                        width=max(1, ss // 48))

    bars = [(0.42, (92, 158, 226)), (0.66, (118, 184, 246)),
            (1.00, (238, 104, 94)), (0.50, (92, 158, 226)),
            (0.78, (118, 184, 246))]
    n = len(bars)
    pad = ss * 0.17
    gap = ss * 0.042
    usable = ss - 2 * pad
    bw = (usable - gap * (n - 1)) / n
    base_y = ss - pad
    max_h = ss - 2 * pad - ss * 0.05
    for i, (h, col) in enumerate(bars):
        x0 = pad + i * (bw + gap)
        y0 = base_y - max_h * h
        d.rounded_rectangle([x0, y0, x0 + bw, base_y],
                            radius=bw * 0.34, fill=col + (255,))
    return img.resize((size, size), Image.LANCZOS)


frames = [draw(s) for s in SIZES]
frames[-1].save("icon.ico", format="ICO", sizes=[(s, s) for s in SIZES])
frames[-1].save("icon_preview.png")
print("icon.ico / icon_preview.png written", frames[-1].size)
