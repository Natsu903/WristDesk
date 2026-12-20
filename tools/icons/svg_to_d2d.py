#!/usr/bin/env python3
"""Compile Lucide-style SVG icons into pure C++20 Direct2D PathCmd tables."""

from __future__ import annotations

import argparse
import dataclasses
import math
import pathlib
import re
import sys
import xml.etree.ElementTree as ET

KAPPA = 0.5522847498

LEGACY_ALIASES: dict[str, str] = {
    "desktop": "monitor",
    "preview": "picture-in-picture-2",
    "recall": "locate-fixed",
    "swap_hand": "arrow-left-right",
    "touch_mode": "pointer",
    "mouse_mode": "mouse-pointer-2",
}

COMMAND_RE = re.compile(r"[MmZzLlHhVvCcSsQqTtAa]")
NUMBER_RE = re.compile(r"[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?")
SEP_RE = re.compile(r"[\s,]+")


@dataclasses.dataclass(frozen=True)
class PathCmd:
    op: str  # "MoveTo", "LineTo", "CubicTo", "Close"
    x1: float = 0.0
    y1: float = 0.0
    x2: float = 0.0
    y2: float = 0.0
    x3: float = 0.0
    y3: float = 0.0


class PathCursor:
    def __init__(self, d: str) -> None:
        self.d = d
        self.pos = 0
        self.n = len(d)

    def skip_ws_comma(self) -> None:
        m = SEP_RE.match(self.d, self.pos)
        if m:
            self.pos = m.end()

    def peek_is_command(self) -> bool:
        self.skip_ws_comma()
        return self.pos < self.n and self.d[self.pos].isalpha()

    def eof(self) -> bool:
        self.skip_ws_comma()
        return self.pos >= self.n

    def read_command(self) -> str:
        self.skip_ws_comma()
        if self.pos >= self.n:
            raise ValueError("Unexpected end of path data while reading command")
        ch = self.d[self.pos]
        if not COMMAND_RE.fullmatch(ch):
            raise ValueError(f"Invalid SVG path command {ch!r} at index {self.pos}")
        self.pos += 1
        return ch

    def read_number(self) -> float:
        self.skip_ws_comma()
        m = NUMBER_RE.match(self.d, self.pos)
        if not m:
            snippet = self.d[self.pos : self.pos + 20]
            raise ValueError(f"Expected number at index {self.pos}, got {snippet!r}")
        self.pos = m.end()
        return float(m.group(0))

    def read_flag(self) -> int:
        self.skip_ws_comma()
        if self.pos >= self.n:
            raise ValueError("Unexpected end of path data while reading arc flag")
        ch = self.d[self.pos]
        if ch not in ("0", "1"):
            raise ValueError(f"Expected arc flag '0' or '1' at index {self.pos}, got {ch!r}")
        self.pos += 1
        return int(ch)


def vec_angle(ux: float, uy: float, vx: float, vy: float) -> float:
    dot = ux * vx + uy * vy
    norm = math.hypot(ux, uy) * math.hypot(vx, vy)
    if norm == 0.0:
        return 0.0
    cos_val = max(-1.0, min(1.0, dot / norm))
    angle = math.acos(cos_val)
    if ux * vy - uy * vx < 0.0:
        angle = -angle
    return angle


def arc_to_cubics(
    x1: float,
    y1: float,
    rx_in: float,
    ry_in: float,
    phi_deg: float,
    large_arc: int,
    sweep: int,
    x2: float,
    y2: float,
) -> list[PathCmd]:
    """Convert SVG elliptical arc to cubic Beziers (W3C SVG 1.1 Appendix F.6)."""
    if math.isclose(x1, x2, abs_tol=1e-9) and math.isclose(y1, y2, abs_tol=1e-9):
        return []

    rx = abs(rx_in)
    ry = abs(ry_in)
    if rx < 1e-9 or ry < 1e-9:
        return [PathCmd("LineTo", x2, y2)]

    phi = math.radians(phi_deg % 360.0)
    cos_phi = math.cos(phi)
    sin_phi = math.sin(phi)

    # Step 1: Compute (x1', y1')
    dx2 = (x1 - x2) * 0.5
    dy2 = (y1 - y2) * 0.5
    x1p = cos_phi * dx2 + sin_phi * dy2
    y1p = -sin_phi * dx2 + cos_phi * dy2

    # Ensure radii are large enough (F.6.6)
    x1p_sq = x1p * x1p
    y1p_sq = y1p * y1p
    rx_sq = rx * rx
    ry_sq = ry * ry
    lam = x1p_sq / rx_sq + y1p_sq / ry_sq
    if lam > 1.0:
        scale = math.sqrt(lam)
        rx *= scale
        ry *= scale
        rx_sq = rx * rx
        ry_sq = ry * ry

    # Step 2: Compute (cx', cy')
    num = max(0.0, rx_sq * ry_sq - rx_sq * y1p_sq - ry_sq * x1p_sq)
    den = rx_sq * y1p_sq + ry_sq * x1p_sq
    coef = math.sqrt(num / den) if den > 0.0 else 0.0
    if large_arc == sweep:
        coef = -coef
    cxp = coef * (rx * y1p / ry)
    cyp = coef * -(ry * x1p / rx)

    # Step 3: Compute (cx, cy) from (cx', cy')
    cx = cos_phi * cxp - sin_phi * cyp + (x1 + x2) * 0.5
    cy = sin_phi * cxp + cos_phi * cyp + (y1 + y2) * 0.5

    # Step 4: Compute theta1 and dtheta
    ux = (x1p - cxp) / rx
    uy = (y1p - cyp) / ry
    vx = (-x1p - cxp) / rx
    vy = (-y1p - cyp) / ry

    theta1 = vec_angle(1.0, 0.0, ux, uy)
    dtheta = vec_angle(ux, uy, vx, vy)
    if sweep == 0 and dtheta > 0.0:
        dtheta -= 2.0 * math.pi
    elif sweep == 1 and dtheta < 0.0:
        dtheta += 2.0 * math.pi

    # Split arc into segments of at most pi/2
    segments = max(1, int(math.ceil(abs(dtheta) / (math.pi * 0.5))))
    delta = dtheta / segments
    alpha = (4.0 / 3.0) * math.tan(delta * 0.25)

    def ellipse_point(angle: float) -> tuple[float, float]:
        ca = math.cos(angle)
        sa = math.sin(angle)
        return (
            cx + rx * cos_phi * ca - ry * sin_phi * sa,
            cy + rx * sin_phi * ca + ry * cos_phi * sa,
        )

    def ellipse_deriv(angle: float) -> tuple[float, float]:
        ca = math.cos(angle)
        sa = math.sin(angle)
        return (
            -rx * cos_phi * sa - ry * sin_phi * ca,
            -rx * sin_phi * sa + ry * cos_phi * ca,
        )

    cmds: list[PathCmd] = []
    t = theta1
    p1 = ellipse_point(t)
    d1 = ellipse_deriv(t)
    for _ in range(segments):
        t_next = t + delta
        p2 = ellipse_point(t_next)
        d2 = ellipse_deriv(t_next)
        cp1x = p1[0] + alpha * d1[0]
        cp1y = p1[1] + alpha * d1[1]
        cp2x = p2[0] - alpha * d2[0]
        cp2y = p2[1] - alpha * d2[1]
        cmds.append(PathCmd("CubicTo", cp1x, cp1y, cp2x, cp2y, p2[0], p2[1]))
        t = t_next
        p1 = p2
        d1 = d2
    return cmds


def quad_to_cubic(
    x0: float, y0: float, qx: float, qy: float, x: float, y: float
) -> PathCmd:
    cp1x = x0 + (2.0 / 3.0) * (qx - x0)
    cp1y = y0 + (2.0 / 3.0) * (qy - y0)
    cp2x = x + (2.0 / 3.0) * (qx - x)
    cp2y = y + (2.0 / 3.0) * (qy - y)
    return PathCmd("CubicTo", cp1x, cp1y, cp2x, cp2y, x, y)


def parse_path_d(d: str) -> list[PathCmd]:
    cursor = PathCursor(d)
    cmds: list[PathCmd] = []

    cur_x = 0.0
    cur_y = 0.0
    start_x = 0.0
    start_y = 0.0
    last_ctrl_x = 0.0
    last_ctrl_y = 0.0
    last_cmd = ""
    active_cmd = ""

    while not cursor.eof():
        if cursor.peek_is_command() or not active_cmd:
            active_cmd = cursor.read_command()

        cmd = active_cmd
        if cmd in ("M", "m"):
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "m":
                x += cur_x
                y += cur_y
            cmds.append(PathCmd("MoveTo", x, y))
            cur_x, cur_y = x, y
            start_x, start_y = x, y
            last_cmd = cmd
            active_cmd = "L" if cmd == "M" else "l"
        elif cmd in ("L", "l"):
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "l":
                x += cur_x
                y += cur_y
            cmds.append(PathCmd("LineTo", x, y))
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("H", "h"):
            x = cursor.read_number()
            if cmd == "h":
                x += cur_x
            # Preserve short dot segments like h.01 so round-cap strokes render dots.
            cmds.append(PathCmd("LineTo", x, cur_y))
            cur_x = x
            last_cmd = cmd
        elif cmd in ("V", "v"):
            y = cursor.read_number()
            if cmd == "v":
                y += cur_y
            cmds.append(PathCmd("LineTo", cur_x, y))
            cur_y = y
            last_cmd = cmd
        elif cmd in ("C", "c"):
            x1 = cursor.read_number()
            y1 = cursor.read_number()
            x2 = cursor.read_number()
            y2 = cursor.read_number()
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "c":
                x1 += cur_x
                y1 += cur_y
                x2 += cur_x
                y2 += cur_y
                x += cur_x
                y += cur_y
            cmds.append(PathCmd("CubicTo", x1, y1, x2, y2, x, y))
            last_ctrl_x, last_ctrl_y = x2, y2
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("S", "s"):
            if last_cmd in ("C", "c", "S", "s"):
                x1 = 2.0 * cur_x - last_ctrl_x
                y1 = 2.0 * cur_y - last_ctrl_y
            else:
                x1, y1 = cur_x, cur_y
            x2 = cursor.read_number()
            y2 = cursor.read_number()
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "s":
                x2 += cur_x
                y2 += cur_y
                x += cur_x
                y += cur_y
            cmds.append(PathCmd("CubicTo", x1, y1, x2, y2, x, y))
            last_ctrl_x, last_ctrl_y = x2, y2
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("Q", "q"):
            qx = cursor.read_number()
            qy = cursor.read_number()
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "q":
                qx += cur_x
                qy += cur_y
                x += cur_x
                y += cur_y
            cmds.append(quad_to_cubic(cur_x, cur_y, qx, qy, x, y))
            last_ctrl_x, last_ctrl_y = qx, qy
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("T", "t"):
            if last_cmd in ("Q", "q", "T", "t"):
                qx = 2.0 * cur_x - last_ctrl_x
                qy = 2.0 * cur_y - last_ctrl_y
            else:
                qx, qy = cur_x, cur_y
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "t":
                x += cur_x
                y += cur_y
            cmds.append(quad_to_cubic(cur_x, cur_y, qx, qy, x, y))
            last_ctrl_x, last_ctrl_y = qx, qy
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("A", "a"):
            rx = cursor.read_number()
            ry = cursor.read_number()
            x_rot = cursor.read_number()
            large_arc = cursor.read_flag()
            sweep = cursor.read_flag()
            x = cursor.read_number()
            y = cursor.read_number()
            if cmd == "a":
                x += cur_x
                y += cur_y
            cmds.extend(
                arc_to_cubics(cur_x, cur_y, rx, ry, x_rot, large_arc, sweep, x, y)
            )
            cur_x, cur_y = x, y
            last_cmd = cmd
        elif cmd in ("Z", "z"):
            cmds.append(PathCmd("Close"))
            cur_x, cur_y = start_x, start_y
            last_cmd = cmd
            active_cmd = ""
        else:
            raise ValueError(f"Unsupported SVG path command: {cmd!r}")

    return cmds


def rect_to_cmds(
    x: float, y: float, w: float, h: float, rx: float = 0.0, ry: float = 0.0
) -> list[PathCmd]:
    if w <= 0.0 or h <= 0.0:
        return []
    if rx <= 0.0 and ry > 0.0:
        rx = ry
    elif ry <= 0.0 and rx > 0.0:
        ry = rx
    rx = min(max(0.0, rx), w * 0.5)
    ry = min(max(0.0, ry), h * 0.5)

    if rx <= 1e-6 or ry <= 1e-6:
        return [
            PathCmd("MoveTo", x, y),
            PathCmd("LineTo", x + w, y),
            PathCmd("LineTo", x + w, y + h),
            PathCmd("LineTo", x, y + h),
            PathCmd("Close"),
        ]

    kx = rx * KAPPA
    ky = ry * KAPPA
    x0, x1 = x, x + w
    y0, y1 = y, y + h
    return [
        PathCmd("MoveTo", x0 + rx, y0),
        PathCmd("LineTo", x1 - rx, y0),
        PathCmd("CubicTo", x1 - rx + kx, y0, x1, y0 + ry - ky, x1, y0 + ry),
        PathCmd("LineTo", x1, y1 - ry),
        PathCmd("CubicTo", x1, y1 - ry + ky, x1 - rx + kx, y1, x1 - rx, y1),
        PathCmd("LineTo", x0 + rx, y1),
        PathCmd("CubicTo", x0 + rx - kx, y1, x0, y1 - ry + ky, x0, y1 - ry),
        PathCmd("LineTo", x0, y0 + ry),
        PathCmd("CubicTo", x0, y0 + ry - ky, x0 + rx - kx, y0, x0 + rx, y0),
        PathCmd("Close"),
    ]


def ellipse_to_cmds(cx: float, cy: float, rx: float, ry: float) -> list[PathCmd]:
    if rx <= 0.0 or ry <= 0.0:
        return []
    kx = rx * KAPPA
    ky = ry * KAPPA
    return [
        PathCmd("MoveTo", cx, cy - ry),
        PathCmd("CubicTo", cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy),
        PathCmd("CubicTo", cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry),
        PathCmd("CubicTo", cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy),
        PathCmd("CubicTo", cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry),
        PathCmd("Close"),
    ]


def parse_points(raw: str) -> list[tuple[float, float]]:
    nums = [float(m.group(0)) for m in NUMBER_RE.finditer(raw)]
    if len(nums) % 2 != 0:
        raise ValueError(f"Odd number of coordinates in points attribute: {raw!r}")
    return [(nums[i], nums[i + 1]) for i in range(0, len(nums), 2)]


def parse_svg_file(svg_path: pathlib.Path) -> list[PathCmd]:
    tree = ET.parse(svg_path)
    root = tree.getroot()
    cmds: list[PathCmd] = []

    for elem in root.iter():
        tag = elem.tag.split("}")[-1]
        if tag in ("svg", "g", "defs", "title", "desc"):
            continue
        if tag == "path":
            d = elem.attrib.get("d", "")
            if d:
                cmds.extend(parse_path_d(d))
        elif tag == "rect":
            x = float(elem.attrib.get("x", "0"))
            y = float(elem.attrib.get("y", "0"))
            w = float(elem.attrib.get("width", "0"))
            h = float(elem.attrib.get("height", "0"))
            rx = float(elem.attrib.get("rx", "0"))
            ry = float(elem.attrib.get("ry", "0"))
            cmds.extend(rect_to_cmds(x, y, w, h, rx, ry))
        elif tag == "circle":
            cx = float(elem.attrib.get("cx", "0"))
            cy = float(elem.attrib.get("cy", "0"))
            r = float(elem.attrib.get("r", "0"))
            cmds.extend(ellipse_to_cmds(cx, cy, r, r))
        elif tag == "ellipse":
            cx = float(elem.attrib.get("cx", "0"))
            cy = float(elem.attrib.get("cy", "0"))
            rx = float(elem.attrib.get("rx", "0"))
            ry = float(elem.attrib.get("ry", "0"))
            cmds.extend(ellipse_to_cmds(cx, cy, rx, ry))
        elif tag == "line":
            x1 = float(elem.attrib.get("x1", "0"))
            y1 = float(elem.attrib.get("y1", "0"))
            x2 = float(elem.attrib.get("x2", "0"))
            y2 = float(elem.attrib.get("y2", "0"))
            cmds.append(PathCmd("MoveTo", x1, y1))
            cmds.append(PathCmd("LineTo", x2, y2))
        elif tag in ("polyline", "polygon"):
            pts = parse_points(elem.attrib.get("points", ""))
            if pts:
                cmds.append(PathCmd("MoveTo", pts[0][0], pts[0][1]))
                for px, py in pts[1:]:
                    cmds.append(PathCmd("LineTo", px, py))
                if tag == "polygon":
                    cmds.append(PathCmd("Close"))
        else:
            raise ValueError(f"Unsupported SVG tag <{tag}> in {svg_path}")

    return cmds


def fmt_float(val: float) -> str:
    if abs(val) < 1e-6:
        return "0.0f"
    s = f"{val:.6f}".rstrip("0")
    if s.endswith("."):
        s += "0"
    if s == "-0.0":
        return "0.0f"
    return f"{s}f"


def make_ident(name: str) -> str:
    parts = re.split(r"[^a-zA-Z0-9]+", name)
    return "kIcon" + "".join(p.capitalize() for p in parts if p)


def generate_header(icons: dict[str, list[PathCmd]]) -> str:
    lines: list[str] = [
        "#pragma once",
        "",
        "// Auto-generated by tools/icons/svg_to_d2d.py from tools/icons/svg/*.svg.",
        "// Do not edit manually.",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace wd::ui::icons {",
        "",
        "enum class PathOp : std::uint8_t {",
        "  MoveTo = 0,",
        "  LineTo,",
        "  CubicTo,",
        "  Close,",
        "};",
        "",
        "struct PathCmd {",
        "  PathOp op{PathOp::MoveTo};",
        "  float x1{0.0f};",
        "  float y1{0.0f};",
        "  float x2{0.0f};",
        "  float y2{0.0f};",
        "  float x3{0.0f};",
        "  float y3{0.0f};",
        "};",
        "",
        "struct IconDef {",
        "  std::string_view name;",
        "  const PathCmd* cmds{nullptr};",
        "  std::size_t count{0};",
        "};",
        "",
    ]

    sorted_names = sorted(icons.keys())
    for name in sorted_names:
        ident = make_ident(name)
        cmds = icons[name]
        lines.append(f"inline constexpr PathCmd {ident}[] = {{")
        for c in cmds:
            if c.op == "Close":
                lines.append("    {PathOp::Close, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f},")
            elif c.op in ("MoveTo", "LineTo"):
                lines.append(
                    f"    {{PathOp::{c.op}, {fmt_float(c.x1)}, {fmt_float(c.y1)}, "
                    f"0.0f, 0.0f, 0.0f, 0.0f}},"
                )
            else:
                lines.append(
                    f"    {{PathOp::CubicTo, {fmt_float(c.x1)}, {fmt_float(c.y1)}, "
                    f"{fmt_float(c.x2)}, {fmt_float(c.y2)}, "
                    f"{fmt_float(c.x3)}, {fmt_float(c.y3)}}},"
                )
        lines.append("};")
        lines.append("")

    lines.append("inline constexpr IconDef kIcons[] = {")
    for name in sorted_names:
        ident = make_ident(name)
        lines.append(f'    {{"{name}", {ident}, std::size({ident})}},')
    lines.append("};")
    lines.append("")

    lines.append("inline constexpr std::string_view resolveIconAlias(std::string_view name) noexcept {")
    for alias, target in LEGACY_ALIASES.items():
        lines.append(f'  if (name == "{alias}") return "{target}";')
    lines.append("  return name;")
    lines.append("}")
    lines.append("")

    lines.extend(
        [
            "inline const IconDef* findIcon(std::string_view name) noexcept {",
            "  const std::string_view canonical = resolveIconAlias(name);",
            "  for (const IconDef& icon : kIcons) {",
            "    if (icon.name == canonical) {",
            "      return &icon;",
            "    }",
            "  }",
            "  return nullptr;",
            "}",
            "",
            "}  // namespace wd::ui::icons",
            "",
        ]
    )

    return "\n".join(lines)


def render_preview(icons: dict[str, list[PathCmd]], out_png: pathlib.Path) -> None:
    import os

    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    from PIL import Image, ImageDraw, ImageFont
    from PySide6.QtCore import QPointF, QRectF, Qt
    from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter, QPainterPath, QPen

    _app = QGuiApplication.instance() or QGuiApplication(["svg_to_d2d"])

    names = sorted(icons.keys())
    cols = 6
    rows = math.ceil(len(names) / cols)
    cell_w = 180
    cell_h = 150
    margin = 24
    header_h = 56
    img_w = margin * 2 + cols * cell_w
    img_h = margin * 2 + header_h + rows * cell_h

    img = QImage(img_w, img_h, QImage.Format.Format_RGBA8888)
    img.fill(QColor("#1C1C1E"))

    p = QPainter(img)
    p.setRenderHint(QPainter.RenderHint.Antialiasing, True)

    label_positions: list[tuple[float, float, str, str]] = []
    for idx, name in enumerate(names):
        r = idx // cols
        c = idx % cols
        x0 = margin + c * cell_w
        y0 = margin + header_h + r * cell_h

        # Subtle tile card
        p.setPen(QPen(QColor("#2C2C2E"), 1.0))
        p.setBrush(QColor("#242426"))
        p.drawRoundedRect(QRectF(x0 + 6, y0 + 6, cell_w - 12, cell_h - 12), 14, 14)

        path = QPainterPath()
        for cmd in icons[name]:
            if cmd.op == "MoveTo":
                path.moveTo(QPointF(cmd.x1, cmd.y1))
            elif cmd.op == "LineTo":
                path.lineTo(QPointF(cmd.x1, cmd.y1))
            elif cmd.op == "CubicTo":
                path.cubicTo(
                    QPointF(cmd.x1, cmd.y1),
                    QPointF(cmd.x2, cmd.y2),
                    QPointF(cmd.x3, cmd.y3),
                )
            elif cmd.op == "Close":
                path.closeSubpath()

        pen = QPen(
            QColor("#FFFFFF"),
            2.0,
            Qt.PenStyle.SolidLine,
            Qt.PenCapStyle.RoundCap,
            Qt.PenJoinStyle.RoundJoin,
        )
        p.setBrush(Qt.BrushStyle.NoBrush)

        # Draw large 48px preview
        p.save()
        p.translate(x0 + cell_w * 0.5 - 24.0, y0 + 28.0)
        p.scale(2.0, 2.0)
        p.setPen(pen)
        p.drawPath(path)
        p.restore()

        # Draw small 24px preview on the right corner of the card for pixel sharpness check
        p.save()
        p.translate(x0 + cell_w - 40.0, y0 + 18.0)
        p.setPen(pen)
        p.drawPath(path)
        p.restore()

        label_positions.append((x0 + cell_w * 0.5, y0 + 104, name, f"{len(icons[name])} cmds"))

    p.end()

    buf = bytes(img.constBits())
    pil_img = Image.frombuffer("RGBA", (img_w, img_h), buf, "raw", "RGBA", img.bytesPerLine(), 1).copy()
    draw = ImageDraw.Draw(pil_img)

    font_path = pathlib.Path("C:/Windows/Fonts/segoeui.ttf")
    font_bold = pathlib.Path("C:/Windows/Fonts/seguisb.ttf")
    if font_bold.exists():
        title_font = ImageFont.truetype(str(font_bold), 20)
    else:
        title_font = ImageFont.load_default()
    if font_path.exists():
        label_font = ImageFont.truetype(str(font_path), 12)
        small_font = ImageFont.truetype(str(font_path), 11)
    else:
        label_font = ImageFont.load_default()
        small_font = ImageFont.load_default()

    draw.text(
        (margin, margin + 6),
        f"WristDesk Vector Icons QA ({len(names)} Lucide icons replayed from PathCmd)",
        font=title_font,
        fill=(242, 242, 247, 255),
    )

    for cx, ty, name, count_txt in label_positions:
        draw.text((cx, ty), name, font=label_font, fill=(229, 229, 234, 255), anchor="mm")
        draw.text((cx, ty + 18), count_txt, font=small_font, fill=(142, 142, 147, 255), anchor="mm")

    out_png.parent.mkdir(parents=True, exist_ok=True)
    pil_img.save(out_png, format="PNG")


def main() -> int:
    parser = argparse.ArgumentParser(description="Compile SVG icons to Direct2D PathCmd C++20 header.")
    parser.add_argument("--svg-dir", required=True, help="Directory containing *.svg icons")
    parser.add_argument("--out", required=True, help="Output C++ header path")
    parser.add_argument("--preview", default="", help="Optional PNG contact sheet output path")
    args = parser.parse_args()

    svg_dir = pathlib.Path(args.svg_dir)
    if not svg_dir.is_dir():
        print(f"ERROR: svg directory not found: {svg_dir}", file=sys.stderr)
        return 2

    svg_files = sorted(svg_dir.glob("*.svg"))
    if not svg_files:
        print(f"ERROR: no *.svg files found in {svg_dir}", file=sys.stderr)
        return 3

    icons: dict[str, list[PathCmd]] = {}
    for svg_path in svg_files:
        cmds = parse_svg_file(svg_path)
        if not cmds:
            print(f"ERROR: parsed 0 commands from {svg_path}", file=sys.stderr)
            return 4
        icons[svg_path.stem] = cmds

    # Verify all legacy alias targets exist.
    for alias, target in LEGACY_ALIASES.items():
        if target not in icons:
            print(f"ERROR: legacy alias {alias!r} targets missing icon {target!r}", file=sys.stderr)
            return 5

    out_path = pathlib.Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header_text = generate_header(icons)
    out_path.write_text(header_text, encoding="utf-8", newline="\n")

    total_cmds = sum(len(v) for v in icons.values())
    print(f"Generated {out_path} ({len(icons)} icons, {total_cmds} path commands, {len(LEGACY_ALIASES)} aliases)")

    if args.preview:
        preview_path = pathlib.Path(args.preview)
        render_preview(icons, preview_path)
        print(f"Rendered QA preview: {preview_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
