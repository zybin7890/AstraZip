"""Generate small unencrypted solid EGG fixtures with the Python standard library."""

import argparse
import hashlib
import json
import random
from pathlib import Path
from struct import pack
import zlib


END = 0x08E28222
PREFIX = pack("<IHIIIBHI", 0x41474745, 0x100, 7, 0, 0x24E5A060, 0, 0, END)


def header(files):
    table = bytearray(PREFIX)
    for i, (name, content) in enumerate(files.items()):
        encoded = name.encode("utf8")
        table += pack("<IIQ", 0x0A8590E3, i, len(content or b""))
        table += pack("<IBH", 0x0A8591AC, 0, len(encoded)) + encoded
        folder = 128 if content is None else 0
        table += pack("<IBHQBI", 0x2C86950B, 0, 9, 133801632000000000, folder, END)
    return bytes(table)


def record(raw, data=None, *, method=1, crc_mask=0, size_delta=0):
    if data is None:
        stream = zlib.compressobj(6, zlib.DEFLATED, -15)
        data = stream.compress(raw) + stream.flush()
    size = len(raw) + size_delta
    crc = zlib.crc32(raw) ^ crc_mask
    return pack("<IBBIIII", 0x02B50C13, method, 6, size, len(data), crc, END) + data


def fixtures():
    # Each of the first two block boundaries splits a different UTF-8 codepoint.
    body = (
        "AstraZip · 固实 EGG 文本预览\n"
        "\n选中 body.txt 后，按 F3 预览。\n"
        "首块从前一个文件开始，末块延伸至下一个文件。\n"
        "\n完整性校验通过。"
    ).encode("utf8")
    files = {"a.txt": b"first file\n", "body.txt": body, "c.txt": b"\nlast file"}
    text = b"".join(files.values())
    p = text.index("固".encode()) + 1
    q = text.index("首".encode()) + 2
    first, middle, last = text[:p], text[p:q], text[q:]
    yield "preview", files, record(first) + record(middle) + record(last), True
    yield "mixed", files, record(first) + record(middle, middle, method=0) + record(last), False
    yield "bad-size", files, record(text, size_delta=1), False
    yield "bad-crc", files, record(text[:q]) + record(last, crc_mask=1), False
    stream = zlib.compressobj(6, zlib.DEFLATED, -15)
    partial = stream.compress(text) + stream.flush(zlib.Z_SYNC_FLUSH)
    yield "unfinished", files, record(text, partial), False

    # Two independent streams surround a pair of blocks that share a dictionary.
    seed = random.Random(747).randbytes(18000)
    stream = zlib.compressobj(6, zlib.DEFLATED, -15)
    start = stream.compress(seed) + stream.flush(zlib.Z_SYNC_FLUSH)
    finish = stream.compress(seed) + stream.flush()
    members = {
        "first.txt": b"ABC",
        "docs": None,
        "docs/body.bin": b"DE" + seed + seed[:17000],
        "docs/empty.txt": b"",
        "last.bin": seed[17000:] + b"xy",
        "empty": None,
    }
    blocks = record(b"ABCDE") + record(seed, start) + record(seed, finish) + record(b"xy")
    yield "reset-linked", members, blocks, True
    yield "only-empty", {"folder": None, "empty.txt": b""}, b"", True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="new output directory")
    dest = parser.parse_args().directory
    dest.mkdir(parents=True, exist_ok=False)
    manifest = {}
    for name, files, blocks, supported in fixtures():
        filename = name + ".egg"
        data = header(files) + blocks + pack("<I", END)
        (dest / filename).write_bytes(data)
        manifest[filename] = {
            "expect_success": supported,
            "archive_sha256": hashlib.sha256(data).hexdigest(),
            "members": {
                key: None if value is None else hashlib.sha256(value).hexdigest()
                for key, value in files.items()
            },
        }
    text = json.dumps(manifest, ensure_ascii=False, indent=2)
    (dest / "truth.json").write_text(text + "\n", encoding="utf8")


if __name__ == "__main__":
    main()
