# LaunchWatch: launch an app in a test and know when it goes wrong

A test thread that launches the game player, the editor or a server must not wait on a dialog nobody can see. Two parts:

1. **`--unattended`** (command-line flag, never an environment variable) on `CreationEnginePlayer`, `CreationEngineEditor`
   and `CreationEngineServer`. A fatal or startup error never opens a modal dialog. It is written to standard error and the
   log with the marker `[FATAL-UNATTENDED]` and the process exits nonzero (2). A modal alert that is not fatal becomes
   `[ERROR-UNATTENDED]` in the log. The Server never opens dialogs; its fatal startup errors carry the same marker.
   The Player also appends the line to `game-unattended.log` beside its exe, because its normal log folder may not exist yet.
2. **`Invoke-LaunchWatch.ps1`**: launches a program and watches it.

## Use

```powershell
.\scripts\launchwatch\Invoke-LaunchWatch.ps1 -Exe D:\game\DjehutiGamePlayer.exe -Arguments '--unattended','--world','lobby' `
    -RunSeconds 60 -ExpectedWindowTitle 'Strataforge' -OutDir D:\Temp\run1
echo $LASTEXITCODE
```

Success is one of: the program exits 0 within `-TimeoutSec` (default 120), or with `-RunSeconds N` it is still running and
healthy after N seconds (it is then stopped). The last line of output is `LAUNCHWATCH <RESULT> (code n) ...`; the same detail is
in `<OutDir>\result.json` (window title and text, screenshot path, matched log line). `stdout.log` and `stderr.log` are kept.

| Code | Result | Meaning |
| --- | --- | --- |
| 0 | OK | exited 0, or stayed healthy for `-RunSeconds` |
| 10 | DIALOG | an error/modal window appeared; `dialog.png` and the title and text are saved |
| 11 | HUNG | process not responding for `-HangSec` (default 15); `hung.png` saved |
| 12 | MARKER | `-ErrorPattern` (default `[FATAL-UNATTENDED]` or `[ERROR-UNATTENDED]`) seen in stdout, stderr or a `-LogFile` |
| 13 | EXIT_NONZERO | exited nonzero (or exited 0 before `-RunSeconds`) |
| 14 | TIMEOUT | did not exit within `-TimeoutSec` |
| 15 | LAUNCH_FAILED | the exe could not be started |
| 16 | STALLED | `-LogStallSec` > 0 and no watched log grew for that long |

A window counts as a dialog when it is a native dialog (`#32770`), its title looks like an error (`-ErrorTitlePattern`), or it is
a small captioned window without minimise/maximise. Give `-ExpectedWindowTitle` (regex) for the real game or editor window so
it is never taken for a dialog. `-ExpectNoWindows` makes any visible window a failure (for runs that must be headless).
Text is read from child controls and through UI Automation, so the JUCE alert text is captured too.

It only ever stops the process it started and that process's descendants, by id. It reads no environment variables and does
not touch the mouse or keyboard.

## Self-test

```powershell
.\scripts\launchwatch\Test-LaunchWatch.ps1 -WorkDir D:\Temp\lw-selftest
```

Builds a stub exe and checks every result above, including the real failure: a "Could not start game / Missing or corrupt
runtime dependency DjehutiGamePlayer.exe" box. A window flashes up briefly during the dialog and hung cases. Add
`-RealPlayer <CreationEnginePlayer.exe>` to also run the real player with no package, with `--unattended`.

## No windows on anyone's screen

For Djehuti/CreationEngine exes the watcher adds `--unattended` itself (pass `-AllowDialogs` to test the dialog on purpose). The self-test runs only window-free cases unless you pass `-ShowWindows`.
