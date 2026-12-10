# Veylune 0.4.3

Quick Search remains available through Ctrl+K inside Veylune. It has native two-line suggestions with action indicators, keyboard and pointer selection, and a subtle opening animation. Windows accessibility settings control motion. The popup requests the Windows 11 acrylic system backdrop in dark mode when transparency and composition are available. Light mode and high contrast use solid surfaces.

The address bar shows up to six local suggestions while typing. Up and Down choose a suggestion, Enter submits the chosen row or the typed address, and Escape dismisses the dropdown. Local matching uses open tabs and recent history. Google receives search text when a search is submitted.

Moving a tab transfers its live WebView2 controller between native windows, retaining the current document and back history. After a WebView2 browser-process exit, the app rebuilds the environment and restores each window’s active tab. Background tabs are loaded when selected. Automatic recovery is limited to one attempt per minute, with manual Retry available after a subsequent failure.

The toolbar uses a centered address field capped at 640 DIP. On narrower windows it shifts enough to keep the navigation buttons and connection status visible. Back, Forward, Reload, and the menu have 42-by-40 DIP targets with 17 DIP icons. The update retains the existing installer identity and local profile.

Tabs occupy the title bar alongside Fluent caption buttons for the Windows minimize, maximize, and close commands. Alt+Tab and taskbar previews use the page title. The toolbar, Quick Search, and overflow menu use Segoe Fluent Icons with a Windows font fallback. The overflow remains a native keyboard-operated popup.

## Chrome polish

Smaller Fluent glyphs sit inside roomier targets. The toolbar and tab strip gain 2 DIP of height each. New Tab and the menu have soft surfaces, the plus is spaced from the last tab, and the address field stays centered with its 640 DIP cap. Native chrome controls repaint together after maximize or restore.

## 0.4.1 hardening

Windows builds explicitly enable DEP and ASLR compatibility, plus Control Flow Guard. The x64 build also requests CET compatibility. The release job checks the packaged executable flags, verifies asset hashes and requires a completed Defender on-demand scan before publishing. Hosted scans depend on the runner's Defender settings and do not reproduce every Windows download-time or cloud verdict.

The Downloads list reveals completed files in Explorer. Permission requests are tied to the active tab and its current web origin, including after confirmation. The release is unsigned. The previous Microsoft Defender detection has no confirmed cause or vendor verdict.

## Windows verification

GitHub Actions runs the x64 MSVC build, URL resolver tests, and a native Windows Server 2022 smoke test against controlled loopback pages. The smoke test exercises navigation, URL forwarding, Quick Search, address suggestions, tab moves with back history, a WebView2 process exit, a download, and clean shutdown. It also installs and removes the per-user package. The workflow publishes the executable, installer, ZIP, and SHA-256 checksums.

The first-launch trace reports the native shell, WebView2 environment request and completion, controller creation, and first completed page. A separate benchmark starts three new Veylune processes against the existing profile and reports the median. These are hosted runner timings over loopback. The first WebView2 controller was the largest first-launch cost in the measured run. Runtime version lookup now uses the initialized environment and the favicon decoder initializes on demand.

## Known limitations

- The Windows Server runner exercises the solid palette fallback. Windows 11 acrylic, system animation settings, high contrast, Narrator, Windows 11 Snap Layout hover, and per-monitor DPI still need interactive verification.
- The smoke fixtures cover local pages and a download. Real-site authentication popups, fullscreen video, accessibility and longer stress runs remain unverified.
- Browser-process recovery reloads page URLs. Live page state is lost when the engine exits, and renderer failures retain a manual reload action.
- Permission prompts are per request. Persistent permission controls and per-category data clearing remain unavailable.
- The settings menu exposes the common settings. The configurable sleep threshold, history retention and download directory are represented in local settings.
- Print, find and save-page availability depends on the installed WebView2 runtime. External URL launches accept HTTP and HTTPS.
- Diagnostic log rotation, extended CPU and GPU profiling, long idle, and multi-tab memory measurements remain pending.
