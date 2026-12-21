# Interface languages and plugin resources

OmniFile defaults to 中文. Choose 中文 or English under Settings → Appearance → Language. The choice is saved in `settings.cfg` and provided to mounted views through HuxerUI's `Locale` environment.

Add the following arguments to the plugin's `hpk_add_plugin()` call.

```cmake
RESOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/resources"
RESOURCE_NAMESPACE my_plugin
```

Define `title = "History"` in `resources/strings/default.properties` and `title = "历史记录"` in `resources/strings/zh.properties`. Include the generated `my_plugin_resources.h` and keep a reference to the `PluginContext` passed to your extension constructor. Resolve the title inside the mounted view so it updates when the language changes.

```cpp
return huxerui::Scope([this] {
  auto config = context_.Resources().Configuration();
  config.locale = huxerui::UseEnvironment<huxerui::Locale>();
  return huxerui::Text(context_.Resources().GetString(my_plugin::strings::title, config));
});
```

PluginKit opens the package resources for the lifetime of the activation. The existing `freeide.i18n` metadata still supplies host-rendered labels such as theme and command names. A plugin that only translates its own views can use the resource package alone.
