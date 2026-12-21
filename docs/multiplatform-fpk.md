# Native PluginKit bundles (breaking migration)

OmniFile now adopts the bundle format and lifecycle of [Lib-PluginKit](https://github.com/HuxerUI/Lib-PluginKit) at revision `973979548154ceeb0459d168f1da944f171eadf5` directly. The former OmniFile schema-1/schema-2 `.fpk` archive reader and Python packer have been removed. There is no fallback conversion or compatibility reader. Rebuild plugins using the matching new OmniFile SDK.

## Build and distribute

Build each plugin target with its matching OmniFile SDK, HuxerUI SDK, compiler/runtime and configuration. The generated package directory contains the upstream schema-1 `plugin.json`, target-native module and resources. Use the upstream `hpk` tool to create a distribution bundle:

```sh
hpk bundle build/windows/packages/my_plugin/Release \
  build/linux/packages/my_plugin/Release \
  --output my-plugin.hpk
```

The Windows SDK supplies `hpk.exe`; run the tool for the build machine's operating system, not a foreign executable. `hpk bundle` can combine generated package directories or existing native bundles. It never makes incompatible C++ ABIs compatible. Preserve the exact SDK's ABI identity.

A native bundle is ZIP with root `bundle.json`. Its schema-1 index contains `schema_version`, `id`, `version` and a `targets` map from target name to payload digest. Full per-target packages reside under `targets/<target>/`. This is the upstream structure; resources may be present in each payload. A bundle supports one selected payload per exact target, rather than OmniFile's removed multi-ABI-per-target artifact catalog.

## Inspection, approval and installation

OmniFile imports provider-selected files into private local storage. PluginKit asynchronously snapshots and inspects the bundle, selects the current process target, validates the package and invokes the host's contract verifier. The UI presents metadata before requesting explicit approval to execute native code.

`PackageApproval` binds both the selected payload digest and the digest of the entire bundle ZIP. Installation and upgrades reverify the approved snapshot. A changed source requires a fresh inspection and approval. Signature and publisher trust policy belong to the host verifier; a matching digest alone is not publisher authentication.

OmniFile passes native bundles to `InspectPackage`, `InstallPackage` and `UpgradePackage` directly. It does not parse bundle indexes, extract native modules or normalize manifests itself. Old `.fpk` packages are unsupported. In-process plugin updates can require restarting the host to apply the staged replacement; new installations refresh already-open editors.

## Capabilities

The dependency now provides worker-hosted extension views. Existing OmniFile desktop editor and status-bar contracts remain explicitly in-process; adopting PluginKit does not automatically make these native interfaces remotely callable. Official desktop builds enable native plugin hosting on Windows, Linux and macOS. Recognized bundle targets do not imply additional OmniFile host support.

See the pinned upstream README for native bundle limits, `hpk` tool prerequisites and SDK generation details. Old published releases remain immutable and must be used only with their matching historical clients.
