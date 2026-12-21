# Built-in Terminal

This in-process static module implements the public `freeide::plugins::ToolWindow`
interface. It links `HuxerUI::Terminal` and is built on every application platform;
it does not use HPK loading or handwritten asynchronous SDK dispatch.

Create one `CreateTerminalTool()` instance per workbench window on the UI thread.
Keep that instance when hiding the panel, compose its `Content()` in the bounded
shared bottom panel (240-unit initial height, persisted between 96 and 480 units), and await `CloseAsync()`
on window shutdown before releasing the owner. On desktop, opening the panel starts a shell if there are no tabs.
Existing sessions survive hiding and reopening the panel. Use **+** after the last tab to start another session.

**Settings → Terminal** controls the font family, font size (14 by default),
scrollback limit (10,000 lines by default), and **Follow app theme** (enabled by
default). An empty font family requests system monospace. Font and color changes
update existing terminal views without restarting their sessions. Theme following
uses the bottom panel's `surface_container_low` background, `on_surface` text,
`primary` cursor, and `primary_container` selection. Turning it off selects a fixed
dark background (`#1e1e1e`), text (`#d4d4d4`), white cursor, and blue selection
(`#264f78`). ANSI colors retain the framework theme defaults.

The host provides the public SDK's `TerminalPreferences` through the composition
environment. A launch snapshots `scrollback_lines` into Lib-Terminal session
options, for both local shells and application commands; changing that limit
affects **new sessions only**. Existing session history is preserved.

On Windows the module opens `%COMSPEC%` (falling back to System32's `cmd.exe`)
with `/Q`. Linux and macOS use an existing absolute `$SHELL` path, falling back
to `/bin/sh`. A launch snapshots the current window's `ProjectContext`; its local
project directory becomes the child working directory. A project without a local
directory leaves the working directory unspecified. Existing sessions remain
bound to their original project when the user switches projects.

Web builds show **Application commands**, with registered `pwd`,
`project`, and `echo` commands plus Lib-Terminal's built-in `help` and `clear`.
This is explicitly labeled as application commands, and the UI states that local
shells are unsupported. Native terminal errors, including `Unsupported`, are
shown directly; a failed desktop launch never substitutes a command session.

Each window owns its tabs and model. Switching tabs mounts only the selected
session's interactive terminal view; hidden sessions retain output, history,
and drafts. Closing a tab awaits native session cleanup before removing it.
Panel hiding does not close sessions or cancel in-flight native launches.
Window shutdown rejects new launches, drains already-started launches and tab
close operations, then awaits every remaining session's `CloseAsync()`. This
avoids discarding a worker's process handle by canceling its suspended launch
continuation. The host must keep the application task scope alive until the
window's awaited shutdown completes.
