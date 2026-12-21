# OmniFile 0.2.0

[Download OmniFile 0.2.0](https://free-ide.github.io/OmniFile/#downloads) for Windows x86_64, Linux x86_64 and ARM64, or macOS Intel and Apple silicon. The [official desktop plugins](https://free-ide.github.io/OmniFile/#plugins) cover these targets starting with the second plugin release, which adds LeetCode 0.3.1 for Windows x64.

This release adopts native Lib-PluginKit bundles and asynchronous package operations. It breaks compatibility with earlier FreeIDE plugin archives.

- Rebuild plugins with the matching 0.2.0 SDK and distribute `.hpk` bundles using `hpk bundle PACKAGE_DIR --output name.hpk` (the Windows SDK supplies `hpk.exe`). The custom FreeIDE schema-1/schema-2 `.fpk` readers and Python packer are removed; there is no compatibility fallback. Generated native payload directories may still contain schema-1 `plugin.json`. Distribution bundles use root `bundle.json` and per-target payloads.
- The host asynchronously inspects, installs and upgrades bundles through PluginKit. Installation requires an explicit `PackageApproval` bound to both the selected payload digest and the entire bundle ZIP digest; changed input requires fresh inspection and approval. Native in-process updates can require a restart to apply the staged replacement.
- Publisher authentication is not provided by matching digests. Upstream supports an optional host trust verifier; this release does not claim authenticated package signatures or a signed plugin repository.
- Upstream PluginKit supports worker-hosted remote views. OmniFile runs native extensions in the application process.
- Git History follows changes to the project's selected root while its panel is open.

See the [native bundle migration guide](multiplatform-fpk.md) and plugin examples for packaging commands. Keep historical releases and their assets unchanged, and use them only with their matching clients.
