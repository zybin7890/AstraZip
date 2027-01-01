# 构建 AstraZip

## Windows 11 x64

发行构建采用 CMake、Ninja、WinLibs GCC 16.2 和 Qt 6.9.2 MinGW x64。自有代码采用 C23 和 C++26。请使用匹配架构的 GCC 和 Qt，将 CMake、Ninja、GCC 放进 PATH。Windows 发行版通过 zlib 兼容接口静态链接 zlib-ng 2.3.3。静态 zlib 也可以构建，设置 `ZLIB_ROOT` 指向相应前缀。需要 7-Zip 26.06 x64，默认从标准安装目录读取 7z.exe、7z.dll、7z.sfx 和许可。

为复现 Windows 发行版，在工程外的依赖目录执行以下命令，保留运行时指令集检测，避免依赖构建机的特定指令集。对应 zlib-ng 提交为 `12731092979c6d07f42da27da673a9f6c7b13586`。切换 zlib 实现时请使用新的应用构建目录，避免沿用旧头文件和库缓存。

```powershell
git clone --depth 1 --branch 2.3.3 https://github.com/zlib-ng/zlib-ng.git
$env:ZLIB_ROOT = Join-Path $PWD 'zstage'
cmake -S zlib-ng -B zbuild -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DZLIB_COMPAT=ON -DWITH_RUNTIME_CPU_DETECTION=ON -DWITH_NATIVE_INSTRUCTIONS=OFF "-DCMAKE_INSTALL_PREFIX=$env:ZLIB_ROOT"
cmake --build zbuild --target install
```

发行版还使用 PATH 中的 JWasm 汇编 7-Zip LZMA SDK 的 x64 解码循环。CMake 未找到 `jwasm.exe` 时，LZMA2 流交给 7-Zip 动态库或命令行处理。SDK 源码随仓库提供，无需另行下载。

在 PowerShell 7 中设置 `QT_ROOT` 为 Qt 前缀目录，其中包含 bin、lib、plugins 和 translations。安装包需要 Inno Setup 6，压缩便携包需要 7-Zip。把 ISCC.exe 加入 PATH 或显式传入 `-Iscc`。

```powershell
$env:Path = "$env:QT_ROOT\bin;$env:Path"
$env:QT_PLUGIN_PATH = "$env:QT_ROOT\plugins"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$env:QT_ROOT" "-DZLIB_ROOT=$env:ZLIB_ROOT" "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=-s" "-DCMAKE_MODULE_LINKER_FLAGS_RELEASE=-s"
cmake --build build --parallel 4
ctest --test-dir build --no-tests=error --output-on-failure
./packaging/windows.ps1 -Build build -Qt $env:QT_ROOT -Destination dist
```

打包脚本在指定目录生成独立的程序子目录、便携 ZIP 和安装包（默认版本 `2.1.0`）。再次运行时请选择新的输出目录。只准备可运行目录时传入 `-StageOnly`。若需在原便携目录就地更新程序与运行库并**保留已有 `Data\` 配置目录**，请显式传入 `-Update -StageOnly`（`-Update` 强制与 `-StageOnly` 同用，避免误将个人配置打入发布包）。

新便携包只从仓库的 `packaging/bandizip-keys.ini` 生成默认按键预设。更新已有目录时保留用户的配置文件。开发环境若没有安装 Inno Setup 6，可用 `-StageOnly` 生成便携目录。生成安装程序时请将 ISCC.exe 加入 PATH，或传入 `-Iscc` 指定路径。

## Debian 13 amd64

```sh
sudo apt install build-essential cmake ninja-build qt6-base-dev qt6-base-dev-tools qt6-qpa-plugins dpkg-dev desktop-file-utils 7zip zlib1g-dev qt6-image-formats-plugins
bash packaging/debian.sh
```

脚本会编译、运行测试并检查软件包。成品在 dist 目录内。指定 `BUILD_DIR` 可以复用之前的 Ninja 构建目录。项目在编译器支持时使用 `-std=c++26`，也可接受 `-std=c++2c`。

DEB 包含两个程序。命令行入口 `/usr/bin/astrazip` 来自仅链接 Qt Core 和归档引擎的 `AstraZipEntry` 目标。图形程序 `/usr/bin/astrazip-gui` 来自 `AstraZip` 目标。桌面快捷方式仍调用 `astrazip`。入口使用 `/proc/self/exe` 定位同目录图形程序，启动图形界面需要可用的 procfs。请一起部署两个文件。

普通 CMake 构建默认生成同时支持图形和命令行的 `AstraZip`。打包脚本会额外构建 `AstraZipEntry`，并用两个可执行文件计算运行库依赖。可在解包目录下运行以下命令检查版本。

```sh
dpkg-deb -x dist/astrazip_2.1.0_amd64.deb unpacked
unpacked/usr/bin/astrazip --version
unpacked/usr/bin/astrazip-gui --version
```

## 隔离的 Shell 集成测试

Windows 的 `isolated_shell` 测试（目标 `shell_test`）在进程专属的易失性注册表子树 `HKCU\Software\AstraZipShellTest_<pid>_<uuid>` 下验证回滚、7 个右键菜单命令、Unicode 参数解析、`AstraZip.Archive.<ext>` 文件关联备份/还原、迁移与零残留清理，不会修改真实的 `HKCU\Software\Classes` 或 Bandizip/7-Zip 关联。

## ALZ 和 EGG 测试

两个解码器随源码构建，保留 `zip/alzbzip.h` 和 `zip/eggazo.h`，无需另装 libbz2 或 AZO 库。构建测试目标后，运行 `build/zip/archive_test alzBzip2 eggBlocks eggAzo eggSolid`（Windows 使用 `archive_test.exe`）可检查 ALZ 的变种 BZip2、EGG 多块解码和 AZO v1 的历史引用、重叠复制与 x86 逆过滤。测试覆盖预览、提取、转存、解码内存上限、损坏数据拒绝和取消。固实 EGG 用例还会验证连续 Deflate 字典、独立流复位、跨文件块、目录和末块 CRC。

如需在命令行或界面中复测，使用 Python 3.9 以上版本执行 `python zip/tests/solid_egg.py egg-samples`。目标目录须为新目录。`truth.json` 给出每份样本的预期结果和 SHA-256。打开 `preview.egg` 后选中 `body.txt`，按 F3 检查跨块的中文文本。生成器只依赖 Python 标准库，构建和使用程序均无需 Python。
