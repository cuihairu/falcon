#!/usr/bin/env python3
"""Generate commercial-grade Windows installer artwork for Inno Setup & WiX MSI.

Produces:
  - packaging/windows/assets/wizard-{100,125,150,175,200,250}.bmp (164x314 aspect)
  - packaging/windows/assets/wizard-small-{100,125,150,175,200,250}.bmp (55x55 aspect)
  - packaging/windows/wix/assets/dialog.bmp (986x624 = 2x of 493x312)
  - packaging/windows/wix/assets/banner.bmp (986x116 = 2x of 493x58)

Visual identity matches assets/falcon-social-preview.png:
  - Deep plum-charcoal gradient (#221520 -> #171018 -> #100a11)
  - Warm amber-coral gradient accent (#ffc06a -> #ff6a3d)
  - Subtle flowing wave curves and centered Falcon emblem
"""

from __future__ import annotations

import math
import os
from pathlib import Path
from typing import Tuple

from PIL import Image, ImageDraw, ImageFilter, ImageFont

REPO_ROOT = Path(__file__).resolve().parent.parent
FALCON_PLAIN_PNG = REPO_ROOT / "assets" / "falcon-plain.png"
FALCON_ICON_PNG = REPO_ROOT / "assets" / "falcon.png"

LINUX_HICOLOR_DIR = REPO_ROOT / "apps" / "desktop" / "resources" / "linux" / "hicolor"
FALCON_SVG = REPO_ROOT / "assets" / "falcon.svg"
LINUX_ICON_SIZES = [16, 22, 24, 32, 48, 64, 128, 256, 512]

INNO_OUT_DIR = REPO_ROOT / "packaging" / "windows" / "assets"
WIX_OUT_DIR = REPO_ROOT / "packaging" / "windows" / "wix" / "assets"

INNO_SCALES = [
    (100, (164, 314), (55, 55)),
    (125, (205, 393), (69, 69)),
    (150, (246, 471), (83, 83)),
    (175, (287, 550), (96, 96)),
    (200, (328, 628), (110, 110)),
    (250, (410, 785), (138, 138)),
]


def load_font(candidates: list[str], size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    win_fonts = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts"
    search_dirs = [win_fonts, Path("/usr/share/fonts")]
    for name in candidates:
        for base in search_dirs:
            path = base / name
            if path.exists():
                try:
                    return ImageFont.truetype(str(path), size)
                except OSError:
                    continue
    return ImageFont.load_default()


def lerp_color(
    c1: Tuple[int, int, int], c2: Tuple[int, int, int], t: float
) -> Tuple[int, int, int]:
    t = max(0.0, min(1.0, t))
    return (
        int(c1[0] + (c2[0] - c1[0]) * t),
        int(c1[1] + (c2[1] - c1[1]) * t),
        int(c1[2] + (c2[2] - c1[2]) * t),
    )


def extract_gradient_falcon_emblem(target_width: int) -> Image.Image:
    """Extract crisp falcon silhouette from falcon.png and re-fill with brand gradient."""
    src = Image.open(FALCON_ICON_PNG).convert("RGBA")
    # Build smooth anti-aliased alpha mask of the bright eagle inside the dark #171018 badge.
    # Background badge pixels have max RGB <= ~32; eagle pixels have R >= 220.
    w, h = src.size
    mask = Image.new("L", (w, h), 0)
    spx = src.load()
    mpx = mask.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = spx[x, y]
            if a < 10:
                continue
            # Smooth ramp between background luminance (~20) and anti-aliased eagle edge
            lum = max(r, g)
            if lum <= 45:
                mv = 0
            elif lum >= 175:
                mv = a
            else:
                mv = int(a * (lum - 45) / (175 - 45))
            mpx[x, y] = mv

    bbox = mask.getbbox()
    if bbox:
        mask = mask.crop(bbox)
    scale = target_width / mask.width
    target_h = max(1, int(mask.height * scale))
    mask = mask.resize((target_width, target_h), Image.Resampling.LANCZOS)

    # Paint smooth vertical gradient (#ffc06a -> #ff6a3d) through the eagle alpha mask
    grad = Image.new("RGBA", (target_width, target_h), (0, 0, 0, 0))
    gpx = grad.load()
    top = (255, 192, 106)
    bot = (255, 106, 61)
    for y in range(target_h):
        c = lerp_color(top, bot, y / max(1, target_h - 1))
        for x in range(target_width):
            gpx[x, y] = (*c, 255)
    grad.putalpha(mask)
    return grad


def render_hero_panel(width: int, height: int) -> Image.Image:
    """Render the vertical dark brand hero panel at high resolution."""
    # Supersample 2x for crisp curves and typography
    sw, sh = width * 2, height * 2

    # 1. Vertical gradient background (#261621 -> #171018 -> #0e090f)
    grad = Image.new("RGB", (sw, sh))
    px = grad.load()
    top = (38, 22, 33)
    mid = (23, 16, 24)
    bot = (14, 9, 15)
    for y in range(sh):
        t = y / max(1, sh - 1)
        color = lerp_color(top, mid, t / 0.55) if t < 0.55 else lerp_color(mid, bot, (t - 0.55) / 0.45)
        for x in range(sw):
            px[x, y] = color

    canvas = grad.convert("RGBA")

    # 2. Subtle warm radial glow behind the emblem
    glow_layer = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    gdraw = ImageDraw.Draw(glow_layer)
    cx, cy = sw // 2, int(sh * 0.36)
    glow_r = int(sw * 0.62)
    gdraw.ellipse((cx - glow_r, cy - glow_r, cx + glow_r, cy + glow_r), fill=(255, 130, 68, 52))
    glow_r2 = int(sw * 0.40)
    gdraw.ellipse((cx - glow_r2, cy - glow_r2, cx + glow_r2, cy + glow_r2), fill=(255, 192, 106, 40))
    glow_layer = glow_layer.filter(ImageFilter.GaussianBlur(radius=sw * 0.14))
    canvas = Image.alpha_composite(canvas, glow_layer)

    # 3. Flowing warm ribbon curves (echoing falcon-social-preview.png)
    wave_layer = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    wdraw = ImageDraw.Draw(wave_layer)
    num_lines = 16
    for i in range(num_lines):
        frac = i / (num_lines - 1)
        line_color = (*lerp_color((255, 192, 106), (255, 106, 61), frac), int(18 + 30 * (1.0 - abs(frac - 0.45))))
        pts = []
        y_base = sh * (0.60 + frac * 0.28)
        amp = sh * (0.045 + frac * 0.025)
        phase = frac * 1.15
        for step in range(60):
            u = step / 59.0
            x = int(-sw * 0.08 + u * sw * 1.16)
            y = int(y_base + math.sin(u * math.pi * 1.35 + phase) * amp - u * sh * 0.14)
            pts.append((x, y))
        wdraw.line(pts, fill=line_color, width=max(1, int(sw * 0.0028)))
    canvas = Image.alpha_composite(canvas, wave_layer)

    # 4. Subtle dot grid texture on top corner for depth
    dot_layer = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    ddraw = ImageDraw.Draw(dot_layer)
    spacing = max(12, sw // 18)
    for gy in range(spacing, int(sh * 0.50), spacing):
        fade = 1.0 - (gy / (sh * 0.50))
        alpha = int(20 * fade)
        if alpha <= 2:
            continue
        for gx in range(spacing // 2, sw, spacing):
            r = max(1, sw // 260)
            ddraw.ellipse((gx - r, gy - r, gx + r, gy + r), fill=(255, 224, 190, alpha))
    canvas = Image.alpha_composite(canvas, dot_layer)

    # 5. Subtle outer vignette frame accent (thin warm gradient bar at top edge)
    top_bar = Image.new("RGBA", (sw, max(4, sh // 130)), (0, 0, 0, 0))
    tbpx = top_bar.load()
    for x in range(sw):
        c = lerp_color((255, 192, 106), (255, 106, 61), x / max(1, sw - 1))
        for y in range(top_bar.height):
            tbpx[x, y] = (*c, 240)
    canvas.paste(top_bar, (0, 0), top_bar)

    # 6. Floating gradient Falcon emblem (no square box over the warm glow)
    target_w = int(sw * 0.56)
    emblem = extract_gradient_falcon_emblem(target_w)
    target_h = emblem.height
    ex = (sw - target_w) // 2
    ey = int(sh * 0.23)

    # Soft dark drop shadow behind emblem (padded so blur never clips at bbox edge)
    spad = max(8, int(sw * 0.08))
    sw_img = Image.new("L", (emblem.width + spad * 2, emblem.height + spad * 2), 0)
    sw_img.paste(emblem.split()[3], (spad, spad))
    shadow_alpha = sw_img.filter(ImageFilter.GaussianBlur(radius=max(2, sw * 0.025)))
    shadow = Image.new("RGBA", sw_img.size, (8, 4, 10, 0))
    shadow.putalpha(shadow_alpha.point(lambda p: int(p * 0.55)))
    canvas.alpha_composite(shadow, (ex - spad, ey - spad + int(sh * 0.012)))
    canvas.alpha_composite(emblem, (ex, ey))

    # 7. Crisp wordmark & tagline
    draw = ImageDraw.Draw(canvas)
    title_font = load_font(["segoeuib.ttf", "bahnschrift.ttf", "msyhbd.ttc"], int(sw * 0.145))
    sub_font = load_font(["msyh.ttc", "segoeui.ttf"], int(sw * 0.056))
    ver_font = load_font(["segoeui.ttf", "msyh.ttc"], int(sw * 0.044))

    wordmark = "FALCON"
    w_box = draw.textbbox((0, 0), wordmark, font=title_font)
    w_tw = w_box[2] - w_box[0]
    wy = ey + target_h + int(sh * 0.055)
    draw.text(((sw - w_tw) // 2 - w_box[0], wy - w_box[1]), wordmark, font=title_font, fill=(255, 255, 255, 248))

    # Thin gradient accent rule under wordmark
    rule_w = int(sw * 0.34)
    rule_h = max(3, int(sh * 0.0045))
    rule_x = (sw - rule_w) // 2
    rule_y = wy + (w_box[3] - w_box[1]) + int(sh * 0.022)
    rule_img = Image.new("RGBA", (rule_w, rule_h), (0, 0, 0, 0))
    rpx = rule_img.load()
    for x in range(rule_w):
        c = lerp_color((255, 192, 106), (255, 106, 61), x / max(1, rule_w - 1))
        for y in range(rule_h):
            rpx[x, y] = (*c, 255)
    canvas.paste(rule_img, (rule_x, rule_y), rule_img)

    # Tagline
    tagline = "统一资源传输引擎"
    t_box = draw.textbbox((0, 0), tagline, font=sub_font)
    t_tw = t_box[2] - t_box[0]
    ty = rule_y + rule_h + int(sh * 0.026)
    draw.text(((sw - t_tw) // 2 - t_box[0], ty - t_box[1]), tagline, font=sub_font, fill=(224, 212, 206, 220))

    # Secondary English caption
    cap = "MULTI-PROTOCOL DOWNLOADER"
    cap_font = load_font(["segoeui.ttf"], int(sw * 0.036))
    c_box = draw.textbbox((0, 0), cap, font=cap_font)
    c_tw = c_box[2] - c_box[0]
    cy_txt = ty + (t_box[3] - t_box[1]) + int(sh * 0.015)
    draw.text(((sw - c_tw) // 2 - c_box[0], cy_txt - c_box[1]), cap, font=cap_font, fill=(176, 156, 148, 185))

    # Bottom footer subtle label
    footer = "Desktop Setup  ·  x64"
    f_box = draw.textbbox((0, 0), footer, font=ver_font)
    f_tw = f_box[2] - f_box[0]
    fy = sh - int(sh * 0.068)
    draw.text(((sw - f_tw) // 2 - f_box[0], fy - f_box[1]), footer, font=ver_font, fill=(154, 138, 134, 165))

    # Downsample to exact requested resolution
    return canvas.convert("RGB").resize((width, height), Image.Resampling.LANCZOS)


def render_small_icon(size: int) -> Image.Image:
    """Render square top-right installer corner icon on clean white background."""
    bg = Image.new("RGBA", (size * 2, size * 2), (255, 255, 255, 255))
    icon = Image.open(FALCON_ICON_PNG).convert("RGBA")
    pad = max(2, int(size * 2 * 0.08))
    inner = size * 2 - pad * 2
    icon = icon.resize((inner, inner), Image.Resampling.LANCZOS)
    bg.alpha_composite(icon, (pad, pad))
    return bg.convert("RGB").resize((size, size), Image.Resampling.LANCZOS)


def render_wix_dialog(width: int = 986, height: int = 624) -> Image.Image:
    """Render WiX full-dialog bitmap (exact 2x of 493x312).

    Left 1/3 (~328px at 2x) = dark brand hero; right 2/3 = pure white (#FFFFFF)
    so WiX text controls remain crisp and legible.
    """
    hero_w = round(width * 164 / 493)
    canvas = Image.new("RGB", (width, height), (255, 255, 255))
    hero = render_hero_panel(hero_w, height)
    canvas.paste(hero, (0, 0))

    # Subtle vertical separator line between dark hero and white content area
    draw = ImageDraw.Draw(canvas)
    draw.line([(hero_w, 0), (hero_w, height)], fill=(230, 224, 220), width=2)
    return canvas


def render_wix_banner(width: int = 986, height: int = 116) -> Image.Image:
    """Render WiX inner-page top banner bitmap (exact 2x of 493x58).

    Left region stays pure white for WiX Title/Description text; right edge
    hosts the Falcon icon emblem, with a subtle bottom hairline divider.
    """
    canvas = Image.new("RGBA", (width, height), (255, 255, 255, 255))
    icon = Image.open(FALCON_ICON_PNG).convert("RGBA")
    icon_size = int(height * 0.72)
    icon = icon.resize((icon_size, icon_size), Image.Resampling.LANCZOS)
    ix = width - icon_size - int(height * 0.24)
    iy = (height - icon_size) // 2 - 1
    canvas.alpha_composite(icon, (ix, iy))

    draw = ImageDraw.Draw(canvas)
    # Subtle warm top accent bar (2px)
    top_bar = Image.new("RGBA", (width, 4), (0, 0, 0, 0))
    tbpx = top_bar.load()
    for x in range(width):
        c = lerp_color((255, 192, 106), (255, 106, 61), x / max(1, width - 1))
        for y in range(4):
            tbpx[x, y] = (*c, 220)
    canvas.alpha_composite(top_bar, (0, 0))

    # Bottom hairline divider separating header from dialog body
    draw.line([(0, height - 2), (width, height - 2)], fill=(232, 227, 223, 255), width=2)
    return canvas.convert("RGB")


def render_dmg_background(width: int, height: int) -> Image.Image:
    """Render the macOS DMG window background (DMG-004/005).

    Matches the create-dmg layout used by scripts/make-dmg.sh (window
    600x400, app icon at (150,185), Applications drop link at (450,185)):
    deep plum-charcoal brand gradient with a subtle flowing wave, plus a
    warm amber arrow pointing from the app icon toward Applications so the
    drag direction is unmistakable (DMG-005). Everything scales linearly so
    the same routine renders the Retina @2x variant.
    """
    scale = width / 600.0
    canvas = Image.new("RGB", (width, height))
    px = canvas.load()
    for y in range(height):
        t = y / max(1, height - 1)
        for x in range(width):
            cx = lerp_color(
                lerp_color((34, 21, 32), (23, 16, 24), t),
                (16, 10, 17),
                (x / max(1, width - 1)) * 0.35,
            )
            px[x, y] = cx

    draw = ImageDraw.Draw(canvas, "RGBA")

    # Flowing wave curves (same family as the wizard hero art)
    wave = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    wpx = wave.load()
    for y in range(height):
        for x in range(width):
            import math
            v = (
                math.sin((x / width) * 6.2 + (y / height) * 2.6) * 0.5
                + math.sin((x / width) * 11.7 - (y / height) * 4.4) * 0.3
            )
            if v > 0.62:
                glow = min(60, int((v - 0.62) * 220))
                wpx[x, y] = (255, 150, 90, glow)
    wave = wave.filter(ImageFilter.GaussianBlur(radius=max(2, int(6 * scale))))
    canvas = Image.alpha_composite(canvas.convert("RGBA"), wave).convert("RGB")

    draw = ImageDraw.Draw(canvas, "RGBA")

    # Drag arrow (DMG-005): from the app icon toward the drop link, both at
    # y=185 in the 600x400 window. Amber brand gradient, soft glow.
    y_arrow = round(185 * scale)
    x_from = round(230 * scale)
    x_to = round(370 * scale)
    arrow_w = max(3, round(5 * scale))
    for x in range(x_from, x_to):
        c = lerp_color((255, 192, 106), (255, 106, 61),
                       (x - x_from) / max(1, x_to - x_from - 1))
        draw.line([(x, y_arrow - arrow_w), (x, y_arrow + arrow_w)],
                  fill=(*c, 235), width=1)
    head = [
        (x_to, y_arrow - round(14 * scale)),
        (x_to + round(26 * scale), y_arrow),
        (x_to, y_arrow + round(14 * scale)),
    ]
    draw.polygon(head, fill=(255, 106, 61, 245))
    # Caption under the arrow
    font = load_font(["segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"],
                     max(9, round(12 * scale)))
    caption = "Drag to Applications to install"
    try:
        tw = draw.textlength(caption, font=font)
    except AttributeError:
        tw = len(caption) * scale * 6
    draw.text(
        (round((x_from + x_to) / 2 - tw / 2), y_arrow + round(26 * scale)),
        caption, font=font, fill=(235, 226, 228, 255))
    return canvas


DMG_OUT_DIR = REPO_ROOT / "packaging" / "macos"


def save_png(img: Image.Image, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path, format="PNG")
    print(f"Generated {path.relative_to(REPO_ROOT)} ({img.width}x{img.height}, {path.stat().st_size} bytes)")


def save_bmp(img: Image.Image, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    img.convert("RGB").save(path, format="BMP")
    print(f"Generated {path.relative_to(REPO_ROOT)} ({img.width}x{img.height}, {path.stat().st_size} bytes)")


def generate_linux_appimage_icons() -> None:
    """Refresh AppImage / Linux hicolor icon suite from assets/falcon.png + falcon.svg."""
    import shutil

    # Upscale master 1024px rounded-square badge for crisp 512px..16px downsampling
    base = Image.open(FALCON_ICON_PNG).convert("RGBA")
    for sz in LINUX_ICON_SIZES:
        out_path = LINUX_HICOLOR_DIR / f"{sz}x{sz}" / "apps" / "falcon-desktop.png"
        out_path.parent.mkdir(parents=True, exist_ok=True)
        resized = base.resize((sz, sz), Image.Resampling.LANCZOS)
        resized.save(out_path, format="PNG", optimize=True)
        print(f"Generated {out_path.relative_to(REPO_ROOT)} ({sz}x{sz}, {out_path.stat().st_size} bytes)")

    scalable_path = LINUX_HICOLOR_DIR / "scalable" / "apps" / "falcon-desktop.svg"
    scalable_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(FALCON_SVG, scalable_path)
    print(f"Copied {scalable_path.relative_to(REPO_ROOT)} ({scalable_path.stat().st_size} bytes)")


def main() -> None:
    # Render master hero at 250% DPI (410x785), then cleanly downsample
    master_hero = render_hero_panel(410, 785)
    for pct, (hw, hh), (sw, sh) in INNO_SCALES:
        hero = master_hero if (hw, hh) == (410, 785) else master_hero.resize((hw, hh), Image.Resampling.LANCZOS)
        save_bmp(hero, INNO_OUT_DIR / f"wizard-{pct}.bmp")
        small = render_small_icon(sw)
        save_bmp(small, INNO_OUT_DIR / f"wizard-small-{pct}.bmp")

    save_bmp(render_wix_dialog(986, 624), WIX_OUT_DIR / "dialog.bmp")
    save_bmp(render_wix_banner(986, 116), WIX_OUT_DIR / "banner.bmp")

    # DMG-004/005: brand background for the macOS DMG window, standard and
    # Retina (@2x) variants so create-dmg can merge a multi-resolution TIFF.
    save_png(render_dmg_background(600, 400), DMG_OUT_DIR / "dmg-background.png")
    save_png(render_dmg_background(1200, 800), DMG_OUT_DIR / "dmg-background@2x.png")

    generate_linux_appimage_icons()


if __name__ == "__main__":
    main()
