# AstraZip 缩略图扩展

Windows 11 x64 的可选 ZIP / CBZ 封面提供程序，与现代菜单和经典菜单独立。使用 IInitializeWithStream 与 IThumbnailProvider，保留 [Windows 默认的进程隔离](https://learn.microsoft.com/en-us/windows/win32/shell/building-thumbnail-providers)。不设置 DisableProcessIsolation，不挂接 Explorer，不调用应用或外部程序。组件只读 Shell 传入的流，不按文件名打开路径，不解压到磁盘。

## 独立构建

在仓库根目录使用 PowerShell、CMake 4、Ninja、MinGW GCC 16。测试素材由 Python 3 标准库生成。仅构建产品时可指定 -DBUILD_TESTING=OFF。

```powershell
cmake -S shell/thumbnail -B build-thumbnail -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-thumbnail --parallel 3
ctest --test-dir build-thumbnail -V
```

产物为 AstraZipThumbnail.dll 和 AstraZipThumbnailSetup.exe。二者放入同一受保护的应用目录。DLL 静态复用项目 zip/third_party/libdeflate 的 MIT 许可解压和 CRC 代码，发行时附带该目录的 COPYING。使用系统 WIC 解码，无需在缩略图进程加载 Qt 或应用插件。

## 启用和撤销

Windows x64 构建 AstraZip 时会同时生成同目录的 DLL 和 Setup 工具。F5 → 文件关联 → 资源管理器缩略图中有“显示 ZIP 封面”和“显示 CBZ 封面”。默认关闭，状态来自当前用户的 CLSID 所有者、DLL 位置、线程模型和扩展名处理程序，不写入应用偏好。被占用时禁用对应选项并注明原因。只有更改后按“确定”才应用，关闭窗口或重置应用偏好不会改动注册。

设置页和 Setup 命令行工具共享注册实现。设置页不启动外部进程，不自动重复注册。安装器不要默认启用。用户明确选择或卸载前可按下表分别调用同目录的 AstraZipThumbnailSetup.exe。

| 文件 | 选中 | 取消或卸载前 |
| --- | --- | --- |
| ZIP | --enable .zip | --disable .zip |
| CBZ | --enable .cbz | --disable .cbz |

操作仅针对当前用户的 Software\Classes。两个扩展名使用不同 CLSID。启用前检查关联查询、扩展名、ProgID 及 SystemFileAssociations，拒绝替换已有处理程序或占用已有 CLSID。撤销核对 DLL 路径、所有者和注册内容，保留其他处理程序。搬迁安装目录前先在旧目录撤销。不会更改默认打开方式、清缓存或重启 Explorer。返回 0 表示成功，1 表示失败，2 表示参数无效，3 表示已有处理程序或归属冲突。撤销不递归删除共享父键。系统设置禁用缩略图、已有缓存或系统策略均可能影响显示。

## 选择规则与边界

- 支持可寻址的普通单卷 ZIP32，Store 和 Deflate。优先取任意目录下名为 cover、front、folder、封面 的 PNG、JPG、JPEG，其余按归档目录顺序。跳过加密、隐藏路径、链接、路径穿越和 macOS 辅助目录。尝试至多 6 张，损坏时尝试下一张。
- 只读末尾最多 65557 字节、最多 4 MiB 中央目录和候选项。目录至多 20000 条，单项名称最多 1024 字节。单张压缩与展开数据各不超过 12 MiB，累计候选数据预算 48 MiB。先校验头、范围、CRC 和图像声明尺寸，再用系统 PNG / JPEG 解码器按需解码并复核尺寸。图像每边最多 16384 像素，总像素最多 16777216。上述是输入与处理上限，不等于系统 WIC 的实测内存峰值。
- 等比缩小到请求尺寸，最大边不超过 1024，不放大。返回 32 位预乘 BGRA DIB。无匹配、异常或超限时不提供位图，返回 WTS_E_FAILEDEXTRACTION，由 Windows 决定回退图标。没有 ZIP64、多卷、密码解密或外部编解码器回退。
- CTest 在独立进程中直接加载测试 DLL，以内存流调用 COM，逐像素验证透明度、颜色、缩放和回退。注册测试仅使用内存模型。测试不注册组件，不验证系统实际显示及缓存。
