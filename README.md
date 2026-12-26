# AstraZip

拖入压缩包就能浏览目录、看图、改文本。只需其中几份文件时，选中后按 `Ctrl+E`。不知道包里是否已经套了一层文件夹时，用智能解压。

[下载安装包](https://github.com/zybin7890/AstraZip/releases/latest) · [完整用法与快捷键](zip/README.md) · [从源码构建](BUILDING.md)

![中文界面下浏览压缩包](docs/archive.png)

## 常用场景

- **一次解多个包**　按 `Ctrl+Shift+E`，或把多个压缩包一起拖到启动画面。可按包分目录输出，或只做完整性检查。
- **解压到合适的位置**　顶层有多个项目时，智能解压会创建同名文件夹。遇到重名文件，默认在新文件名末尾加序号。
- **检查下载的文件**　可以测试归档、对比 SHA-256、检查文件是否完整。提取前检查路径，写入临时目录并验证后再合并到目标文件夹。
- **恢复损坏的 ZIP**　在“工具 → 修复压缩包”中选中下载中断或目录损坏的文件。将能通过校验的完整项目写到新包中，保留原包。支持未加密的单卷 ZIP 和 ZIP64，压缩方式限存储和 Deflate。
- **压缩并分享**　支持 ZIP、7Z、ZIPX、TAR、GZ、BZ2、XZ 和组合格式，可设置分卷、压缩级别及密码。需要中文密码时请用 7Z。
- **批处理脚本**　命令行会返回 JSON。可以列目录、创建归档、解压选定文件或测试归档。

```powershell
.\AstraZip.exe --list "资料.zip" | ConvertFrom-Json
.\AstraZip.exe --extract-to ".\导出" "资料.zip" "项目/说明.txt" | ConvertFrom-Json
.\AstraZip.exe --repair-to "恢复.zip" "不完整.zip" | ConvertFrom-Json
```

<img src="docs/repair.png" width="330" alt="修复结果提示已恢复和跳过的项目数">

## 在压缩包里查找文件

按 **Ctrl+F** 即可搜索整个归档，输入时会陆续显示结果。试试 `*.txt;*.csv` 一次找两种文件。点击右侧筛选图标可限定文件名、所在文件夹、大小和修改时间。选中结果按 F3 预览，双击回到包内原目录。

![按关键词筛选归档内容](docs/find-hit.png)

## 打开和创建 ZPAQ

直接打开未加密的单卷 ZPAQ，查看最近一次更新后的文件，也能只解压选中的项目。新建时在「压缩格式」选 ZPAQ，展开「更多选项」选择快速、标准或极限。默认使用标准模式。已有 ZPAQ 需要先解压再另存，不能直接在包内修改文件。

![新建 ZPAQ 归档](docs/zpaq.png)

## 编辑 ZIPX 内的文件

选中已有的文本，按 F3 编辑，按 Ctrl+S 写回。也可以在关联程序里修改文档，关闭后确认更新。遇到原包变化或校验失败时，请将修改另存。

仅适用于使用默认编码、未加密、没有分卷的顶层 ZIPX，支持存储、Deflate、Deflate64、LZMA、BZip2 和 PPMd。暂不支持新增、删除或改名。

<img src="docs/zipx-edit.png" width="520" alt="中文 ZIPX 文本编辑与保存">

## 分卷和文档编辑

- **分卷 ZIP**　选好分卷大小后，将所有 .z01、.z02 等分卷和最后的 .zip 一起交给收件人。打开第一卷或最后的 .zip 即可解压。7Z、ZIPX 以及旧版 .zip.001 请选择 .001。
- **编辑文档**　右键文件，选“使用关联的程序打开”。确认文件来源可信后，在外部程序中编辑临时副本。保存并关闭后，回到 AstraZip 选择更新压缩包或另存。支持可编辑的顶层 ZIP、7Z、TAR 及下述 ZIPX。
- **预览压缩包封面**　在 Windows 按 F5 打开“文件关联”，分别勾选 ZIP 或 CBZ 封面。缩略图来自包内的 PNG 或 JPEG。若已有其他程序提供封面，当前选项会变灰。详见[适用范围](shell/thumbnail/README.md)。
- **其他格式**　可以查看和提取 ASAR 内嵌内容，以及 UUE、UU 文件。暂不支持 ASAR 外部目录和链接。

<img src="docs/thumbnails.png" width="620" alt="ZIP 与 CBZ 的独立封面开关">

## 窄窗口

在较窄的窗口里，「代码页」仍可切换文件名编码，最右侧的小房子打开启动画面。单击文件列表的列名排序，再点一次反向排列。按 F7 可以收起目录树，给长文件名留出位置。

## 速度与格式

常见的 ZIP 和 ZIP64 文件可并行解压，Windows 版对大文件使用内存映射。符合条件的 7Z 通过同目录的 7-Zip 动态库直接提取，其他格式按需调用 7-Zip。速度受归档结构、磁盘、系统缓存和文件数量影响。

Debian 版使用系统的 7zip。解压部分 RAR 和 CBR 时还需要系统提供 7zip-rar。程序不写入 RAR 或 LZH。未加密的单卷、非固实 ALZ 和 EGG 支持多种压缩方法，具体限制见[格式表](zip/README.md)。

Windows 创建归档时可选「EXE 自解压 (7Z)」。它使用标准的 7-Zip 自解压模块，收件人可以直接选择保存位置。此选项不支持分卷。

![启动画面](docs/welcome.png)

## 安装

Windows 11 x64 可选当前用户安装包或便携 ZIP。便携版请完整解压后再打开 `AstraZip.exe`。发行包未做代码签名，可按同一版本的 `SHA256SUMS.txt` 核对文件。

Debian 13 amd64 下载 DEB 后，在下载目录运行以下命令。

```sh
sudo apt install ./astrazip_1.8.0_amd64.deb
```

开发者可单独构建 [Windows 11 右键菜单扩展](shell/modern/README.md)。该扩展需要签名和额外注册，标准安装程序不会注册这个组件。

## 许可

[自有代码许可](LICENSE) 允许非商业使用和修改。商业用途、部分或完整的 Rust 改写需另获书面许可。[第三方组件](THIRD_PARTY.md) 各自沿用原许可。
