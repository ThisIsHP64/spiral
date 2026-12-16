TARGET := iphone:clang:10.3:5.0
ARCHS := armv7
SPIRAL_ROOT := $(abspath ..)

include $(THEOS)/makefiles/common.mk

TWEAK_NAME = Spiral
Spiral_FILES = Spiral.c
Spiral_CFLAGS = -std=c99 -Wall -Wextra -Werror
Spiral_FRAMEWORKS = CoreFoundation
Spiral_PRIVATE_FRAMEWORKS = GraphicsServices
Spiral_LDFLAGS = -L$(SPIRAL_ROOT)/sdkcompat/out -lsystem_c_ios5 -lobjc

include $(THEOS_MAKE_PATH)/tweak.mk
