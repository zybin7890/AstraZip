# AstraZip

简体中文压缩文件管理器。界面由 Qt Widgets 和 QPainter 实现，压缩目录、解压调度、文件校验和编辑逻辑使用 C++26 与 C23。Windows 版与 AstraView、AstraShell 协作。运行本程序不需要安装 Bandizip。

## 使用

把压缩包拖进窗口即可浏览。拖入普通文件或文件夹可新建压缩包，已打开归档时可选择添加到当前目录。双击子文件夹进入，双击嵌套压缩包打开内层，按 F4 返回。嵌套包的默认解压位置使用最外层归档所在的目录。

| 操作 | 按键 |
| --- | --- |
| 打开、新建、新建窗口 | Ctrl+O、Ctrl+N、Ctrl+Shift+N |
| 选择解压路径、智能解压、解压到此处 | Ctrl+E、Ctrl+Shift+S、Ctrl+Shift+C |
| 另存为其他压缩格式、测试、扫描 | Ctrl+Shift+A、Ctrl+T、Ctrl+I |
| 查找、全选、添加、新建文件夹 | Ctrl+F、Ctrl+A、Insert、Ctrl+Shift+F |
| 重命名、预览或编辑、关闭归档 | F2、F3、F4 |
| 设置、启动画面、目录树、注释 | F5、F6、F7、F8 |
| 拷贝文件、粘贴文件、拷贝路径 | Ctrl+C、Ctrl+V、Ctrl+Shift+P |
| 重新加载、返回上层、退出 | Ctrl+R、Backspace、Ctrl+W |

- **查找文件**按 Ctrl+F，输入文字匹配包内路径。使用 `*` 或 `?` 时匹配整条路径，多个通配式可用分号分隔，如 `*.txt;*.csv`。点击右侧筛选图标可限定文件夹、类型、大小和修改日期，也可仅匹配文件名。选择结果后按 F3 只读预览，双击定位到原目录。
- **智能解压**按归档顶层组织文件。仅有一个根文件夹或一个文件时，默认直接放在包旁边。存在多个根项目时，新建同名文件夹。F5 的解压设置可让单文件也进入新文件夹。
- **批量处理**按 Ctrl+Shift+E，或把多个压缩包一起拖入启动画面。可统一指定输出目录，也可以分别解到各压缩包旁。选择“仅测试完整性”可逐包检查，不写出文件。分卷只需选择第一卷。
- **重名处理**默认给新文件加序号，保留已有文件。也可设置跳过或询问。原文件移至回收站需要另行选择并确认。选定解压、分卷、嵌套包以及跳过文件时不会自动删除原包。
- **图片与文本**支持图片预览、缩放、旋转、复制和另存为。F3 可在允许编辑的归档内修改 UTF-8 文本并按 Ctrl+S 保存。预览成员上限 32 MiB，文本编辑上限 4 MiB。二进制内容以十六进制显示前 64 KiB。
- **外部编辑**适用于 TXT、CSV、MD、RTF、PDF、DOCX、XLSX 和 PPTX。右键选择“使用关联的程序打开”，确认来源后打开临时副本。在外部程序中保存并关闭文档，再回到 AstraZip 选择“更新压缩包”。只有可编辑的顶层 ZIP、ZIPX、7Z、TAR 支持回写。原包已改变或只读时，可另存为新文件。取消会保留有修改的临时副本并显示路径，请及时移出系统临时目录。
- **校验和**提供 CRC32、MD5、SHA-256、SHA-512 及对比输入框。测试归档用于发现数据损坏。扫描使用已安装的 Windows AMSI 提供程序，其他平台需要 ClamAV。Windows 单文件扫描上限 512 MiB，扫描未完成时会提示。
- **设置**支持深色、浅色、跟随系统、主题色、字体、工具栏尺寸与按钮、列表列、树形目录、历史记录、解压和压缩参数。Windows 优先使用程序旁的 Data/AstraZip.ini，目录不可写时新配置采用用户应用配置目录。密码管理器在 Windows 使用当前用户的凭据管理器，需要手动保存和选择。其他平台仅保留本次会话。
- **资源管理器**的上下文菜单需在设置中主动启用，文件关联通过 Windows 默认应用设置选择。程序不会在启动时自动注册。

## 格式和边界

| 用途 | 支持范围 |
| --- | --- |
| 新建归档 | ZIP、7Z、ZIPX、TAR、TGZ、TBZ、TXZ、TAR.GZ、TAR.BZ2、TAR.XZ |
| 单个文件压缩 | GZ、BZ2、XZ |
| 编辑原包 | 未加密、未分卷、使用默认编码打开的独立 .zip、.7z、.tar |
| ZIPX 文档回写 | 独立、未加密、未分卷且使用默认编码打开的 .zipx，支持 F3 保存和外部编辑确认更新。仅替换已有文档，不开放添加、删除、重命名或注释编辑 |
| 打开与提取 | 常规 ZIP 和 7Z 以及 7-Zip 识别的 RAR、CAB、ISO、WIM、DMG、JAR 等，受格式及安全检查限制 |
| ASAR | 只读内嵌文件和目录，可列目录、预览、测试、提取及“另存为”。按包内声明校验 SHA-256 和分块摘要。拒绝链接和依赖外部 .unpacked 目录的归档，JSON 头最多 64 MiB |
| UUEncode | 读取 .uue 和 .uu，包括传统空格或反引号编码、多个完整 begin/end 文件段及 begin-base64。支持预览、测试、提取和“另存为”。文件名按 UTF-8 读取，不应用编码中的系统权限 |
| ALZ 与 EGG | 读取未加密的单卷、非固实包。支持目录、测试、预览、提取和转换。ALZ 支持 Store、Deflate，EGG 还支持 BZip2 和 LZMA（字典最多 256 MiB）。ALZ 变种 BZip2 与 EGG 的 AZO 仅列目录，不能提取这两种方法的文件 |
| 修复 | 未加密的单卷 ZIP 和 ZIP64，可找回存储或 Deflate 压缩的完整项目。支持带签名或无签名的数据描述符。只写入新文件 |
| 分卷 | ZIP 使用 .z01、.z02 等标准分卷和最后的 .zip。ZIPX 和 7Z 使用 .001、.002 分块。打开旧版 .zip.001 时依然选第一卷 |
| 自解压 | Windows 选择「EXE 自解压 (7Z)」，收件人可用标准 7-Zip 窗口选择目标目录。不支持分卷 |

ZIPX 采用 ZIP 容器，新建时默认使用 LZMA。回写已有文档会沿用该条目的 Store、Deflate、Deflate64、BZip2、LZMA 或 PPMd 方法。若压缩后更大，编码器可能改为直接存储。其他压缩方法的文档请另存。保存前先验证临时副本，失败时不替换原包。

TGZ、TBZ、TXZ 分别是 TAR.GZ、TAR.BZ2、TAR.XZ 的短扩展名。内层 TAR 超过内存预算时，临时盘须有足够空间。ZIP 和 ZIPX 的新建密码使用可打印 ASCII 字符，中文密码请选 7Z。密码通过标准输入传给编码器。加密包可解压或另存为其他格式。仅支持使用已知密码。

ZIP 分卷请将全部文件放在同一文件夹，打开最后的 .zip 或第一卷 .z01。每卷上限为 4 GiB 减 1 字节，最多 65,535 卷。分卷时会先生成普通 ZIP 再整理为多卷，临时磁盘空间应能放下两份压缩包。压缩后能装进一卷时，只生成一个普通 ZIP。

Windows 自解压文件使用 7-Zip 原版 `7z.sfx`。如需把生成的文件再分发，请同时提供 7-Zip 许可说明和对应源码信息，见 [第三方许可](../THIRD_PARTY.md)。只看内容时，用 AstraZip 打开 EXE 即可，无需运行它。

AstraZip 是独立实现，外观和操作以 Windows 中文版压缩管理器为参照。未提供原产品商业授权、在线更新、论坛入口、自动提权、直接永久删除、RAR/LZH 写入或自动猜测密码。其他语言和原产品的专有设置不能直接导入。

## 修复损坏的 ZIP

在“工具”菜单选择“修复压缩包”，指定原文件和一个尚不存在的新文件名。可以直接从空白窗口进入，无需先打开损坏的压缩包。

- 从第一个本地文件头开始读取，逐项核对数据长度、解码结果与 CRC32。遇到错误校验、重复名称、路径冲突或不支持的压缩方法时，如果能确定下一项的位置，就继续检查后面的内容。目录丢失或最后一项下载不完整时，前面通过校验的项目仍可保留。
- 程序显示已恢复和已跳过的数量，最多列出五条跳过原因。无法确认后续记录边界时就停止，剩余项目数标为未知。加密、自解压和分卷格式不在修复范围内，注释与部分额外属性可能丢失。
- 重建的压缩包通过完整性测试后，才另存并打开。原包和已有目标都不会被覆盖。没有完整项目、取消或测试失败时，不会生成目标压缩包。

## 解压与性能

- ZIP32 与 ZIP64 快速通道读取单卷 Store 和 Deflate 数据。接受 ASCII、标记为 UTF-8 的文件名、通过名称 CRC 校验的 Unicode 路径扩展。旧代码页、加密、特殊压缩算法和超出阈值的条目会使整包转交 7-Zip。若已识别的目录损坏，则报错停止。
- 默认自动并发不超过 10 个工作线程，可手动指定 1 至 32。并发还受逻辑处理器数、文件数和内存预算限制。默认解码缓冲预算 384 MiB，设置范围 32 至 384 MiB。Windows 下每个成员的缓冲上限为当前预算，Linux 下单项上限还受 192 MiB 限制。内置 ZIP 引擎对超出单项上限的成员按 1 MiB 分块写入，Deflate 数据由 zlib 流式解码。其余 Deflate 成员使用 libdeflate，Windows 版达到 64 MiB 时直接解到映射的暂存文件。Linux 下只含一个大于 256 MiB 文件的普通 ZIP，在自动线程和默认预算下优先使用系统 7-Zip，未找到时仍可流式解压。内存预算不包括目录索引、系统映射及外部解码器。
- 核验本地头与中央目录、数据范围、重叠、实际解码长度、CRC32。拒绝越界、设备名、链接、大小写或规范化重名、文件与目录冲突。根据已知展开大小检查剩余磁盘空间。没有按压缩比统一拦截的阈值，面对超大或未知大小的归档应先核对内容。
- ALZ 与 EGG 在程序内读取目录并逐块核对展开长度和 CRC32。ALZ 文件名默认按 UTF-8 或 CP949 读取，EGG 采用其声明的编码。编码菜单可以手动指定。BZip2、LZMA 以及大于 128 MiB 或解码缓存预算的 Deflate 块通过 7-Zip 管道解码。文件名不会传给块解码器。
- 在 Windows 通过随附的 `7z.dll`，在 Debian 通过兼容的系统 `7z.so`，直接读取常见的 7Z、TAR、RAR、CAB、CPIO、ZIPX 等归档。整包解压可在解码时并行写出已校验的条目。分卷、加密、指定编码、仅解压选中项或系统解码器不兼容时，按需调用 7-Zip 命令行。一个固实归档的选中项统一交给一次解码任务。
- 对于压缩的 TAR，如果展开大小在解压预算的一半以内且不超过 128 MiB，可直接处理内存中的 TAR 数据。超过此值时在临时目录展开。选区和完整性校验等需要文件路径的操作会临时写出 TAR。
- 在目标盘创建暂存目录。校验完成后，优先移动整个目录或新子树。向已有目录合并时先规划重名处理，覆盖模式保留临时回滚副本。发生占用且回滚未完成时提示保留位置。Windows 默认把下载包的 Zone.Identifier 区域编号传递给提取出的文件。在设置中启用扫描后，直接检查本次暂存结果，再写入最终目录。

## 命令行

无窗口操作输出 UTF-8 JSON。Windows 图形程序可用管道等待执行结束。退出码 0 表示成功，2 表示参数、文件或操作错误，3 表示缺少密码或密码验证失败。全局选项放在操作前，归档内路径使用正斜杠。

~~~powershell
.\AstraZip.exe --help | ConvertFrom-Json
(.\AstraZip.exe --version | ConvertFrom-Json).version
.\AstraZip.exe --list "资料.zip" | ConvertFrom-Json
.\AstraZip.exe --test "资料.zip" | ConvertFrom-Json
.\AstraZip.exe --extract-to "D:\输出" "资料.zip" "项目/说明.txt" | ConvertFrom-Json
.\AstraZip.exe --conflict skip --extract-to "D:\输出" "资料.7z" | ConvertFrom-Json
.\AstraZip.exe --level 5 --create "资料.tar.gz" "项目" | ConvertFrom-Json
.\AstraZip.exe --level 5 --volume-mib 100 --create "备份.7z" "目录一" "目录二" | ConvertFrom-Json
.\AstraZip.exe --hash "资料.zip" | ConvertFrom-Json
.\AstraZip.exe --repair-to "找回的资料.zip" "未下载完.zip" | ConvertFrom-Json
~~~

- 在操作参数和第一个路径之间可以使用 -- 分隔，如 `--list -- "资料 2026.egg"`。Windows 使用 Unicode 命令行读取路径和选区名称。
- --engine auto 默认自动选择。--engine 7z 可让 ZIP 和 7Z 使用外部 7-Zip 进行对比。ALZ、EGG、ASAR 和 UUEncode 使用内置目录解析器。未带校验信息的 ASAR 和传统 UUEncode 可检查格式及数据长度，无法检出所有内容改动。
- --conflict rename、skip、replace 分别表示改名、跳过、覆盖。默认 rename。--create 依据输出扩展名选择格式，目标已存在时拒绝创建。
- --password-stdin 从标准输入接收一行 UTF-8 密码，不接受命令行明文密码。
- --repair-to 依次指定新文件和损坏的 ZIP。成功时，`recovered` 和 `skipped` 分别为已确认的恢复和跳过数量，`unknownTail` 表示是否存在无法继续判断的尾部，`issues` 提供前五条跳过原因。退出码 0 表示已成功生成新包，仍需查看跳过数量。

桌面入口可直接传入文件路径，或指定下列参数。快速压缩遇到重名时自动附加序号。

| 参数 | 用途 |
| --- | --- |
| --browse、--choose | 浏览归档、打开解压路径选择 |
| --smart、--here、--named | 智能解压、解到当前目录、解到同名目录 |
| --pack、--quick-zip、--quick-7z | 新建对话框、快速压缩为 ZIP 或 7Z。支持多个输入路径 |
| --check、--checksum | 测试压缩包、查看文件校验和 |

## 构建与测试

从项目根目录执行。需要 CMake、Ninja、Qt 6 开发组件、zlib 及支持工程标准的 C/C++ 编译器。Windows 携带同版本的 7z.exe 和 7z.dll，或安装 7-Zip 到标准程序目录。其他平台使用 PATH 中的 7zz 或 7z。

~~~powershell
cmake -S . -B build-zip -G Ninja -DASTRA_APPS=zip -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-zip
ctest --test-dir build-zip -R "^zip_" --output-on-failure
~~~

zip_engine 覆盖各写入选项的往返、编辑、密码、分卷、修复、重名、损坏与取消。zip_ui 通过 Qt Test 操作正式界面类，使用临时设置和文件，不修改系统文件关联。原生 Windows 测试可直接启动 zip_ui_test.exe，设置 ASTRAZIP_TEST_SHOTS 可保存界面快照。

快速 ZIP 解码使用 [libdeflate 1.27](https://github.com/ebiggers/libdeflate/releases/tag/v1.27)，源码和许可见 [third_party/libdeflate/COPYING](third_party/libdeflate/COPYING)。7-Zip 作为独立编解码器随套件部署，许可见套件第三方说明。
