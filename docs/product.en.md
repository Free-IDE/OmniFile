# OmniFile product overview

**OmniFile** is a **Universal File Viewer**.

**One App. Every File.**

OmniFile aims to make many kinds of files easy to open, read, inspect and process in one lightweight, cross-platform app. Read a document, search a log, or compare a web page with its source in a familiar workspace. Plugins add capabilities for more formats and workflows.

## Why OmniFile

People move between editors, preview tools, format converters and development applications to work with different files. OmniFile provides a consistent place to open files quickly, find relevant content, read smoothly and add focused capabilities through plugins.

## Who it serves

- People who need to inspect text, logs, configuration files and source code.
- People comparing files or reviewing several documents in one workspace.
- Users and plugin authors extending file previews and processing.
- People who occasionally need to edit a file or use lightweight development tools.

## Product values

- **Universal** — grow the range of file content that can be handled.
- **Lightweight** — reuse runtimes and plugins where possible.
- **High Performance** — prioritize fast opening and responsive reading, especially for large files.
- **Extensible** — add handlers, viewers and workspace tools through plugins.
- **Cross-platform** — provide a consistent way to open and read files.

## Product boundary

OmniFile focuses on file content: opening, reading, navigation, comparison and preview. It is not a file manager centered on copying, moving, deleting or organizing directories.

Editing remains available when users need to change a file. Plugins can add language services, debugging, builds and project tools. Code editing and professional development no longer define the whole product.

## Available now

The repository contains UTF-8 text and source-file viewing and editing, progressive large-file loading, syntax highlighting, search, symbol outline, breadcrumbs, editor groups and content comparison. Users can browse project files or open an individual text file.

Available plugins add Markdown rendering with highlighted code blocks, local static HTML preview, Git history and diff review, and file icons. The built-in terminal, settings and plugin API also remain available. See the [plugin guide](plugins.md) for platform support and constraints.

These capabilities do not imply dedicated rendering for every file format. Logs, JSON and CSV open as text. The current release does not include dedicated PDF or Office renderers, database table views, media players or archive browsers.

## Roadmap

1. Improve file associations, drag and drop, and quick opening.
2. Continue optimizing large-file opening, search and scrolling.
3. Improve the usability and platform consistency of Markdown, HTML and image preview plugins.
4. Explore PDF and Office document reading.
5. Explore dedicated image, media, SQLite and archive viewers.
6. Improve third-party plugin development, distribution, compatibility and security guidance.
7. Explore optional language services, debugging, builds and project management through plugins.

These items describe product direction. They do not mean work has started or shipped. Check the implementation, plugin documentation and release notes for actual status.

## Platform status

Desktop CI is configured for Windows x86_64, Linux x86_64/ARM64 and macOS x86_64/ARM64. A build matrix does not certify every operating-system version. Web builds remain experimental. Refer to each stable release's artifacts and test reports for supported systems, architectures and dependencies.
