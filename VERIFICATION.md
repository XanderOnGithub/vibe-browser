# Verification

The Windows Server 2022 release workflow configures the x64 MSVC preset, runs the address resolver unit tests, and starts the compiled browser against a loopback HTTP fixture. The smoke test checks rendering via page titles, external URL forwarding to a second tab, switching back through native Quick Search, and clean process shutdown. Packaging builds the standalone executable, portable-style ZIP, and per-user installer. The installer smoke test checks installation and removal.

The workflow logs report the executable and package sizes, observed native-window and first-page startup times, and shell and process-tree working sets for the local page. The timings are a single sample with 200 ms polling on a hosted CI runner. The sum of process working sets can count shared pages more than once.

## Known limitations

- Browser-local Quick Search is included. There is no system-wide activation, tray process, or startup registration.
- A detached tab reopens its URL in a new window. Its live page state and navigation stack are not moved.
- Tab text includes loading and audio markers. Address-bar suggestions are not implemented. Quick Search provides local suggestions.
- Permission prompts are per request. Persistent permission controls and per-category data clearing are not implemented.
- The settings menu exposes the common settings. Configurable sleep thresholds, history retention and download directory are represented in local settings, without dedicated settings controls.
- WebView2 print, find and save-page availability depends on the installed runtime. Authentication, media and external-protocol compatibility have not been established.
- A page can be reloaded after a renderer failure. Full browser-process recovery and diagnostic log rotation are not implemented.
- Unit coverage currently focuses on address resolution. The full integration, visual, accessibility, stress and public website matrices are pending.
- Repeated cold and warm runs, percentile latency, CPU and GPU use, long idle, and realistic multi-tab profiling remain unmeasured.
