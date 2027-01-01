"""Exercise the Windows mapped LZMA2 output path with a partial-MiB tail.

Run with Python 3 and the built AstraZip executable. Use a local NTFS
temporary directory. A 16-core host with 12 GiB available exercises the
original boundary. Smaller hosts can also check the restored bytes.
"""

import argparse
import hashlib
import json
import lzma
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib


def number(value):
    """The variable-size unsigned integer used by 7z headers."""
    for low in range(9):
        if value < 1 << (7 * (low + 1)):
            first = 256 - (256 >> low) + (value >> (low * 8))
            return bytes([first]) + value.to_bytes(8, "little")[:low]
    raise ValueError("unsupported integer")


def make_archive(path):
    # Four 95.5 MiB blocks followed by twelve 256 KiB dictionary resets.
    # A 96 MiB per-worker budget leaves room for the full 95.5 MiB span
    # after reserving 128 KiB. Rounding it down to 95 MiB would wrap the
    # dictionary and overwrite the first 512 KiB with the final COPY run.
    mib = 1024 * 1024
    zeros = bytes(mib)
    encoder = lzma.LZMACompressor(
        format=lzma.FORMAT_RAW, filters=[{"id": lzma.FILTER_LZMA2, "preset": 0}]
    )
    prefix = b"".join(encoder.compress(zeros) for _ in range(95)) + encoder.flush()
    assert prefix[0] >= 224 and prefix[-1] == 0
    data = bytearray()
    length = 0
    checksum = 0
    digest = hashlib.sha256()

    def account(buf):
        nonlocal length, checksum
        length += len(buf)
        checksum = zlib.crc32(buf, checksum)
        digest.update(buf)

    for index in range(16):
        if index < 4:
            for _ in range(95):
                account(zeros)
            data.extend(prefix[:-1])
        value = bytes([0x70 + index]) * 65536
        for piece in range(8 if index < 4 else 4):
            data.append(1 if index >= 4 and piece == 0 else 2)
            data.extend(b"\xff\xff")
            data.extend(value)
            account(value)
    data.append(0)
    assert length == 385 * mib
    # One file and one LZMA2 coder. Property 29 declares a 96 MiB dictionary.
    name = b"\0" + "test.bin\0".encode("utf-16-le")
    pack = b"\x06\0\x01\x09" + number(len(data)) + b"\0"
    unpack = (
        b"\x07\x0b\x01\0\x01\x21\x21\x01\x1d\x0c" + number(length)
        + b"\x0a\x01" + struct.pack("<I", checksum) + b"\0"
    )
    files = b"\x05\x01\x11" + number(len(name)) + name + b"\0"
    header = b"\x01\x04" + pack + unpack + b"\x08\0\0" + files + b"\0"
    start = struct.pack("<QQI", len(data), len(header), zlib.crc32(header))
    with path.open("xb") as f:
        f.write(b"7z\xbc\xaf\x27\x1c\x00\x04")
        f.write(struct.pack("<I", zlib.crc32(start)))
        f.write(start)
        f.write(data)
        f.write(header)
    return digest.digest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        archive = work / "partial.7z"
        expected = make_archive(archive)
        dest = work / "out"
        result = subprocess.run(
            [args.executable.resolve(), "--extract-to", dest, archive],
            cwd=work, stdout=subprocess.PIPE, check=True, timeout=90,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        info = json.loads(result.stdout)
        if not info["ok"] or info["files"] != 1:
            raise RuntimeError(info)
        actual = hashlib.sha256()
        with (dest / "test.bin").open("rb") as f:
            for part in iter(lambda: f.read(1024 * 1024), b""):
                actual.update(part)
        # The decoder's running CRC can be correct even if an earlier view
        # was overwritten. Always read back the file independently.
        if actual.digest() != expected:
            raise RuntimeError("restored file differs from the original")
        print("385 MiB SHA-256 OK", actual.hexdigest(), "blocks", info.get("lzma2Blocks", 0))


if __name__ == "__main__":
    main()
