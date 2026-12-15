"""what spiral installs: the 4s source firmware and the siri paths taken from it.

see docs/phase1-findings.md for why exactly these paths are needed.
"""
from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class SourceFirmware:
    device: str
    version: str
    build: str
    url: str
    size: int
    sha1: str


SOURCE = SourceFirmware(
    device="iPhone4,1",
    version="5.1.1",
    build="9B206",
    url="https://secure-appldnld.apple.com/iOS5.1.1/041-4346.20120427.1RuDG/iPhone4,1_5.1.1_9B206_Restore.ipsw",
    size=841767623,
    sha1="ac99928cc52fcb24502959ace3c36a63ba75ab6c",
)

# directories copied recursively, with every file, folder and symlink beneath them
TREES = (
    "/System/Library/PrivateFrameworks/AssistantServices.framework",
    "/System/Library/PrivateFrameworks/SAObjects.framework",
    "/System/Library/Assistant",
    "/System/Library/PreferenceBundles/Assistant.bundle",
    "/System/Library/PrivateFrameworks/VoiceServices.framework/TTSResources/Tones",
    "/System/Library/AccessibilityBundles/AssistantUI.axbundle",
    "/System/Library/AccessibilityBundles/AddressBook-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/ChatKitAssistantUI-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/FMF-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/Mail-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/Maps-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/MobileTimer-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/Notes-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/Stocks-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/WAAnswer-Assistant.axbundle",
    "/System/Library/AccessibilityBundles/WeatherAssistantUI-Assistant.axbundle",
)

# single files whose parent directories already exist on every target device
FILES = (
    "/Applications/Preferences.app/5.0~General Assistant.plist",
    "/Applications/Preferences.app/5.0~Passcode Lock Assistant.plist",
    "/Applications/Preferences.app/5.0~Restrictions-Assistant.plist",
)

CACHE_PATH = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7"

# bundle executables that exist only inside the shared cache and must be extracted
CACHE_IMAGES = (
    "/System/Library/Assistant/UIPlugins/SpringBoard.assistantUIBundle/SpringBoard",
)
