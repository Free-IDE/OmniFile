<p align="center">
  <img src="platform/web/favicon.svg" width="96" height="96" alt="OmniFile 图标">
</p>

<h1 align="center">OmniFile</h1>
<p align="center"><strong>Universal File Viewer</strong></p>
<p align="center">One App. Every File.</p>

OmniFile 是一款轻量、跨平台、可扩展的文件内容查看平台。它让文本、日志、源文件和文档预览汇集在同一个应用里，并通过插件逐步扩展对其他文件格式的支持。

OmniFile 关注文件的打开、阅读、定位、对照和预览。它不以目录管理为目标。需要修改内容时，现有编辑器仍然可用，开发工具也可由插件提供。

## 当前功能

- 打开普通 UTF-8 文本和多种代码文件，提供 SweetLine 语法高亮。
- 支持大文件渐进式阅读、查找、符号大纲、面包屑和多个编辑分组。
- 以 Git 插件查看提交图、工作区变更并进行并排差异比较。
- 以 Markdown 插件预览 Markdown 排版和嵌入式代码高亮。
- 以 HTML 插件预览本地静态页面。
- 使用文件图标插件识别常见文件与文件夹类型。
- 支持拖放文件、打开项目目录、独立文本文件、保存和差异编辑。
- 内置终端和可扩展插件 API。具体插件及平台支持情况见[扩展指南](docs/plugins.md)。

## 文件格式路线图

专用 PDF、Word、Excel、PowerPoint、独立图片、音视频、SQLite、日志分析和压缩包浏览器属于发展方向，并非当前版本已经提供的功能。普通文本日志、JSON 和 CSV 可以作为文本阅读，尚无独立数据库或表格查看器。

## 平台

桌面发布配置覆盖 Windows x86_64、Linux x86_64 与 ARM64、macOS x86_64 与 ARM64。每个版本的实际发布文件和系统要求以[下载页面](https://free-ide.github.io/OmniFile/)及对应发行说明为准。Web 构建仍处于实验阶段。

## 下载与使用

从 [GitHub Releases](https://github.com/Free-IDE/OmniFile/releases) 获取与操作系统和处理器架构匹配的文件。各安装包的校验和随版本发布。

阅读[使用指南](docs/user-guide.md)了解打开文件、并排预览、Git 比较、设置和快捷键。查看[产品说明](docs/product.md)了解目标用户、产品边界和路线图。

## 插件与开发

OmniFile 延续现有原生插件机制，插件可为文件提供处理器、预览器、图标主题和面板等能力。原生插件在应用进程中运行，安装前请确认来源可信，并匹配操作系统、处理器架构与 SDK。

- [插件目录及安装方式](docs/plugins.md)
- [构建与开发指南](docs/build.md)
- [插件 API](plugin-sdk/)

## 构建

从源码克隆并初始化子模块：

```sh
git clone --recurse-submodules https://github.com/Free-IDE/OmniFile.git
cd OmniFile
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
```

完整依赖、SDK 和平台步骤见[构建指南](docs/build.md)。源代码使用 MIT 许可证，第三方依赖与素材见 [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES)。
