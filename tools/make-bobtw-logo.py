# 將 Bob.tw-logo.webp 轉成去底的 res\bobtw-logo.png（256px，透明背景，可疊在任何底色上）
# 用法：python -I tools\make-bobtw-logo.py <來源.webp> [輸出.png [最大邊長]]   （需要 Pillow）
#   預設輸出 res\bobtw-logo.png、256px；浮水印用：... res\bobtw-watermark.png 512
import sys
from PIL import Image

src = sys.argv[1]
out_path = sys.argv[2] if len(sys.argv) > 2 else "res/bobtw-logo.png"
max_px = int(sys.argv[3]) if len(sys.argv) > 3 else 256
im = Image.open(src).convert("RGB")
im.thumbnail((max_px * 2, max_px * 2), Image.LANCZOS)
BG = (247.0, 250.0, 253.0)                     # 估計的背景色（淺藍白）
px = im.load()
out = Image.new("RGBA", im.size)
op = out.load()
for y in range(im.height):
    for x in range(im.width):
        p = px[x, y]
        # 色彩轉透明：alpha 取各通道相對背景的最大「變暗比例」
        al = max((BG[i] - p[i]) / BG[i] for i in range(3))
        al = 0.0 if al < 0.04 else min(al, 1.0)
        if al == 0.0:
            op[x, y] = (0, 0, 0, 0)
        else:
            fg = tuple(max(0, min(255, int(round((p[i] - (1 - al) * BG[i]) / al)))) for i in range(3))
            op[x, y] = fg + (int(round(al * 255)),)
img = out.crop(out.getchannel("A").getbbox())
pad = int(max(img.size) * 0.06)
canvas = Image.new("RGBA", (img.width + 2 * pad, img.height + 2 * pad), (0, 0, 0, 0))
canvas.paste(img, (pad, pad))
canvas.thumbnail((max_px, max_px), Image.LANCZOS)
canvas.save(out_path)
print("ok", canvas.size)
