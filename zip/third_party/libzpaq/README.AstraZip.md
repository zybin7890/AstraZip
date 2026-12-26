# libzpaq 7.15

Source [Matt Mahoney's ZPAQ 7.15](https://mattmahoney.net/dc/zpaq.html) from [zpaq715.zip](https://mattmahoney.net/dc/zpaq715.zip). Only libzpaq.cpp, libzpaq.h and COPYING are vendored. The application does not run or require the upstream CLI.

The original [COPYING](COPYING) covers both the public-domain dedication and the MIT notice for the embedded libdivsufsort-lite code by Yuta Mori. Preserve both when distributing binaries. Only CRLF line endings were converted to LF in COPYING.

## SHA-256 before normalization

| File | SHA-256 |
| --- | --- |
| zpaq715.zip | e85ec2529eb0ba22ceaeabd461e55357ef099b80f61c14f377b429ea3d49d418 |
| libzpaq.cpp | 151eb6bd83cb6c6f5261d64b1db49358710f844ee1a2aa4b9cb63e17319df122 |
| libzpaq.h | 08bd9ce17ce018468e35721e2c6a8bd13c0c5e397ce4e9c90c52aec389662f79 |
| COPYING | 927b5feda84f7a7f2063998b124829182967f54b954db2c3569e8bd07958bf07 |

## Local changes

- Require NOJIT at compile time. Build the interpreter on Windows and Linux. On Linux define unix for the upstream platform selection.
- Poll the host's cancellation and work budget every 32,768 interpreted instructions. The instruction counter belongs to each ZPAQL machine.
- Enforce Array access bounds in release builds. Use uintptr_t for pointer alignment.
- Reject short block headers and incomplete segment checksums. Normalize source whitespace.
- The parent zpaq.cpp provides error and work callbacks. It bounds model and block sizes, interprets journal indexes, validates names, and handles all filesystem access.
