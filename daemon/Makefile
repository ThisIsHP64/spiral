TARGET := iphone:clang:10.3:5.0
ARCHS := armv7
SPIRAL_ROOT := $(abspath ..)

include $(THEOS)/makefiles/common.mk

TOOL_NAME = spirald
spirald_FILES = spirald.c fetch.c install.c
spirald_INSTALL_PATH = /usr/libexec
spirald_CFLAGS = -std=c99 -Wall -Wextra -Wshadow -Werror -I$(SPIRAL_ROOT)/libspiral/include
spirald_FRAMEWORKS = CoreFoundation CFNetwork IOKit
spirald_PRIVATE_FRAMEWORKS = GraphicsServices
spirald_LDFLAGS = $(SPIRAL_ROOT)/libspiral/build/ios/libspiral.a -lz \
	-L$(SPIRAL_ROOT)/sdkcompat/out -lsystem_c_ios5

include $(THEOS_MAKE_PATH)/tool.mk

before-all::
	$(MAKE) -C $(SPIRAL_ROOT)/sdkcompat
	$(MAKE) -C $(SPIRAL_ROOT)/libspiral ios
