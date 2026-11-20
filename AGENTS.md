Ask the user before spamming up README.md.

## Do not pop up windows or take focus

The user keeps working while agents run. Never put windows on their screen:

- Test with `bin/test`, or `bin/test <suite> [testfunction...]` for a subset. Test binaries render offscreen unless `SNITT_INTERACTIVE_TESTS` is set; never set it.
- To see the app, use `bin/agent` (`start [--show | image.png]`, `open`, `screenshot out.png`, `quit`). It runs a separate headless instance with its own settings and output folders, and then you read the PNG.
- Never run `bin/run`, `bin/restart`, `bin/install`, `bin/uninstall`, `open …Snitt.app`, the `build/Snitt.app` binary or the benchmarks/`recording_marker` directly. They capture the screen, raise windows, or quit and replace the user's own Snitt.
- Code that opens other apps (Finder, System Settings, browsers) must do nothing when `QGuiApplication::platformName()` is `offscreen`, as `recording::revealSavedFile` does.
