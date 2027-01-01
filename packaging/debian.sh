#!/usr/bin/env bash
# Build, test and package AstraZip on Debian 13 amd64 without installing it.
# Usage: bash packaging/debian.sh [output-directory]
# BUILD_DIR may name a reusable CMake tree. The default is a fresh private build.
set -euo pipefail
umask 022

src=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
output=${1:-"$src/dist"}
name=astrazip
arch=$(dpkg --print-architecture)
[[ $arch == amd64 ]] || { echo "This package targets amd64." >&2; exit 1; }
for tool in cmake ctest ninja dpkg-shlibdeps dpkg-deb strip desktop-file-validate; do
    command -v "$tool" >/dev/null || { echo "Required command missing: $tool" >&2; exit 1; }
done
if ! command -v 7zz >/dev/null && ! command -v 7z >/dev/null; then
    echo "Install Debian's 7zip package before running the tests." >&2
    exit 1
fi
mkdir -p -- "$output"
output=$(realpath -- "$output")
base=$(realpath -e -- "${TMPDIR:-/tmp}")
staging=$(mktemp -d "$base/astrazip-package-XXXXXXXX")
cleanup() {
    if [[ $staging == "$base"/astrazip-package-???????? && -d $staging && ! -L $staging &&
          $(realpath -e -- "$staging") == "$staging" && -O $staging ]]; then
        rm -rf -- "$staging"
    fi
}
trap cleanup EXIT
export HOME="$staging/home" TMPDIR="$staging/tmp" XDG_RUNTIME_DIR="$staging/runtime"
export XDG_CACHE_HOME="$staging/cache" XDG_CONFIG_HOME="$staging/config" XDG_DATA_HOME="$staging/data"
export LC_ALL=C.UTF-8
mkdir -m 700 -- "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(stat -c %Y "$src/CMakeLists.txt")}
build=${BUILD_DIR:-"$staging/build"}
mkdir -p -- "$build"
build=$(realpath -- "$build")

cmake -S "$src" -B "$build" -G Ninja -DASTRA_APPS=zip -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
nice -n 10 cmake --build "$build" --target AstraZip AstraZipEntry archive_test zip_ui_test lzma_plan --parallel 2
ctest --test-dir "$build" -R '^zip_' --output-on-failure -j1

cd "$staging"
pkg="$staging/package"
doc="$pkg/usr/share/doc/$name"
exe="$pkg/usr/bin/$name"
gui="$pkg/usr/bin/astrazip-gui"
install -Dm755 "$build/zip/AstraZip" "$gui"
install -Dm755 "$build/zip/AstraZipEntry" "$exe"
strip --strip-unneeded "$exe" "$gui"
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
dpkg --validate-version "$version"
[[ $("$exe" --version) == "{\"name\":\"AstraZip\",\"ok\":true,\"version\":\"$version\"}" ]] ||
    { echo "AstraZip package and executable versions differ." >&2; exit 1; }
install -Dm644 "$src/packaging/astrazip.desktop" "$pkg/usr/share/applications/$name.desktop"
desktop-file-validate "$pkg/usr/share/applications/$name.desktop"
install -Dm644 "$src/art/zip.png" "$pkg/usr/share/icons/hicolor/256x256/apps/$name.png"
if [[ -f "$src/art/zip.svg" ]]; then
    install -Dm644 "$src/art/zip.svg" "$pkg/usr/share/icons/hicolor/scalable/apps/$name.svg"
fi
mkdir -p "$doc" "$pkg/DEBIAN" debian
{
    cat "$src/LICENSE"
    printf '\n\nBundled C sources from libdeflate 1.27\n'
    printf '%s\n\n' 'https://github.com/ebiggers/libdeflate/tree/v1.27'
    cat "$src/zip/third_party/libdeflate/COPYING"
    printf '\n\nBundled C++ sources from libzpaq 7.15 (including libdivsufsort-lite)\n'
    printf '%s\n\n' 'https://mattmahoney.net/dc/zpaq.html'
    cat "$src/zip/third_party/libzpaq/COPYING"
    printf '\n\nLZMA2 encoder adapted from the public-domain 7-Zip LZMA SDK 26.06 by Igor Pavlov.\n'
    printf '%s\n' 'https://www.7-zip.org/sdk.html'
    printf '\nQt 6, libarchive and the 7-Zip CLI and decoder are provided by Debian packages.\n'
    printf '%s\n' 'See /usr/share/doc/libqt6widgets6/copyright, /usr/share/doc/zlib1g/copyright, /usr/share/doc/libarchive13t64/copyright and /usr/share/doc/7zip/copyright.'
} > "$doc/copyright"
cat > "$doc/README.Debian" <<'NOTES'
AstraZip uses the system 7zip and libarchive packages. Ordinary unencrypted
single-volume RAR4 and RAR5 archives can be read through libarchive.
Other RAR features may need the optional 7zip-rar plugin from non-free
and a plugin-capable 7z executable.
ClamAV is optional for on-demand scanning.
The command entry /usr/bin/astrazip locates the sibling astrazip-gui
through /proc/self/exe for desktop operations. Keep both files installed.

AstraZip 使用系统的 7zip 和 libarchive 软件包。普通未加密的单卷 RAR4、RAR5
可由 libarchive 提取。其他 RAR 特性可能需要 non-free 区的 7zip-rar 插件
和可加载插件的 7z。按需扫描使用 ClamAV。
桌面入口通过 /proc/self/exe 定位同目录的 astrazip-gui，请保留两个程序。
NOTES
gzip -9n < "$src/zip/README.md" > "$doc/README.md.gz"
gzip -9n < "$src/THIRD_PARTY.md" > "$doc/THIRD_PARTY.md.gz"

cat > debian/control <<'EOF'
Source: astrazip
Section: utils
Priority: optional
Maintainer: AstraZip contributors
Rules-Requires-Root: no

Package: astrazip
Architecture: amd64
Depends: ${shlibs:Depends}, 7zip, qt6-qpa-plugins
Description: AstraZip desktop archive manager
 Qt desktop archive manager with a command-line interface.
EOF
deps=$(dpkg-shlibdeps -O "$exe" "$gui" | sed -n 's/^shlibs:Depends=//p')
[[ -n $deps ]] || { echo "dpkg-shlibdeps did not find the runtime libraries." >&2; exit 1; }
size=$(du -sk "$pkg/usr" | cut -f1)
cat > "$pkg/DEBIAN/control" <<EOF
Package: $name
Version: $version
Section: utils
Priority: optional
Architecture: $arch
Maintainer: AstraZip contributors
Installed-Size: $size
Depends: $deps, 7zip, qt6-qpa-plugins
Recommends: fonts-noto-cjk, qt6-image-formats-plugins, qt6-translations-l10n, qt6-wayland
Suggests: clamav, 7zip-rar
Description: AstraZip desktop archive manager
 Browse, preview, create, test and extract compressed files using a Qt
 desktop interface in Simplified Chinese or via JSON command-line tools.
EOF
(cd "$pkg" && find usr -type f -print0 | sort -z | xargs -0 md5sum > DEBIAN/md5sums)
filename="${name}_${version}_${arch}.deb"
dpkg-deb --build --root-owner-group --threads-max=2 -Zxz -z6 "$pkg" "$staging/$filename"
dpkg-deb --info "$staging/$filename"
dpkg-deb -x "$staging/$filename" "$staging/test-root"
"$staging/test-root/usr/bin/$name" --help
install -m644 "$staging/$filename" "$output/$filename"
(cd "$output" && sha256sum "$filename" | tee "$filename.sha256")
