# Third-party notices

Original application code is covered by the [custom license](LICENSE). Each component below retains its own license. Windows releases carry license texts in the licenses directory. Debian packages use system libraries unless a component is identified as bundled.

## Desktop runtime

The Windows build dynamically links Qt 6.9.2, copyright The Qt Company Ltd. and other contributors, under LGPL 3.0. The included LGPL 3.0 and GPL 3.0 texts describe your rights. You can replace the DLLs and plugins with ABI-compatible versions. The project can be rebuilt from the source tag with an alternative Qt installation. Debugging those changes through reverse engineering is permitted.

Obtain matching Qt sources without charge from the [Qt 6.9.2 archive](https://download.qt.io/archive/qt/6.9/6.9.2/submodules/). The release uses qtbase, qtsvg, qtimageformats and qttranslations. The official Qt MinGW packages supply the unmodified shared libraries. Attribution for bundled components is in licenses/Qt-attributions.txt. This software is based in part on the work of the Independent JPEG Group.

The Windows runtime includes GCC 16.2.0 libstdc++ and libgcc under GPL 3.0 with the GCC Runtime Library Exception and the MinGW-w64 14.0.0 winpthreads runtime. See [GCC sources](https://gcc.gnu.org/releases.html), [MinGW-w64 sources](https://www.mingw-w64.org/) and [WinLibs](https://winlibs.com/). Windows installers use [Inno Setup](https://jrsoftware.org/isinfo.php) and the Simplified Chinese messages maintained by Zhenghan Yang and contributors.

The Debian package ships two AstraZip executables. Both include the same archive engine, libdeflate and libzpaq sources. Both dynamically link the system Qt Core and zlib libraries. Only the desktop executable requires the Qt Widgets stack. Debian provides the 7-Zip CLI and optional in-process codec library through the 7zip package. The CLI and GUI use the same system codecs.

Linux builds link the distribution's [libarchive](https://www.libarchive.org/) for RAR extraction. The library retains its upstream license notices. On Debian 13 see `/usr/share/doc/libarchive13t64/copyright`. No libarchive source or binary is included in the Windows portable package.

## Archives

The embedded [libdeflate 1.27](https://github.com/ebiggers/libdeflate) sources in `zip/third_party/libdeflate` retain the license in `COPYING`. AstraZip adds a non-final, byte-aligned Deflate encoder and a matching bounded decoder for validated ZIP restart points. The compressor also includes a local cost parser for large blocks, shortcuts for matching high-entropy regions, and revised split statistics for the near-optimal parser. The highest level compares several length-limited Huffman trees using the combined cost of their headers and encoded data. It can split literal-heavy data when two separate codebooks save space. The binary tree match finder uses a larger table for four-byte prefixes. A sliding output window retains 32 KiB of history for large conventional Deflate streams. The ZIP data uses standard method 8. Other readers can ignore the optional central directory field.

On Windows, the bundled LZMA SDK workers also request preferred processors for the binary tree match finder and parallel block encoders. These changes are confined to the embedded sources.

The embedded 7z container reader, LZMA2 encoder and decoder in `zip/third_party/lzma` use public-domain C and x86-64 assembly sources by Igor Pavlov from the [7-Zip LZMA SDK 26.06](https://www.7-zip.org/sdk.html). The [source archive](https://github.com/ip7z/7zip/releases/download/26.06/lzma2606.7z) has SHA-256 `1d9da340870b12712e9068be178a4436fbad785486b62aed6e2aa88ea1e3bb65`. AstraZip adds an optional page planner, sparse HC4 indexing for stored data, direct copying of stored block tails, bounded word comparisons, worker CPU preferences, dynamic LZMA2 block boundaries and Windows x64 exception unwinding to those sources. Builds without the Windows x64 assembler still encode standard 7z files in-process on Windows and Linux. They use the 7-Zip handler for 7z decoding. Multi-block XZ streams can be decoded with the SDK on both platforms.

The ALZ method 1 decoder in `zip/alzbzip.h` is part of AstraZip. It implements the bitstream described in the [ALZ format notes, section 5.1](https://github.com/alkegi/docs/blob/master/alz.md#51-alz-modified-bzip2). It adds no third-party runtime or library.

The EGG method 3 decoder in `zip/eggazo.h` implements AZO v1 independently, following [Appendix A of the EGG format notes](https://github.com/alkegi/docs/blob/c9f27e2b8213f2489e4aa2246fc3655b33bd4747/egg.md#a-azo-compression-algorithm) (CC0 1.0). It adds no third-party runtime or library.

AstraZip uses the unmodified [7-Zip 26.06](https://www.7-zip.org/download.html) executable and library on Windows. Copyright © 1999–2026 Igor Pavlov and other contributors. The distribution includes LGPL 2.1 or later code, the unRAR restriction and BSD notices. See licenses/7-Zip/License.txt and licenses/LGPL-2.1.txt. Matching [7-Zip source](https://www.7-zip.org/a/7z2606-src.7z) is available from the author. The DLL and CLI may be replaced by the user. Debian uses the distribution's 7zip package.

AstraZip contains the standard, unmodified 7-Zip 26.06 `7z.sfx` GUI extraction module on Windows, covered by the LGPL terms above. Selecting EXE embeds that module in the output archive. When distributing these files, include 7-Zip's copyright, license notices, and corresponding source information. AstraZip uses selected C sources of [libdeflate 1.27](https://github.com/ebiggers/libdeflate/tree/v1.27). See zip/third_party/libdeflate/COPYING for the MIT license and author credits.

Streaming Deflate extraction uses [zlib](https://zlib.net/) for large ZIP entries and solid EGG archives. The latter follow [sections 6.2 and 14 of the EGG format notes](https://github.com/alkegi/docs/blob/c9f27e2b8213f2489e4aa2246fc3655b33bd4747/egg.md#14-solid-archives) (CC0 1.0). Windows release builds statically link [zlib-ng 2.3.3](https://github.com/zlib-ng/zlib-ng/tree/2.3.3) through its zlib-compatible API for streaming compression and decompression. See licenses/zlib-ng.txt and licenses/zlib.txt. Debian uses the system zlib1g package.

AstraZip includes [libzpaq 7.15](https://github.com/zpaq/zpaq) in portable interpreter mode (NOJIT). The library is in the public domain except for libdivsufsort-lite, which is provided under the MIT license. See `zip/third_party/libzpaq/COPYING` in the source, `licenses/libzpaq/COPYING` on Windows, or `/usr/share/doc/astrazip/copyright` on Debian.
