#!/usr/bin/env python3
"""Render handcrafted WristDesk app & tray SVGs into PNGs, multi-size ICOs, and QA sheet."""

from __future__ import annotations

import io
import os
import pathlib
import struct
import sys

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PIL import Image, ImageDraw, ImageFont
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QGuiApplication, QImage, QPainter
from PySide6.QtSvg import QSvgRenderer

APP_ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
SMALL_APP_SIZES = {16, 20, 24}
TRAY_ICO_SIZES = [16, 20, 24, 32, 48]


def render_svg_to_pil(svg_path: pathlib.Path, size: int) -> Image.Image:
    renderer = QSvgRenderer(str(svg_path))
    if not renderer.isValid():
        raise RuntimeError(f"Invalid SVG: {svg_path}")
    img = QImage(size, size, QImage.Format.Format_RGBA8888)
    img.fill(Qt.GlobalColor.transparent)
    painter = QPainter(img)
    painter.setRenderHint(QPainter.RenderHint.Antialiasing, True)
    painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, True)
    renderer.render(painter, QRectF(0.0, 0.0, float(size), float(size)))
    painter.end()
    buf = bytes(img.constBits())
    return Image.frombuffer("RGBA", (size, size), buf, "raw", "RGBA", img.bytesPerLine(), 1).copy()


def write_png_ico(out_path: pathlib.Path, images: list[Image.Image]) -> None:
    """Write a standard Windows multi-resolution ICO with PNG-encoded payloads."""
    entries: list[tuple[int, bytes]] = []
    for im in images:
        if im.width != im.height:
            raise ValueError(f"ICO image must be square, got {im.size}")
        bio = io.BytesIO()
        im.convert("RGBA").save(bio, format="PNG")
        entries.append((im.width, bio.getvalue()))

    # ICONDIR: reserved(2)=0, type(2)=1 (icon), count(2)
    header = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    dir_entries = bytearray()
    payload = bytearray()

    for size, png_bytes in entries:
        w = 0 if size >= 256 else size
        h = 0 if size >= 256 else size
        # ICONDIRENTRY: width, height, color_count, reserved, planes, bit_count, bytes_in_res, image_offset
        dir_entries += struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(png_bytes), offset)
        payload += png_bytes
        offset += len(png_bytes)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + dir_entries + payload)


def verify_ico_sizes(ico_path: pathlib.Path, expected_sizes: list[int]) -> list[int]:
    data = ico_path.read_bytes()
    if len(data) < 6:
        raise RuntimeError(f"ICO too short: {ico_path}")
    reserved, ico_type, count = struct.unpack_from("<HHH", data, 0)
    if reserved != 0 or ico_type != 1:
        raise RuntimeError(f"Invalid ICO header in {ico_path}: reserved={reserved}, type={ico_type}")
    found: list[int] = []
    for i in range(count):
        off = 6 + i * 16
        w, h, _cc, _res, _planes, _bpp, size_bytes, img_off = struct.unpack_from("<BBBBHHII", data, off)
        dim = 256 if w == 0 else w
        dim_h = 256 if h == 0 else h
        if dim != dim_h:
            raise RuntimeError(f"Non-square ICO entry in {ico_path}: {dim}x{dim_h}")
        chunk = data[img_off : img_off + size_bytes]
        with Image.open(io.BytesIO(chunk)) as decoded:
            if decoded.size != (dim, dim):
                raise RuntimeError(f"ICO payload size mismatch: header={dim}, png={decoded.size}")
        found.append(dim)
    if sorted(found) != sorted(expected_sizes):
        raise RuntimeError(f"ICO size mismatch for {ico_path}: got {found}, expected {expected_sizes}")
    return found


def build_qa_sheet(
    app_images: dict[int, Image.Image],
    tray_images: dict[int, Image.Image],
    out_path: pathlib.Path,
) -> None:
    width = 1120
    height = 760
    sheet = Image.new("RGBA", (width, height), (28, 28, 30, 255))
    draw = ImageDraw.Draw(sheet)

    font_title_p = pathlib.Path("C:/Windows/Fonts/seguisb.ttf")
    font_reg_p = pathlib.Path("C:/Windows/Fonts/segoeui.ttf")
    font_title = ImageFont.truetype(str(font_title_p), 22) if font_title_p.exists() else ImageFont.load_default()
    font_sub = ImageFont.truetype(str(font_title_p), 15) if font_title_p.exists() else ImageFont.load_default()
    font_lbl = ImageFont.truetype(str(font_reg_p), 12) if font_reg_p.exists() else ImageFont.load_default()

    draw.text((28, 22), "WristDesk App & Tray Icons QA Contact Sheet", font=font_title, fill=(242, 242, 247, 255))

    sections = [
        ("Dark Background (#1C1C1E)", (28, 28, 30, 255), (229, 229, 234, 255), 72),
        ("Light Background (#E5E5EA)", (229, 229, 234, 255), (28, 28, 30, 255), 418),
    ]

    app_show = [256, 64, 32, 24, 16]
    tray_show = [32, 24, 16]

    for title, bg, fg, y_top in sections:
        draw.rounded_rectangle((28, y_top, width - 28, y_top + 318), radius=18, fill=bg, outline=(120, 120, 128, 80), width=1)
        draw.text((50, y_top + 18), title, font=font_sub, fill=fg)

        # App icon row
        x = 52
        baseline_y = y_top + 286
        for sz in app_show:
            im = app_images[sz]
            iy = baseline_y - sz - 24
            if sz == 256:
                iy = y_top + 40
            sheet.alpha_composite(im, (x, iy))
            src_tag = "small" if sz in SMALL_APP_SIZES else "main"
            draw.text((x + sz // 2, baseline_y), f"{sz}px ({src_tag})", font=font_lbl, fill=fg, anchor="mm")
            x += max(sz, 76) + 34

        # Vertical divider
        div_x = x + 12
        draw.line((div_x, y_top + 48, div_x, y_top + 292), fill=(120, 120, 128, 90), width=1)

        # Tray icon row
        tx = div_x + 42
        draw.text((tx, y_top + 60), "Tray Icon (Monochrome White)", font=font_sub, fill=fg)
        for sz in tray_show:
            im = tray_images[sz]
            iy = y_top + 180 - sz // 2
            sheet.alpha_composite(im, (tx, iy))
            draw.text((tx + sz // 2, y_top + 236), f"{sz}px", font=font_lbl, fill=fg, anchor="mm")
            tx += max(sz, 48) + 42

    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_path, format="PNG")


def main() -> int:
    _app = QGuiApplication.instance() or QGuiApplication(["build_app_icons"])

    repo_root = pathlib.Path(__file__).resolve().parents[2]
    icons_dir = repo_root / "assets" / "icons"
    src_dir = icons_dir / "source"

    app_svg = src_dir / "app_icon.svg"
    app_small_svg = src_dir / "app_icon_small.svg"
    tray_svg = src_dir / "tray_icon.svg"

    for p in (app_svg, app_small_svg, tray_svg):
        if not p.exists():
            print(f"ERROR: missing source SVG: {p}", file=sys.stderr)
            return 2

    # Export 512x512 PNGs
    app_512 = render_svg_to_pil(app_svg, 512)
    app_512.save(icons_dir / "app_icon.png", format="PNG")
    app_512.save(icons_dir / "dashboard_thumb.png", format="PNG")

    # Export wristdesk.ico (10 sizes)
    app_images: dict[int, Image.Image] = {}
    for sz in APP_ICO_SIZES:
        src = app_small_svg if sz in SMALL_APP_SIZES else app_svg
        app_images[sz] = render_svg_to_pil(src, sz)
    wristdesk_ico = icons_dir / "wristdesk.ico"
    write_png_ico(wristdesk_ico, [app_images[sz] for sz in APP_ICO_SIZES])
    verified_app = verify_ico_sizes(wristdesk_ico, APP_ICO_SIZES)

    # Export tray_icon.ico (5 sizes)
    tray_images: dict[int, Image.Image] = {sz: render_svg_to_pil(tray_svg, sz) for sz in TRAY_ICO_SIZES}
    tray_ico = icons_dir / "tray_icon.ico"
    write_png_ico(tray_ico, [tray_images[sz] for sz in TRAY_ICO_SIZES])
    verified_tray = verify_ico_sizes(tray_ico, TRAY_ICO_SIZES)

    # Export QA contact sheet
    qa_sheet = src_dir / "app_icons_qa.png"
    build_qa_sheet(app_images, tray_images, qa_sheet)

    print(f"Exported app_icon.png & dashboard_thumb.png (512x512)")
    print(f"Exported {wristdesk_ico.name} with {len(verified_app)} sizes: {verified_app}")
    print(f"Exported {tray_ico.name} with {len(verified_tray)} sizes: {verified_tray}")
    print(f"Exported QA sheet: {qa_sheet}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
