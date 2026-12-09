# Vibe Browser

Vibe Browser is a native Windows 11 browser with Google as the home page and default search provider. Quick Search opens with **Ctrl+K** while Vibe Browser has focus.

Download the Windows x64 package from [GitHub Releases](https://github.com/XanderOnGithub/vibe-browser/releases). Run **VibeBrowser.exe** directly, or use **VibeBrowser-Setup-x64.exe** for per-user installation and a Start menu shortcut. The package uses the Microsoft Edge WebView2 Evergreen Runtime. Install the runtime from Microsoft if the app reports it missing.

## Build

Install Visual Studio 2022 with Desktop development with C++, a recent Windows SDK, CMake 3.24 or newer, and Inno Setup 6 for the installer. From a developer PowerShell:

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --preset windows-x64
./scripts/package.ps1
```

The app uses the pinned WebView2 SDK and a static loader. The ARM64 preset builds the app using the ARM64 MSVC and Windows SDK toolchain. Packaging targets x64. Packages are unsigned unless packaged with an Authenticode certificate.

## Keyboard

| Shortcut | Action |
| --- | --- |
| Ctrl+K | Quick Search |
| Ctrl+L or Alt+D | Address bar |
| Ctrl+T / Ctrl+W / Ctrl+Shift+T | New, close, or reopen tab |
| Ctrl+Tab / Ctrl+Shift+Tab | Next or previous tab |
| Ctrl+1–8 / Ctrl+9 | Numbered or last tab |
| Ctrl+N | New window |
| Alt+Left / Alt+Right | Back or forward |
| F5 / Ctrl+F5 | Reload or reload without cache |
| Ctrl+F / Ctrl+G / Ctrl+Shift+G | Find, next match, previous match |
| Ctrl+H / Ctrl+J | History or downloads |
| Ctrl+P / Ctrl+S | Print or save page |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0 | Zoom |
| F11 / F12 | Fullscreen or developer tools |

In Quick Search, Up and Down select a result, Enter activates it, Ctrl+Enter opens a navigation in a new tab, and Escape dismisses the popup. The address bar also suggests open tabs and recent history as you type. Use the same arrow keys to choose a suggestion, or press Enter to submit the typed address directly.

Use **Move tab to new window** in a tab’s context menu to take its live page and back history with you. After WebView2 exits unexpectedly, Vibe Browser tries to restore each window’s active tab.

## Implementation and scope

The Win32 shell owns the shared WebView2 environment and one native controller per loaded tab. Tab callbacks look up stable IDs through a weak window reference. Restored background tabs initialize when selected. Settings, history and session snapshots are stored under `%LOCALAPPDATA%\Vibe Browser` and written on a background thread. Website data lives in the dedicated WebView2 profile.

HTTP and HTTPS are the supported user navigation schemes. The browser leaves certificate validation, process isolation and attachment security to Evergreen. Native host objects and page-to-host messages are disabled. Permissions are granted per request. External launches accept a validated HTTP or HTTPS URL. The installer registers Vibe Browser in Windows Default Apps and leaves the current default under Windows control.

See [verification and known limitations](VERIFICATION.md) and [dependency notices](THIRD_PARTY_NOTICES.md).
