TARGET := iphone:clang:10.3:5.0
ARCHS := armv7
SPIRAL_ROOT := $(abspath ..)

include $(THEOS)/makefiles/common.mk

BUNDLE_NAME = SpiralSettings
SpiralSettings_FILES = SpiralSettingsController.m
SpiralSettings_INSTALL_PATH = /Library/PreferenceBundles
SpiralSettings_CFLAGS = -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-parameter
SpiralSettings_FRAMEWORKS = UIKit Foundation CoreFoundation SystemConfiguration
SpiralSettings_PRIVATE_FRAMEWORKS = Preferences
SpiralSettings_LDFLAGS = -L$(SPIRAL_ROOT)/sdkcompat/out -F$(SPIRAL_ROOT)/sdkcompat/out -lsystem_c_ios5

include $(THEOS_MAKE_PATH)/bundle.mk
