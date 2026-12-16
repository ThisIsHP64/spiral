# host build and tests use the system zlib and openssl; the ios build uses the sdk zlib and commoncrypto
SRCS := src/manifest.c src/stream.c src/volume.c src/build.c src/crypto.c
OUT := build

HOST_CC ?= cc
HOST_CFLAGS := -std=c99 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 -Wall -Wextra -Wshadow -Wconversion \
	-Wno-sign-conversion -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude
HOST_LIBS := -lz -lcrypto

THEOS ?= $(HOME)/theos
IOS_BIN := $(THEOS)/toolchain/linux/iphone/bin
IOS_SDK := $(THEOS)/sdks/iPhoneOS10.3.sdk
IOS_CFLAGS := -std=c99 -target armv7-apple-ios5.0 -isysroot $(IOS_SDK) -miphoneos-version-min=5.0 \
	-Wall -Wextra -Wshadow -Werror -Os -Iinclude

.PHONY: all test test-firmware ios clean

all: $(OUT)/spiral_test

$(OUT)/spiral_test: $(SRCS) tests/spiral_test.c src/internal.h include/spiral.h
	@mkdir -p $(OUT)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(SRCS) tests/spiral_test.c $(HOST_LIBS)

test: $(OUT)/spiral_test
	$(OUT)/spiral_test

# needs the binary manifest and the ipsw: make test-firmware SPMF=... IPSW=...
test-firmware: $(OUT)/spiral_test
	$(OUT)/spiral_test "$(SPMF)" "$(IPSW)"

ios: $(OUT)/ios/libspiral.a

$(OUT)/ios/libspiral.a: $(SRCS) src/internal.h include/spiral.h
	@mkdir -p $(OUT)/ios
	cd $(OUT)/ios && $(IOS_BIN)/clang $(IOS_CFLAGS:-Iinclude=-I$(CURDIR)/include) -c $(addprefix $(CURDIR)/,$(SRCS))
	$(IOS_BIN)/libtool -static -o $@ $(addprefix $(OUT)/ios/,$(notdir $(SRCS:.c=.o)))

clean:
	rm -rf $(OUT)
