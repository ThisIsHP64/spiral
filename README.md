<p align="center"><img src="docs/icon.png" width="128" height="128" alt="Spiral icon"></p>

<h1 align="center">Spiral</h1>

<p align="center">Siri enabler for non-Siri devices on iOS 5.1.1.</p>

Spiral turns on the iPhone 4S's Siri client on devices Apple never enabled it for. Siri's files come straight from Apple to the device, out of Apple's iPhone 4S restore image, and [AssistantX](http://cydia.skyglow.es/depictions/com.skyglow.assistantx/depictions/index.html) answers Siri's requests in place of Apple's dead servers.

The package ships no Apple files. It contains only Spiral's own code and a manifest of numbers (byte ranges, offsets, sizes, and hashes) that tells the device which parts of Apple's download to keep.

## Supported devices

| Device | Status |
|---|---|
| iPhone 4 (GSM and CDMA) | Tested |
| iPod touch (4th generation) | Expected to work, untested |
| iPhone 3GS | Expected to work, untested |
| iPod touch (3rd generation) | Expected to work, untested; has no built-in microphone, so needs a headset |

iOS 5.1.1 only. iPads aren't supported, because no iPad ever had a Siri interface on iOS 5.

## Requirements

- A jailbroken device on iOS 5.1.1
- MobileSubstrate, PreferenceLoader, ldid
- AssistantX (`com.skyglow.assistantx`), which handles Siri's requests
- TLSFix (`com.skyglow.tlsfix`), so iOS 5 can reach Apple's download server over modern TLS
- Wi-Fi, about 750 MB of download, and about 35 MB free on the system partition

## Install

1. Install the package with your package manager, or as root:

   ```bash
   dpkg -i dev.thisishp64.spiral_1.0_iphoneos-arm.deb
   ```

2. Open **Settings > Spiral** and tap **Install Siri**. Keep the device on Wi-Fi and charging. The download takes a few minutes, and progress shows in the pane.
3. Tap **Restart SpringBoard** when asked.
4. Turn Siri on in **Settings > General > Siri**, then hold the home button.

To remove Siri, tap **Remove Siri** in the pane, or uninstall the package: uninstalling removes every file Spiral installed and leaves the system as it was.

## How it works

- **Installer.** The pane never touches system files. It writes a request that launchd hands to `spirald`, a small root daemon that accepts only four fixed actions: install, remove, cancel, and restart SpringBoard. spirald streams Apple's restore image over HTTPS and stops as soon as it has everything it needs. It decrypts and decompresses only the parts listed in the manifest, rebuilds about 1,900 files, and checks each one against its SHA-256 before anything is placed. Placement is journaled, so an interrupted install can be rolled back cleanly.
- **Tweak.** iOS decides whether a device has Siri in three places: GraphicsServices (Settings and UIKit), MobileGestalt (Siri's own support check), and SpringBoard's platform table (the home button). The tweak answers yes for `assistant` and `dictation` in all three, and only while the installed files are present.
- **Settings pane.** Shows status and progress, and offers Install, Cancel, Remove, and Restart SpringBoard.

The `docs` folder has the details, from the firmware analysis to the installer's security properties.

## Building

You need [Theos](https://theos.dev) at `~/theos` with an iOS SDK, and Python 3 with Pillow for the icon script.

The manifest is generated from your own copy of the iPhone 4S iOS 5.1.1 (9B206) restore image, plus its root filesystem decryption key, which is public. Neither belongs in the repository: put them in `assets/firmware/`, which git ignores.

```bash
cd host
python3 -m spiral_host build --ipsw ../assets/firmware/iPhone4,1_5.1.1_9B206_Restore.ipsw \
    --key-file ../assets/firmware/keys.txt --work /tmp/spiral-work \
    --out ../build/manifest.json --out-bin ../build/manifest.spmf
cd ..
THEOS=~/theos make clean package FINALPACKAGE=1
```

The package is written to `packages/`.

Tests:

```bash
cd host && python3 -m unittest discover -s tests -t .
make -C libspiral test
```

## Repository layout

| Folder | Contents |
|---|---|
| `host/` | Python tools that read the restore image and generate the manifest |
| `libspiral/` | The C pipeline the device runs: stream, decrypt, decompress, rebuild, verify |
| `daemon/` | `spirald`, the root installer |
| `tweak/` | The capability hooks |
| `prefs/` | The Settings pane, its strings and icons |
| `shared/` | Paths and keys shared by the daemon and the pane |
| `sdkcompat/` | Shims that let a modern SDK build binaries iOS 5 can load |
| `layout/` | Package metadata and the launchd job |
| `tools/icon/` | The script that draws the icon |
| `docs/` | Findings and design notes |

## AI Usage Disclosure
I built Spiral with the assistance of Claude Code. If you do not want to use it because of this, I entirely understand. I thoroughly tested every feature by hand before adding it.

## Credits

- [AssistantX](http://cydia.skyglow.es/depictions/com.skyglow.assistantx/depictions/index.html) by Requis, which answers Siri's requests
- TLSFix by nfzerox and Requis, which lets iOS 5 make modern TLS connections

Both are available from the Skyglow repo (`http://cydia.skyglow.es`).

## License

Spiral is licensed under the GNU General Public License v3.0. See [LICENSE](LICENSE).

Siri, iPhone, iPod touch, and iOS are trademarks of Apple Inc. Spiral isn't affiliated with or endorsed by Apple.
