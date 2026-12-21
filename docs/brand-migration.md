# OmniFile 品牌迁移清单

FreeIDE 更名为 **OmniFile**。产品类型为 **Universal File Viewer**，口号为 **One App. Every File.**。本次迁移沿用版本号和现有技术架构。

| 检查范围 | 迁移要求 |
| --- | --- |
| 运行时 | 共享名称、窗口、空白页、示例、设置、通知、CLI 帮助和错误同步。保留编辑、终端、对比与扩展入口。 |
| 桌面 | 更新可执行文件、资源包、快捷方式、安装程序、打开方式和产品描述。检查 Linux 桌面启动参数与 AppRun。 |
| Web | 核对网页标题和图标。 |
| 视觉 | 以 platform/web/favicon.svg 为源，更新各尺寸图标。旧版截图仅用于历史资料。 |
| 分发 | 对齐构建目标、SDK 导出目录、安装包、工作流、校验清单和下载页。历史资产按原文件名验证。 |
| 文档 | 中英文首页、产品说明、官网、使用与构建指南、扩展示例区分现状和规划。 |
| 验收 | 检查新旧发布资产、编译应用与 SDK、运行可用测试、核对实际界面和遗留引用。 |

## 兼容边界

- 保留 com.xiaoa.freeide、Windows 升级 GUID 和 Markdown ProgID、Web 存储键与 Windows 的 FreeIDE/WebView2 目录，延续安装身份与本地数据。
- Linux 保留 freeide 包名、/usr/lib/freeide、桌面文件 ID、图标 ID、软件源路径及 APT Origin 和 Label，避免已有安装失去升级渠道。新入口为 /usr/lib/freeide/bin/OmniFile。
- 保留 freeide::plugins、freeide_* 头文件、扩展点、插件 ID、FREEIDE_* 构建选项、folio 内部模块名及已有数据格式。插件仍需匹配平台和 ABI。
- GitHub 项目地址 Free-IDE/OmniFile、关联仓库与历史版本记录按实际名称引用。旧发布包仍使用 FreeIDE 前缀，升级自动化脚本时请更新可执行文件和构建目标名。

Historical release notes, ecosystem audit records, and screenshots retain the product name used when they were written. Those records describe earlier releases and are not current product copy. Source compatibility identifiers intentionally remain unchanged as listed above.
