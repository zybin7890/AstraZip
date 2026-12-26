"""Synthetic archives for the isolated COM test. Standard library only."""
import base64
import struct
import zipfile
import zlib
from pathlib import Path


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def png(w, h):
    # Half-opacity red, transparent green, opaque blue, opaque white.
    pixels = bytes((255, 0, 0, 128, 0, 255, 0, 0, 0, 0, 255, 255, 255, 255, 255, 255))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"\0" + pixels[:8] + b"\0" + pixels[8:]))
            + chunk(b"IEND", b""))


# A solid 8x4 RGB(20,100,220) JPEG, generated for this test.
jpeg = base64.b64decode(
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAIBAQEBAQIBAQECAgICAgQDAgICAgUEBAMEBgUGBgYFBgYGBwkIBgcJ"
    "BwYGCAsICQoKCgoKBggLDAsKDAkKCgr/2wBDAQICAgICAgUDAwUKBwYHCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoK"
    "CgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgr/wAARCAAEAAgDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAA"
    "AAj/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFQEBAQAAAAAAAAAAAAAAAAAACAn/xAAUEQEAAAAAAAAAAAAAAAAA"
    "AAAA/9oADAMBAAIRAxEAPwCZwFJA3f/Z")
image = png(2, 2)
with zipfile.ZipFile("alpha.zip", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("000.jpg", jpeg)
    z.writestr("漫画/COVER.PNG", image)
    z.comment = b"test comment"
with zipfile.ZipFile("pages.cbz", "w", zipfile.ZIP_STORED) as z:
    z.writestr("__MACOSX/cover.png", image)
    z.writestr("01.jpg", jpeg)
with zipfile.ZipFile("none.zip", "w") as z:
    z.writestr("readme.txt", b"no picture")
    z.writestr("../unsafe.png", image)
    z.writestr("cover.png.exe", image)
with zipfile.ZipFile("recover.cbz", "w") as z:
    z.writestr("cover.png", b"not an image")
    z.writestr("page.png", image)
with zipfile.ZipFile("oversize.zip", "w") as z:
    z.writestr("cover.png", png(20000, 20000))
with zipfile.ZipFile("crc.zip", "w") as z:
    z.writestr("cover.png", image)
data = bytearray(Path("crc.zip").read_bytes())
data[30 + len("cover.png") + 10] ^= 1
Path("crc.zip").write_bytes(data)
Path("cut.zip").write_bytes(data[:-12])
for name, flag in (("encrypted.zip", 1), ("too-large.zip", 0)):
    data = bytearray(Path("recover.cbz").read_bytes())
    pos = data.find(b"PK\x01\x02")
    while pos != -1:
        local, = struct.unpack_from("<I", data, pos+42)
        if flag:
            for off in (pos+8, local+6):
                data[off] |= flag
        else:
            for off in (pos+24, local+22):
                struct.pack_into("<I", data, off, 0x7fffffff)
        pos = data.find(b"PK\x01\x02", pos+4)
    Path(name).write_bytes(data)
