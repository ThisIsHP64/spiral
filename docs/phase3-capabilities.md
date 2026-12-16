# Phase 3: how iOS 5.1.1 decides whether a device has Siri

This is static analysis of the iPhone 4 (N90, 9B208) shared cache and the 4S binaries rebuilt from 9B206. It was done with `host/spiral_host` plus `llvm-mc` and `llvm-nm`.

## Where Siri is checked

Siri and dictation are gated only by GraphicsServices capabilities: `kGSAssistantCapability` (`"assistant"`) and `kGSDictationCapability` (`"dictation"`). These are the only images that import those constants:

| Image | Imports |
|---|---|
| SpringBoard (app binary) | `GSSystemHasCapability`, `GSSystemCopyCapability`, both constants |
| Preferences (app binary and framework) | `GSSystemHasCapability`, `GSSystemCopyCapability`, both constants |
| AssistantServices | `GSSystemHasCapability`, `MGCopyAnswer`, both constants |
| UIKit | `GSSystemHasCapability`, `GSSystemCopyCapability`, `kGSDictationCapability` (the keyboard dictation key) |
| KeyboardSettings | `GSSystemHasCapability`, `kGSDictationCapability` |

libMobileGestalt has no Siri or dictation keys of its own on 5.1.1, and GraphicsServices doesn't import MobileGestalt. But AssistantServices does ask MobileGestalt directly, which the emulator showed at runtime (see "AssistantServices asks MobileGestalt" below). So both GraphicsServices and MobileGestalt need the hook.

assistantd asks MobileGestalt only for `ProductType`, `BuildVersion`, `ProductVersion` and `DeviceName`. These look like request metadata, not a device gate. Phase 5 confirms this at runtime.

## The single choke point

In the iPhone 4's GraphicsServices, `GSSystemHasCapability` and `GSSystemCopyCapability` both call the same exported internal function, `_getCapability` (symbol `__getCapability`), while holding GraphicsServices' capability lock:

- `GSSystemHasCapability(key)` returns `CFBooleanGetValue(v)` if `_getCapability(key)` is a CFBoolean, and false otherwise.
- `GSSystemCopyCapability(key)` returns `CFRetain(_getCapability(key))`.

The tweak hooks `__getCapability` and returns `kCFBooleanTrue` for exactly `"assistant"` and `"dictation"`. This keeps every GraphicsServices capability API consistent: Has, Copy, and anything else built on `_getCapability`. If a device's GraphicsServices doesn't export `__getCapability`, the tweak hooks `GSSystemHasCapability` and `GSSystemCopyCapability` directly. The tier 2 devices haven't been checked yet.

The whole-dictionary form (`GSSystemCopyCapability(NULL)`) returns a copy of the dictionary with `assistant` and `dictation` set to true, because Preferences filters its `requiredCapabilities` specifiers against that dictionary rather than asking key by key. The copy is cached and never freed, because callers of `_getCapability` hold the result without retaining it. installd, which matches App Store apps against device capabilities, isn't in the Substrate filter, so it still sees the stock dictionary.

## AssistantServices asks MobileGestalt

The Siri switch reads `-[AssistantController assistantEnabled:]`, which returns `[[AFPreferences sharedPreferences] assistantIsEnabled] && [AFConnection assistantIsSupportedForLanguageCode:error:]`. Both `+assistantIsSupported` and the language check begin with a small internal function that does `CFEqual(MGCopyAnswer(kGSAssistantCapability, NULL), kCFBooleanTrue)`. A sibling function does the same for `kGSDictationCapability`. The stub targets were resolved on the device by following the stubs' lazy pointers and calling `dladdr`. MobileGestalt answers `NULL` for both keys on the iPhone 4, so the check fails with `kAFAssistantErrorDomain` error 400, and the switch flips itself back off.

The tweak therefore also hooks `MGCopyAnswer` and answers `kCFBooleanTrue`, retained under the copy rule, for exactly those two keys. It hooks `MGGetBoolAnswer` too where it exists; it doesn't exist on 5.1.1. On the emulator, with the tweak loaded, `+assistantIsSupported` and `assistantIsSupportedForLanguageCode:@"en-US"` both return YES, and they return NO without it.

## SpringBoard keeps its own table

On a home button hold, SpringBoard opens Siri only if `+[SBAssistantController shouldEnterAssistant]` is true. Otherwise it falls back to Voice Control. That method needs `supportedAndEnabled`, which in turn needs three things: `deviceSupported`, the user's preference, and AssistantServices' language check for VoiceServices' spoken language. `deviceSupported` returns a developer override default or `[[SBPlatformController sharedInstance] hasCapability:kGSAssistantCapability]`. `SBPlatformController` answers from its own capability table, built from the device's platform plist, and never calls GraphicsServices. So on the emulator it reported 0 while every other check passed.

The tweak hooks `-[SBPlatformController infoForCapability:]`, which `hasCapability:` reads, and returns `kCFBooleanTrue` for the two keys. A temporary SpringBoard probe confirmed the result after a respring: `deviceSupported`, `supportedAndEnabled` and `shouldEnterAssistant` all became 1, and `+[SBVoiceControlAlert shouldEnterVoiceControl]` became 0.

## Processes that need the hook

- Every UIKit process: SpringBoard, Preferences, and any app that shows the keyboard with its dictation key.
- assistantd, assistant_service and assistant_analyzer, which don't link UIKit.

The Substrate filter covers both groups: bundle `com.apple.UIKit` plus those three executables.
