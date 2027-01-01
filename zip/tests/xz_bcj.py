"""Check multiblock XZ x86 BCJ decoding with Python 3 and AstraZip.

Run with the built AstraZip.exe or astrazip. Use --require-parallel on a
host with at least two available threads and sufficient memory for both
workers. Otherwise a correct fallback is allowed and reported.
"""

import argparse
import json
from itertools import chain
import lzma
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import zlib


def crc32(data):
    return struct.pack("<I", zlib.crc32(data))


def make_archive(parts, check, delta=False):
    """Combine liblzma blocks under one index, not concatenated XZ streams."""
    blocks = bytearray()
    records = bytearray()
    for raw, offset in parts:
        filters = [{"id": lzma.FILTER_LZMA2, "preset": 0, "dict_size": 1 << 18}]
        if offset is not None:
            filters.insert(0, {"id": lzma.FILTER_X86, "start_offset": offset})
        elif delta:
            filters.insert(0, {"id": lzma.FILTER_DELTA, "dist": 2})
        stream = lzma.compress(raw, check=check, filters=filters)
        backward = struct.unpack_from("<I", stream, len(stream) - 8)[0]
        index_pos = len(stream) - 12 - 4 * (backward + 1)
        if stream[index_pos:index_pos + 2] != b"\0\1":
            raise ValueError("expected a single block from liblzma")
        blocks += stream[12:index_pos]
        # Each record ends with a positive raw size, so its last VLI byte
        # cannot be zero. Discard only index padding, CRC and footer.
        records += stream[index_pos + 2:-16].rstrip(b"\0")

    index = b"\0" + bytes([len(parts)]) + records  # Fewer than 128 blocks.
    index += bytes(-len(index) % 4)
    index += crc32(index)
    footer = struct.pack("<I", len(index) // 4 - 1) + stream[6:8]
    return stream[:12] + blocks + index + crc32(footer) + footer + b"YZ"


def fixtures():
    mib = 1 << 20
    parts = [
        # CALL spans a 2 MiB output slice. The final JMP is incomplete.
        (b"A" * (2 * mib - 2) + b"\xe8\x10\0\0\0tail\xe9\x21", 0),
        # Cross a compressed-input refill and use a nonzero little-endian PC.
        (random.Random(7).randbytes(mib + 133) + b"\xe9\x70\0\0\0", 0x12345),
        (b"plain" * 100, None),
        (b"\xe8\0\0\0\0" * 17777, 0xfffffff0),  # Wrap the 32-bit PC.
        (b"\xe8\x01\x02\x03", 0),  # No complete instruction.
    ]
    expected = b"".join(raw for raw, _ in parts)
    for name, check in (("crc32", lzma.CHECK_CRC32), ("crc64", lzma.CHECK_CRC64)):
        data = make_archive(parts, check)
        yield name, data, expected, len(parts)
        # The final block's check ends immediately before the index.
        backward = struct.unpack_from("<I", data, len(data) - 8)[0]
        damaged = bytearray(data)
        damaged[-13 - 4 * (backward + 1)] ^= 0x80
        yield "bad-" + name, damaged, None, 0

    mixed = parts[2:]
    data = make_archive(mixed, lzma.CHECK_CRC64, delta=True)
    yield "delta", data, b"".join(raw for raw, _ in mixed), 0


def large_fixture():
    """Unaligned BCJ and plain blocks, short tails and bad final checks.

    The 384 MiB default private budget fits seven full-size BCJ spans.
    A sufficiently large NTFS output can instead be the decoder history.
    """
    mib = 1 << 20
    raw = b"\x90" * (2 * mib - 2) + b"\xe8\x10\0\0\0" + b"\0" * (46 * mib)
    parts = [(raw, i * 12345) for i in range(8)] + [(b"\xe9\x0f\0\0\0end", 0)]
    data = make_archive(parts, lzma.CHECK_CRC64)
    yield "wide", data, b"".join(raw for raw, _ in parts), len(parts)
    backward = struct.unpack_from("<I", data, len(data) - 8)[0]
    damaged = bytearray(data)
    damaged[-13 - 4 * (backward + 1)] ^= 0x40
    yield "bad-wide", damaged, None, 0

    # A small dictionary fits in every worker. Exercise all 24 mapped slots
    # plus one reuse, including an unaligned tail whose CRC must still pass.
    chunk = raw[:16 * mib + 3]
    parts = [(raw[:32 * mib + 1], None)] + [(chunk, None)] * 23 + [(b"next-slot", None)]
    data = make_archive(parts, lzma.CHECK_CRC32)
    yield "many", data, b"".join(part for part, _ in parts), len(parts)
    backward = struct.unpack_from("<I", data, len(data) - 8)[0]
    damaged = bytearray(data)
    damaged[-13 - 4 * (backward + 1)] ^= 0x20
    yield "bad-many", damaged, None, 0


def run(executable, archive, args, expected, count, require_parallel):
    result = subprocess.run(
        [executable, *args, archive], cwd=archive.parent, timeout=60,
        env={**os.environ, "QT_QPA_PLATFORM": "offscreen"},
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    label = f"{archive.name} {args[0]}"
    try:
        info = json.loads(result.stdout)
    except ValueError as error:
        raise RuntimeError(f"{label} returned {result.returncode}: {result.stderr!r}") from error
    if expected is None:
        if result.returncode != 2 or info.get("ok") is not False or not info.get("error"):
            raise RuntimeError(f"{label} did not reject the damaged check: {info}")
        return "rejected"
    if (result.returncode or info.get("ok") is not True or info.get("format") != "xz"
            or info.get("files") != 1 or info.get("bytes") != len(expected)):
        raise RuntimeError(f"{label} failed: {info}")
    engine = info["engine"]
    blocks = info.get("lzma2Blocks", 0)
    if engine == "7z-sdk" or blocks:
        if not count or engine != "7z-sdk" or blocks != count:
            raise RuntimeError(f"{label} unexpected decoder: {info}")
        return f"{engine}/{blocks}"
    if require_parallel and count:
        raise RuntimeError(f"{label} parallel decoder required: {info}")
    return f"{engine}/fallback"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--require-parallel", action="store_true")
    parser.add_argument("--large", action="store_true", help="Also check large mapped outputs and slot reuse")
    args = parser.parse_args()
    executable = args.executable.resolve(strict=True)
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder).resolve()
        for name, data, expected, count in chain(fixtures(), large_fixture() if args.large else ()):
            archive = work / (name + ".bin.xz")
            archive.write_bytes(data)
            dest = work / ("out-" + name)
            test = run(executable, archive, ["--test"], expected, count, args.require_parallel)
            extract = run(
                executable, archive, ["--extract-to", dest], expected, count, args.require_parallel
            )
            if expected is None:
                if dest.exists() and any(dest.iterdir()):
                    raise RuntimeError(f"{name} committed output after a failed check")
            elif (dest / archive.stem).read_bytes() != expected:
                raise RuntimeError(f"{name} restored file differs from the original")
            print(name, "OK", "test", test, "extract", extract)


if __name__ == "__main__":
    main()
