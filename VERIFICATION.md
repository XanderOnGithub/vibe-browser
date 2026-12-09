# Verification

The Windows release workflow configures the x64 MSVC preset, builds the application, runs the URL resolver tests, and packages the executable and installer. Native Windows interaction, compatibility, accessibility, and performance need separate verification. The workflow logs contain the build and test results.

## Known limitations

- Browser-local Quick Search is included. There is no system-wide activation, tray process, or startup registration.
- A detached tab reopens its URL in a new window. Its live page state and navigation stack are not moved.
- Tab text includes loading and audio markers. Address-bar suggestions are not implemented. Quick Search provides local suggestions.
- Permission prompts are per request. Persistent permission controls and per-category data clearing are not implemented.
- The settings menu exposes the common settings. Configurable sleep thresholds, history retention and download directory are represented in local settings, without dedicated settings controls.
- WebView2 print, find and save-page availability depends on the installed runtime. Authentication, media and external-protocol compatibility have not been established.
- A page can be reloaded after a renderer failure. Full browser-process recovery and diagnostic log rotation are not implemented.
- Unit coverage currently focuses on address resolution. The full integration, visual, accessibility, stress and public website matrices are pending.
- No startup, memory, CPU, GPU or long-idle measurements are available.
