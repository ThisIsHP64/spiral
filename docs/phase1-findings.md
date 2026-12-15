# Phase 1 findings: iPhone 4 (5.1.1) compared with iPhone 4S (5.1.1)

Baseline device: the Fourscore emulator, iPhone3,1 (N90AP), iOS 5.1.1 **build 9B208** (the GSM-only rebuild). Source: iPhone4,1 (N94AP) 9B206 IPSW, SHA-1 `ac99928cc52fcb24502959ace3c36a63ba75ab6c`.

## The Siri client already ships on the iPhone 4

| Component | iPhone 4 5.1.1 | Notes |
|---|---|---|
| AssistantServices, AssistantUI, SAObjects, VoiceServices (code) | present in the shared cache, **identical UUID** to the 4S | no extraction, relinking or re-signing needed |
| AppSupport, SpringBoardServices, UIKit, libMobileGestalt, AudioToolbox | identical UUID | |
| GraphicsServices | present, different UUID (9B208 rebuild) | same ABI, only consulted for capabilities |
| SpringBoard `SBAssistantController` and activation code | present | gated by the capability |
| Preferences.app Siri passcode-lock and restrictions code | present | gated by the capability |
| AssistantUI.framework resources | present, same file list | |
| VoiceServices TTS voices | present | only `TTSResources/Tones` is missing |
| `SpringBoard.assistantUIBundle` executable | **missing** | the only Siri image that exists only in the 4S shared cache |

Overall, 448 of 520 shared images have identical UUIDs. The 72 that differ are telephony, media, ISP and the 9B208 libsystem rebuild, none of them Siri code.

## What the iPhone 4 lacks

Capabilities in `N94AP.plist` that `N90AP.plist` lacks: `assistant`, `dictation`, `bluetooth-le`, `display-mirroring`, `ptp-large-files`. Spiral reports only **`assistant` and `dictation`** (AssistantX also answers dictation), and nothing else.

Files that exist only on the 4S root filesystem, all installed at their stock paths:

| Path | Files | Size |
|---|---|---|
| `/System/Library/PrivateFrameworks/AssistantServices.framework/` (assistantd, assistant_service, assistant_analyzer, sounds, strings) | 44 | 0.6 MB |
| `/System/Library/PrivateFrameworks/SAObjects.framework/` (Info.plist, signature) | 3 | <0.1 MB |
| `/System/Library/Assistant/` (13 `.assistantBundle` plugins, 13 `.assistantUIBundle` UI plugins) | 608 | 5.7 MB |
| `/System/Library/PreferenceBundles/Assistant.bundle` (Siri settings pane) | 73 | 0.2 MB |
| `/System/Library/PrivateFrameworks/VoiceServices.framework/TTSResources/Tones` | 1 | <0.1 MB |
| `/Applications/Preferences.app/5.0~{General,Passcode Lock,Restrictions-}Assistant.plist` | 3 | <0.1 MB |
| `SpringBoard.assistantUIBundle` executable, from the 4S shared cache | 1 | small |
| Optional: 11 `*-Assistant.axbundle` / `AssistantUI.axbundle` VoiceOver bundles | 11 | |

Total: about 730 files, 6.5 MB, plus one cache image.

Launchd jobs (Spiral writes its own plists; none are copied): `com.apple.assistantd` (runs as `mobile`, MachServices `com.apple.assistant.{client,dictation,settings,sync}`), `com.apple.assistant_service` and `com.apple.assistant.analyzer`.

## Consequences for the plan

1. **No framework extraction, relinking or coexistence work.** The 4S on-disk binaries keep their original Apple signatures and load the iPhone 4's identical cached frameworks at the stock paths.
2. **The dyld extractor shrinks to one image** (`SpringBoard.assistantUIBundle`). That image alone is rebuilt, given a pseudo-signature with ldid, and installed. The manifest only needs that image's byte ranges inside the cache, not the whole 200 MB file.
3. **The installer can stop streaming early.** The rootfs is deflated, so the device must inflate from the start, but it can stop once it has passed the last byte range in the manifest. The cutoff gets measured in phase 2.
4. **The capability hook covers `assistant` and `dictation` only.**
5. **Installed files go to stock system paths.** Removal deletes exactly the manifest's paths plus Spiral's launchd plists, never anything that was already on the device.

## Emulator environment

Already installed: AssistantX 1.3.1, mobilesubstrate 0.9.7114, preferenceloader 2.2.6, ldid 1.2.1, openssh 6.7p1, and `com.skyglow.tlsfix` 1.3, which updates the system TLS stack so old iOS can reach modern servers. Access is key-only SSH over Fourscore's `--hostfwd tcp::2222-:22`.

## Still unverified

- Other 5.1.1 targets (iPhone 4 CDMA on 9B206, iPhone 3GS, iPod touch 3G and 4G): the Siri framework UUIDs are expected to match, since Apple built the shared frameworks once per build, but that needs confirming on those devices' caches.
- Whether Preferences.app loads `5.0~*.plist` specifier inserts on non-4S models. To be checked on the device in phase 3.
