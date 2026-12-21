# OmniFile user guide

[OmniFile](../README.md) · [Build from source](build.md) · [Plugins](plugins.md)

This guide covers the `main` branch. Check [Releases](https://github.com/Free-IDE/OmniFile/releases) for packaged versions.

## Files and sidebar

The sidebar shows mounted directories under **External locations**, and **Recently opened** files and folders. Resize or hide the sidebar on desktop. On compact hosts, **Show sidebar** opens the drawer and the file name in the header opens the tab switcher.

**Open file…** opens UTF-8 text directly, including `.txt` and files with unrecognized extensions. Source files use available syntax highlighting. On Windows, opening a local non-text file from the file picker, file tree, or an editor drop shows the system's **Open with** dialog. **Open folder…** mounts an external directory and requests write access on platforms that support it, so you can create files and folders from the sidebar. Use **Open folder read-only…** to browse without granting write access. **Remove from external locations** unmounts a folder, and double-clicking a folder in **Recently opened** on desktop mounts it again.

On desktop, each editor group has its own tabs. Use **Split editor right** or **Split editor down** in the file menu to open a new group with an empty code tab. You can drag tabs between groups or to an editor edge to split, and resize the groups by dragging their separators. On restart, restored tabs open in one group.

On Linux, drop one or more local files and folders onto the OmniFile launcher. Files open in tabs and folders join the current workspace. This also works from the command line with `OmniFile "/path/to/folder" "/path/to/notes.md"`.

On Windows and Linux, drag files or folders into OmniFile. The drag badge shows the item type and count. Drop a file in the center of an editor group to open it there. Near an edge, the highlighted half previews the new group.

When you drop a folder into the editor, choose a new window or replace the current workspace. **Save first. Replacing the workspace discards unsaved edits.** Dropping onto a writable external folder in the file tree copies the items without overwriting existing entries. A drop on a file row copies into its parent folder.

Select a symbol in **Outline** to jump to its definition. The bottom breadcrumb shows the current file and enclosing symbols as you move the caret.

## Opening and saving files

OmniFile opens text files from Windows File Explorer and macOS Finder. The Windows installer adds OmniFile to **Open with**. Opening a file starts OmniFile or opens it in the running app. If OmniFile can identify an already open file, it switches to its tab.

Desktop windows have independent tabs and sidebars. **Recently opened** is shared across windows. When saving back to an external file, **Save** checks the original for changes. **Save as…** creates and binds a file in a writable directory.

## Compare changes

For an editable file with a saved version, choose **Compare with last save** beside Undo and Redo. The editor highlights additions, deletions and replacements inline. Use the up and down arrows to jump between changes. Saving updates the comparison baseline. **Hide changes** clears the highlights and keeps your edits.

With the [Git plugin](plugins.md), open a repository folder, then select a file under **Worktree** to compare the index with the saved file on disk. **Staged** compares HEAD with the index. Choose **Graph** and select a commit to review its changes against its first parent. Switch between **Split** and **Unified** in the diff tab. Edits on the right stay in a separate draft.

## Find and replace

Open **Find** and expand **Find and replace**. The desktop shortcut is **Command+R** on macOS or **Ctrl+R** on Windows and Linux. Use the find bar on the Web to leave the browser reload shortcut available.

Search matches literal, case-sensitive text. Leave **Replace with** empty to delete matching text.

## Built-in terminal

Open **Terminal** near the bottom of the left sidebar to start the first shell. Select **+** after the last tab to open another. With a local project selected, the shell starts in its directory. Windows uses ConPTY with `cmd.exe`. Linux and macOS use the local shell.

- Hide the panel to keep a session running. Closing its tab or window ends the session.
- Drag the panel edge to resize it. OmniFile remembers the selected bottom panel and height.
- In **Settings → Terminal**, change the font and background for existing sessions. The scrollback limit applies to new sessions.

OmniFile bundles [Lib-Terminal](https://github.com/HuxerUI/Lib-Terminal/tree/cbf4c36288f20bdf699c7521f146c715a5f88e2b). No plugin installation is required.

Web builds provide a clearly labeled **Application commands** console (`help`, `clear`, `pwd`, `project`, `echo`), because upstream does not provide local shell/PTY support in a browser. See the [terminal module guide](../plugins/terminal/README.md) for lifecycle and platform details.

## Workspace restoration

At startup, OmniFile restores the recorded active window with its saved tabs, selected tab, and sidebar settings. On hosts that support multiple windows, it also reopens the other recorded windows. Tabs reopen with their last saved contents. If an external source is unavailable or needs authorization, use **Locate again** in its tab to select the file or folder. Closing prompts you to handle any unsaved changes. Closed tabs and windows are removed from the restore record.

When upgrading from an earlier release, legacy formatted-document and package tabs are omitted from restoration. OmniFile preserves the original workspace metadata as `workspace.json.legacy` before writing the migrated state. Existing package directories are left on disk. Markdown and JSON files open directly as plain source text, preserving their contents.

## Settings and shortcuts

Open **Settings** from the sidebar or **File actions**. **Appearance** offers eight themes, **Follow system**, and a UI font scale from 85% to 150%. The editor text size is configured separately. **Editor** controls text size. In **Keyboard**, choose a command and press a combination on a physical keyboard to replace its current shortcuts. Confirming a conflict removes just the overlapping combination from the other command. Clear or restore a command from its shortcut dialog, or use **Restore all defaults** in the keyboard settings. Preferences apply immediately across windows and are restored on launch.

On desktop, open **Command palette…** from **File actions**, or press **Command+Shift+P** on macOS or **Ctrl+Shift+P** on other platforms. Search by command name or a common Chinese alias. Results show the current shortcut and whether the action can run at the current caret or selection. Use the arrow keys and Enter to run a result, or select it directly.

OmniFile follows the system language. Its interface supports English, Simplified Chinese, Japanese, Korean, German, French, and Spanish. English is the fallback.

## Text and syntax settings

On desktop, new profiles start with 14 px text. Existing profiles keep their saved text size. At 100% UI scale, file rows are 24 px high and the tab strip is 30 px high. Undo, redo and comparison controls sit beside the tabs. In compact windows they move below the tabs and the file tree starts collapsed. Desktop dimensions are defined in [workbench_metrics.h](../src/workbench_metrics.h).

The code editor defaults to the bundled Maple Mono font from the Lib-CodeEditor preview. In **Settings → Editor**, select **Maple Mono (built in)** or **Use system monospace**, or enter the name of an installed font family and select **Apply**. The code editor and font preview use the same setting. Maple Mono is distributed under the [SIL Open Font License 1.1](../resources/raw/fonts/MapleMono-LICENSE.txt).

In **Settings → Syntax rules**, choose **Load template**, edit the SweetLine JSON, and select **Install rule**. You can also choose **Import JSON…** to install a standalone grammar from disk. Set `name`, `fileSuffixes`, and `states.default`. For example, the template includes the `.demo` extension and highlights `let`, `print`, and `#` comments. Rules with the same name replace the installed version. The most recently installed rule for an extension takes precedence. Installed rules and the font preference persist across launches.

## Desktop command line

Invoke the OmniFile executable from your terminal. On macOS, use the executable inside the app bundle (`OmniFile.app/Contents/MacOS/OmniFile`). On Windows, OmniFile is a GUI executable. Use `Start-Process -Wait -NoNewWindow` in PowerShell or `start "" /wait` at an interactive `cmd.exe` prompt when you need to wait for completion.

```sh
OmniFile help
OmniFile --lang zh help
OmniFile version
OmniFile agent
```

On Windows and Linux desktop builds with PluginKit, `plugin list` shows installed plugins and `plugin browse` prints the [Free-IDE GitHub organization](https://github.com/Free-IDE). Obtain a matching native `.hpk` from a trusted publisher or [build it from source](plugins.md). Run `plugin install <file.hpk> --yes` to install it or `plugin update <file.hpk> --yes` to stage a different version of an installed plugin with the same ID. `--yes` explicitly authorizes installing or updating native code. Use packages from sources you trust. Close the OmniFile GUI before running `list`, `install`, or `update` so the CLI can open the same plugin profile. Launch the GUI again to apply a staged update.

The CLI returns `0` on success, `1` on operation failure, and `2` on invalid usage.
