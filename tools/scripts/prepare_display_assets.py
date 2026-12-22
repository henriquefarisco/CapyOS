#!/usr/bin/env python3
"""Generate checked-in CapyDisplay 2.0 assets (CC0 icons, Kenney cursors,
SIL OFL 1.1 Noto Sans AA fonts, and Aguas do Brasil baseline JPEG wallpapers).
"""

from __future__ import annotations

import argparse
import math
import re
import shutil
import struct
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

GLYPH_COUNT = 95 + 96 + 16  # ASCII 32..126, Latin-1 160..255, extra UI 256..271
EXTRA_CODEPOINTS = [
    0x2022,  # bullet
    0x2014,  # em dash
    0x2013,  # en dash
    0x2026,  # ellipsis
    0x203A,  # single right angle quote
    0x2039,  # single left angle quote
    0x25A1,  # white square (maximize)
    0x2191,  # up arrow
    0x2193,  # down arrow
    0x21B5,  # return arrow
    0x2190,  # left arrow
    0x2192,  # right arrow
    0x2265,  # >=
    0x2264,  # <=
    0x2212,  # minus sign
    0x2248,  # approx
]

CURSOR_SPECS = [
    ("bracket_a_vertical.png", "TEXT", 16, 16),
    ("busy_hourglass.png", "LOADING", 16, 16),
    ("cursor_alias.png", "ALIAS", 3, 3),
    ("cursor_busy.png", "BUSY_ARROW", 5, 3),
    ("cursor_copy.png", "COPY", 3, 3),
    ("cursor_disabled.png", "NOT_ALLOWED", 4, 3),
    ("cursor_help.png", "HELP", 6, 3),
    ("cursor_none.png", "ARROW", 9, 5),
    ("hand_thin_closed.png", "GRABBING", 16, 16),
    ("hand_thin_open.png", "GRAB", 16, 16),
    ("hand_thin_point.png", "HAND", 9, 6),
    ("resize_a_cross.png", "MOVE", 16, 16),
    ("resize_a_diagonal.png", "RESIZE_NESW", 16, 16),
    ("resize_a_diagonal_mirror.png", "RESIZE_NWSE", 16, 16),
    ("resize_a_horizontal.png", "RESIZE_H", 16, 16),
    ("resize_a_vertical.png", "RESIZE_V", 16, 16),
    ("zoom_in.png", "ZOOM_IN", 14, 14),
    ("zoom_out.png", "ZOOM_OUT", 14, 14),
]

WALLPAPERS = [
    ("01-igarape.png", "igarape.jpg"),
    ("02-vazante.png", "vazante.jpg"),
    ("03-buriti.png", "buriti.jpg"),
]

CAPYBARA_PROFILE_SVG = (
    '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
    'fill="none" stroke="currentColor" stroke-width="1.75" '
    'stroke-linecap="round" stroke-linejoin="round">'
    '<path d="M4 18V12C4 8.5 6.8 6.5 11.5 6.5L13 4.2L14.5 6.5'
    'C17.2 6.8 19.6 8.2 20.4 10.6C20.9 12.1 20.5 14.3 18.8 15.2'
    'C17 16.1 14 15.8 12.2 17.5C11.4 18.3 11 19.5 11 20.5"/>'
    '<path d="M15.8 10.2h.02"/><path d="M18.6 12.4h.8"/></svg>'
)

# 14 additional 24x24 CC0-equivalent geometric vector icons appended after the
# 48 Line-01 icons + capybara so existing enum IDs (0..48) remain unchanged.
SYNTHETIC_SVGS = [
    ("home",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M3 10.5L12 3l9 7.5"/>'
     '<path d="M5.5 9.5V20h13V9.5"/><path d="M9.5 20v-6h5v6"/></svg>'),
    ("image",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><rect x="3" y="4" width="18" height="16" rx="2"/>'
     '<circle cx="8.5" cy="9.5" r="1.5"/>'
     '<path d="M21 15l-4.5-4.5L6 20"/></svg>'),
    ("video",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><rect x="2.5" y="5.5" width="13.5" height="13" rx="2"/>'
     '<path d="M16 10l5.5-3.2v10.4L16 14"/></svg>'),
    ("user",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><circle cx="12" cy="8" r="4"/>'
     '<path d="M4.5 20c0-3.5 3.4-6 7.5-6 4.1 0 7.5 2.5 7.5 6"/></svg>'),
    ("shield",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M12 3l7.5 3.2v5.6c0 4.6-3.2 8.1-7.5 9.4'
     '-4.3-1.3-7.5-4.8-7.5-9.4V6.2L12 3Z"/></svg>'),
    ("chevron-left",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M15 5l-7 7 7 7"/></svg>'),
    ("chevron-right",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M9 5l7 7-7 7"/></svg>'),
    ("sparkle",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M12 3l2.2 6.8L21 12l-6.8 2.2L12 21'
     'l-2.2-6.8L3 12l6.8-2.2L12 3Z"/><path d="M18.5 5.2h.02"/></svg>'),
    ("list",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M4 6h.02M4 12h.02M4 18h.02"/>'
     '<path d="M8.5 6H20M8.5 12H20M8.5 18H20"/></svg>'),
    ("brush",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M18.5 3.5l2 2-9.2 9.2-2-2 9.2-9.2Z"/>'
     '<path d="M10.3 13.7c-1.8-.4-3.7.4-4.3 2-.4 1.1-.8 2.2-2.2 3'
     ' 2.2.8 5.4.2 6.8-1.7.7-1 .6-2.3-.3-3.3Z"/></svg>'),
    ("accessibility",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><circle cx="12" cy="5.2" r="1.8"/>'
     '<path d="M4.5 9.5h15"/><path d="M12 9.5v4.5l-3.5 6M12 14l3.5 6"/></svg>'),
    ("clock",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><circle cx="12" cy="12" r="9"/>'
     '<path d="M12 7v5l3.5 2.2"/></svg>'),
    ("logout",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M10 4H5a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h5"/>'
     '<path d="M15 16l4-4-4-4M19 12H9"/></svg>'),
    ("plus",
     '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
     'stroke-width="1.75"><path d="M12 5v14M5 12h14"/></svg>'),
]

TOKEN_RE = re.compile(r"[MmLlHhVvCcQqAaZz]|[-+]?(?:\d*\.\d+|\d+)(?:[eE][-+]?\d+)?")


def svg_arc_points(x0, y0, rx, ry, phi_deg, large_arc, sweep, x1, y1, steps=16):
    if rx == 0 or ry == 0 or (x0 == x1 and y0 == y1):
        return [(x1, y1)]
    rx, ry = abs(rx), abs(ry)
    phi = math.radians(phi_deg)
    cp, sp = math.cos(phi), math.sin(phi)
    dx2, dy2 = (x0 - x1) / 2.0, (y0 - y1) / 2.0
    x1p = cp * dx2 + sp * dy2
    y1p = -sp * dx2 + cp * dy2
    lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry)
    if lam > 1.0:
        s = math.sqrt(lam)
        rx *= s
        ry *= s
    num = max(0.0, rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p)
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    coef = math.sqrt(num / den) if den > 1e-9 else 0.0
    if large_arc == sweep:
        coef = -coef
    cxp = coef * (rx * y1p / ry)
    cyp = coef * (-ry * x1p / rx)
    cx = cp * cxp - sp * cyp + (x0 + x1) / 2.0
    cy = sp * cxp + cp * cyp + (y0 + y1) / 2.0

    def vec_angle(ux, uy, vx, vy):
        dot = ux * vx + uy * vy
        mag = math.hypot(ux, uy) * math.hypot(vx, vy)
        ang = math.acos(max(-1.0, min(1.0, dot / max(1e-9, mag))))
        return -ang if (ux * vy - uy * vx) < 0 else ang

    t1 = vec_angle(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dt = vec_angle((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not sweep and dt > 0:
        dt -= 2.0 * math.pi
    elif sweep and dt < 0:
        dt += 2.0 * math.pi
    pts = []
    for i in range(1, steps + 1):
        t = t1 + dt * (i / steps)
        ex, ey = rx * math.cos(t), ry * math.sin(t)
        pts.append((cp * ex - sp * ey + cx, sp * ex + cp * ey + cy))
    return pts


def parse_svg_path(d_attr: str):
    tokens = TOKEN_RE.findall(d_attr)
    idx = 0
    cmd = ""
    cx = cy = sx = sy = 0.0
    subpaths = []
    cur = []

    def is_cmd(tok: str) -> bool:
        return len(tok) == 1 and tok.isalpha()

    def next_f() -> float:
        nonlocal idx
        v = float(tokens[idx])
        idx += 1
        return v

    def next_flag() -> int:
        return int(next_f())

    while idx < len(tokens):
        if is_cmd(tokens[idx]):
            cmd = tokens[idx]
            idx += 1
        elif cmd in ("M", "m"):
            cmd = "L" if cmd == "M" else "l"
        if cmd in ("Z", "z"):
            if cur:
                cur.append((sx, sy))
                subpaths.append(cur)
                cur = []
            cx, cy = sx, sy
            continue
        if cmd in ("M", "m"):
            if cur:
                subpaths.append(cur)
            x, y = next_f(), next_f()
            if cmd == "m":
                x, y = cx + x, cy + y
            cx, cy = sx, sy = x, y
            cur = [(cx, cy)]
            cmd = "L" if cmd == "M" else "l"
        elif cmd in ("L", "l"):
            x, y = next_f(), next_f()
            if cmd == "l":
                x, y = cx + x, cy + y
            cx, cy = x, y
            cur.append((cx, cy))
        elif cmd in ("H", "h"):
            x = next_f()
            cx = x if cmd == "H" else cx + x
            cur.append((cx, cy))
        elif cmd in ("V", "v"):
            y = next_f()
            cy = y if cmd == "V" else cy + y
            cur.append((cx, cy))
        elif cmd in ("Q", "q"):
            x1, y1, x, y = next_f(), next_f(), next_f(), next_f()
            if cmd == "q":
                x1, y1, x, y = cx + x1, cy + y1, cx + x, cy + y
            p0 = (cx, cy)
            for s in range(1, 13):
                t = s / 12.0
                mt = 1.0 - t
                cur.append((
                    mt * mt * p0[0] + 2 * mt * t * x1 + t * t * x,
                    mt * mt * p0[1] + 2 * mt * t * y1 + t * t * y,
                ))
            cx, cy = x, y
        elif cmd in ("C", "c"):
            x1, y1, x2, y2, x, y = [next_f() for _ in range(6)]
            if cmd == "c":
                x1, y1, x2, y2, x, y = (
                    cx + x1, cy + y1, cx + x2, cy + y2, cx + x, cy + y
                )
            p0 = (cx, cy)
            for s in range(1, 17):
                t = s / 16.0
                mt = 1.0 - t
                cur.append((
                    mt**3 * p0[0] + 3 * mt**2 * t * x1 + 3 * mt * t**2 * x2 + t**3 * x,
                    mt**3 * p0[1] + 3 * mt**2 * t * y1 + 3 * mt * t**2 * y2 + t**3 * y,
                ))
            cx, cy = x, y
        elif cmd in ("A", "a"):
            rx, ry, rot = next_f(), next_f(), next_f()
            la, sw = next_flag(), next_flag()
            x, y = next_f(), next_f()
            if cmd == "a":
                x, y = cx + x, cy + y
            cur.extend(svg_arc_points(cx, cy, rx, ry, rot, la, sw, x, y))
            cx, cy = x, y
        else:
            raise ValueError(f"Unsupported SVG path cmd {cmd!r} in {d_attr!r}")
    if cur:
        subpaths.append(cur)
    return subpaths


def stroke_polyline_ss(draw: ImageDraw.ImageDraw, pts, scale: float, width_px: float):
    r = width_px * 0.5
    spts = [(x * scale, y * scale) for x, y in pts]
    if len(spts) == 1:
        x, y = spts[0]
        draw.ellipse((x - r, y - r, x + r, y + r), fill=255)
        return
    iw = max(1, int(round(width_px)))
    for i in range(len(spts) - 1):
        x0, y0 = spts[i]
        x1, y1 = spts[i + 1]
        if math.hypot(x1 - x0, y1 - y0) < 0.05 * scale:
            draw.ellipse((x0 - r, y0 - r, x0 + r, y0 + r), fill=255)
            continue
        draw.line((x0, y0, x1, y1), fill=255, width=iw)
        draw.ellipse((x0 - r, y0 - r, x0 + r, y0 + r), fill=255)
        draw.ellipse((x1 - r, y1 - r, x1 + r, y1 + r), fill=255)


def rasterize_svg(svg_text: str, out_size: int) -> bytes:
    ss = 4
    canvas_sz = out_size * ss
    scale = canvas_sz / 24.0
    img = Image.new("L", (canvas_sz, canvas_sz), 0)
    draw = ImageDraw.Draw(img)
    root = ET.fromstring(svg_text)
    stroke_w = float(root.attrib.get("stroke-width", "1.75")) * scale

    def walk(node):
        tag = node.tag.split("}")[-1]
        sw = float(node.attrib.get("stroke-width", root.attrib.get("stroke-width", "1.75"))) * scale
        if tag == "path":
            for sp in parse_svg_path(node.attrib["d"]):
                stroke_polyline_ss(draw, sp, scale, sw)
        elif tag == "line":
            pts = [
                (float(node.attrib["x1"]), float(node.attrib["y1"])),
                (float(node.attrib["x2"]), float(node.attrib["y2"])),
            ]
            stroke_polyline_ss(draw, pts, scale, sw)
        elif tag in ("polyline", "polygon"):
            nums = [float(n) for n in re.findall(r"[-+]?(?:\d*\.\d+|\d+)", node.attrib["points"])]
            pts = [(nums[i], nums[i + 1]) for i in range(0, len(nums), 2)]
            if tag == "polygon" and pts:
                pts.append(pts[0])
            stroke_polyline_ss(draw, pts, scale, sw)
        elif tag == "circle":
            cx, cy, r = float(node.attrib["cx"]), float(node.attrib["cy"]), float(node.attrib["r"])
            pts = [(cx + r * math.cos(2 * math.pi * k / 32.0), cy + r * math.sin(2 * math.pi * k / 32.0)) for k in range(33)]
            stroke_polyline_ss(draw, pts, scale, sw)
        elif tag == "rect":
            x, y = float(node.attrib.get("x", 0)), float(node.attrib.get("y", 0))
            w, h = float(node.attrib["width"]), float(node.attrib["height"])
            rx = min(float(node.attrib.get("rx", 0)), w * 0.5, h * 0.5)
            pts = []
            if rx > 0.05:
                corners = [
                    (x + w - rx, y + rx, -math.pi / 2, 0),
                    (x + w - rx, y + h - rx, 0, math.pi / 2),
                    (x + rx, y + h - rx, math.pi / 2, math.pi),
                    (x + rx, y + rx, math.pi, 3 * math.pi / 2),
                ]
                for acx, acy, a0, a1 in corners:
                    for k in range(6):
                        ang = a0 + (a1 - a0) * (k / 5.0)
                        pts.append((acx + rx * math.cos(ang), acy + rx * math.sin(ang)))
                pts.append(pts[0])
            else:
                pts = [(x, y), (x + w, y), (x + w, y + h), (x, y + h), (x, y)]
            stroke_polyline_ss(draw, pts, scale, sw)
        for child in node:
            walk(child)

    walk(root)
    down = img.resize((out_size, out_size), Image.Resampling.LANCZOS)
    raw = list(down.getdata())
    packed = bytearray(len(raw) // 2)
    for i in range(0, len(raw), 2):
        a0 = (raw[i] + 8) // 17
        a1 = (raw[i + 1] + 8) // 17
        packed[i // 2] = ((a0 & 0xF) << 4) | (a1 & 0xF)
    return bytes(packed)


def extract_svg_primitives(svg_text: str):
    """Extract normalized 24x24 vector primitives: ('dot', r, x, y) or ('poly', sw, pts)."""
    root = ET.fromstring(svg_text)
    default_sw = float(root.attrib.get("stroke-width", "1.75"))
    prims = []

    def emit_polyline(pts, sw):
        if not pts:
            return
        if len(pts) == 1 or (
            len(pts) == 2 and math.hypot(pts[1][0] - pts[0][0], pts[1][1] - pts[0][1]) < 0.05
        ):
            prims.append(("dot", sw * 0.5, pts[0][0], pts[0][1]))
            return
        idx = 0
        while idx < len(pts):
            chunk = pts[idx : idx + 250]
            prims.append(("poly", sw, chunk))
            if idx + 250 >= len(pts):
                break
            idx += 249

    def walk(node):
        tag = node.tag.split("}")[-1]
        sw = float(node.attrib.get("stroke-width", default_sw))
        if tag == "path":
            for sp in parse_svg_path(node.attrib["d"]):
                emit_polyline(sp, sw)
        elif tag == "line":
            pts = [
                (float(node.attrib["x1"]), float(node.attrib["y1"])),
                (float(node.attrib["x2"]), float(node.attrib["y2"])),
            ]
            emit_polyline(pts, sw)
        elif tag in ("polyline", "polygon"):
            nums = [float(n) for n in re.findall(r"[-+]?(?:\d*\.\d+|\d+)", node.attrib["points"])]
            pts = [(nums[i], nums[i + 1]) for i in range(0, len(nums), 2)]
            if tag == "polygon" and pts:
                pts.append(pts[0])
            emit_polyline(pts, sw)
        elif tag == "circle":
            cx, cy, r = float(node.attrib["cx"]), float(node.attrib["cy"]), float(node.attrib["r"])
            pts = [
                (cx + r * math.cos(2.0 * math.pi * k / 28.0), cy + r * math.sin(2.0 * math.pi * k / 28.0))
                for k in range(29)
            ]
            emit_polyline(pts, sw)
        elif tag == "rect":
            x, y = float(node.attrib.get("x", 0)), float(node.attrib.get("y", 0))
            w, h = float(node.attrib["width"]), float(node.attrib["height"])
            rx = min(float(node.attrib.get("rx", 0)), w * 0.5, h * 0.5)
            pts = []
            if rx > 0.05:
                corners = [
                    (x + w - rx, y + rx, -math.pi / 2.0, 0.0),
                    (x + w - rx, y + h - rx, 0.0, math.pi / 2.0),
                    (x + rx, y + h - rx, math.pi / 2.0, math.pi),
                    (x + rx, y + rx, math.pi, 3.0 * math.pi / 2.0),
                ]
                for acx, acy, a0, a1 in corners:
                    for k in range(6):
                        ang = a0 + (a1 - a0) * (k / 5.0)
                        pts.append((acx + rx * math.cos(ang), acy + rx * math.sin(ang)))
                pts.append(pts[0])
            else:
                pts = [(x, y), (x + w, y), (x + w, y + h), (x, y + h), (x, y)]
            emit_polyline(pts, sw)
        for child in node:
            walk(child)

    walk(root)
    return prims


def encode_vector_stream(svg_text: str) -> bytes:
    """Encode an SVG into CPYV v2 fixed-point Q8.8 primitives (24.0 viewBox)."""
    prims = extract_svg_primitives(svg_text)
    out = bytearray()
    for prim in prims:
        if prim[0] == "dot":
            _, r, x, y = prim
            r_q8 = max(16, min(65535, int(round(r * 256.0))))
            x_q8 = max(-32767, min(32767, int(round(x * 256.0))))
            y_q8 = max(-32767, min(32767, int(round(y * 256.0))))
            out.extend(struct.pack("<BBHhh", 2, 0, r_q8, x_q8, y_q8))
        else:
            _, sw, pts = prim
            sw_q8 = max(64, min(65535, int(round(sw * 256.0))))
            out.extend(struct.pack("<BBH", 1, len(pts), sw_q8))
            for x, y in pts:
                x_q8 = max(-32767, min(32767, int(round(x * 256.0))))
                y_q8 = max(-32767, min(32767, int(round(y * 256.0))))
                out.extend(struct.pack("<hh", x_q8, y_q8))
    out.append(0)  # OP_END
    return bytes(out)


def build_icons_pack(svg_dir: Path, out_bin: Path, out_header: Path):
    svgs = sorted(svg_dir.glob("*.svg"))
    items = [(p.stem, p.read_text(encoding="utf-8")) for p in svgs]
    items.append(("capybara", CAPYBARA_PROFILE_SVG))
    items.extend(SYNTHETIC_SVGS)

    names = [name for name, _ in items]
    streams = [encode_vector_stream(svg_text) for _, svg_text in items]

    # CPYV v2: magic(4)="CPYV" version(u16)=2 count(u16) viewBoxQ8(u16)=6144 pad(u16)=0
    # Followed by count * (offset(u32), len(u32)), then vector streams.
    hdr_sz = 12
    dir_sz = len(streams) * 8
    cur_off = hdr_sz + dir_sz
    dir_buf = bytearray()
    payload = bytearray()
    for st in streams:
        dir_buf.extend(struct.pack("<II", cur_off, len(st)))
        payload.extend(st)
        cur_off += len(st)

    with out_bin.open("wb") as f:
        f.write(struct.pack("<4sHHHH", b"CPYV", 2, len(streams), 24 * 256, 0))
        f.write(dir_buf)
        f.write(payload)

    enum_lines = ["#ifndef GUI_COMPOSITOR_ASSETS_IDS_H", "#define GUI_COMPOSITOR_ASSETS_IDS_H", ""]
    enum_lines.append("enum capy_icon_id {")
    for idx, name in enumerate(names):
        ident = "CAPY_ICON_" + name.upper().replace("-", "_")
        enum_lines.append(f"  {ident} = {idx},")
    enum_lines.append(f"  CAPY_ICON_COUNT = {len(names)}")
    enum_lines.append("};")
    enum_lines.append("")
    enum_lines.append("enum capy_cursor_pack_id {")
    for idx, (_, ident, _, _) in enumerate(CURSOR_SPECS):
        enum_lines.append(f"  CAPY_CURSOR_PACK_{ident} = {idx},")
    enum_lines.append(f"  CAPY_CURSOR_PACK_COUNT = {len(CURSOR_SPECS)}")
    enum_lines.append("};")
    enum_lines.append("")
    enum_lines.append("enum capy_font_role {")
    enum_lines.append("  CAPY_FONT_CAPTION = 0,")
    enum_lines.append("  CAPY_FONT_BODY = 1,")
    enum_lines.append("  CAPY_FONT_HEADING = 2,")
    enum_lines.append("  CAPY_FONT_TITLE = 3,")
    enum_lines.append("  CAPY_FONT_ROLE_COUNT = 4")
    enum_lines.append("};")
    enum_lines.append("")
    enum_lines.append("enum capy_wallpaper_id {")
    enum_lines.append("  CAPY_WALLPAPER_IGARAPE = 0,")
    enum_lines.append("  CAPY_WALLPAPER_VAZANTE = 1,")
    enum_lines.append("  CAPY_WALLPAPER_BURITI = 2,")
    enum_lines.append("  CAPY_WALLPAPER_COUNT = 3")
    enum_lines.append("};")
    enum_lines.append("")
    enum_lines.append("enum capy_app_plaque_id {")
    for idx, name in enumerate([
        "FILES", "BROWSER", "EDITOR", "CAPYAI", "MEDIA",
        "TERMINAL", "SOFTWARE", "TASKS", "SETTINGS", "CALCULATOR"
    ]):
        enum_lines.append(f"  CAPY_PLAQUE_{name} = {idx},")
    enum_lines.append("  CAPY_PLAQUE_COUNT = 10")
    enum_lines.append("};")
    enum_lines.append("")
    enum_lines.append("#endif")
    out_header.write_text("\n".join(enum_lines) + "\n", encoding="utf-8")


def build_cursors_pack(hd_cursor_dir: Path, fallback_dir: Path, out_bin: Path):
    # Header: magic(4) version(u16)=2 count(u16) w(u16)=32 h(u16)=32 -> 12 bytes
    # Per cursor: hx(u8) hy(u8) pad(u16) + 2048 bytes of (luma8, alpha8) pairs
    with out_bin.open("wb") as f:
        f.write(struct.pack("<4sHHHH", b"CPYC", 2, len(CURSOR_SPECS), 32, 32))
        for fname, _, hx, hy in CURSOR_SPECS:
            src = hd_cursor_dir / fname
            if not src.exists():
                src = fallback_dir / fname
            im = Image.open(src).convert("RGBA")
            if im.size != (32, 32):
                im = im.resize((32, 32), Image.Resampling.LANCZOS)
            f.write(struct.pack("<BBH", hx, hy, 0))
            buf = bytearray(32 * 32 * 2)
            pxs = list(im.getdata())
            for i, (r, g, b, a) in enumerate(pxs):
                luma = min(255, (r * 3 + g * 6 + b) // 10)
                buf[i * 2] = luma
                buf[i * 2 + 1] = a
            f.write(buf)


def _pick_glyph_font(ch: str, primary, fallbacks, primary_notdef: bytes):
    """Return the first font that actually defines a glyph for `ch`."""
    def _sig(fnt, c: str) -> bytes:
        im = Image.new("L", (48, 48), 0)
        ImageDraw.Draw(im).text((10, 32), c, font=fnt, anchor="ls", fill=255)
        return im.tobytes()

    if _sig(primary, ch) != primary_notdef:
        return primary
    for fb, fb_notdef in fallbacks:
        if _sig(fb, ch) != fb_notdef:
            return fb
    return primary


def build_font_pack(out_bin: Path):
    noto_reg = Path("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf")
    noto_bold = Path("/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf")
    noto_math = Path("/usr/share/fonts/truetype/noto/NotoSansMath-Regular.ttf")
    dejavu_reg = Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
    dejavu_bold = Path("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf")
    faces = [
        (noto_reg, 12, False),   # CAPY_FONT_CAPTION
        (noto_reg, 14, False),   # CAPY_FONT_BODY
        (noto_bold, 14, True),   # CAPY_FONT_HEADING
        (noto_bold, 20, True),   # CAPY_FONT_TITLE
    ]
    codepoints = list(range(32, 127)) + list(range(160, 256)) + EXTRA_CODEPOINTS
    assert len(codepoints) == GLYPH_COUNT

    # CPYF v2 layout:
    # Header: magic(4)="CPYF", version(u16)=2, num_faces(u16)=4, glyph_count(u16)=207, pad(u16)=0 -> 12 bytes
    # FaceHeader[4]: px_size(u8) line_height(u8) baseline(u8) descent(u8) metrics_off(u32) bitmap_off(u32) -> 12 B each
    # GlyphMetric: w(u8) h(u8) bx(i8) by(i8) adv(u8) pad(u8) pad2(u16) bmp_rel_off(u32) -> 12 B each
    # Bitmap payload: uncompressed 8-bit alpha coverage (gw * gh bytes) for crisp antialiasing.
    def _notdef_sig(fnt) -> bytes:
        im = Image.new("L", (48, 48), 0)
        ImageDraw.Draw(im).text((10, 32), "\uffff", font=fnt, anchor="ls", fill=255)
        return im.tobytes()

    face_records = []
    anchor_x = 32
    anchor_y = 80
    for path, px, is_bold in faces:
        font = ImageFont.truetype(str(path), px)
        primary_notdef = _notdef_sig(font)
        fb_paths = [dejavu_bold if is_bold else noto_math, dejavu_reg]
        fallbacks = []
        for fbp in fb_paths:
            if fbp.exists():
                fbf = ImageFont.truetype(str(fbp), px)
                fallbacks.append((fbf, _notdef_sig(fbf)))
        rendered = []
        min_rel_y = 0
        max_rel_y = 0
        has_ink = False
        for cp in codepoints:
            ch = chr(cp)
            gfont = (
                font
                if cp < 0x2000
                else _pick_glyph_font(ch, font, fallbacks, primary_notdef)
            )
            adv = max(1, min(255, int(round(gfont.getlength(ch)))))
            canvas = Image.new("L", (128, 128), 0)
            d = ImageDraw.Draw(canvas)
            d.text((anchor_x, anchor_y), ch, font=gfont, anchor="ls", fill=255)
            bbox = canvas.getbbox()
            if not bbox:
                rendered.append((None, adv))
                continue
            x0 = max(0, bbox[0] - 1)
            y0 = max(0, bbox[1] - 1)
            x1 = min(128, bbox[2] + 1)
            y1 = min(128, bbox[3] + 1)
            crop = canvas.crop((x0, y0, x1, y1))
            rel_y0 = y0 - anchor_y
            rel_y1 = y1 - anchor_y
            if not has_ink:
                min_rel_y = rel_y0
                max_rel_y = rel_y1
                has_ink = True
            else:
                if rel_y0 < min_rel_y:
                    min_rel_y = rel_y0
                if rel_y1 > max_rel_y:
                    max_rel_y = rel_y1
            rendered.append(((crop, x0 - anchor_x, rel_y0, x1 - x0, y1 - y0), adv))

        baseline = max(0, -min_rel_y)
        descent = max(0, max_rel_y)
        line_h = max(px, baseline + descent)
        metrics = []
        bitmaps = bytearray()
        for info, adv in rendered:
            if info is None:
                metrics.append((0, 0, 0, 0, adv, len(bitmaps)))
                continue
            crop, bx_val, rel_y0, gw, gh = info
            by_val = rel_y0 + baseline
            off = len(bitmaps)
            bitmaps.extend(crop.tobytes())
            bx = max(-127, min(127, bx_val))
            by = max(-127, min(127, by_val))
            metrics.append((min(255, gw), min(255, gh), bx, by, adv, off))

        face_records.append((px, min(255, line_h), min(255, baseline), min(255, descent), metrics, bytes(bitmaps)))

    header_sz = 12 + len(faces) * 12
    cur_off = header_sz
    face_headers = bytearray()
    payload = bytearray()
    for px, lh, asc, desc, metrics, bmps in face_records:
        m_off = cur_off
        b_off = cur_off + len(metrics) * 12
        face_headers.extend(struct.pack("<BBBBII", px, lh, asc, desc, m_off, b_off))
        for gw, gh, bx, by, adv, rel_off in metrics:
            payload.extend(struct.pack("<BBbbBBHI", gw, gh, bx, by, adv, 0, 0, rel_off))
        payload.extend(bmps)
        cur_off = header_sz + len(payload)

    with out_bin.open("wb") as f:
        f.write(struct.pack("<4sHHHH", b"CPYF", 2, len(faces), GLYPH_COUNT, 0))
        f.write(face_headers)
        f.write(payload)


def build_wallpapers(wp_dir: Path, out_dir: Path):
    out_dir.mkdir(parents=True, exist_ok=True)
    for src_name, dst_name in WALLPAPERS:
        subprocess.run(
            [
                "ffmpeg", "-y", "-loglevel", "error",
                "-i", str(wp_dir / src_name),
                "-vf", "scale=1280:720:flags=lanczos",
                "-pix_fmt", "yuvj420p",
                "-q:v", "5",
                str(out_dir / dst_name),
            ],
            check=True,
        )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--design-dir", default="/home/henrique/Área de trabalho/CapyOS/CapyDisplay-15")
    ap.add_argument("--capyos-dir", default="/home/henrique/Área de trabalho/CapyOS/CapyOS")
    ap.add_argument("--preview-dir", default="")
    args = ap.parse_args()

    design = Path(args.design_dir)
    capyos = Path(args.capyos_dir)
    disp = capyos / "assets" / "display"
    disp.mkdir(parents=True, exist_ok=True)
    tp = capyos / "assets" / "third_party"
    tp.mkdir(parents=True, exist_ok=True)

    shutil.copyfile(design / "03-ativos" / "CC0-1.0.txt", tp / "CC0-1.0-LINE01-KENNEY.txt")
    noto_lic = Path("/usr/share/doc/fonts-noto-core/copyright")
    if noto_lic.exists():
        shutil.copyfile(noto_lic, tp / "OFL-1.1-NOTO-SANS.txt")

    build_wallpapers(design / "02-fundos", disp / "wallpapers")
    build_icons_pack(
        design / "03-ativos" / "line-01",
        disp / "icons_pack.bin",
        capyos / "include" / "gui" / "compositor_assets_ids.h",
    )
    build_cursors_pack(
        design / "03-ativos" / "kenney" / "PNG" / "Outline" / "Double",
        design / "03-ativos" / "kenney" / "PNG" / "Outline" / "Default",
        disp / "cursors_pack.bin",
    )
    build_font_pack(disp / "font_noto_pack.bin")

    sizes = {
        p.name: p.stat().st_size
        for p in sorted(list((disp / "wallpapers").glob("*.jpg")) + list(disp.glob("*.bin")))
    }
    print("[ok] generated CapyDisplay 2.0 assets:", sizes, "total=", sum(sizes.values()))

    if args.preview_dir:
        pdir = Path(args.preview_dir)
        pdir.mkdir(parents=True, exist_ok=True)
        # Visual sanity sheet for icons + capybara + synthetic vectors
        svgs = sorted((design / "03-ativos" / "line-01").glob("*.svg"))
        items = [(p.stem, p.read_text(encoding="utf-8")) for p in svgs] + [("capybara", CAPYBARA_PROFILE_SVG)] + SYNTHETIC_SVGS
        rows = (len(items) + 13) // 14
        sheet = Image.new("RGB", (560, rows * 44 + 24), (246, 250, 248))
        for idx, (_, svg_text) in enumerate(items):
            b24 = rasterize_svg(svg_text, 24)
            ox = 16 + (idx % 14) * 38
            oy = 16 + (idx // 14) * 44
            for y in range(24):
                for x in range(24):
                    pi = y * 24 + x
                    byte = b24[pi // 2]
                    a4 = (byte >> 4) if (pi % 2 == 0) else (byte & 0xF)
                    a = a4 / 15.0
                    c = (int(246 * (1 - a) + 16 * a), int(250 * (1 - a) + 47 * a), int(248 * (1 - a) + 49 * a))
                    sheet.putpixel((ox + x, oy + y), c)
        sheet.save(pdir / "icons_preview.png")


if __name__ == "__main__":
    main()
