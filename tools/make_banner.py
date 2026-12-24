"""Draw assets/brand/banner.png from a game capture. Usage: python tools/make_banner.py CAPTURE (needs Pillow, Windows fonts)"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT, SCALE = 1920, 640, 2
NIGHT, INK, MUTED, CYAN, GOLD = (11, 23, 34), (242, 247, 252), (168, 196, 212), (99, 230, 213), (255, 200, 97)


def font(name, size): return ImageFont.truetype(f"C:/Windows/Fonts/{name}.ttf", size * SCALE)


def main():
    scene = Image.open(sys.argv[1]).convert("RGB")
    # The strip between the upper panels and the toolbar of the game, on the right of the banner.
    w, h = scene.size
    strip = scene.crop((int(w * 0.29), int(h * 0.27), int(w * 0.70), int(h * 0.27 + w * 0.41 * HEIGHT / 1130)))
    strip = strip.resize((1130 * SCALE, HEIGHT * SCALE), Image.LANCZOS)
    banner = Image.new("RGB", (WIDTH * SCALE, HEIGHT * SCALE), NIGHT)
    fade = Image.new("L", (1130, 1))
    for x in range(1130): fade.putpixel((x, 0), int(255 * min(1.0, x / 200)))
    banner.paste(strip, ((WIDTH - 1130) * SCALE, 0), fade.resize(strip.size))
    draw, s = ImageDraw.Draw(banner), SCALE
    draw.text((76 * s, 150 * s), "A MOD FOR MMORPG TYCOON 2", font=font("segoeui", 24), fill=MUTED)
    draw.text((72 * s, 200 * s), "PERFORMANCE", font=font("segoeuib", 98), fill=CYAN)
    draw.rectangle([78 * s, 356 * s, 154 * s, 361 * s], fill=GOLD)
    draw.text((76 * s, 384 * s), "Less work for your processor", font=font("seguisb", 36), fill=INK)
    draw.text((76 * s, 430 * s), "in busy worlds.", font=font("seguisb", 36), fill=INK)
    draw.text((76 * s, 560 * s), "Powered by MT2 Mod Framework", font=font("segoeui", 20), fill=MUTED)
    target = ROOT / "assets/brand/banner.png"
    target.parent.mkdir(parents=True, exist_ok=True)
    banner.resize((WIDTH, HEIGHT), Image.LANCZOS).save(target, optimize=True)
    print(target)


if __name__ == "__main__":
    main()
