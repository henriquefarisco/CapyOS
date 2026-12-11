"""Read a single VMware console frame through its loopback VNC listener."""

from pathlib import Path
import socket
import struct
import zlib


def _read(stream, size: int) -> bytes:
    data = stream.read(size)
    if len(data) != size:
        raise RuntimeError("VMware VNC connection closed during capture")
    return data


def _png_chunk(tag: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def capture_frame(port: int, path: Path) -> None:
    # RFB 3.8, raw true-color rectangles. The console is read-only and
    # restricted to the loopback listener of the disposable test VM.
    with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
        with client.makefile("rb") as stream:
            if _read(stream, 12) != b"RFB 003.008\n":
                raise RuntimeError("invalid VMware VNC greeting")
            client.sendall(b"RFB 003.008\n")
            count, = _read(stream, 1)
            if not count or 1 not in _read(stream, count):
                raise RuntimeError("VMware VNC did not accept the loopback capture client")
            client.sendall(b"\1")  # No authentication on the loopback-only test console.
            if _read(stream, 4) != bytes(4):
                raise RuntimeError("VMware VNC refused the loopback capture client")
            client.sendall(b"\1")  # Shared client; leave the console's other clients attached.
            width, height = struct.unpack(">HH", _read(stream, 4))
            # VMware's raw framebuffer is little-endian BGRX. Keep its native
            # format so the console can send the pixels without conversion.
            fmt = struct.pack(">BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
            if _read(stream, 16) != fmt:
                raise RuntimeError("unexpected VMware framebuffer pixel format")
            name_size, = struct.unpack(">I", _read(stream, 4))
            if not (0 < width <= 4096 and 0 < height <= 2160 and name_size <= 4096):
                raise RuntimeError("unexpected VMware framebuffer dimensions or name length")
            _read(stream, name_size)

            client.sendall(struct.pack(">BBHi", 2, 0, 1, 0))
            client.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, width, height))
            kind, _, count = struct.unpack(">BBH", _read(stream, 4))
            if kind != 0 or not count:
                raise RuntimeError("VMware VNC returned no framebuffer update")
            stride = 4 * width
            frame = bytearray(stride * height)
            for _ in range(count):
                x, y, w, h, encoding = struct.unpack(">HHHHi", _read(stream, 12))
                if encoding != 0 or not w or not h or x + w > width or y + h > height:
                    raise RuntimeError("unexpected VMware framebuffer rectangle")
                pixels = _read(stream, 4 * w * h)
                for row in range(h):
                    dest = (y + row) * stride + 4 * x
                    frame[dest:dest + 4 * w] = pixels[row * 4 * w:(row + 1) * 4 * w]

    rows = bytearray()
    for offset in range(0, len(frame), stride):
        rgb = bytearray(3 * width)
        for channel in range(3):
            rgb[channel::3] = frame[offset + 2 - channel:offset + stride:4]
        rows.extend(b"\0" + rgb)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + _png_chunk(b"IDAT", zlib.compress(rows))
        + _png_chunk(b"IEND", b"")
    )
