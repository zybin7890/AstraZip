# Windows 11 原生右键菜单（可选，x64）

此目录为独立 CMake 工程。脚本只生成仓库中附有对应应用图标的稀疏包。经典右键、“打开方式”和应用默认安装流程均保持原样，设置里的开关只管理经典注册项。

## 构建、隔离测试和未签名打包

在项目根目录使用 PowerShell 7、MinGW GCC 16、CMake 4、Ninja 和 Windows SDK x64 MakeAppx。此组件无需 Qt。MakeAppx 不在 PATH 时通过 -MakeAppx 指定完整路径。

```powershell
cmake -S shell/modern -B build-modern -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-modern
ctest --test-dir build-modern -V
./shell/modern/pack.ps1 -Build build-modern
```

测试在构建目录生成专用子目录，用真实 IShellItemArray 和直接加载的 COM DLL 调用同名模拟程序，检查 Unicode argv、顺序、混合目录、过滤、对象释放及启动器嵌入的身份清单。不会注册组件或启动实际应用。部分 MinGW 发行版会报告默认清单合并警告，须以测试读取到最终资源为准。

打包脚本先把外部文件和清单一起交给 MakeAppx 做正常校验，再以 /nv 创建仅包含身份清单的稀疏包，检查内容。输出位于 build-modern/unsigned-随机值 下。validation-only 仅供检查，不可分发。仅在本地暂存文件，不执行部署。

## 部署契约

- 发布前指定 -DASTRA_PUBLISHER="CN=实际证书主体" 和递增的 -DASTRA_PACKAGE_VERSION=1.0.0.1 重新配置并构建。默认 CN=AstraSuite 只是占位。签名证书的完整 Subject 必须与 Publisher 一致。由发行方以可信证书签署 MSIX，并按发行规范签署外部 PE。此工程不包含证书、私钥或签名动作。
- 用户选择启用时，将 external/Zip 内三个文件放在 AstraZip.exe 同目录，external/View 同理对应 AstraView.exe。同目录的两应用共用同一版本 AstraModern.dll，更新和卸载需协调，仍有包使用时保留 DLL。安装目录应受保护。
- 由安装器按当前用户为 AstraZipMenu.msix 或 AstraViewMenu.msix 注册外部位置，ExternalLocation 指向对应 EXE 所在目录。启动器单独携带包身份，原应用无需替换清单。撤销时先移除对应 AstraSuite.AstraZipMenu 或 AstraSuite.AstraViewMenu 包，再清理专用文件。经典菜单仍可在“显示更多选项”中使用。未经签名与实际部署，不能确认 Explorer 展现、排序或激活效果。
- AstraZip 使用单个子菜单。单选归档可预览目录，多选归档可智能解压、就地解压、解到同名目录或测试，进入应用已有批处理窗口。普通文件和目录可混选添加、快速 ZIP 或 7z。AstraView 对图片、漫画归档和文件夹直接发起查看，格式按内置扩展名筛选，解码取决于应用插件。仅接受文件系统项，超过 Windows 命令行长度限制时拒绝整次操作，避免遗漏部分文件。

[微软的 IExplorerCommand 和清单示例](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/integrate-packaged-app-with-file-explorer) · [外部位置与包身份](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/grant-identity-to-nonpackaged-apps)
