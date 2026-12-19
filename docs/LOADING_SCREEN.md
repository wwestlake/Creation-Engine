# Loading screen and headset start-up

The game client (editor Play window and exported Player) opens on the Engine's loading screen (`Source/Runtime/LoadingScreen.*`)
and keeps it up until the world is running. The Engine supplies the look; the game supplies everything else in its
game document (`engine/games.xml`):

```xml
<Game ...>
  <LoadingScreen background="ui/loading/background.png" logo="ui/loading/logo.png" title="Strataforge"
                 status="Loading..." fit="contain" showProgress="1" showPercent="1"
                 logoWidth="0.34" logoTop="0.10"
                 backdropColour="0b0e12" accentColour="f2b84b" textColour="f4efe6"
                 headsetTimeoutSeconds="8"/>
</Game>
```

- `background`, `logo`: game asset references (under the game's asset root, same resolution as game UI images). Decoded by
  content, so the file extension does not matter. Empty `background` = plain backdrop colour. Empty `logo` = `title` is drawn
  as a wordmark instead.
- `fit`: `contain` shows the whole artwork, `cover` fills the window and crops. Both keep the aspect ratio; nothing is stretched.
- `status`: default `Loading...`. The percentage appears where progress is measurable (stage fractions of the start); while
  scripts compile the bar is animated and shows no percentage.
- A game with no `<LoadingScreen/>` element gets a plain backdrop with the bar. `enabled="0"` turns it off.
- `headsetTimeoutSeconds` (1..120): how long the OpenXR lookup may take before the client reports "no headset" and plays on the desktop.

Responsiveness: stages that block the message thread repaint the screen first (`LoadingScreen::present`). The OpenXR runtime
lookup runs on a worker thread, never on the render thread; an immersive-only game with no headset falls back to desktop controls
and shows the reason on screen.

Diagnostics: every `juce::Logger` line is also appended to `logs\engine.log` beside the executable (previous run:
`engine.previous.log`); the OpenXR trace stays in `logs\openxr-diagnostics.log`. A watchdog logs `[watchdog]` lines when the
message thread stops answering for 3 s and when it recovers.
