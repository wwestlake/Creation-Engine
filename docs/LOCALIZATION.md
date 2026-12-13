# Localization

A game's interfaces are translated with a **string table** at `localization/strings.json` in the game's folder:

```json
{
  "formatVersion": 1,
  "kind": "djehuti.string-table",
  "defaultLanguage": "en",
  "languages": [
    { "code": "en", "name": "English" },
    { "code": "ja", "name": "Japanese", "font": "asset:<font asset id>" }
  ],
  "strings": {
    "menu.play": { "en": "Play", "ja": "..." },
    "menu.quit": { "en": "Quit", "ja": "..." }
  }
}
```

A text property in a game interface (label text, input placeholder, tooltip, list, tab and dropdown items) written as `@key`
shows that key's text in the current language. A key with no text in the current language shows the default language's text,
and a key the table does not have shows `[key]`, so a gap is visible. `@@` starts a literal `@`. Text a player types is never
looked up.

A language with a `font` uses that font asset for all interface text that names no font of its own, so a script the default
font lacks (Japanese, Chinese, Arabic ...) is drawn with a font that has it.

## Choosing the language

The default language is used until the player picks another. A control whose event handler is `engine.language.<code>`
(for example a button's activate handler `engine.language.ja`) switches to that language with no script. An interface script
can do the same through `engine_ui_call`:

| Operation | Arguments | Answer |
|---|---|---|
| `language.set` | `{"language": "ja"}` | true, or false for a language the table does not have |
| `language.get` | none | the current language code |
| `language.list` | none | the table's language codes |
| `text` | `{"key": "menu.play"}` | the key's text in the current language |

The choice applies to every interface of the running program at once (world panels are redrawn), and carries from the Player's
start menu into the game it starts. It is not yet saved between runs.

`game.client.inspect` reports `gameUi.localization`: language, default, languages, key count, font and problems (languages
missing texts, a default language that is not listed). Exported packages carry the table with the game's other files.

## Not built yet

A string table editor in the Engine (the file is edited as JSON for now), keeping the player's language between runs,
right-to-left layout, plural and number formatting, and localized text in gameplay scripts outside the interfaces.
