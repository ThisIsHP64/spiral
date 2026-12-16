# Editing Spiral's text

All the text a user sees lives in four files. After editing any of them, rebuild with `make package` at the top level.

| What | File | Notes |
|---|---|---|
| Package name, author, one-line summary, long description | `layout/DEBIAN/control` | See below. |
| Settings row that opens the pane | `layout/Library/PreferenceLoader/Preferences/Spiral.plist` | The `label` value, currently `Spiral`. |
| Everything inside the pane: status, buttons, alerts, the explanation under "Siri" | `prefs/Resources/English.lproj/Spiral.strings` | Edit only the text on the right of each `=`. |
| Installer progress and error messages shown in the pane | `daemon/messages.h` | One `#define` per message, grouped by stage. |

## Package description (`layout/DEBIAN/control`)

- `Name:` is the name package managers show.
- `Author:` and `Maintainer:` are shown on the package page. Maintainer may include an email address in angle brackets.
- `Description:` takes the **short description** on the same line. Package lists show it, so keep it to one line.
- The **long description** follows on the next lines. Each of those lines must start with one space. For a blank line, write a single space followed by a full stop (` .`).
- The file must end with a newline, and it can't contain comment lines.
- Optional fields that package managers understand: `Depiction:` (a web page URL for the package page), `Homepage:` and `Icon:`.

## Pane text (`Spiral.strings`)

- Keys such as `"BUTTON_INSTALL"` are what the code asks for. Renaming a key shows the raw key in Settings, as happened with `ASSISTANT_ABOUT`.
- Inside the text, write a double quote as `\"` and a line break as `\n`.
- `STATUS_DOWNLOADING_PERCENT` must keep exactly one `%d`, which is where the percentage goes, and write a literal percent sign as `%%`. If the edited text breaks that rule, the pane falls back to `STATUS_DOWNLOADING`, so Settings can't crash.
- These strings are read at runtime. On a device you can edit `/Library/PreferenceBundles/SpiralSettings.bundle/English.lproj/Spiral.strings` directly to try wording out; close Settings and reopen it to see the change.
- To add a language, copy `English.lproj` to that language's folder, such as `French.lproj`, and translate the right-hand side.

## Installer messages (`daemon/messages.h`)

- Each message is a C string literal. Write a double quote as `\"`.
- Keep each placeholder (`%s`, `%ld`, `%llu`) in the same order and type. The build compiles with warnings as errors, so a mismatched placeholder fails the build instead of reaching a device.
- The `MSG_DETAIL_` messages appear under the status row while Spiral is working. The rest appear when an install or removal fails.

## Icon

The icon is drawn by `tools/icon/make_icon.py`, an original brushed-metal tile with a mint spiral and no third-party artwork. The script renders the shapes at 1024 px and scales them down into the pane bundle:

```bash
python3 tools/icon/make_icon.py prefs/Resources --readme docs/icon.png
```

It writes `icon.png` (29 px) and `icon@2x.png` (58 px) for the Settings row, and `package-icon.png` (64 px) for the package page, plus the 256 px `docs/icon.png` the README shows. The Settings row names `icon.png` in its PreferenceLoader plist, and iOS picks the `@2x` file on retina devices. The control file's `Icon:` field points at the package icon on the device. Colours, spiral turns and stroke width are constants at the top of the script, and the output is identical every time it runs.
