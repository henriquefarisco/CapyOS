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


def build_icons_pack(svg_dir: Path, out_bin: Path, out_header: Path):
    svgs = sorted(svg_dir.glob("*.svg"))
    names = [p.stem for p in svgs] + ["capybara"]
    blobs = []
    for p in svgs:
        text = p.read_text(encoding="utf-8")
        blobs.append((p.stem, rasterize_svg(text, 20), rasterize_svg(text, 24)))
    blobs.append(("capybara", rasterize_svg(CAPYBARA_PROFILE_SVG, 20), rasterize_svg(CAPYBARA_PROFILE_SVG, 24)))

    # Header: magic(4) version(u16) count(u16) -> 8 bytes, followed by entries (200 + 288 = 488 B each)
    with out_bin.open("wb") as f:
        f.write(struct.pack("<4sHH", b"CPYI", 1, len(blobs)))
        for _, b20, b24 in blobs:
            f.write(b20)
            f.write(b24)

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


def build_cursors_pack(cursor_dir: Path, out_bin: Path):
    # Header: magic(4) version(u16) count(u16) w(u16) h(u16) -> 12 bytes
    # Per cursor: hx(u8) hy(u8) pad(u16) + 1024 bytes of (luma4 << 4) | alpha4
    with out_bin.open("wb") as f:
        f.write(struct.pack("<4sHHHH", b"CPYC", 1, len(CURSOR_SPECS), 32, 32))
        for fname, _, hx, hy in CURSOR_SPECS:
            im = Image.open(cursor_dir / fname).convert("RGBA")
            if im.size != (32, 32):
                im = im.resize((32, 32), Image.Resampling.LANCZOS)
            f.write(struct.pack("<BBH", hx, hy, 0))
            buf = bytearray(32 * 32)
            pxs = list(im.getdata())
            for i, (r, g, b, a) in enumerate(pxs):
                luma = (r * 3 + g * 6 + b) // 10
                l4 = min(15, (luma + 8) // 17)
                a4 = min(15, (a + 8) // 17)
                buf[i] = (l4 << 4) | a4
            f.write(buf)


def build_font_pack(out_bin: Path):
    noto_reg = Path("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf")
    noto_bold = Path("/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf")
    faces = [
        (noto_reg, 13),   # CAPY_FONT_CAPTION
        (noto_reg, 14),   # CAPY_FONT_BODY
        (noto_bold, 16),  # CAPY_FONT_HEADING
        (noto_bold, 22),  # CAPY_FONT_TITLE
    ]
    codepoints = list(range(32, 127)) + list(range(160, 256)) + EXTRA_CODEPOINTS
    assert len(codepoints) == GLYPH_COUNT

    # Layout:
    # Header: magic(4)="CPYF", version(u16)=1, num_faces(u16)=4, glyph_count(u16)=207, pad(u16)=0 -> 12 bytes
    # FaceHeader[4]: px_size(u8) line_height(u8) ascent(u8) descent(u8) metrics_off(u32) bitmap_off(u32) -> 12 B each
    # GlyphMetric[207] per face: w(u8) h(u8) bx(i8) by(i8) adv(u8) pad(u8) bmp_rel_off(u16) -> 8 B each (1656 B)
    # Wait: bitmap payload per face can exceed 64 KiB only if large; at 22px, total bitmap < 24 KiB -> u32 offset is safer!
    # GlyphMetric: w(u8) h(u8) bx(i8) by(i8) adv(u8) pad(u8) pad2(u16) bmp_rel_off(u32) -> 12 B each (2484 B)
    face_records = []
    for path, px in faces:
        font = ImageFont.truetype(str(path), px)
        ascent, descent = font.getmetrics()
        line_h = ascent + max(2, descent)
        metrics = []
        bitmaps = bytearray()
        for cp in codepoints:
            ch = chr(cp)
            adv = int(round(font.getlength(ch)))
            bbox = font.getbbox(ch)
            if not bbox or bbox[2] <= bbox[0] or bbox[3] <= bbox[1]:
                metrics.append((0, 0, 0, 0, max(1, adv), len(bitmaps)))
                continue
            x0, y0, x1, y1 = bbox
            gw, gh = min(64, x1 - x0), min(64, y1 - y0)
            canvas = Image.new("L", (gw + 4, gh + 4), 0)
            d = ImageDraw.Draw(canvas)
            d.text((-x0 + 2, -y0 + 2), ch, font=font, fill=255)
            # Crop back tightly
            crop = canvas.crop((2, 2, 2 + gw, 2 + gh))
            raw = list(crop.getdata())
            packed = bytearray((len(raw) + 1) // 2)
            for i in range(0, len(raw), 2):
                a0 = (raw[i] + 8) // 17
                a1 = (raw[i + 1] + 8) // 17 if i + 1 < len(raw) else 0
                packed[i // 2] = ((a0 & 0xF) << 4) | (a1 & 0xF)
            off = len(bitmaps)
            bitmaps.extend(packed)
            bx = max(-127, min(127, x0))
            by = max(-127, min(127, y0))
            metrics.append((gw, gh, bx, by, max(1, min(255, adv)), off))
        face_records.append((px, min(255, line_h), min(255, ascent), min(255, descent), metrics, bytes(bitmaps)))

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
        f.write(struct.pack("<4sHHHH", b"CPYF", 1, len(faces), GLYPH_COUNT, 0))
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
    build_cursors_pack(design / "03-ativos" / "kenney" / "PNG" / "Outline" / "Default", disp / "cursors_pack.bin")
    build_font_pack(disp / "font_noto_pack.bin")

    sizes = {
        p.name: p.stat().st_size
        for p in sorted(list((disp / "wallpapers").glob("*.jpg")) + list(disp.glob("*.bin")))
    }
    print("[ok] generated CapyDisplay 2.0 assets:", sizes, "total=", sum(sizes.values()))

    if args.preview_dir:
        pdir = Path(args.preview_dir)
        pdir.mkdir(parents=True, exist_ok=True)
        # Visual sanity sheet for icons + capybara
        sheet = Image.new("RGB", (560, 260), (246, 250, 248))
        raw = (disp / "icons_pack.bin").read_bytes()[8:]
        for idx in range(49):
            b24 = raw[idx * 488 + 200 : idx * 488 + 488]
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
