<p align="center">
  <img src="platform/web/favicon.svg" width="96" height="96" alt="OmniFile icon">
</p>

<h1 align="center">OmniFile</h1>
<p align="center"><strong>Universal File Viewer</strong></p>
<p align="center">One App. Every File.</p>

OmniFile is a lightweight, cross-platform and extensible platform for opening and reading file contents. It brings text, logs, source files and document previews into one app, with plugins for additional formats and workflows.

OmniFile focuses on opening, reading, navigating, comparing and previewing files. It is not designed as a directory manager. The existing editor remains available when a file needs changes, and plugins can add development tools.

## Available today

- Open UTF-8 text and many source files with SweetLine syntax highlighting.
- Read large files progressively. Find text, navigate symbols with Outline and breadcrumbs, and use multiple editor groups.
- Use the Git plugin to inspect the commit graph, review worktree changes and compare revisions side by side.
- Use the Markdown plugin for rendered documents and highlighted code blocks.
- Use the HTML plugin to preview local static pages.
- Use the file icon plugin to recognize common file and folder types.
- Drag and drop files, open project folders and individual text files, save changes and compare edits.
- Use the built-in terminal and extend the app through its plugin API. See the [plugin guide](docs/plugins.md) for plugin and platform details.

## Format roadmap

Dedicated PDF, Word, Excel, PowerPoint, image, audio/video, SQLite, log-analysis and archive viewers are future directions. They are not available features in the current release. Plain-text logs, JSON and CSV can be read as text. A dedicated table or database viewer is not included.

## Platforms

Desktop release configuration covers Windows x86_64, Linux x86_64 and ARM64, and macOS x86_64 and ARM64. See the [download page](https://free-ide.github.io/OmniFile/) and each release for the artifacts and system requirements actually published. Web builds remain experimental.

## Download and use

Get a build for your operating system and processor from [GitHub Releases](https://github.com/Free-IDE/OmniFile/releases). Checksums are published with each release.

The [user guide](docs/user-guide.md) covers opening files, previews, Git comparisons, settings and shortcuts. Read the [product overview](docs/product.en.md) · [产品说明](docs/product.md) for the intended audience, product boundaries and roadmap.

## Plugins and development

OmniFile retains its native plugin system. Plugins can provide file handlers, previews, icon themes, panels and other capabilities. Native plugins run inside the app process. Install plugins only from trusted sources, and match the operating system, processor architecture and SDK.

- [Available plugins and installation](docs/plugins.md)
- [Build and development guide](docs/build.md)
- [Plugin API](plugin-sdk/)

## Build

Clone the repository and initialize its submodules:

```sh
git clone --recurse-submodules https://github.com/Free-IDE/OmniFile.git
cd OmniFile
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
```

See the [build guide](docs/build.md) for dependencies, SDK setup and platform-specific steps. Source code is licensed under MIT. Third-party dependencies and assets are listed in [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES).
