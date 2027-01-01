#!/usr/bin/env python3
"""從 logo 產生 Microsoft Store（MSIX）需要的圖示。logo 換了才要重跑：

  python3 tools/store-assets.py      需要 Pillow

輸出 installer/store/Assets/（放進 MSIX 套件）與 docs/store/images/（上傳到 Partner Center）。
"""
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
LOGO = ROOT / "meikou/resources/logo"
ASSETS = ROOT / "installer/store/Assets"
LISTING = ROOT / "docs/store/images"


def place(src, size, box, path, background=(0, 0, 0, 0)):
    """把 src 等比例縮到 box 以內，置中放在 size 大小的畫布上。"""
    scale = min(box[0] / src.width, box[1] / src.height)
    art = src.resize((round(src.width * scale), round(src.height * scale)), Image.LANCZOS)
    canvas = Image.new("RGBA", size, background)
    canvas.alpha_composite(art, ((size[0] - art.width) // 2, (size[1] - art.height) // 2))
    canvas.save(path, optimize=True)
    if path.stat().st_size >= 200_000:  # 微軟認證工具規定套件裡的圖示要小於 200 KB
        canvas.quantize(256, method=Image.Quantize.FASTOCTREE).save(path, optimize=True)


def main():
    ASSETS.mkdir(parents=True, exist_ok=True)
    LISTING.mkdir(parents=True, exist_ok=True)
    badge = Image.open(LOGO / "round-1024.png").convert("RGBA")
    badge = badge.crop(badge.getbbox())
    emblem = Image.open(LOGO / "emblem.png").convert("RGBA")
    emblem = emblem.crop(emblem.getbbox())
    word = Image.open(LOGO / "wordmark.png").convert("RGBA")

    for scale in (100, 200, 400):
        k = scale / 100
        for name, art, w, h, fill in (
            ("Square44x44Logo", emblem, 44, 44, 0.9),
            ("Square71x71Logo", emblem, 71, 71, 0.7),
            ("Square150x150Logo", badge, 150, 150, 0.7),
            ("StoreLogo", badge, 50, 50, 1.0),
        ):
            size = (round(w * k), round(h * k))
            place(art, size, (size[0] * fill, size[1] * fill), ASSETS / f"{name}.scale-{scale}.png")
        size = (round(310 * k), round(150 * k))
        place(word, size, (size[0] * 0.84, size[1] * 0.6), ASSETS / f"Wide310x150Logo.scale-{scale}.png")
    # 工作列、檔案總管用的小圖示（太小看不清楚文字，只放 M 標誌）；unplated＝不要系統加底色
    for px in (16, 24, 32, 48, 256):
        for suffix in ("", "_altform-unplated", "_altform-lightunplated"):
            place(badge if px >= 256 else emblem, (px, px), (px, px), ASSETS / f"Square44x44Logo.targetsize-{px}{suffix}.png")

    place(badge, (300, 300), (300, 300), LISTING / "app-tile-icon-300x300.png")


if __name__ == "__main__":
    main()
