# OpenXR Loader 构建说明

本目录只包含纯文本的 `openxr_loader.def`（OpenXR Loader 的导出符号表），用于在构建 `hwrx-overlay.exe` 时生成导入库：

```bat
lib /nologo /def:openxr_loader.def /machine:x64 /out:obj\openxr_loader.lib
```

`tools\overlay\build.cmd` 会自动执行这一步。仓库不提交 `openxr_loader.lib` 或 `openxr_loader.dll`。

运行 overlay 和 OpenXR 客户端时，需要把 `openxr_loader.dll`（Windows x64）放在 Release 的 `tools\` 目录。可从 Khronos OpenXR-SDK-Source 官方项目构建，或从 OpenXR-SDK 官方 Release 获取；许可为 Apache-2.0，文本见 `../licenses/Apache-2.0.txt`。本项目的 Release 包已经附带该 DLL。